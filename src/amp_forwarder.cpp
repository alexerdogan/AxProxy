#include "axproxy/amp_forwarder.hpp"
#include "axproxy/curl_relay.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace axproxy {

namespace {
std::string rewrite_amp_header_line(std::string line) {
    if (line == "\r\n") return line;
    const auto lower = lowercase(line);
    if (starts_with(lower, "location: /") && !starts_with(lower, "location: /api/"))
        line.insert(std::string("Location: ").size(), "api/");
    if (starts_with(lower, "location: https://ampcode.com/"))
        line = "Location: /api/" + line.substr(std::string("Location: https://ampcode.com/").size());
    if (starts_with(lower, "location: http://ampcode.com/"))
        line = "Location: /api/" + line.substr(std::string("Location: http://ampcode.com/").size());

    auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) { s.replace(pos, from.size(), to); pos += to.size(); }
    };
    replace_all(line, "Domain=.ampcode.com", "Domain=localhost");
    replace_all(line, "Domain=ampcode.com", "Domain=localhost");
    return line;
}
} // namespace

AmpForwarder::AmpForwarder(std::vector<std::string> local_api_keys, std::string amp_api_key, UpstreamTimeouts timeouts)
    : local_api_keys_(std::move(local_api_keys)), amp_api_key_(std::move(amp_api_key)), timeouts_(timeouts) {}

bool AmpForwarder::is_local_key(const std::string& header_value) const {
    std::string token = trim(header_value);
    if (starts_with(lowercase(token), "bearer ")) token = trim(token.substr(7));
    return !token.empty() && std::find(local_api_keys_.begin(), local_api_keys_.end(), token) != local_api_keys_.end();
}

std::vector<std::string> AmpForwarder::build_upstream_headers(const HttpRequest& request) const {
    std::vector<std::string> out;
    bool has_authorization = false;
    for (const auto& [name, value] : request.headers) {
        const auto lower = lowercase(name);
        if (lower == "host" || lower == "content-length" || lower == "expect" || is_hop_by_hop_header(lower)) continue;
        if (lower == "authorization" || lower == "x-api-key") {
            if (is_local_key(value)) continue;
            if (lower == "authorization") has_authorization = true;
        }
        out.push_back(name + ": " + value);
    }
    if (!amp_api_key_.empty() && !has_authorization) out.push_back("Authorization: Bearer " + amp_api_key_);
    return out;
}

ForwardResult AmpForwarder::forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const {
    CurlRelayRequest relay;
    relay.method = request.method;
    relay.url = "https://ampcode.com" + rewritten.path;
    relay.headers = build_upstream_headers(request);
    relay.body = rewritten.body;
    relay.header_rewriter = rewrite_amp_header_line;
    relay.timeouts = timeouts_;
    return curl_relay(client_fd, relay);
}

} // namespace axproxy
