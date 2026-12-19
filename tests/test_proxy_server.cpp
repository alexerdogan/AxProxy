#include "axproxy/http_proxy_server.hpp"
#include "axproxy/string_utils.hpp"
#include "test_support.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <exception>
#include <mutex>
#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

const std::string kAuth = "Authorization: Bearer local-key";

template <typename Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!predicate()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

int listen_on(uint16_t port, uint16_t& bound_port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(fd, 16) != 0 ||
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        return -1;
    }
    bound_port = ntohs(addr.sin_port);
    return fd;
}

uint16_t unused_port() {
    uint16_t port = 0;
    const int fd = listen_on(0, port);
    REQUIRE(fd >= 0);
    ::close(fd);
    return port;
}

bool peer_closed(int fd) {
    pollfd p{fd, POLLRDHUP, 0};
    return ::poll(&p, 1, 0) > 0 && (p.revents & (POLLRDHUP | POLLHUP | POLLERR)) != 0;
}

void send_text(int fd, const std::string& data) {
    ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
}

bool read_request(int fd, std::string& head, std::string& body) {
    std::string data;
    char buf[4096];
    size_t header_end = std::string::npos;
    while ((header_end = data.find("\r\n\r\n")) == std::string::npos) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        data.append(buf, static_cast<size_t>(n));
    }
    head = data.substr(0, header_end + 4);
    body = data.substr(header_end + 4);
    size_t length = 0;
    const auto lower = axproxy::lowercase(head);
    if (const auto pos = lower.find("\r\ncontent-length:"); pos != std::string::npos) {
        length = std::stoul(head.substr(pos + 17));
    }
    while (body.size() < length) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        body.append(buf, static_cast<size_t>(n));
    }
    return true;
}

struct Recorded {
    std::string head;
    std::string body;
};

// A minimal stand-in for the backend that records requests and can stream,
// stall, or answer with something that is not HTTP.
class FakeBackend {
public:
    explicit FakeBackend(uint16_t port = 0) {
        listen_fd_ = listen_on(port, port_);
        REQUIRE(listen_fd_ >= 0);
        acceptor_ = std::thread([this] { accept_loop(); });
    }
    ~FakeBackend() {
        stopping_ = true;
        stream_released_ = true;
        acceptor_.join();
        for (auto& handler : handlers_) handler.join();
        ::close(listen_fd_);
    }
    FakeBackend(const FakeBackend&) = delete;
    FakeBackend& operator=(const FakeBackend&) = delete;

    uint16_t port() const { return port_; }
    void hold_stream() { stream_released_ = false; }
    void release_stream() { stream_released_ = true; }
    int abandoned_requests() const { return abandoned_; }

