#include "axproxy/amp_forwarder.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <curl/curl.h>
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

bool AmpForwarder::forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const {
    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string body;
    std::vector<std::string> raw_headers;
    struct curl_slist* hl = nullptr;

    for (const auto& [k, v] : request.headers) {
        const auto lower = lowercase(k);
        if (lower == "host" || lower == "content-length" || lower == "connection" || lower == "transfer-encoding") continue;
        hl = curl_slist_append(hl, (k + ": " + v).c_str());
    }
    hl = curl_slist_append(hl, "Host: ampcode.com");

    const std::string url = "https://ampcode.com" + rewritten.path;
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

    auto out_headers = parse_curl_response_headers(raw_headers, rewrite_amp_header_line);
    auto response = build_http_response(static_cast<int>(status), out_headers, body);
    return send_all(client_fd, response.data(), response.size()) >= 0;
}

} // namespace axproxy
