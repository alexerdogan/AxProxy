#include "axproxy/http_request_parser.hpp"
#include "axproxy/string_utils.hpp"

#include <cerrno>
#include <sstream>
#include <sys/socket.h>
#include <vector>

namespace axproxy {

namespace {
constexpr size_t kReadChunk = 16384;
constexpr size_t kMaxRequestSize = 16 * 1024 * 1024;

// Parse a Content-Length field value strictly: digits only (optional surrounding
// whitespace), no sign, no overflow past the request cap. Returns false on any
// malformed or oversized value so the caller can reject the request.
bool parse_content_length(std::string_view value, size_t& out) {
    size_t start = 0;
    while (start < value.size() && (value[start] == ' ' || value[start] == '\t')) ++start;
    size_t end = value.size();
    while (end > start && (value[end - 1] == ' ' || value[end - 1] == '\t')) --end;
    if (start == end) return false;

    size_t result = 0;
    for (size_t i = start; i < end; ++i) {
        const char c = value[i];
        if (c < '0' || c > '9') return false;
        result = result * 10 + static_cast<size_t>(c - '0');
        if (result > kMaxRequestSize) return false;
    }
    out = result;
    return true;
}

// Extract the single Content-Length value from a raw header block. Returns false
// if the header is malformed or appears more than once with conflicting values.
bool extract_content_length(const std::string& header_part, size_t& out, bool& present) {
    const auto lowered = lowercase(header_part);
    present = false;
    size_t search = 0;
    while (true) {
        const auto pos = lowered.find("content-length:", search);
        if (pos == std::string::npos) break;
        // Must be at the start of a header line (preceded by CRLF or be the first line).
        if (pos != 0 && !(pos >= 2 && header_part[pos - 1] == '\n' && header_part[pos - 2] == '\r')) {
            search = pos + 1;
            continue;
        }
        const auto line_end = header_part.find("\r\n", pos);
        const auto vstart = header_part.find(':', pos);
        if (line_end == std::string::npos || vstart == std::string::npos || vstart > line_end) return false;

        size_t value = 0;
        if (!parse_content_length(std::string_view(header_part).substr(vstart + 1, line_end - vstart - 1), value)) {
            return false;
        }
        if (present && value != out) return false;
        out = value;
        present = true;
        search = line_end + 2;
    }
    return true;
}
} // namespace

bool HttpRequestParser::read_request(int client_fd, std::string& raw_request) {
    raw_request.clear();
    std::vector<char> buf(kReadChunk);
    size_t header_end = std::string::npos;
    size_t expected_body = 0;

    while (true) {
        const ssize_t n = recv(client_fd, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return !raw_request.empty();

        raw_request.append(buf.data(), static_cast<size_t>(n));

        if (header_end == std::string::npos) {
            header_end = raw_request.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                const auto header_part = raw_request.substr(0, header_end + 4);
                bool present = false;
                if (!extract_content_length(header_part, expected_body, present)) {
                    return false;
                }
                if (!present) expected_body = 0;
            }
        }

        if (header_end != std::string::npos) {
            if (raw_request.size() - (header_end + 4) >= expected_body) return true;
        }

        if (raw_request.size() > kMaxRequestSize) return false;
    }
}

bool HttpRequestParser::parse(const std::string& raw, HttpRequest& request) {
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) return false;

    const auto headers_part = raw.substr(0, header_end);
    request.body = raw.substr(header_end + 4);

    std::istringstream stream(headers_part);
    std::string line;

    if (!std::getline(stream, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();

    std::istringstream rl(line);
    if (!(rl >> request.method >> request.path >> request.version)) return false;

    request.headers.clear();
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        const auto sep = line.find(':');
        if (sep == std::string::npos) continue;
        std::string name = trim(line.substr(0, sep));
        std::string value = trim(line.substr(sep + 1));
        request.headers.emplace_back(std::move(name), std::move(value));
    }

    // Truncate the body to the declared Content-Length so any pipelined bytes
    // read past the request boundary are not forwarded downstream.
    for (const auto& [k, v] : request.headers) {
        if (lowercase(k) != "content-length") continue;
        size_t declared = 0;
        if (parse_content_length(v, declared) && declared < request.body.size()) {
            request.body.resize(declared);
        }
        break;
    }
    return true;
}

} // namespace axproxy
