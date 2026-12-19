#pragma once

#include "axproxy/forwarder.hpp"
#include "axproxy/rewrite_options.hpp"
#include "axproxy/thinking_proxy_logic.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace axproxy {

struct ProxySettings {
    uint16_t backend_port = 8318;
    // Keys clients present as a Bearer token or x-api-key; empty disables authentication.
    std::vector<std::string> api_keys;
    VercelGatewayConfig vercel;
    // Sent to ampcode.com in place of the client's local key; empty sends no credential.
    std::string amp_api_key;
    RewriteOptions rewrite;
    UpstreamTimeouts timeouts;
};

class HttpProxyServer {
public:
    explicit HttpProxyServer(ProxySettings settings);
    ~HttpProxyServer();
    HttpProxyServer(const HttpProxyServer&) = delete;
    HttpProxyServer& operator=(const HttpProxyServer&) = delete;

    // Binds 127.0.0.1:port. A running server switches to the new socket within
    // a fraction of a second; requests already accepted are not affected.
    bool listen(uint16_t port, std::string& error);
    // Applies to requests accepted from now on, and to backend requests that
    // are waiting while the backend is paused.
    void update_settings(ProxySettings settings);
    // While paused, new backend requests wait (up to the connect timeout, then
    // 503) instead of reaching a backend that is about to be replaced.
    void pause_backend();
    void resume_backend();
    // Accepts connections until `running` is false, then closes the listening socket.
    void run(const std::atomic<bool>& running);

    int requests_in_flight() const;
    int backend_requests_in_flight() const;
    // Waits up to `grace` for in-flight requests, then aborts the remaining ones.
    // Returns how many had to be aborted.
    int drain(std::chrono::milliseconds grace);

private:
    struct State;
    struct Shared;

    static void serve(int client_fd, Shared& shared);

    std::shared_ptr<Shared> shared_;
    std::mutex listen_mutex_;
    int pending_listen_fd_ = -1;
};

} // namespace axproxy
