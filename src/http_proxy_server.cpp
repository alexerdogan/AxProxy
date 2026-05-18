#include "axproxy/http_proxy_server.hpp"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace axproxy {
namespace {
constexpr int kBacklog = 64;
constexpr size_t kReadChunk = 16384;
constexpr int kClientTimeoutSec = 30;
constexpr const char* kInterleavedThinkingBeta = "interleaved-thinking-2025-05-14";
constexpr const char* kVercelHost = "ai-gateway.vercel.sh";
constexpr const char* kAnthropicVersion = "2023-06-01";

struct SocketGuard {
    int fd = -1;
    explicit SocketGuard(int fd) : fd(fd) {}
    ~SocketGuard() { if (fd >= 0) ::close(fd); }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    int release() { int f = fd; fd = -1; return f; }
};

std::string lowercase(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.rfind(prefix, 0) == 0;
}

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t curl_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* out = static_cast<std::vector<std::string>*>(userdata);
    out->emplace_back(buffer, size * nitems);
    return size * nitems;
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
    for (const auto& [k, v] : headers) {
        out << k << ": " << v << "\r\n";
    }
    out << "Content-Length: " << body.size() << "\r\n";
    out << "Connection: close\r\n\r\n";
    out << body;
    return out.str();
}

std::string rewrite_amp_header_line(std::string line) {
    if (line == "\r\n") {
        return line;
    }

    const auto lower = lowercase(line);
    if (starts_with(lower, "location: /")) {
        if (!starts_with(lower, "location: /api/")) {
            line.insert(std::string("Location: ").size(), "api/");
        }
    }

    if (starts_with(lower, "location: https://ampcode.com/")) {
        line = "Location: /api/" + line.substr(std::string("Location: https://ampcode.com/").size());
    }
    if (starts_with(lower, "location: http://ampcode.com/")) {
        line = "Location: /api/" + line.substr(std::string("Location: http://ampcode.com/").size());
    }

    auto replace_all_case_sensitive = [](std::string& s, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };

    replace_all_case_sensitive(line, "Domain=.ampcode.com", "Domain=localhost");
    replace_all_case_sensitive(line, "Domain=ampcode.com", "Domain=localhost");
    return line;
}

ssize_t send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            break;
        }
        sent += static_cast<size_t>(n);
    }
    return static_cast<ssize_t>(sent);
}

