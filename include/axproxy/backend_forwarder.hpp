#pragma once

#include "axproxy/forwarder.hpp"
#include <cstdint>

namespace axproxy {

class BackendForwarder : public Forwarder {
public:
    explicit BackendForwarder(uint16_t backend_port) : backend_port_(backend_port) {}
    bool forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const override;

private:
    bool stream(int client_fd, const HttpRequest& request, const RewriteResult& rewritten, bool retry_with_api_prefix) const;
    uint16_t backend_port_;
};

} // namespace axproxy
