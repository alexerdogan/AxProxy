#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace axproxy {

constexpr const char* kInterleavedThinkingBeta = "interleaved-thinking-2025-05-14";

ssize_t send_all(int fd, const char* data, size_t len);

std::string reason_phrase(int status);

std::string build_http_response(
    int status_code,
    const std::vector<std::pair<std::string, std::string>>& headers,
    const std::string& body
);

void append_anthropic_beta(
    std::vector<std::pair<std::string, std::string>>& out_headers,
    const std::optional<std::string>& existing,
    bool thinking_enabled
);

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata);
size_t curl_header_cb(char* buffer, size_t size, size_t nitems, void* userdata);

std::vector<std::pair<std::string, std::string>> parse_curl_response_headers(
    const std::vector<std::string>& raw_headers,
    const std::function<std::string(std::string)>& line_rewriter = nullptr
);

} // namespace axproxy
