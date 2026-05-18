#pragma once

#include "axproxy/forwarder.hpp"

namespace axproxy {

class AmpForwarder : public Forwarder {
public:
    bool forward(int client_fd, const HttpRequest& request, const RewriteResult& rewritten) const override;
};

} // namespace axproxy