    size_t request_count() {
        std::lock_guard lock(mutex_);
        return requests_.size();
    }
    Recorded last_request() {
        std::lock_guard lock(mutex_);
        return requests_.empty() ? Recorded{} : requests_.back();
    }

private:
    void accept_loop() {
        while (!stopping_) {
            pollfd p{listen_fd_, POLLIN, 0};
            if (::poll(&p, 1, 50) <= 0) continue;
            const int fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) continue;
            handlers_.emplace_back([this, fd] {
                handle(fd);
                ::close(fd);
            });
        }
    }

    void handle(int fd) {
        Recorded request;
        if (!read_request(fd, request.head, request.body)) return;
        {
            std::lock_guard lock(mutex_);
            requests_.push_back(request);
        }
        const std::string line = request.head.substr(0, request.head.find("\r\n"));
        if (line.find(" /v1/stream ") != std::string::npos) {
            send_text(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\ndata: one\n\n");
            wait_until([this] { return stream_released_.load(); }, 5s);
            send_text(fd, "data: two\n\n");
            return;
        }
        if (line.find(" /v1/slow ") != std::string::npos) {
            const auto deadline = Clock::now() + 3s;
            while (Clock::now() < deadline && !stopping_) {
                if (peer_closed(fd)) {
                    ++abandoned_;
                    return;
                }
                std::this_thread::sleep_for(10ms);
            }
        }
        if (line.find(" /v1/garbage ") != std::string::npos) {
            send_text(fd, "this is not HTTP\r\n\r\n");
            return;
        }
        const std::string body = "{\"ok\":true}";
        send_text(fd, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                          std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    }

    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> stream_released_{true};
    std::atomic<int> abandoned_{0};
    std::mutex mutex_;
    std::vector<Recorded> requests_;
    std::vector<std::thread> handlers_;
    std::thread acceptor_;
};

class ProxyUnderTest {
public:
    explicit ProxyUnderTest(axproxy::ProxySettings settings) : server_(std::move(settings)) {
        std::string error;
        for (int attempt = 0; attempt < 5 && port_ == 0; ++attempt) {
            const uint16_t candidate = unused_port();
            if (server_.listen(candidate, error)) port_ = candidate;
        }
        REQUIRE(port_ != 0);
        thread_ = std::thread([this] { server_.run(running_); });
    }
    ~ProxyUnderTest() {
        running_ = false;
        thread_.join();
        server_.drain(2000ms);
    }
    ProxyUnderTest(const ProxyUnderTest&) = delete;
    ProxyUnderTest& operator=(const ProxyUnderTest&) = delete;

    axproxy::HttpProxyServer& server() { return server_; }
    uint16_t port() const { return port_; }

private:
    axproxy::HttpProxyServer server_;
    std::atomic<bool> running_{true};
    uint16_t port_ = 0;
    std::thread thread_;
};

int connect_client(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    REQUIRE(fd >= 0);
    timeval tv{};
    tv.tv_sec = 10;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    return fd;
}

std::string read_all(int fd) {
    std::string out;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

std::string read_until(int fd, const std::string& marker, std::chrono::milliseconds timeout) {
    std::string out;
    char buf[4096];
    const auto deadline = Clock::now() + timeout;
    while (out.find(marker) == std::string::npos && Clock::now() < deadline) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

std::string request(const std::string& method, const std::string& path, const std::string& body,
                    const std::vector<std::string>& headers) {
    std::string out = method + " " + path + " HTTP/1.1\r\nHost: localhost\r\n";
    for (const auto& header : headers) out += header + "\r\n";
    if (!body.empty() || method == "POST") out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    return out + "\r\n" + body;
}

std::string exchange(uint16_t port, const std::string& raw) {
    const int fd = connect_client(port);
    send_text(fd, raw);
    auto response = read_all(fd);
    ::close(fd);
    return response;
}

std::string status_line(const std::string& response) { return response.substr(0, response.find("\r\n")); }

std::string body_of(const std::string& response) {
    const auto pos = response.find("\r\n\r\n");
    return pos == std::string::npos ? std::string() : response.substr(pos + 4);
}

axproxy::ProxySettings settings_for(uint16_t backend_port) {
    axproxy::ProxySettings settings;
    settings.backend_port = backend_port;
    settings.api_keys = {"local-key"};
    settings.timeouts.connect_ms = 1000;
    settings.timeouts.idle_ms = 5000;
    return settings;
}

void test_authentication(FakeBackend& backend, ProxyUnderTest& proxy) {
    const auto before = backend.request_count();
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {}))) == "HTTP/1.1 401 Unauthorized");
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {"Authorization: Bearer wrong"}))) ==
          "HTTP/1.1 401 Unauthorized");
    CHECK(backend.request_count() == before);
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {kAuth}))) == "HTTP/1.1 200 OK");
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {"x-api-key: local-key"}))) == "HTTP/1.1 200 OK");
    CHECK(backend.request_count() == before + 2);
}

void test_request_forwarding(FakeBackend& backend, ProxyUnderTest& proxy) {
    const std::string body = R"({ "model": "claude-sonnet-4", "messages": [{"role": "user", "content": [{"type": "text", "text": "hi", "cache_control": {"type": "ephemeral"}}]}] })";
    const auto response = exchange(proxy.port(), request("POST", "/v1/messages", body,
        {kAuth, "Content-Type: application/json", "Connection: keep-alive", "Proxy-Authorization: Basic eA=="}));
    CHECK(status_line(response) == "HTTP/1.1 200 OK");
    CHECK(body_of(response) == "{\"ok\":true}");

    const auto recorded = backend.last_request();
    CHECK(axproxy::starts_with(recorded.head, "POST /v1/messages HTTP/1.1\r\n"));
    CHECK(recorded.body == body);
    const auto head = axproxy::lowercase(recorded.head);
    CHECK(head.find("\r\nconnection: close\r\n") != std::string::npos);
    CHECK(head.find("keep-alive") == std::string::npos);
    CHECK(head.find("proxy-authorization") == std::string::npos);
    CHECK(head.find("\r\nhost: 127.0.0.1:" + std::to_string(backend.port()) + "\r\n") != std::string::npos);
}

