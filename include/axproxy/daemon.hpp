#pragma once

#include <atomic>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>
#include <sys/types.h>

#include "axproxy/backend_probe.hpp"
#include "axproxy/config_store.hpp"

namespace axproxy {

class Daemon {
public:
    int run_foreground();
    void handle_signal(int signal);

private:
    using file_time = std::filesystem::file_time_type;

    std::string compute_fingerprint(const struct RuntimeContext& ctx,
                                     bool vercel_enabled, const std::string& vercel_api_key,
                                     const BackendProbeConfig& probe_config) const;

    bool wait_for_backend_ready(pid_t pid, uint16_t backend_port, const BackendProbeConfig& probe_config, int timeout_ms, std::ostream& log) const;

    static file_time safe_mtime(const std::filesystem::path& path);
    bool config_files_changed(const std::string& base_config, const std::optional<std::string>& user_config) const;

    void write_pid() const;
    void remove_pid() const;

    // Cleared by handle_signal to stop run_foreground(). run_foreground() is
    // single-shot: once this goes false the loop exits and the Daemon is done.
    std::atomic<bool> running_{true};
    file_time last_runtime_mtime_{};
    file_time last_auth_mtime_{};
    file_time last_base_mtime_{};
    file_time last_user_mtime_{};
};

} // namespace axproxy
