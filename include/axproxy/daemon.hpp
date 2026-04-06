#pragma once

#include <atomic>
#include <iosfwd>
#include <string>
#include <unordered_set>
#include <vector>
#include <sys/types.h>

#include "axproxy/backend_probe.hpp"
#include "axproxy/config_composer.hpp"

namespace axproxy {

class ConfigStore;
class AuthStore;
struct AuthAccount;

class Daemon {
public:
    int run_foreground();
    void handle_signal(int signal);

private:
    int load_port(ConfigStore& config, const char* key, int fallback) const;
    std::string load_string(ConfigStore& config, const char* key, const std::string& fallback) const;
    bool load_bool(ConfigStore& config, const char* key, bool fallback) const;
    BackendProbeConfig load_probe_config(ConfigStore& config) const;

    std::vector<std::string> split_args(const std::string& raw) const;
    std::vector<std::string> split_csv(const std::string& raw) const;
    std::string join_args_for_log(const std::vector<std::string>& args) const;
    std::vector<ConfigProviderAuthRecord> load_custom_provider_auth_records(AuthStore& auth_store) const;
    std::vector<std::string> load_zai_api_keys(AuthStore& auth_store) const;
    std::vector<std::string> to_sorted_vector(const std::unordered_set<std::string>& values) const;

    bool wait_for_backend_ready(pid_t pid, uint16_t backend_port, const BackendProbeConfig& probe_config, int timeout_ms, std::ostream& log) const;

    void write_pid() const;
    void remove_pid() const;

    std::atomic<bool> running_{true};
};

} // namespace axproxy
