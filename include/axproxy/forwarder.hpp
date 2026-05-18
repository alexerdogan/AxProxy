#pragma once

#include "axproxy/http_request_parser.hpp"
#include "axproxy/thinking_proxy_logic.hpp"

namespace axproxy {

class Forwarder {
public:
    virtual ~Forwarder() = default;
    virtual bool forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const = 0;
};

} // namespace axproxy
