#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>
#include <vector>

namespace axproxy {

constexpr const char* kInterleavedThinkingBeta = "interleaved-thinking-2025-05-14";

// Never raises SIGPIPE. Returns the number of bytes sent, or -1 with errno set.
ssize_t send_all(int fd, const char* data, size_t len);
inline ssize_t send_all(int fd, std::string_view data) { return send_all(fd, data.data(), data.size()); }

std::string reason_phrase(int status);

// Connection-level headers a proxy must not forward (RFC 9110, section 7.6.1). Expects a lowercase name.
bool is_hop_by_hop_header(std::string_view lowercase_name);

bool loopback_port_accepts_connections(uint16_t port);

// True once the client closed or reset its connection, or the server shut it
// down to abort the request. HTTP clients do not half-close while waiting for
// a response, so an end-of-stream from the client means it has gone away.
bool client_disconnected(int fd);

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
