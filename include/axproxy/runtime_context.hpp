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
};

ConfigPaths resolve_config_paths(ConfigStore& config);

struct RuntimeContext {
    ConfigStore config;
    AuthStore auth;

    int proxy_port = 8317;
    int backend_port = 8318;

    std::string backend_executable;
    std::vector<std::string> backend_args;

    std::string active_config_path;
    std::vector<std::string> local_client_api_keys;
    std::vector<std::string> zai_api_keys;
    std::vector<ConfigProviderAuthRecord> custom_provider_auth_records;
};

bool build_runtime_context(RuntimeContext& ctx, const std::string& self_path, std::string& error);

} // namespace axproxy
