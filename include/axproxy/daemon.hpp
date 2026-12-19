#pragma once

#include <atomic>
#include <string>

namespace axproxy {

class Daemon {
public:
    // `self_path` is the axproxy executable; it is used to find a backend installed next to it.
    explicit Daemon(std::string self_path = "");

    // Runs until SIGINT or SIGTERM; SIGHUP forces a configuration reload. Single-shot.
    int run_foreground();
    void handle_signal(int signal);

private:
    std::string self_path_;
    std::atomic<bool> running_{true};
    std::atomic<bool> reload_requested_{false};
};

} // namespace axproxy
