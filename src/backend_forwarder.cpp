#include "axproxy/backend_forwarder.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/socket_guard.hpp"
#include "axproxy/string_utils.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sstream>
#include <sys/socket.h>
#include <vector>

namespace axproxy {

namespace {
constexpr size_t kReadChunk = 16384;
} // namespace

bool BackendForwarder::forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const {
    return stream(client_fd, request, rewritten, true);
}

bool BackendForwarder::stream(int client_fd, const HttpRequest& request, const RewriteResult& rewritten, bool retry_with_api_prefix) const {
    SocketGuard sock(socket(AF_INET, SOCK_STREAM, 0));
    if (sock.fd < 0) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(backend_port_);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(sock.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) return false;

    std::optional<std::string> existing_beta;
    std::vector<std::pair<std::string, std::string>> out_headers;
    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "content-length" || lower == "host" || lower == "transfer-encoding" || lower == "connection") continue;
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
    const auto req_s = req.str();
    if (send_all(sock.fd, req_s.data(), req_s.size()) < 0) return false;

    std::vector<char> buf(kReadChunk);
    std::string first_chunk;
    // Accumulate until we have at least the full status line, so the 404-retry
    // decision and the HTTP prefix check don't depend on TCP segmentation.
    while (first_chunk.find("\r\n") == std::string::npos) {
        const ssize_t n = recv(sock.fd, buf.data(), buf.size(), 0);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) break;
        first_chunk.append(buf.data(), static_cast<size_t>(n));
        if (first_chunk.size() > kReadChunk) break;
    }
    if (first_chunk.empty()) return false;

    if (retry_with_api_prefix) {
        const bool is_404 = first_chunk.find("HTTP/1.1 404") != std::string::npos ||
                            first_chunk.find("HTTP/1.0 404") != std::string::npos ||
                            first_chunk.find("404 page not found") != std::string::npos;
        if (is_404 && !starts_with(rewritten.path, "/api/") && !starts_with(rewritten.path, "/v1/")) {
            RewriteResult retry = rewritten;
            retry.path = "/api" + rewritten.path;
            return stream(client_fd, request, retry, false);
        }
    }

    if (!starts_with(first_chunk, "HTTP/1.")) return false;
    if (send_all(client_fd, first_chunk.data(), first_chunk.size()) < 0) return false;

    while (true) {
        const ssize_t n = recv(sock.fd, buf.data(), buf.size(), 0);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) break;
        if (send_all(client_fd, buf.data(), static_cast<size_t>(n)) < 0) break;
    }
    return true;
}

} // namespace axproxy
