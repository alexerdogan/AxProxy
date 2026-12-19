#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>
#include <sys/types.h>

namespace axproxy {

struct LaunchSpec {
    std::string executable;
    std::vector<std::string> args;
    // When set, the child's stdout and stderr are appended to this file instead of inherited.
    std::string output_path;
    bool stdin_from_devnull = false;
    // When >= 0, becomes the child's stdin (takes precedence over stdin_from_devnull).
    int stdin_fd = -1;
    // When >= 0, stays open in the child under the same number; every other descriptor above 2 is closed.
    int inherit_fd = -1;
    bool new_session = false;
    // Delivers SIGTERM to the child when the launching *thread* exits (Linux
    // PR_SET_PDEATHSIG semantics), so only use it from a thread that lives as
    // long as the process, such as the daemon's main thread.
    bool terminate_with_parent = false;
};

class ProcessManager {
public:
    // Returns the child pid, or -1 with errno set when fork or exec failed.
    pid_t launch(const LaunchSpec& spec) const;
    bool terminate(pid_t pid) const;
    // Signal-based check for processes that are not our children. For our own
    // children use try_reap: an exited but unreaped child still answers kill(pid, 0).
    bool is_running(pid_t pid) const;

    // Reaps the child if it has exited and returns its wait status (-1 when it
    // was already reaped elsewhere); returns nullopt while it is still running.
    static std::optional<int> try_reap(pid_t pid);
    // Sends SIGTERM, waits up to `grace`, then SIGKILLs. Always reaps the child.
    // Returns false if the child had to be killed.
    static bool stop_child(pid_t pid, std::chrono::milliseconds grace);
    static std::string describe_exit(int wait_status);
};

} // namespace axproxy
