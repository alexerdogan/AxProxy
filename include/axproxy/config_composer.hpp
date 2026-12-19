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
    // The rendered merged config; empty when the base config is used unchanged.
    std::string content;
    // Canonical YAML of the settings the backend applies only at startup
    // (host, port, tls, auth-dir); everything else it reloads from the file.
    std::string backend_restart_settings;
};

struct MergedConfigInspection {
    bool parsed = false;
    std::string error;
    std::optional<int> port;
    std::vector<std::string> api_keys;
    std::optional<std::string> auth_dir;
};

class ConfigComposer {
public:
    // With write_output false nothing is written; the result still describes
    // the config that would be written.
    static ComposeConfigResult compose_runtime_config(
        const std::string& base_config_path,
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
        const std::string& output_path,
        bool write_output = true
    );

    // True when both texts parse to the same YAML. Key order and layout are
    // ignored; quoting is not, because it decides a scalar's type.
    static bool same_config(const std::string& a, const std::string& b);

    static MergedConfigInspection inspect_config(const std::string& path);
    static MergedConfigInspection inspect_config_text(const std::string& yaml);
};

} // namespace axproxy
