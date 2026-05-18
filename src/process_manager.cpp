#include "axproxy/process_manager.hpp"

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

    // Close inherited file descriptors in child (except stdin/stdout/stderr)
    if (DIR* d = opendir("/proc/self/fd")) {
        int dir_fd = dirfd(d);
        struct dirent* entry;
        while ((entry = readdir(d)) != nullptr) {
            int fd = atoi(entry->d_name);
            if (fd > STDERR_FILENO && fd != dir_fd) {
                close(fd);
            }
        }
        closedir(d);
    }

    std::vector<char*> argv;
    argv.reserve(spec.args.size() + 2);
    argv.push_back(const_cast<char*>(spec.executable.c_str()));
    for (const auto& arg : spec.args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    execvp(spec.executable.c_str(), argv.data());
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
