#pragma once

#include "axproxy/http_request_parser.hpp"
#include "axproxy/thinking_proxy_logic.hpp"

namespace axproxy {

struct UpstreamTimeouts {
    int connect_ms = 10000;
    // A response is abandoned when the upstream sends nothing for this long.
    int idle_ms = 600000;
};

struct ForwardResult {
    // True once anything reached the client; otherwise the caller answers with error_status.
    bool responded = false;
    int error_status = 502;
};

class Forwarder {
public:
    virtual ~Forwarder() = default;
    virtual ForwardResult forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const = 0;
};

} // namespace axproxy
