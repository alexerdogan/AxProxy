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
                const auto cl_pos = lowercase(header_part).find("content-length:");
                if (cl_pos != std::string::npos) {
                    const auto line_end = header_part.find("\r\n", cl_pos);
                    const auto vstart = header_part.find(':', cl_pos);
                    if (line_end != std::string::npos && vstart != std::string::npos) {
                        try { expected_body = static_cast<size_t>(std::stoul(header_part.substr(vstart + 1, line_end - vstart - 1))); }
                        catch (...) { expected_body = 0; }
                    }
                }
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
        std::string name = line.substr(0, sep);
        std::string value = line.substr(sep + 1);
        while (!value.empty() && value.front() == ' ') value.erase(value.begin());
        request.headers.emplace_back(std::move(name), std::move(value));
    }
    return true;
}

} // namespace axproxy
