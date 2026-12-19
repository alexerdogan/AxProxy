#include "axproxy/vercel_forwarder.hpp"
#include "axproxy/curl_relay.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <optional>
#include <string>
#include <vector>

namespace axproxy {

namespace {
constexpr const char* kVercelHost = "ai-gateway.vercel.sh";
constexpr const char* kAnthropicVersion = "2023-06-01";
} // namespace

std::vector<std::string> VercelForwarder::build_upstream_headers(const HttpRequest& request, bool thinking_enabled) const {
    std::vector<std::string> out;
    std::optional<std::string> existing_beta;
    bool has_version = false;
    bool has_content_type = false;
    for (const auto& [name, value] : request.headers) {
        const auto lower = lowercase(name);
        if (lower == "host" || lower == "content-length" || lower == "expect" || is_hop_by_hop_header(lower) ||
            lower == "authorization" || lower == "x-api-key") continue;
        if (lower == "anthropic-beta") { existing_beta = value; continue; }
        if (lower == "anthropic-version") has_version = true;
        if (lower == "content-type") has_content_type = true;
        out.push_back(name + ": " + value);
    }

    std::vector<std::pair<std::string, std::string>> beta_headers;
    append_anthropic_beta(beta_headers, existing_beta, thinking_enabled);
    for (const auto& [name, value] : beta_headers) out.push_back(name + ": " + value);

    out.push_back("x-api-key: " + api_key_);
    if (!has_version) out.push_back(std::string("anthropic-version: ") + kAnthropicVersion);
    if (!has_content_type) out.push_back("content-type: application/json");
    return out;
}

ForwardResult VercelForwarder::forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const {
    CurlRelayRequest relay;
    relay.method = request.method;
    relay.url = std::string("https://") + kVercelHost + rewritten.path;
    relay.headers = build_upstream_headers(request, rewritten.thinking_enabled);
    relay.body = rewritten.body;
    relay.timeouts = timeouts_;
    return curl_relay(client_fd, relay);
}

} // namespace axproxy
