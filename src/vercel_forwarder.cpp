#include "axproxy/vercel_forwarder.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <curl/curl.h>
#include <string>
#include <vector>

namespace axproxy {

namespace {
constexpr const char* kVercelHost = "ai-gateway.vercel.sh";
constexpr const char* kAnthropicVersion = "2023-06-01";
} // namespace

bool VercelForwarder::forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const {
    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string body;
    std::vector<std::string> raw_headers;
    struct curl_slist* hl = nullptr;
    std::optional<std::string> existing_beta;

    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "host" || lower == "content-length" || lower == "connection" ||
            lower == "transfer-encoding" || lower == "authorization" || lower == "x-api-key") continue;
        if (lower == "anthropic-beta") { existing_beta = v; continue; }
        hl = curl_slist_append(hl, (k + ": " + v).c_str());
    }

    std::vector<std::pair<std::string, std::string>> beta_headers;
    append_anthropic_beta(beta_headers, existing_beta, rewritten.thinking_enabled);
    for (const auto& [k, v] : beta_headers) hl = curl_slist_append(hl, (k + ": " + v).c_str());

    hl = curl_slist_append(hl, (std::string("x-api-key: ") + api_key_).c_str());
    hl = curl_slist_append(hl, (std::string("anthropic-version: ") + kAnthropicVersion).c_str());
    hl = curl_slist_append(hl, "content-type: application/json");
    hl = curl_slist_append(hl, (std::string("Host: ") + kVercelHost).c_str());

    const std::string url = std::string("https://") + kVercelHost + rewritten.path;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, rewritten.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(rewritten.body.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &raw_headers);

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(hl);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) return false;

    auto out_headers = parse_curl_response_headers(raw_headers);
    auto response = build_http_response(static_cast<int>(status), out_headers, body);
    return send_all(client_fd, response.data(), response.size()) >= 0;
}

} // namespace axproxy
