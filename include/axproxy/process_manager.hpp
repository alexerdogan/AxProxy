#pragma once

#include <string>
#include <vector>
#include <sys/types.h>

namespace axproxy {

struct LaunchSpec {
    std::string executable;
    std::vector<std::string> args;
};

class ProcessManager {
public:
    pid_t launch(const LaunchSpec& spec) const;
    bool terminate(pid_t pid) const;
    bool is_running(pid_t pid) const;
};

} // namespace axproxy
