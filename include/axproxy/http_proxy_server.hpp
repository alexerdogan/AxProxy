#pragma once

#include "axproxy/thinking_proxy_logic.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace axproxy {

class HttpProxyServer {
public:
    HttpProxyServer(uint16_t listen_port, uint16_t backend_port, VercelGatewayConfig vercel_config);
    ~HttpProxyServer();
    int run(const std::atomic<bool>& running) const;

private:
    struct HttpRequest {
        std::string method;
        std::string path;
        std::string version;
        std::vector<std::pair<std::string, std::string>> headers;
        std::string body;
    };

    int handle_client(int client_fd) const;
    bool read_http_request(int client_fd, std::string& raw_request) const;
    bool parse_http_request(const std::string& raw, HttpRequest& request) const;

    std::string send_redirect_response(const std::string& location) const;
    std::string send_error_response(int status_code, const std::string& message) const;

    std::string forward_backend(const HttpRequest& request, const RewriteResult& rewritten, bool retry_with_api_prefix) const;
    bool stream_backend(int client_fd, const HttpRequest& request, const RewriteResult& rewritten, bool retry_with_api_prefix) const;
    std::string forward_amp(const HttpRequest& request, const RewriteResult& rewritten) const;
    std::string forward_vercel(const HttpRequest& request, const RewriteResult& rewritten) const;

    static std::vector<std::pair<std::string, std::string>> parse_curl_response_headers(
        const std::vector<std::string>& raw_headers,
        const std::function<std::string(std::string)>& line_rewriter = nullptr
    );

    uint16_t listen_port_;
    uint16_t backend_port_;
    VercelGatewayConfig vercel_config_;
};

} // namespace axproxy
