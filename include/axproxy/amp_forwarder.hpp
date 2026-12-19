#pragma once

#include "axproxy/forwarder.hpp"

#include <string>
#include <vector>

namespace axproxy {

class AmpForwarder : public Forwarder {
public:
    // `local_api_keys` authenticate clients to the proxy and are never sent to
    // ampcode.com; `amp_api_key`, when set, is sent there instead.
    explicit AmpForwarder(std::vector<std::string> local_api_keys = {}, std::string amp_api_key = {},
                          UpstreamTimeouts timeouts = {});
    ForwardResult forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const override;

    std::vector<std::string> build_upstream_headers(const HttpRequest& request) const;

private:
    bool is_local_key(const std::string& header_value) const;

    std::vector<std::string> local_api_keys_;
    std::string amp_api_key_;
    UpstreamTimeouts timeouts_;
};

} // namespace axproxy