void test_cache_control_and_thinking(FakeBackend& backend, ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    const std::string body = R"({"model":"claude-sonnet-4-thinking-8000","max_tokens":100,"messages":[{"role":"user","content":[{"type":"text","text":"hi","cache_control":{"type":"ephemeral"}}]}]})";
    CHECK(status_line(exchange(proxy.port(), request("POST", "/v1/messages", body, {kAuth}))) == "HTTP/1.1 200 OK");
    auto recorded = backend.last_request();
    auto j = nlohmann::json::parse(recorded.body, nullptr, false);
    REQUIRE(!j.is_discarded());
    CHECK(j["model"] == "claude-sonnet-4");
    CHECK(j["thinking"]["budget_tokens"] == 8000);
    CHECK(j["max_tokens"].get<int>() > 8000);
    CHECK(j["messages"][0]["content"][0].contains("cache_control"));
    CHECK(axproxy::lowercase(recorded.head).find("\r\nanthropic-beta: interleaved-thinking-2025-05-14\r\n") != std::string::npos);

    settings.rewrite.strip_cache_control = true;
    proxy.server().update_settings(settings);
    CHECK(status_line(exchange(proxy.port(), request("POST", "/v1/messages", body, {kAuth}))) == "HTTP/1.1 200 OK");
    j = nlohmann::json::parse(backend.last_request().body, nullptr, false);
    REQUIRE(!j.is_discarded());
    CHECK(!j["messages"][0]["content"][0].contains("cache_control"));
    settings.rewrite.strip_cache_control = false;
    proxy.server().update_settings(settings);
}

void test_streaming_is_incremental(FakeBackend& backend, ProxyUnderTest& proxy) {
    backend.hold_stream();
    const int fd = connect_client(proxy.port());
    send_text(fd, request("POST", "/v1/stream", "{}", {kAuth}));
    std::string received = read_until(fd, "data: one", 3s);
    CHECK(status_line(received) == "HTTP/1.1 200 OK");
    CHECK(received.find("data: one") != std::string::npos);
    CHECK(received.find("data: two") == std::string::npos);
    backend.release_stream();
    received += read_all(fd);
    ::close(fd);
    CHECK(received.find("data: two") != std::string::npos);
}

void test_client_gone_mid_stream(FakeBackend& backend, ProxyUnderTest& proxy) {
    backend.hold_stream();
    const int fd = connect_client(proxy.port());
    send_text(fd, request("POST", "/v1/stream", "{}", {kAuth}));
    CHECK(read_until(fd, "data: one", 3s).find("data: one") != std::string::npos);
    linger hard_close{1, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_LINGER, &hard_close, sizeof(hard_close));
    ::close(fd);
    backend.release_stream();
    // Still running here means writing to the vanished client raised no SIGPIPE.
    CHECK(wait_until([&] { return proxy.server().requests_in_flight() == 0; }, 3s));
}

void test_client_disconnect_stops_upstream(FakeBackend& backend, ProxyUnderTest& proxy) {
    const int abandoned = backend.abandoned_requests();
    const auto before = backend.request_count();
    const int fd = connect_client(proxy.port());
    send_text(fd, request("POST", "/v1/slow", "{}", {kAuth}));
    REQUIRE(wait_until([&] { return backend.request_count() == before + 1; }, 2s));
    ::close(fd);
    const auto closed_at = Clock::now();
    CHECK(wait_until([&] { return backend.abandoned_requests() == abandoned + 1; }, 2s));
    CHECK(Clock::now() - closed_at < 1500ms);
    CHECK(wait_until([&] { return proxy.server().requests_in_flight() == 0; }, 2s));
    CHECK(proxy.server().backend_requests_in_flight() == 0);
}

