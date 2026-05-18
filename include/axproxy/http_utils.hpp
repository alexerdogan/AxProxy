#pragma once

#include <optional>
#include <sstream>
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

} // namespace axproxy
