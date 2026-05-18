#pragma once

#include <string>
#include <utility>
#include <vector>

namespace axproxy {

struct HttpRequest {
    std::string method;
    std::string path;
    std::string version;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

class HttpRequestParser {
public:
    static bool read_request(int client_fd, std::string& raw_request);
    static bool parse(const std::string& raw, HttpRequest& request);
};

} // namespace axproxy
