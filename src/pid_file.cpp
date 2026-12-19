#include "axproxy/pid_file.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace axproxy {

namespace {

pid_t read_pid(int fd) {
    char buf[32] = {};
    const ssize_t n = ::pread(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return 0;
    char* end = nullptr;
    const long value = std::strtol(buf, &end, 10);
    return (end != buf && value > 0) ? static_cast<pid_t>(value) : 0;
}

bool process_exists(pid_t pid) {
    return pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM);
}

// Daemons started by axproxy versions that wrote the PID file without locking
// it are recognized by their command line instead.
bool is_unlocked_axproxy_daemon(pid_t pid) {
    if (!process_exists(pid) || pid == ::getpid()) return false;
    std::ifstream in("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::string> argv;
    size_t start = 0;
    while (start < raw.size()) {
        const size_t end = raw.find('\0', start);
        argv.push_back(raw.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (argv.empty()) return false;
    const auto exe = std::filesystem::path(argv[0]).filename().string();
    return exe.find("axproxy") != std::string::npos &&
           std::find(argv.begin(), argv.end(), "start") != argv.end();
}

bool refers_to_same_file(int fd, const std::filesystem::path& path) {
    struct stat by_fd{};
    struct stat by_path{};
    return ::fstat(fd, &by_fd) == 0 && ::stat(path.c_str(), &by_path) == 0 &&
           by_fd.st_dev == by_path.st_dev && by_fd.st_ino == by_path.st_ino;
}

} // namespace

PidFileLock::PidFileLock(std::filesystem::path path) : path_(std::move(path)) {}

PidFileLock::~PidFileLock() { release(); }

bool PidFileLock::acquire(pid_t& holder, std::string& error) {
    holder = 0;
    for (int attempt = 0; attempt < 10; ++attempt) {
        const int fd = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) {
            error = "cannot open " + path_.string() + ": " + std::strerror(errno);
            return false;
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const int saved = errno;
            holder = read_pid(fd);
            ::close(fd);
            error = saved == EWOULDBLOCK ? "another axproxy daemon is running"
                                         : "cannot lock " + path_.string() + ": " + std::strerror(saved);
            return false;
        }
        // The previous owner unlinks the file before unlocking it; a lock taken
        // on that unlinked inode would not keep the next daemon out.
        if (!refers_to_same_file(fd, path_)) {
            ::close(fd);
            continue;
        }
        const pid_t previous = read_pid(fd);
        if (is_unlocked_axproxy_daemon(previous)) {
            holder = previous;
            ::close(fd);
            error = "an axproxy daemon started by an older version is running";
            return false;
        }
        const std::string content = std::to_string(::getpid()) + "\n";
        if (::ftruncate(fd, 0) != 0 ||
            ::pwrite(fd, content.data(), content.size(), 0) != static_cast<ssize_t>(content.size())) {
            error = "cannot write " + path_.string() + ": " + std::strerror(errno);
            ::close(fd);
            return false;
        }
        fd_ = fd;
        return true;
    }
    error = path_.string() + " kept changing while locking it";
    return false;
}

void PidFileLock::release() {
    if (fd_ < 0) return;
    // Unlink while still holding the lock so no other process can lock this inode afterwards.
    ::unlink(path_.c_str());
    ::close(fd_);
    fd_ = -1;
}

DaemonStatus query_daemon_status(const std::filesystem::path& pid_file) {
    DaemonStatus status;
    const int fd = ::open(pid_file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return status;

    status.pid = read_pid(fd);
    if (::flock(fd, LOCK_SH | LOCK_NB) != 0) {
        status.running = errno == EWOULDBLOCK;
        ::close(fd);
        return status;
    }
    ::flock(fd, LOCK_UN);
    ::close(fd);

    if (is_unlocked_axproxy_daemon(status.pid)) {
        status.running = true;
        return status;
    }
    // An empty file belongs to a daemon that is between creating and locking it.
    status.stale_file = status.pid > 0 && !process_exists(status.pid);
    return status;
}

} // namespace axproxy
