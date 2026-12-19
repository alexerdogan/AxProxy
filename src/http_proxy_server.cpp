#include "axproxy/http_proxy_server.hpp"
#include "axproxy/amp_forwarder.hpp"
#include "axproxy/backend_forwarder.hpp"
#include "axproxy/http_request_parser.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"
#include "axproxy/vercel_forwarder.hpp"

#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace axproxy {

namespace {

constexpr int kBacklog = 128;
constexpr int kClientTimeoutSec = 30;
constexpr int kMaxConcurrentRequests = 256;
constexpr auto kAbortWait = std::chrono::milliseconds(2000);

void set_client_timeouts(int fd) {
    timeval tv{};
    tv.tv_sec = kClientTimeoutSec;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    // Also bound writes so a client that stops reading can't pin a worker thread
    // for the full lifetime of a large/streamed response.
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void send_plain(int fd, int status, const std::string& body) {
    send_all(fd, build_http_response(status, {{"Content-Type", "text/plain"}}, body));
}

int create_listener(uint16_t port, std::string& error) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        error = std::string("cannot create a socket: ") + std::strerror(errno);
        return -1;
    }
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(fd, kBacklog) != 0) {
        error = "cannot listen on 127.0.0.1:" + std::to_string(port) + ": " + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    return fd;
}

bool authenticate(const HttpRequest& request, const std::vector<std::string>& api_keys) {
    if (api_keys.empty()) return true;

    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "x-api-key") {
            for (const auto& key : api_keys) {
                if (v == key) return true;
            }
        }
        if (lower == "authorization" && starts_with(v, "Bearer ")) {
            const auto token = v.substr(7);
            for (const auto& key : api_keys) {
                if (token == key) return true;
            }
        }
    }
    return false;
}

} // namespace

struct HttpProxyServer::State {
    ProxySettings settings;
    std::array<std::unique_ptr<Forwarder>, static_cast<size_t>(ForwardTarget::Count)> forwarders;

    explicit State(ProxySettings s) : settings(std::move(s)) {
        forwarders[static_cast<size_t>(ForwardTarget::Backend)] =
            std::make_unique<BackendForwarder>(settings.backend_port, settings.timeouts);
        forwarders[static_cast<size_t>(ForwardTarget::Amp)] =
            std::make_unique<AmpForwarder>(settings.api_keys, settings.amp_api_key, settings.timeouts);
        if (settings.vercel.is_active()) {
            forwarders[static_cast<size_t>(ForwardTarget::Vercel)] =
                std::make_unique<VercelForwarder>(settings.vercel.api_key, settings.timeouts);
        }
    }
};

// Shared with the worker threads, so it outlives the server if a worker is still running.
struct HttpProxyServer::Shared {
    std::mutex mutex;
    std::condition_variable changed;
    std::shared_ptr<const State> state;
    std::unordered_set<int> client_fds;
    int backend_requests = 0;
    bool backend_paused = false;
    // Bumped by abort_all(), so requests waiting for a paused backend give up.
    unsigned abort_generation = 0;

    explicit Shared(std::shared_ptr<const State> initial) : state(std::move(initial)) {}

    std::shared_ptr<const State> snapshot() {
        std::lock_guard lock(mutex);
        return state;
    }

    void set_state(std::shared_ptr<const State> next) {
        std::lock_guard lock(mutex);
        state = std::move(next);
    }

    void add(int fd) {
        std::lock_guard lock(mutex);
        client_fds.insert(fd);
    }

    void finish(int fd) {
        {
            // Closing under the lock guarantees abort_all() never shuts down a
            // descriptor number that has already been reused.
            std::lock_guard lock(mutex);
            client_fds.erase(fd);
            ::close(fd);
        }
        changed.notify_all();
    }

    int count() {
        std::lock_guard lock(mutex);
        return static_cast<int>(client_fds.size());
    }

    int backend_count() {
        std::lock_guard lock(mutex);
        return backend_requests;
    }

    // Checking the pause and counting the request happen under one lock: once
    // the daemon has paused the backend and seen the count reach zero, no
    // request can still be on its way to the old backend.
    bool backend_begin(std::chrono::milliseconds wait) {
        std::unique_lock lock(mutex);
        const unsigned generation = abort_generation;
        changed.wait_for(lock, wait, [&] { return !backend_paused || abort_generation != generation; });
        if (backend_paused || abort_generation != generation) return false;
        ++backend_requests;
        return true;
    }

    void backend_end() {
        {
            std::lock_guard lock(mutex);
            --backend_requests;
        }
        changed.notify_all();
    }

    void set_backend_paused(bool paused) {
        {
            std::lock_guard lock(mutex);
            backend_paused = paused;
        }
        changed.notify_all();
    }

    bool wait_idle(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, timeout, [this] { return client_fds.empty(); });
    }

    // Shutting a socket down makes the worker's next send or poll fail, which ends the request.
    int abort_all() {
        int aborted = 0;
        {
            std::lock_guard lock(mutex);
            ++abort_generation;
            for (const int fd : client_fds) ::shutdown(fd, SHUT_RDWR);
            aborted = static_cast<int>(client_fds.size());
        }
        changed.notify_all();
        return aborted;
    }
};

