#include "axproxy/curl_relay.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <curl/curl.h>
#include <memory>
#include <optional>

namespace axproxy {

namespace {

struct RelayState {
    CURL* curl = nullptr;
    int client_fd = -1;
    const std::function<std::string(std::string)>* header_rewriter = nullptr;
    // Header lines of the response being received; reset on every status line
    // so interim 1xx responses are not mixed into the final one.
    std::vector<std::string> header_lines;
    bool head_sent = false;
    bool client_failed = false;
};

bool send_head(RelayState& state) {
    state.head_sent = true;
    long status = 0;
    curl_easy_getinfo(state.curl, CURLINFO_RESPONSE_CODE, &status);

    std::optional<std::string> content_length;
    bool chunked = false;
    for (const auto& line : state.header_lines) {
        const auto lower = lowercase(line);
        if (starts_with(lower, "content-length:")) content_length = trim(line.substr(15));
        if (starts_with(lower, "transfer-encoding:")) chunked = true;
    }

    std::function<std::string(std::string)> rewriter;
    if (state.header_rewriter != nullptr) rewriter = *state.header_rewriter;
    std::string head = "HTTP/1.1 " + std::to_string(status) + " " + reason_phrase(static_cast<int>(status)) + "\r\n";
    for (const auto& [name, value] : parse_curl_response_headers(state.header_lines, rewriter)) {
        head += name + ": " + value + "\r\n";
    }
    // libcurl hands over the body exactly as received (no decoding), so a
    // Content-Length from a non-chunked response still matches it.
    if (content_length && !chunked && !content_length->empty() &&
        content_length->find_first_not_of("0123456789") == std::string::npos) {
        head += "Content-Length: " + *content_length + "\r\n";
    }
    head += "Connection: close\r\n\r\n";
    return send_all(state.client_fd, head) >= 0;
}

size_t on_header(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* state = static_cast<RelayState*>(userdata);
    const size_t len = size * nitems;
    std::string line(buffer, len);
    if (starts_with(line, "HTTP/")) {
        state->header_lines.clear();
    } else if (line != "\r\n" && line != "\n") {
        state->header_lines.push_back(std::move(line));
    }
    return len;
}

size_t on_body(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* state = static_cast<RelayState*>(userdata);
    const size_t len = size * nmemb;
    if (!state->head_sent && !send_head(*state)) {
        state->client_failed = true;
        return 0;
    }
    if (len > 0 && send_all(state->client_fd, ptr, len) < 0) {
        state->client_failed = true;
        return 0;
    }
    return len;
}

int on_progress(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* state = static_cast<RelayState*>(userdata);
    if (client_disconnected(state->client_fd)) {
        state->client_failed = true;
        return 1;
    }
    return 0;
}

struct CurlDeleter {
    void operator()(CURL* curl) const { curl_easy_cleanup(curl); }
};
struct SlistDeleter {
    void operator()(curl_slist* list) const { curl_slist_free_all(list); }
};

bool has_header(const std::vector<std::string>& headers, std::string_view lowercase_name) {
    for (const auto& line : headers) {
        const auto colon = line.find(':');
        if (colon != std::string::npos && lowercase(line.substr(0, colon)) == lowercase_name) return true;
    }
    return false;
}

} // namespace

ForwardResult curl_relay(int client_fd, const CurlRelayRequest& request) {
    std::unique_ptr<CURL, CurlDeleter> curl(curl_easy_init());
    if (!curl) return {false, 502};

    const bool is_head = request.method == "HEAD";
    const bool sends_body = !is_head && (!request.body.empty() || request.method == "POST" ||
                                         request.method == "PUT" || request.method == "PATCH");

    curl_slist* raw_list = nullptr;
    for (const auto& line : request.headers) raw_list = curl_slist_append(raw_list, line.c_str());
    // The body is already complete, and libcurl must not invent a form content type.
    if (!has_header(request.headers, "expect")) raw_list = curl_slist_append(raw_list, "Expect:");
    if (sends_body && !has_header(request.headers, "content-type")) raw_list = curl_slist_append(raw_list, "Content-Type:");
    std::unique_ptr<curl_slist, SlistDeleter> header_list(raw_list);

    RelayState state;
    state.curl = curl.get();
    state.client_fd = client_fd;
    state.header_rewriter = request.header_rewriter ? &request.header_rewriter : nullptr;

    CURL* handle = curl.get();
    curl_easy_setopt(handle, CURLOPT_URL, request.url.c_str());
    if (is_head) {
        curl_easy_setopt(handle, CURLOPT_NOBODY, 1L);
    } else {
        curl_easy_setopt(handle, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    }
    if (sends_body) {
        curl_easy_setopt(handle, CURLOPT_POSTFIELDS, request.body.data());
        curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
    }
    curl_easy_setopt(handle, CURLOPT_HTTPHEADER, header_list.get());
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(request.timeouts.connect_ms));
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, std::max(1L, static_cast<long>(request.timeouts.idle_ms / 1000)));
    curl_easy_setopt(handle, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(handle, CURLOPT_HEADERDATA, &state);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &state);
    curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &state);

    const CURLcode rc = curl_easy_perform(handle);
    if (state.head_sent || state.client_failed) return {true};
    if (rc != CURLE_OK) {
        return {false, rc == CURLE_OPERATION_TIMEDOUT ? 504 : 502};
    }
    // Responses without a body never reach the write callback.
    send_head(state);
    return {true};
}

} // namespace axproxy