void append_anthropic_beta(
    std::vector<std::pair<std::string, std::string>>& out_headers,
    const std::optional<std::string>& existing,
    bool thinking_enabled
) {
    if (!thinking_enabled) {
        if (existing.has_value()) {
            out_headers.emplace_back("anthropic-beta", *existing);
        }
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

void set_client_timeout(int fd) {
    timeval tv{};
    tv.tv_sec = kClientTimeoutSec;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

} // namespace

HttpProxyServer::HttpProxyServer(uint16_t listen_port, uint16_t backend_port, VercelGatewayConfig vercel_config)
    : listen_port_(listen_port), backend_port_(backend_port), vercel_config_(std::move(vercel_config)) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

HttpProxyServer::~HttpProxyServer() {
    curl_global_cleanup();
}

int HttpProxyServer::run(const std::atomic<bool>& running) const {
    SocketGuard server_guard(socket(AF_INET, SOCK_STREAM, 0));
    if (server_guard.fd < 0) {
        return 1;
    }

    int yes = 1;
    setsockopt(server_guard.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(listen_port_);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(server_guard.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        return 1;
    }

    if (listen(server_guard.fd, kBacklog) < 0) {
        return 1;
    }

    std::atomic<int> active_workers{0};

    while (running.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(server_guard.fd, &rfds);

        timeval tv{};
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        const int ready = select(server_guard.fd + 1, &rfds, nullptr, nullptr, &tv);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (ready == 0) {
            continue;
        }

        int client_fd = accept(server_guard.fd, nullptr, nullptr);
        if (client_fd < 0) {
            continue;
        }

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
    if (!read_http_request(client_fd, raw_request)) {
        const auto response = send_error_response(400, "Invalid request");
        send_all(client_fd, response.data(), response.size());
        return 1;
    }

    HttpRequest request;
    if (!parse_http_request(raw_request, request)) {
        const auto response = send_error_response(400, "Invalid request");
        send_all(client_fd, response.data(), response.size());
        return 1;
    }

    for (const auto& [k, v] : request.headers) {
        if (lowercase(k) == "transfer-encoding") {
            const auto response = build_http_response(411, {{"Content-Type", "text/plain"}}, "Length Required");
            send_all(client_fd, response.data(), response.size());
            return 1;
        }
    }

    const auto rewritten = ThinkingProxyLogic::rewrite_request(request.method, request.path, request.body, vercel_config_);

    std::string response;
    switch (rewritten.target) {
        case ForwardTarget::Redirect:
            response = send_redirect_response(rewritten.redirect_location);
            send_all(client_fd, response.data(), response.size());
            return 0;
        case ForwardTarget::Amp:
            response = forward_amp(request, rewritten);
            break;
        case ForwardTarget::Vercel:
            response = forward_vercel(request, rewritten);
            break;
        case ForwardTarget::Backend:
        default:
            if (stream_backend(client_fd, request, rewritten, true)) {
                return 0;
            }
            response = send_error_response(502, "Bad Gateway");
            send_all(client_fd, response.data(), response.size());
            return 1;
    }

    if (response.empty()) {
        response = send_error_response(502, "Bad Gateway");
    }

    send_all(client_fd, response.data(), response.size());
    return 0;
}

bool HttpProxyServer::read_http_request(int client_fd, std::string& raw_request) const {
    raw_request.clear();
    std::vector<char> buf(kReadChunk);

    size_t header_end = std::string::npos;
    size_t expected_body = 0;

    while (true) {
        const ssize_t n = recv(client_fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return !raw_request.empty();
        }

        raw_request.append(buf.data(), static_cast<size_t>(n));

        if (header_end == std::string::npos) {
            header_end = raw_request.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                const auto header_part = raw_request.substr(0, header_end + 4);
                const auto cl_pos = lowercase(header_part).find("content-length:");
                if (cl_pos != std::string::npos) {
                    const auto line_end = header_part.find("\r\n", cl_pos);
                    const auto vstart = header_part.find(':', cl_pos);
                    if (line_end != std::string::npos && vstart != std::string::npos) {
                        const auto val = header_part.substr(vstart + 1, line_end - vstart - 1);
                        try {
                            expected_body = static_cast<size_t>(std::stoul(val));
                        } catch (...) {
                            expected_body = 0;
                        }
                    }
                }
            }
        }

        if (header_end != std::string::npos) {
            const size_t have_body = raw_request.size() - (header_end + 4);
            if (have_body >= expected_body) {
                return true;
            }
        }

        if (raw_request.size() > 16 * 1024 * 1024) {
            return false;
        }
    }
}

bool HttpProxyServer::parse_http_request(const std::string& raw, HttpRequest& request) const {
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return false;
    }

    const auto headers_part = raw.substr(0, header_end);
    request.body = raw.substr(header_end + 4);

    std::istringstream stream(headers_part);
    std::string line;

    if (!std::getline(stream, line)) {
        return false;
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }

    std::istringstream rl(line);
    if (!(rl >> request.method >> request.path >> request.version)) {
        return false;
    }

    request.headers.clear();
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            break;
        }
        const auto sep = line.find(':');
        if (sep == std::string::npos) {
            continue;
        }
        std::string name = line.substr(0, sep);
        std::string value = line.substr(sep + 1);
        while (!value.empty() && value.front() == ' ') {
            value.erase(value.begin());
        }
        request.headers.emplace_back(std::move(name), std::move(value));
    }

    return true;
}

