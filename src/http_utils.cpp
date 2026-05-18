#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <cerrno>
#include <sstream>
#include <sys/socket.h>

namespace axproxy {

namespace {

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

} // namespace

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
        if (ln == "content-length" || ln == "connection" || ln == "transfer-encoding") continue;
        out.emplace_back(name, value);
    }
    return out;
}

} // namespace axproxy
