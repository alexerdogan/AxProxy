#pragma once

#include "axproxy/forwarder.hpp"
#include <string>

namespace axproxy {

class VercelForwarder : public Forwarder {
public:
    explicit VercelForwarder(std::string api_key) : api_key_(std::move(api_key)) {}
    bool forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const override;

private:
    std::string api_key_;
};

} // namespace axproxy
