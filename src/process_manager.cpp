#include "axproxy/process_manager.hpp"

#include <cstdlib>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#include <vector>

namespace axproxy {

pid_t ProcessManager::launch(const LaunchSpec& spec) const {
    pid_t child = fork();
    if (child < 0) {
        return -1;
    }
    if (child > 0) {
        return child;
    }

    if (DIR* d = opendir("/proc/self/fd")) {
        int dir_fd = dirfd(d);
        struct dirent* entry;
        while ((entry = readdir(d)) != nullptr) {
            char* endptr = nullptr;
            long fd = std::strtol(entry->d_name, &endptr, 10);
            if (endptr == entry->d_name || *endptr != '\0') continue;
            if (fd > STDERR_FILENO && fd != dir_fd) {
                close(static_cast<int>(fd));
            }
        }
        closedir(d);
    }

    std::vector<std::vector<char>> arg_bufs;
    arg_bufs.reserve(spec.args.size() + 1);
    arg_bufs.emplace_back(spec.executable.begin(), spec.executable.end());
    arg_bufs.back().push_back('\0');
    for (const auto& arg : spec.args) {
        arg_bufs.emplace_back(arg.begin(), arg.end());
        arg_bufs.back().push_back('\0');
    }

    std::vector<char*> argv;
    argv.reserve(arg_bufs.size() + 1);
    for (auto& buf : arg_bufs) {
        argv.push_back(buf.data());
    }
    argv.push_back(nullptr);

    execvp(argv[0], argv.data());
    _exit(127);
}

bool ProcessManager::terminate(pid_t pid) const {
    if (pid <= 0) {
        return false;
    }
    return kill(pid, SIGTERM) == 0;
}

bool ProcessManager::is_running(pid_t pid) const {
    if (pid <= 0) {
        return false;
    }
    return kill(pid, 0) == 0;
}

} // namespace axproxy
