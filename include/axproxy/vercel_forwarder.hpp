#pragma once

#include "axproxy/forwarder.hpp"

#include <string>
#include <vector>

namespace axproxy {

class VercelForwarder : public Forwarder {
public:
    explicit VercelForwarder(std::string api_key, UpstreamTimeouts timeouts = {})
        : api_key_(std::move(api_key)), timeouts_(timeouts) {}
    ForwardResult forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const override;

    std::vector<std::string> build_upstream_headers(const HttpRequest& request, bool thinking_enabled) const;

private:
    std::string api_key_;
    UpstreamTimeouts timeouts_;
};

} // namespace axproxy
