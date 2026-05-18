#include "axproxy/amp_forwarder.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <curl/curl.h>
#include <functional>
#include <string>
#include <vector>

namespace axproxy {

namespace {

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    static_cast<std::string*>(userdata)->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t curl_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    static_cast<std::vector<std::string>*>(userdata)->emplace_back(buffer, size * nitems);
    return size * nitems;
}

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

std::vector<std::pair<std::string, std::string>> parse_curl_headers(
    const std::vector<std::string>& raw_headers,
    const std::function<std::string(std::string)>& rewriter = nullptr
) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto line : raw_headers) {
        if (rewriter) line = rewriter(std::move(line));
        if (line == "\r\n" || starts_with(lowercase(line), "http/")) continue;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        const auto sep = line.find(':');
        if (sep == std::string::npos) continue;
        auto name = line.substr(0, sep);
        auto value = line.substr(sep + 1);
        while (!value.empty() && value.front() == ' ') value.erase(value.begin());
        const auto ln = lowercase(name);
        if (ln == "content-length" || ln == "connection" || ln == "transfer-encoding") continue;
        out.emplace_back(name, value);
    }
    return out;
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

    auto out_headers = parse_curl_headers(raw_headers, rewrite_amp_header_line);
    auto response = build_http_response(static_cast<int>(status), out_headers, body);
    return send_all(client_fd, response.data(), response.size()) >= 0;
}

} // namespace axproxy
