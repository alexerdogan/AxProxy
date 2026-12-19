#pragma once

#include <filesystem>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace axproxy {

// Each line goes out in a single O_APPEND write, so nothing is lost in a buffer
// if the process dies and lines never interleave with the backend's output when
// both share the log file.
class Logger {
public:
    explicit Logger(const std::filesystem::path& path);
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void write_line(std::string_view level, std::string_view message);

    template <typename... Args>
    void info(Args&&... args) { write_line("info", concat(std::forward<Args>(args)...)); }
    template <typename... Args>
    void warn(Args&&... args) { write_line("warn", concat(std::forward<Args>(args)...)); }
    template <typename... Args>
    void error(Args&&... args) { write_line("error", concat(std::forward<Args>(args)...)); }

private:
    template <typename... Args>
    static std::string concat(Args&&... args) {
        std::ostringstream out;
        (out << ... << std::forward<Args>(args));
        return out.str();
    }

    std::mutex mutex_;
    int fd_ = -1;
    bool mirror_to_stderr_ = false;
};

} // namespace axproxy
