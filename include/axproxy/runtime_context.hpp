#pragma once

#include "axproxy/auth_store.hpp"
#include "axproxy/config_composer.hpp"
#include "axproxy/config_store.hpp"

#include <optional>
#include <string>
#include <vector>

namespace axproxy {

struct ConfigPaths {
    std::string base_config;
    std::optional<std::string> user_config;
    // True when the path was set in runtime.conf rather than taken from the default location.
    bool base_is_explicit = false;
    bool user_is_explicit = false;
};

ConfigPaths resolve_config_paths(const ConfigStore& config);

struct RuntimeContext {
    ConfigStore config;
    AuthStore auth;

    int proxy_port = 8317;
    int backend_port = 8318;

    std::string backend_executable;
    std::vector<std::string> backend_args;

    std::string active_config_path;
    std::string merged_config_content;
    // Changes exactly when the running backend must be restarted to apply the configuration.
    std::string backend_restart_key;
    std::vector<std::string> local_client_api_keys;
    std::vector<std::string> zai_api_keys;
    std::vector<ConfigProviderAuthRecord> custom_provider_auth_records;
};

struct RuntimeContextOptions {
    // The daemon writes merged-config.yaml; read-only commands compose in memory only.
    bool write_merged_config = true;
    // Generate and save proxy.local_api_key when it is missing.
    bool persist_generated_key = true;
};

// Reads runtime.conf and auth.db without composing or writing anything.
void load_runtime_context(RuntimeContext& ctx, const std::string& self_path);
// Generates proxy.local_api_key and saves runtime.conf when the key is missing.
bool ensure_local_api_key(ConfigStore& config, std::string& error);
bool build_runtime_context(RuntimeContext& ctx, const std::string& self_path, std::string& error,
                           const RuntimeContextOptions& options = {});

} // namespace axproxy
