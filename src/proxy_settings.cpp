#include "axproxy/proxy_settings.hpp"
#include "axproxy/string_utils.hpp"

namespace axproxy {

RewriteOptions load_rewrite_options(const ConfigStore& config) {
    RewriteOptions options;
    options.strip_cache_control = config.get_bool("proxy.strip_cache_control", false);
    options.thinking.max_tokens = config.get_int("thinking.max_tokens", options.thinking.max_tokens, 1025, 1000000);
    if (config.has("thinking.adaptive_models")) {
        options.thinking.adaptive_models = split_csv(config.get("thinking.adaptive_models"));
    }
    if (config.has("model.aliases")) {
        options.model_aliases.clear();
        for (const auto& entry : split_csv(config.get("model.aliases"))) {
            const auto eq = entry.find('=');
            if (eq == std::string::npos) continue;
            auto alias = trim(entry.substr(0, eq));
            auto target = trim(entry.substr(eq + 1));
            if (!alias.empty() && !target.empty()) options.model_aliases.emplace_back(std::move(alias), std::move(target));
        }
    }
    return options;
}

ProxySettings load_proxy_settings(const RuntimeContext& ctx) {
    ProxySettings settings;
    settings.backend_port = static_cast<uint16_t>(ctx.backend_port);
    settings.api_keys = ctx.local_client_api_keys;
    settings.vercel.enabled = ctx.config.get_bool("vercel.enabled", false);
    settings.vercel.api_key = ctx.config.get("vercel.api_key", "");
    settings.amp_api_key = trim(ctx.config.get("amp.api_key", ""));
    settings.rewrite = load_rewrite_options(ctx.config);
    settings.timeouts.connect_ms = ctx.config.get_int("proxy.upstream_connect_timeout_ms", settings.timeouts.connect_ms, 100, 600000);
    settings.timeouts.idle_ms = ctx.config.get_int("proxy.upstream_idle_timeout_ms", settings.timeouts.idle_ms, 1000, 86400000);
    return settings;
}

} // namespace axproxy
