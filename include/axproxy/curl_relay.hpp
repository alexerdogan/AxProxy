#pragma once

#include "axproxy/forwarder.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace axproxy {

struct CurlRelayRequest {
    std::string method;
    std::string url;
    // Complete "Name: value" header lines.
    std::vector<std::string> headers;
    std::string_view body;
    // Applied to every response header line before it is forwarded.
    std::function<std::string(std::string)> header_rewriter;
    UpstreamTimeouts timeouts;
};

// Streams the upstream response to the client as it arrives, so server-sent
// events are not held back until the upstream finishes.
ForwardResult curl_relay(int client_fd, const CurlRelayRequest& request);

} // namespace axproxy
