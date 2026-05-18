#pragma once

#include "axproxy/forwarder.hpp"
#include "axproxy/thinking_proxy_logic.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace axproxy {

class HttpProxyServer {
public:
    HttpProxyServer(uint16_t listen_port, uint16_t backend_port, VercelGatewayConfig vercel_config);
    ~HttpProxyServer();
    int run(const std::atomic<bool>& running) const;

private:
    int handle_client(int client_fd) const;

    uint16_t listen_port_;
    VercelGatewayConfig vercel_config_;
    std::unordered_map<int, std::unique_ptr<Forwarder>> forwarders_;
};

} // namespace axproxy
