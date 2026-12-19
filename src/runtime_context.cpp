#include "axproxy/runtime_context.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/provider_catalog.hpp"
#include "axproxy/string_utils.hpp"

#include <filesystem>
#include <sstream>

namespace axproxy {

namespace {

int parse_port(const std::string& value, int fallback) {
    if (value.empty()) return fallback;
    try {
        int p = std::stoi(value);
        if (p > 0 && p <= 65535) return p;
    } catch (...) {}
    return fallback;
}

std::string resolve_backend_executable(const ConfigStore& config, const std::string& self_path) {
    auto exe = config.get("backend.executable", "");
    if (!exe.empty()) return exe;

    const auto provisioned = provisioned_backend_path();
    if (std::filesystem::exists(provisioned)) return provisioned.string();

    const auto bundled = bundled_backend_path();
    if (std::filesystem::exists(bundled)) return bundled.string();

    const auto self_dir = std::filesystem::path(self_path).parent_path();
    const auto sibling = self_dir / "cli-proxy-api-plus";
    if (!self_dir.empty() && std::filesystem::exists(sibling)) return sibling.string();

    return "cli-proxy-api-plus";
}

std::vector<std::string> parse_backend_args(const std::string& raw) {
    std::vector<std::string> out;
    std::istringstream ss(raw);
    std::string token;
    while (ss >> token) out.push_back(token);
    return out;
}

bool has_config_arg(const std::vector<std::string>& args) {
    for (const auto& arg : args) {
        if (arg == "--config" || arg == "-config" ||
            arg.rfind("--config=", 0) == 0 || arg.rfind("-config=", 0) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

ConfigPaths resolve_config_paths(const ConfigStore& config) {
    ConfigPaths paths;
    const std::string configured_base = config.get("config.base", "");
    paths.base_is_explicit = !configured_base.empty();
    paths.base_config = paths.base_is_explicit ? configured_base : base_config_path().string();

    const std::string configured_user = config.get("config.user", "");
    if (!configured_user.empty()) {
        paths.user_config = configured_user;
        paths.user_is_explicit = true;
    } else {
        const auto default_user = (config_dir() / "config.yaml").string();
        if (std::filesystem::exists(default_user)) paths.user_config = default_user;
    }
    return paths;
}

void load_runtime_context(RuntimeContext& ctx, const std::string& self_path) {
    ctx.config.load();
    ctx.auth.load();

    ctx.proxy_port = parse_port(ctx.config.get("proxy.port", "8317"), 8317);
    ctx.backend_port = parse_port(ctx.config.get("backend.port", "8318"), 8318);
    ctx.backend_executable = resolve_backend_executable(ctx.config, self_path);
    ctx.backend_args = parse_backend_args(ctx.config.get("backend.args", ""));

    ctx.local_client_api_keys.clear();
    if (auto key = trim(ctx.config.get("proxy.local_api_key", "")); !key.empty()) {
        ctx.local_client_api_keys.push_back(std::move(key));
    }

    const auto& reserved = ProviderCatalog::reserved_custom_provider_keys();
    ctx.zai_api_keys.clear();
    ctx.custom_provider_auth_records.clear();
    for (const auto& account : ctx.auth.list()) {
        if (account.provider.empty() || account.token.empty()) continue;
        if (account.provider == ProviderCatalog::managed_zai_provider_name && !account.is_disabled) {
            ctx.zai_api_keys.push_back(account.token);
            continue;
        }
        if (reserved.count(account.provider)) continue;
        ctx.custom_provider_auth_records.push_back({account.provider, account.token, account.is_disabled});
    }
}

bool ensure_local_api_key(ConfigStore& config, std::string& error) {
    if (!trim(config.get("proxy.local_api_key", "")).empty()) return true;
    auto key = ConfigStore::generate_local_api_key();
    if (key.empty()) {
        error = "cannot generate proxy.local_api_key: /dev/urandom is unreadable";
        return false;
    }
    config.set("proxy.local_api_key", key);
    if (!config.save()) {
        error = "cannot save " + runtime_config_path().string();
        return false;
    }
    return true;
}

bool build_runtime_context(RuntimeContext& ctx, const std::string& self_path, std::string& error,
                           const RuntimeContextOptions& options) {
    load_runtime_context(ctx, self_path);

    if (ctx.local_client_api_keys.empty() && options.persist_generated_key) {
        if (!ensure_local_api_key(ctx.config, error)) return false;
        ctx.local_client_api_keys.push_back(trim(ctx.config.get("proxy.local_api_key", "")));
    }

    const auto paths = resolve_config_paths(ctx.config);
    std::error_code ec;
    if (paths.base_is_explicit && !std::filesystem::exists(paths.base_config, ec)) {
        error = "config.base points to a missing file: " + paths.base_config;
        return false;
    }
    if (paths.user_is_explicit && !std::filesystem::exists(*paths.user_config, ec)) {
        error = "config.user points to a missing file: " + *paths.user_config;
        return false;
    }

    const auto disabled_oauth = split_csv(ctx.config.get("provider.disabled_oauth", ""));
    const auto disabled_custom = split_csv(ctx.config.get("provider.disabled_custom", ""));
    const auto& reserved = ProviderCatalog::reserved_custom_provider_keys();

    const auto compose = ConfigComposer::compose_runtime_config(
        paths.base_config,
        paths.user_config,
        std::vector<std::string>(reserved.begin(), reserved.end()),
        disabled_oauth,
        disabled_custom,
        ctx.local_client_api_keys,
        ctx.zai_api_keys,
        ctx.custom_provider_auth_records,
        true,
        ProviderCatalog::managed_zai_provider_name,
        ctx.backend_port,
        merged_config_path().string(),
        options.write_merged_config
    );

    if (!compose.ok) {
        error = compose.error;
        return false;
    }

    ctx.active_config_path = compose.active_config_path;
    ctx.merged_config_content = compose.content;
    if (!has_config_arg(ctx.backend_args)) {
        ctx.backend_args.push_back("--config");
        ctx.backend_args.push_back(ctx.active_config_path);
    }

    std::string key = ctx.backend_executable;
    for (const auto& arg : ctx.backend_args) {
        key += '\x1f';
        key += arg;
    }
    key += '\x1f' + std::to_string(ctx.backend_port) + '\x1f' + compose.backend_restart_settings;
    ctx.backend_restart_key = std::move(key);
    return true;
}

} // namespace axproxy
