#pragma once

#include "axproxy/forwarder.hpp"
#include <cstdint>

namespace axproxy {

class BackendForwarder : public Forwarder {
public:
    explicit BackendForwarder(uint16_t backend_port, UpstreamTimeouts timeouts = {})
        : backend_port_(backend_port), timeouts_(timeouts) {}
    ForwardResult forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const override;

private:
    uint16_t backend_port_;
    UpstreamTimeouts timeouts_;
};

} // namespace axproxy
