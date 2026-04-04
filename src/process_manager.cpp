#include "axproxy/process_manager.hpp"

#include <csignal>
#include <unistd.h>
#include <sys/wait.h>
#include <vector>

namespace axproxy {

pid_t ProcessManager::launch(const LaunchSpec& spec) const {
    pid_t child = fork();
    if (child != 0) {
        return child;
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
