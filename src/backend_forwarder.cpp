#include "axproxy/backend_forwarder.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/socket_guard.hpp"
#include "axproxy/string_utils.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <thread>
#include <vector>

namespace axproxy {

namespace {

constexpr size_t kReadChunk = 16384;
constexpr auto kConnectRetryInterval = std::chrono::milliseconds(100);

// Connection refusals are retried for up to `timeout_ms`, which covers the
// window in which the daemon is restarting the backend.
int connect_with_retry(uint16_t port, int timeout_ms, int client_fd) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) return fd;
        const int err = errno;
        ::close(fd);
        if (err != ECONNREFUSED || std::chrono::steady_clock::now() >= deadline || client_disconnected(client_fd)) {
            return -1;
        }
        std::this_thread::sleep_for(kConnectRetryInterval);
    }
}

ForwardResult relay_response(int upstream_fd, int client_fd, int idle_ms) {
    std::vector<char> buf(kReadChunk);
    // Held back until it is clear the upstream speaks HTTP; until then a 502 can still be sent.
    std::string head;
    bool streaming = false;
    while (true) {
        pollfd fds[2] = {{upstream_fd, POLLIN, 0}, {client_fd, POLLRDHUP, 0}};
        const int ready = ::poll(fds, 2, idle_ms);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) return streaming ? ForwardResult{true} : ForwardResult{false, 504};
        // The client went away, or the server shut its socket down to abort the
        // request; closing the upstream connection stops the backend's work too.
        if ((fds[1].revents & (POLLRDHUP | POLLHUP | POLLERR)) != 0) return {true};
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;

        const ssize_t n = ::recv(upstream_fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (n == 0) break;
        if (streaming) {
            if (send_all(client_fd, buf.data(), static_cast<size_t>(n)) < 0) return {true};
            continue;
        }
        head.append(buf.data(), static_cast<size_t>(n));
        if (head.size() < 7) continue;
        if (!starts_with(head, "HTTP/1.")) return {false, 502};
        if (send_all(client_fd, head) < 0) return {true};
        streaming = true;
    }
    return streaming ? ForwardResult{true} : ForwardResult{false, 502};
}

} // namespace

ForwardResult BackendForwarder::forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const {
    SocketGuard sock(connect_with_retry(backend_port_, timeouts_.connect_ms, client_fd));
    if (sock.fd < 0) return {false, 502};

    timeval send_timeout{};
    send_timeout.tv_sec = timeouts_.idle_ms / 1000;
    send_timeout.tv_usec = (timeouts_.idle_ms % 1000) * 1000;
    ::setsockopt(sock.fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));

    std::optional<std::string> existing_beta;
    std::vector<std::pair<std::string, std::string>> out_headers;
    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "content-length" || lower == "host" || lower == "expect" || is_hop_by_hop_header(lower)) continue;
        if (lower == "anthropic-beta") { existing_beta = v; continue; }
        out_headers.emplace_back(k, v);
    }
    append_anthropic_beta(out_headers, existing_beta, rewritten.thinking_enabled);
    out_headers.emplace_back("Host", "127.0.0.1:" + std::to_string(backend_port_));
    out_headers.emplace_back("Connection", "close");

    std::ostringstream req;
    req << request.method << " " << rewritten.path << " " << request.version << "\r\n";
    for (const auto& [k, v] : out_headers) req << k << ": " << v << "\r\n";
    req << "Content-Length: " << rewritten.body.size() << "\r\n\r\n" << rewritten.body;
    if (send_all(sock.fd, req.str()) < 0) return {false, 502};

    return relay_response(sock.fd, client_fd, timeouts_.idle_ms);
}

} // namespace axproxy
