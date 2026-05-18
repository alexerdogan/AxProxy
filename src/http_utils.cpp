#include "axproxy/http_utils.hpp"

#include <cerrno>
#include <sys/socket.h>

namespace axproxy {

ssize_t send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        sent += static_cast<size_t>(n);
    }
    return static_cast<ssize_t>(sent);
}

std::string reason_phrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 411: return "Length Required";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        default: return "Unknown";
    }
}

std::string build_http_response(
    int status_code,
    const std::vector<std::pair<std::string, std::string>>& headers,
    const std::string& body
) {
    std::ostringstream out;
    out << "HTTP/1.1 " << status_code << " " << reason_phrase(status_code) << "\r\n";
    for (const auto& [k, v] : headers) out << k << ": " << v << "\r\n";
    out << "Content-Length: " << body.size() << "\r\n";
    out << "Connection: close\r\n\r\n";
    out << body;
    return out.str();
}

void append_anthropic_beta(
    std::vector<std::pair<std::string, std::string>>& out_headers,
    const std::optional<std::string>& existing,
    bool thinking_enabled
) {
    if (!thinking_enabled) {
        if (existing.has_value()) out_headers.emplace_back("anthropic-beta", *existing);
        return;
    }
    if (existing.has_value() && existing->find(kInterleavedThinkingBeta) != std::string::npos) {
        out_headers.emplace_back("anthropic-beta", *existing);
        return;
    }
    if (existing.has_value() && !existing->empty()) {
        out_headers.emplace_back("anthropic-beta", *existing + "," + kInterleavedThinkingBeta);
        return;
    }
    out_headers.emplace_back("anthropic-beta", kInterleavedThinkingBeta);
}

} // namespace axproxy
