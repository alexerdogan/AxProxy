#pragma once

#include <unistd.h>
#include <utility>

namespace axproxy {

struct SocketGuard {
    int fd = -1;
    explicit SocketGuard(int f) : fd(f) {}
    ~SocketGuard() { if (fd >= 0) ::close(fd); }

    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;

    SocketGuard(SocketGuard&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
    SocketGuard& operator=(SocketGuard&& other) noexcept {
        if (this != &other) {
            if (fd >= 0) ::close(fd);
            fd = std::exchange(other.fd, -1);
        }
        return *this;
    }

    int release() { return std::exchange(fd, -1); }
};

} // namespace axproxy
