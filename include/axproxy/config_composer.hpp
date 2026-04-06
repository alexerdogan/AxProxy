#pragma once

#include <optional>
#include <string>
#include <vector>

namespace axproxy {

struct ConfigProviderAuthRecord {
    std::string provider_id;
    std::string api_key;
    bool is_disabled = false;
};

struct ComposeConfigResult {
    bool ok = false;
    std::string active_config_path;
    std::string error;
};

class ConfigComposer {
public:
    static ComposeConfigResult compose_runtime_config(
        const std::string& bundled_config_path,
        const std::optional<std::string>& user_config_path,
        const std::vector<std::string>& reserved_provider_ids,
        const std::vector<std::string>& disabled_oauth_provider_keys,
        const std::vector<std::string>& disabled_custom_provider_ids,
        const std::vector<std::string>& local_client_api_keys,
        const std::vector<std::string>& zai_api_keys,
        const std::vector<ConfigProviderAuthRecord>& custom_provider_auth_records,
        bool include_managed_zai_provider,
        const std::string& managed_zai_provider_name,
        int backend_port,
        const std::string& output_path
    );
};

} // namespace axproxy
