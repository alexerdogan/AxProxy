#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

namespace axproxy {

std::string reason_phrase(int status) {
    switch (status) {
        case 100: return "Continue";
        case 101: return "Switching Protocols";
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 303: return "See Other";
        case 304: return "Not Modified";
        case 307: return "Temporary Redirect";
        case 308: return "Permanent Redirect";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 402: return "Payment Required";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 406: return "Not Acceptable";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 410: return "Gone";
        case 411: return "Length Required";
        case 413: return "Content Too Large";
        case 415: return "Unsupported Media Type";
        case 422: return "Unprocessable Content";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        default: break;
    }
    if (status >= 100 && status < 200) return "Informational";
    if (status >= 200 && status < 300) return "Success";
    if (status >= 300 && status < 400) return "Redirection";
    if (status >= 400 && status < 500) return "Client Error";
    return "Server Error";
}

bool is_hop_by_hop_header(std::string_view name) {
    return name == "connection" || name == "keep-alive" || name == "proxy-connection" ||
           name == "proxy-authenticate" || name == "proxy-authorization" || name == "te" ||
           name == "trailer" || name == "transfer-encoding" || name == "upgrade";
}

bool loopback_port_accepts_connections(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool connected = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    ::close(fd);
    return connected;
}

bool client_disconnected(int fd) {
    pollfd p{fd, POLLRDHUP, 0};
    return ::poll(&p, 1, 0) > 0 && (p.revents & (POLLRDHUP | POLLHUP | POLLERR)) != 0;
}

ssize_t send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        sent += static_cast<size_t>(n);
    }
    return static_cast<ssize_t>(sent);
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

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    static_cast<std::string*>(userdata)->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t curl_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    static_cast<std::vector<std::string>*>(userdata)->emplace_back(buffer, size * nitems);
    return size * nitems;
}

std::vector<std::pair<std::string, std::string>> parse_curl_response_headers(
    const std::vector<std::string>& raw_headers,
    const std::function<std::string(std::string)>& line_rewriter
) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto line : raw_headers) {
        if (line_rewriter) line = line_rewriter(std::move(line));
        if (line == "\r\n" || starts_with(lowercase(line), "http/")) continue;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        const auto sep = line.find(':');
        if (sep == std::string::npos) continue;
        auto name = line.substr(0, sep);
        auto value = line.substr(sep + 1);
        while (!value.empty() && value.front() == ' ') value.erase(value.begin());
        // Sanitize header values: strip embedded CR/LF to prevent response splitting
        value.erase(std::remove_if(value.begin(), value.end(), [](char c) { return c == '\r' || c == '\n'; }), value.end());
        const auto ln = lowercase(name);
        if (ln == "content-length" || is_hop_by_hop_header(ln)) continue;
        out.emplace_back(name, value);
    }
    return out;
}

} // namespace axproxy
