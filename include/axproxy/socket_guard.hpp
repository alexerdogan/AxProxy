#pragma once

#include <unistd.h>

namespace axproxy {

struct SocketGuard {
    int fd = -1;
    explicit SocketGuard(int f) : fd(f) {}
    ~SocketGuard() { if (fd >= 0) ::close(fd); }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    int release() { int f = fd; fd = -1; return f; }
};

} // namespace axproxy
