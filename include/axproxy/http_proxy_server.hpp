#pragma once

#include "axproxy/forwarder.hpp"
#include "axproxy/thinking_proxy_logic.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace axproxy {

class HttpProxyServer {
public:
    HttpProxyServer(uint16_t listen_port, uint16_t backend_port,
                    VercelGatewayConfig vercel_config,
                    std::vector<std::string> api_keys = {});
    ~HttpProxyServer();
    int run(const std::atomic<bool>& running) const;

private:
    int handle_client(int client_fd) const;
    bool authenticate(const HttpRequest& request) const;

    uint16_t listen_port_;
    VercelGatewayConfig vercel_config_;
    std::vector<std::string> api_keys_;
    std::array<std::unique_ptr<Forwarder>, static_cast<size_t>(ForwardTarget::Count)> forwarders_;
};

} // namespace axproxy
