#pragma once

#include <filesystem>
#include <string>
#include <sys/types.h>

namespace axproxy {

// Single-instance guard. The daemon holds an exclusive flock on the PID file for
// its whole life, so "is it running" never depends on whether a PID was reused.
class PidFileLock {
public:
    explicit PidFileLock(std::filesystem::path path);
    ~PidFileLock();
    PidFileLock(const PidFileLock&) = delete;
    PidFileLock& operator=(const PidFileLock&) = delete;

    // On failure `holder` is the running daemon's pid when known, else 0.
    bool acquire(pid_t& holder, std::string& error);
    void release();

private:
    std::filesystem::path path_;
    int fd_ = -1;
};

struct DaemonStatus {
    bool running = false;
    pid_t pid = 0;
    // The PID file names a process that no longer exists.
    bool stale_file = false;
};

DaemonStatus query_daemon_status(const std::filesystem::path& pid_file);

} // namespace axproxy
