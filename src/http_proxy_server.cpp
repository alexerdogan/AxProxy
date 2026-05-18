#include "axproxy/http_proxy_server.hpp"
#include "axproxy/amp_forwarder.hpp"
#include "axproxy/backend_forwarder.hpp"
#include "axproxy/http_request_parser.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/socket_guard.hpp"
#include "axproxy/string_utils.hpp"
#include "axproxy/vercel_forwarder.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace axproxy {

namespace {
constexpr int kBacklog = 64;
constexpr int kClientTimeoutSec = 30;

void set_client_timeout(int fd) {
    timeval tv{};
    tv.tv_sec = kClientTimeoutSec;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}
} // namespace

HttpProxyServer::HttpProxyServer(uint16_t listen_port, uint16_t backend_port, VercelGatewayConfig vercel_config)
    : listen_port_(listen_port), vercel_config_(std::move(vercel_config)) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    forwarders_[static_cast<int>(ForwardTarget::Backend)] = std::make_unique<BackendForwarder>(backend_port);
    forwarders_[static_cast<int>(ForwardTarget::Amp)] = std::make_unique<AmpForwarder>();
    if (vercel_config_.is_active()) {
        forwarders_[static_cast<int>(ForwardTarget::Vercel)] = std::make_unique<VercelForwarder>(vercel_config_.api_key);
    }
}

HttpProxyServer::~HttpProxyServer() {
    curl_global_cleanup();
}

int HttpProxyServer::run(const std::atomic<bool>& running) const {
    SocketGuard server_guard(socket(AF_INET, SOCK_STREAM, 0));
    if (server_guard.fd < 0) return 1;

    int yes = 1;
    setsockopt(server_guard.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(listen_port_);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(server_guard.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) return 1;
    if (listen(server_guard.fd, kBacklog) < 0) return 1;

    std::atomic<int> active_workers{0};

    while (running.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(server_guard.fd, &rfds);
        timeval tv{1, 0};

        const int ready = select(server_guard.fd + 1, &rfds, nullptr, nullptr, &tv);
        if (ready < 0) { if (errno == EINTR) continue; break; }
        if (ready == 0) continue;

        int client_fd = accept(server_guard.fd, nullptr, nullptr);
        if (client_fd < 0) continue;

        set_client_timeout(client_fd);
        active_workers.fetch_add(1);
        std::thread([this, client_fd, &active_workers]() {
            handle_client(client_fd);
            close(client_fd);
            active_workers.fetch_sub(1);
        }).detach();
    }

    while (active_workers.load() > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}

int HttpProxyServer::handle_client(int client_fd) const {
    std::string raw_request;
    if (!HttpRequestParser::read_request(client_fd, raw_request)) {
        auto resp = build_http_response(400, {{"Content-Type", "text/plain"}}, "Invalid request");
        send_all(client_fd, resp.data(), resp.size());
        return 1;
    }

    HttpRequest request;
    if (!HttpRequestParser::parse(raw_request, request)) {
        auto resp = build_http_response(400, {{"Content-Type", "text/plain"}}, "Invalid request");
        send_all(client_fd, resp.data(), resp.size());
        return 1;
    }

    for (const auto& [k, v] : request.headers) {
        if (lowercase(k) == "transfer-encoding") {
            auto resp = build_http_response(411, {{"Content-Type", "text/plain"}}, "Length Required");
            send_all(client_fd, resp.data(), resp.size());
            return 1;
        }
    }

    const auto rewritten = ThinkingProxyLogic::rewrite_request(request.method, request.path, request.body, vercel_config_);

    if (rewritten.target == ForwardTarget::Redirect) {
        std::string resp = "HTTP/1.1 302 Found\r\nLocation: " + rewritten.redirect_location +
                           "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(client_fd, resp.data(), resp.size());
        return 0;
    }

    auto it = forwarders_.find(static_cast<int>(rewritten.target));
    if (it != forwarders_.end() && it->second->forward(client_fd, request, rewritten)) {
        return 0;
    }

    auto resp = build_http_response(502, {{"Content-Type", "text/plain"}}, "Bad Gateway");
    send_all(client_fd, resp.data(), resp.size());
    return 1;
}

} // namespace axproxy