std::string HttpProxyServer::send_redirect_response(const std::string& location) const {
    std::ostringstream out;
    out << "HTTP/1.1 302 Found\r\n";
    out << "Location: " << location << "\r\n";
    out << "Content-Length: 0\r\n";
    out << "Connection: close\r\n\r\n";
    return out.str();
}

std::string HttpProxyServer::send_error_response(int status_code, const std::string& message) const {
    return build_http_response(status_code, {{"Content-Type", "text/plain"}}, message);
}

std::vector<std::pair<std::string, std::string>> HttpProxyServer::parse_curl_response_headers(
    const std::vector<std::string>& raw_headers,
    const std::function<std::string(std::string)>& line_rewriter
) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto line : raw_headers) {
        if (line_rewriter) {
            line = line_rewriter(std::move(line));
        }
        if (line == "\r\n" || starts_with(lowercase(line), "http/")) {
            continue;
        }
        if (!line.empty() && line.back() == '\n') {
            line.pop_back();
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto sep = line.find(':');
        if (sep == std::string::npos) {
            continue;
        }
        const auto name = line.substr(0, sep);
        auto value = line.substr(sep + 1);
        while (!value.empty() && value.front() == ' ') {
            value.erase(value.begin());
        }
        const auto lower_name = lowercase(name);
        if (lower_name == "content-length" || lower_name == "connection" || lower_name == "transfer-encoding") {
            continue;
        }
        out.emplace_back(name, value);
    }
    return out;
}

std::string HttpProxyServer::forward_backend(const HttpRequest& request, const RewriteResult& rewritten, bool retry_with_api_prefix) const {
    SocketGuard sock(socket(AF_INET, SOCK_STREAM, 0));
    if (sock.fd < 0) {
        return {};
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(backend_port_);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(sock.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        return {};
    }

    std::optional<std::string> existing_beta;
    std::vector<std::pair<std::string, std::string>> out_headers;
    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "content-length" || lower == "host" || lower == "transfer-encoding" || lower == "connection") {
            continue;
        }
        if (lower == "anthropic-beta") {
            existing_beta = v;
            continue;
        }
        out_headers.emplace_back(k, v);
    }

    append_anthropic_beta(out_headers, existing_beta, rewritten.thinking_enabled);
    out_headers.emplace_back("Host", "127.0.0.1:" + std::to_string(backend_port_));
    out_headers.emplace_back("Connection", "close");

    std::ostringstream req;
    req << request.method << " " << rewritten.path << " " << request.version << "\r\n";
    for (const auto& [k, v] : out_headers) {
        req << k << ": " << v << "\r\n";
    }
    req << "Content-Length: " << rewritten.body.size() << "\r\n\r\n";
    req << rewritten.body;

    const auto req_s = req.str();
    if (send_all(sock.fd, req_s.data(), req_s.size()) < 0) {
        return {};
    }

    std::string response;
    std::vector<char> buf(kReadChunk);
    while (true) {
        const auto n = recv(sock.fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        response.append(buf.data(), static_cast<size_t>(n));
    }

    if (retry_with_api_prefix) {
        const bool is_404 = response.find("HTTP/1.1 404") != std::string::npos || response.find("HTTP/1.0 404") != std::string::npos || response.find("404 page not found") != std::string::npos;
        if (is_404 && !starts_with(rewritten.path, "/api/") && !starts_with(rewritten.path, "/v1/")) {
            RewriteResult retry = rewritten;
            retry.path = "/api" + rewritten.path;
            return forward_backend(request, retry, false);
        }
    }

    if (!response.empty() && !starts_with(response, "HTTP/1.")) {
        return {};
    }

    return response;
}

