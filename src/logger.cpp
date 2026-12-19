#include "axproxy/logger.hpp"

#include <cerrno>
#include <chrono>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace axproxy {

namespace {

std::string timestamp() {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
    localtime_r(&now, &local);
    char buf[32];
    const size_t n = std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &local);
    return std::string(buf, n);
}

void write_fully(int fd, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        offset += static_cast<size_t>(n);
    }
}

bool same_file(int a, int b) {
    struct stat sa{};
    struct stat sb{};
    if (::fstat(a, &sa) != 0 || ::fstat(b, &sb) != 0) return false;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

} // namespace

Logger::Logger(const std::filesystem::path& path) {
    fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    // A background daemon already has stderr pointed at the log file; mirroring
    // there would duplicate every line. Otherwise stderr is a terminal or journald.
    mirror_to_stderr_ = fd_ < 0 || !same_file(fd_, STDERR_FILENO);
}

Logger::~Logger() {
    if (fd_ >= 0) ::close(fd_);
}

void Logger::write_line(std::string_view level, std::string_view message) {
    std::string line = timestamp();
    line += " [";
    line += level;
    line += "] ";
    line += message;
    line += '\n';

    std::lock_guard lock(mutex_);
    if (fd_ >= 0) write_fully(fd_, line);
    if (mirror_to_stderr_) write_fully(STDERR_FILENO, line);
}

} // namespace axproxy