HttpProxyServer::HttpProxyServer(ProxySettings settings)
    : shared_(std::make_shared<Shared>(std::make_shared<const State>(std::move(settings)))) {}

HttpProxyServer::~HttpProxyServer() {
    if (pending_listen_fd_ >= 0) ::close(pending_listen_fd_);
}

bool HttpProxyServer::listen(uint16_t port, std::string& error) {
    const int fd = create_listener(port, error);
    if (fd < 0) return false;
    std::lock_guard lock(listen_mutex_);
    if (pending_listen_fd_ >= 0) ::close(pending_listen_fd_);
    pending_listen_fd_ = fd;
    return true;
}

void HttpProxyServer::update_settings(ProxySettings settings) {
    shared_->set_state(std::make_shared<const State>(std::move(settings)));
}

void HttpProxyServer::pause_backend() { shared_->set_backend_paused(true); }

void HttpProxyServer::resume_backend() { shared_->set_backend_paused(false); }

int HttpProxyServer::requests_in_flight() const { return shared_->count(); }

int HttpProxyServer::backend_requests_in_flight() const { return shared_->backend_count(); }

int HttpProxyServer::drain(std::chrono::milliseconds grace) {
    if (shared_->wait_idle(grace)) return 0;
    const int aborted = shared_->abort_all();
    shared_->wait_idle(kAbortWait);
    return aborted;
}

void HttpProxyServer::run(const std::atomic<bool>& running) {
    int listen_fd = -1;
    while (running.load()) {
        {
            std::lock_guard lock(listen_mutex_);
            if (pending_listen_fd_ >= 0) {
                if (listen_fd >= 0) ::close(listen_fd);
                listen_fd = std::exchange(pending_listen_fd_, -1);
            }
        }
        if (listen_fd < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        pollfd p{listen_fd, POLLIN, 0};
        if (::poll(&p, 1, 250) <= 0) continue;

        const int client_fd = ::accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (client_fd < 0) {
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        set_client_timeouts(client_fd);

        if (shared_->count() >= kMaxConcurrentRequests) {
            send_plain(client_fd, 503, "Service Unavailable");
            ::close(client_fd);
            continue;
        }

        auto shared = shared_;
        shared->add(client_fd);
        try {
            std::thread([client_fd, shared]() {
                try {
                    serve(client_fd, *shared);
                } catch (...) {
                }
                shared->finish(client_fd);
            }).detach();
        } catch (const std::system_error&) {
            send_plain(client_fd, 503, "Service Unavailable");
            shared->finish(client_fd);
        }
    }
    if (listen_fd >= 0) ::close(listen_fd);
}

void HttpProxyServer::serve(int client_fd, Shared& shared) {
    auto state = shared.snapshot();

    std::string raw_request;
    if (!HttpRequestParser::read_request(client_fd, raw_request)) {
        send_plain(client_fd, 400, "Invalid request");
        return;
    }

    HttpRequest request;
    if (!HttpRequestParser::parse(raw_request, request)) {
        send_plain(client_fd, 400, "Invalid request");
        return;
    }

    if (!authenticate(request, state->settings.api_keys)) {
        send_plain(client_fd, 401, "Unauthorized");
        return;
    }

    for (const auto& [k, v] : request.headers) {
        if (lowercase(k) == "transfer-encoding" && lowercase(trim(v)) != "identity") {
            send_plain(client_fd, 411, "Length Required");
            return;
        }
    }

    const auto rewritten = ThinkingProxyLogic::rewrite_request(
        request.method, request.path, request.body, state->settings.vercel, state->settings.rewrite);

    if (rewritten.target == ForwardTarget::Redirect) {
        const std::string resp = "HTTP/1.1 302 Found\r\nLocation: " + rewritten.redirect_location +
                                 "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(client_fd, resp);
        return;
    }

    struct BackendScope {
        Shared* shared = nullptr;
        ~BackendScope() {
            if (shared != nullptr) shared->backend_end();
        }
    } backend_scope;
    if (rewritten.target == ForwardTarget::Backend) {
        if (!shared.backend_begin(std::chrono::milliseconds(state->settings.timeouts.connect_ms))) {
            send_plain(client_fd, 503, "The backend is restarting; try again");
            return;
        }
        backend_scope.shared = &shared;
        // The request may have waited for a backend restart; use the backend as it is now.
        state = shared.snapshot();
    }

    const auto index = static_cast<size_t>(rewritten.target);
    const Forwarder* forwarder = index < state->forwarders.size() ? state->forwarders[index].get() : nullptr;
    if (forwarder == nullptr) {
        send_plain(client_fd, 502, "Bad Gateway");
        return;
    }

    const auto result = forwarder->forward(client_fd, request, rewritten);
    if (!result.responded) send_plain(client_fd, result.error_status, reason_phrase(result.error_status));
}

} // namespace axproxy