bool HttpProxyServer::stream_backend(int client_fd, const HttpRequest& request, const RewriteResult& rewritten, bool retry_with_api_prefix) const {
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
    req << "Content-Length: " << rewritten.body.size() << "\r\n\r\n";
    req << rewritten.body;
    const auto req_s = req.str();
    if (send_all(sock.fd, req_s.data(), req_s.size()) < 0) return false;

    std::vector<char> buf(kReadChunk);
    const ssize_t first_n = recv(sock.fd, buf.data(), buf.size(), 0);
    if (first_n <= 0) return false;

    std::string first_chunk(buf.data(), static_cast<size_t>(first_n));

    if (retry_with_api_prefix) {
        const bool is_404 = first_chunk.find("HTTP/1.1 404") != std::string::npos ||
                            first_chunk.find("HTTP/1.0 404") != std::string::npos ||
                            first_chunk.find("404 page not found") != std::string::npos;
        if (is_404 && !starts_with(rewritten.path, "/api/") && !starts_with(rewritten.path, "/v1/")) {
            RewriteResult retry = rewritten;
            retry.path = "/api" + rewritten.path;
            return stream_backend(client_fd, request, retry, false);
        }
    }

    if (!starts_with(first_chunk, "HTTP/1.")) return false;

    if (send_all(client_fd, first_chunk.data(), first_chunk.size()) < 0) return false;

    while (true) {
        const ssize_t n = recv(sock.fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (send_all(client_fd, buf.data(), static_cast<size_t>(n)) < 0) break;
    }

    return true;
}

std::string HttpProxyServer::forward_amp(const HttpRequest& request, const RewriteResult& rewritten) const {
    CURL* curl = curl_easy_init();
    if (!curl) {
        return {};
    }

    std::string body;
    std::vector<std::string> raw_headers;
    struct curl_slist* header_list = nullptr;

    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "host" || lower == "content-length" || lower == "connection" || lower == "transfer-encoding") {
            continue;
        }
        header_list = curl_slist_append(header_list, (k + ": " + v).c_str());
    }
    header_list = curl_slist_append(header_list, "Host: ampcode.com");

    const std::string url = "https://ampcode.com" + rewritten.path;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, rewritten.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(rewritten.body.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &raw_headers);

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        return {};
    }

    auto out_headers = parse_curl_response_headers(raw_headers, rewrite_amp_header_line);
    return build_http_response(static_cast<int>(status), out_headers, body);
}

std::string HttpProxyServer::forward_vercel(const HttpRequest& request, const RewriteResult& rewritten) const {
    CURL* curl = curl_easy_init();
    if (!curl) {
        return {};
    }

    std::string body;
    std::vector<std::string> raw_headers;
    struct curl_slist* header_list = nullptr;
    std::optional<std::string> existing_beta;

    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "host" || lower == "content-length" || lower == "connection" || lower == "transfer-encoding" || lower == "authorization" || lower == "x-api-key") {
            continue;
        }
        if (lower == "anthropic-beta") {
            existing_beta = v;
            continue;
        }
        header_list = curl_slist_append(header_list, (k + ": " + v).c_str());
    }

    std::vector<std::pair<std::string, std::string>> beta_headers;
    append_anthropic_beta(beta_headers, existing_beta, rewritten.thinking_enabled);
    for (const auto& [k, v] : beta_headers) {
        header_list = curl_slist_append(header_list, (k + ": " + v).c_str());
    }

    header_list = curl_slist_append(header_list, (std::string("x-api-key: ") + vercel_config_.api_key).c_str());
    header_list = curl_slist_append(header_list, (std::string("anthropic-version: ") + kAnthropicVersion).c_str());
    header_list = curl_slist_append(header_list, "content-type: application/json");
    header_list = curl_slist_append(header_list, (std::string("Host: ") + kVercelHost).c_str());

    const std::string url = std::string("https://") + kVercelHost + rewritten.path;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, rewritten.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(rewritten.body.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &raw_headers);

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        return {};
    }

    auto out_headers = parse_curl_response_headers(raw_headers);
    return build_http_response(static_cast<int>(status), out_headers, body);
}

} // namespace axproxy
