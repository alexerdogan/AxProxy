#include "axproxy/backend_probe.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

namespace {

int pick_port() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return 0;
    }

    socklen_t len = sizeof(addr);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        close(fd);
        return 0;
    }

    const int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

void run_server_once(std::atomic<bool>& running, int port, bool include_version_header) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) return;

    int yes = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(server_fd);
        return;
    }

    if (listen(server_fd, 4) != 0) {
        close(server_fd);
        return;
    }

    while (running.load()) {
        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(server_fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (client_fd < 0) {
            continue;
        }

        const char* ok_body = "{\"status\":\"ok\"}";
        std::string response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n";
        if (include_version_header) {
            response += "X-CPA-VERSION: 9.9.9\r\n";
        }
        response += "Content-Length: ";
        response += std::to_string(std::strlen(ok_body));
        response += "\r\nConnection: close\r\n\r\n";
        response += ok_body;

        send(client_fd, response.data(), response.size(), 0);
        close(client_fd);
    }

    close(server_fd);
}

} // namespace

int main() {
    const int port = pick_port();
    if (port <= 0) {
        std::cerr << "failed to pick port\n";
        return 1;
    }

    std::atomic<bool> running{true};
    std::thread server([&]() { run_server_once(running, port, true); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    axproxy::BackendProbeConfig cfg;
    cfg.health_path = "/healthz";
    cfg.timeout_ms = 1000;
    cfg.require_version = true;
    cfg.version_header = "x-cpa-version";

    const auto ok = axproxy::BackendProbe::probe_localhost(static_cast<uint16_t>(port), cfg);
    running.store(false);

    int wake_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (wake_fd >= 0) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(port));
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        connect(wake_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        close(wake_fd);
    }
    server.join();

    if (!ok.ok || ok.status_code != 200 || ok.version != "9.9.9") {
        std::cerr << "probe expected success with version header\n";
        return 1;
    }

    const int port2 = pick_port();
    if (port2 <= 0) {
        std::cerr << "failed to pick second port\n";
        return 1;
    }

    std::atomic<bool> running2{true};
    std::thread server2([&]() { run_server_once(running2, port2, false); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const auto bad = axproxy::BackendProbe::probe_localhost(static_cast<uint16_t>(port2), cfg);
    running2.store(false);

    wake_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (wake_fd >= 0) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(port2));
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        connect(wake_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        close(wake_fd);
    }
    server2.join();

    if (bad.ok || bad.error.empty()) {
        std::cerr << "probe expected failure when version header missing\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