void test_idle_timeout(ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    auto impatient = settings;
    impatient.timeouts.idle_ms = 500;
    proxy.server().update_settings(impatient);
    const auto start = Clock::now();
    CHECK(status_line(exchange(proxy.port(), request("POST", "/v1/slow", "{}", {kAuth}))) == "HTTP/1.1 504 Gateway Timeout");
    const auto elapsed = Clock::now() - start;
    CHECK(elapsed >= 400ms && elapsed < 2500ms);
    proxy.server().update_settings(settings);
}

void test_upstream_failures(ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    CHECK(status_line(exchange(proxy.port(), request("POST", "/v1/garbage", "{}", {kAuth}))) == "HTTP/1.1 502 Bad Gateway");

    // Refused connections are retried for connect_ms, then reported as 502.
    auto down = settings;
    down.backend_port = unused_port();
    down.timeouts.connect_ms = 300;
    proxy.server().update_settings(down);
    const auto start = Clock::now();
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {kAuth}))) == "HTTP/1.1 502 Bad Gateway");
    const auto elapsed = Clock::now() - start;
    CHECK(elapsed >= 250ms && elapsed < 2s);
    proxy.server().update_settings(settings);
}

void test_client_gone_while_backend_down(ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    auto down = settings;
    down.backend_port = unused_port();
    down.timeouts.connect_ms = 5000;
    proxy.server().update_settings(down);
    const int fd = connect_client(proxy.port());
    send_text(fd, request("GET", "/v1/models", "", {kAuth}));
    REQUIRE(wait_until([&] { return proxy.server().backend_requests_in_flight() == 1; }, 2s));
    ::close(fd);
    // The proxy stops retrying the backend once the client is gone.
    CHECK(wait_until([&] { return proxy.server().requests_in_flight() == 0; }, 1500ms));
    proxy.server().update_settings(settings);
}
void test_waits_for_a_restarting_backend(ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    const uint16_t port = unused_port();
    auto restarting = settings;
    restarting.backend_port = port;
    restarting.timeouts.connect_ms = 3000;
    proxy.server().update_settings(restarting);

    std::string response;
    std::thread client([&] { response = exchange(proxy.port(), request("GET", "/v1/models", "", {kAuth})); });
    std::this_thread::sleep_for(400ms);
    {
        FakeBackend late(port);
        client.join();
    }
    CHECK(status_line(response) == "HTTP/1.1 200 OK");
    proxy.server().update_settings(settings);
}

void test_paused_backend(FakeBackend& backend, ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    // A request waits while the backend is paused, then goes to the backend configured when it resumes.
    FakeBackend replacement;
    auto patient = settings;
    patient.timeouts.connect_ms = 3000;
    proxy.server().update_settings(patient);
    const auto before = backend.request_count();
    proxy.server().pause_backend();

    std::string response;
    std::thread client([&] { response = exchange(proxy.port(), request("GET", "/v1/models", "", {kAuth})); });
    REQUIRE(wait_until([&] { return proxy.server().requests_in_flight() == 1; }, 2s));
    std::this_thread::sleep_for(300ms);
    CHECK(proxy.server().backend_requests_in_flight() == 0);
    auto moved = patient;
    moved.backend_port = replacement.port();
    proxy.server().update_settings(moved);
    proxy.server().resume_backend();
    client.join();
    CHECK(status_line(response) == "HTTP/1.1 200 OK");
    CHECK(replacement.request_count() == 1);
    CHECK(backend.request_count() == before);

    // A backend that stays paused answers 503 once the connect timeout runs out.
    auto quick = settings;
    quick.timeouts.connect_ms = 300;
    proxy.server().update_settings(quick);
    proxy.server().pause_backend();
    const auto start = Clock::now();
    response = exchange(proxy.port(), request("GET", "/v1/models", "", {kAuth}));
    const auto elapsed = Clock::now() - start;
    CHECK(status_line(response) == "HTTP/1.1 503 Service Unavailable");
    CHECK(elapsed >= 250ms && elapsed < 2s);

    // Local responses don't wait for the backend.
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {}))) == "HTTP/1.1 401 Unauthorized");
    proxy.server().resume_backend();
    proxy.server().update_settings(settings);
    CHECK(status_line(exchange(proxy.port(), request("GET", "/v1/models", "", {kAuth}))) == "HTTP/1.1 200 OK");
}
void test_drain_aborts_stuck_requests(FakeBackend& backend, ProxyUnderTest& proxy, axproxy::ProxySettings settings) {
    const auto before = backend.request_count();
    const int fd = connect_client(proxy.port());
    send_text(fd, request("POST", "/v1/slow", "{}", {kAuth}));
    REQUIRE(wait_until([&] { return backend.request_count() == before + 1; }, 2s));
    CHECK(proxy.server().requests_in_flight() == 1);
    CHECK(proxy.server().backend_requests_in_flight() == 1);

    const auto start = Clock::now();
    CHECK(proxy.server().drain(200ms) == 1);
    CHECK(Clock::now() - start < 2s);
    CHECK(read_all(fd).empty());
    ::close(fd);
    CHECK(proxy.server().requests_in_flight() == 0);
    CHECK(proxy.server().backend_requests_in_flight() == 0);

    // A drain also releases requests waiting for a paused backend.
    auto patient = settings;
    patient.timeouts.connect_ms = 5000;
    proxy.server().update_settings(patient);
    proxy.server().pause_backend();
    const int waiting = connect_client(proxy.port());
    send_text(waiting, request("GET", "/v1/models", "", {kAuth}));
    REQUIRE(wait_until([&] { return proxy.server().requests_in_flight() == 1; }, 2s));
    std::this_thread::sleep_for(200ms);
    const auto drain_start = Clock::now();
    CHECK(proxy.server().drain(100ms) == 1);
    CHECK(Clock::now() - drain_start < 1500ms);
    read_all(waiting);
    ::close(waiting);
    CHECK(proxy.server().requests_in_flight() == 0);
    proxy.server().resume_backend();
    proxy.server().update_settings(settings);
}

void test_every_path_reaches_the_backend(FakeBackend& backend, ProxyUnderTest& proxy) {
    for (const std::string path : {"/auth/cli-login?x=1", "/v1beta/models", "/api/user", "/"}) {
        const auto before = backend.request_count();
        CHECK(status_line(exchange(proxy.port(), request("GET", path, "", {kAuth}))) == "HTTP/1.1 200 OK");
        CHECK(backend.request_count() == before + 1);
        CHECK(axproxy::starts_with(backend.last_request().head, "GET " + path + " HTTP/1.1\r\n"));
    }
}

void test_local_responses(ProxyUnderTest& proxy) {
    auto response = exchange(proxy.port(),
        "POST /v1/messages HTTP/1.1\r\nHost: x\r\n" + kAuth + "\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n");
    CHECK(status_line(response) == "HTTP/1.1 411 Length Required");

    CHECK(status_line(exchange(proxy.port(), "garbage\r\n\r\n")) == "HTTP/1.1 400 Bad Request");
}

void test_listen_reports_a_busy_port() {
    uint16_t port = 0;
    const int fd = listen_on(0, port);
    REQUIRE(fd >= 0);
    axproxy::HttpProxyServer server(settings_for(1));
    std::string error;
    CHECK(!server.listen(port, error));
    CHECK(error.find("cannot listen on 127.0.0.1:" + std::to_string(port)) != std::string::npos);
    ::close(fd);
}

} // namespace

int main() {
    // The default disposition: a SIGPIPE from writing to a closed client would kill this test.
    std::signal(SIGPIPE, SIG_DFL);
    axproxy::test::TempHome home;
    try {
        FakeBackend backend;
        const auto settings = settings_for(backend.port());
        {
            ProxyUnderTest proxy(settings);
            test_authentication(backend, proxy);
            test_request_forwarding(backend, proxy);
            test_cache_control_and_thinking(backend, proxy, settings);
            test_streaming_is_incremental(backend, proxy);
            test_client_gone_mid_stream(backend, proxy);
            test_client_disconnect_stops_upstream(backend, proxy);
            test_idle_timeout(proxy, settings);
            test_upstream_failures(proxy, settings);
            test_client_gone_while_backend_down(proxy, settings);
            test_waits_for_a_restarting_backend(proxy, settings);
            test_paused_backend(backend, proxy, settings);
            test_drain_aborts_stuck_requests(backend, proxy, settings);
            test_every_path_reaches_the_backend(backend, proxy);
    test_local_responses(proxy);
        }
        test_listen_reports_a_busy_port();
    } catch (const std::exception& e) {
        std::cerr << "unexpected exception: " << e.what() << "\n";
        return 1;
    }
    return axproxy::test::finish("test_proxy_server");
}
