#include "axproxy/thinking_proxy_logic.hpp"

#include "axproxy/model_alias_mapper.hpp"
#include "axproxy/string_utils.hpp"
#include "axproxy/thinking_transformer.hpp"

#include <nlohmann/json.hpp>

namespace axproxy {

RewriteResult ThinkingProxyLogic::rewrite_request(
    const std::string& method,
    const std::string& path,
    const std::string& body,
    const VercelGatewayConfig& vercel_config,
    const RewriteOptions& options
) {
    RewriteResult result;
    result.path = path;
    result.body = body;

    if (starts_with(path, "/auth/cli-login") || starts_with(path, "/api/auth/cli-login")) {
        const auto login_path = starts_with(path, "/api/") ? path.substr(4) : path;
        result.target = ForwardTarget::Redirect;
        result.redirect_location = "https://ampcode.com" + login_path;
        return result;
    }

    if (starts_with(path, "/provider/")) {
        result.path = "/api" + path;
    }

    const bool is_provider_path = starts_with(result.path, "/api/provider/");
    const bool is_cli_proxy_path = starts_with(result.path, "/v1/") || starts_with(result.path, "/api/v1/");
    if (!is_provider_path && !is_cli_proxy_path) {
        result.target = ForwardTarget::Amp;
        return result;
    }

    if (method == "POST" && !result.body.empty()) {
        nlohmann::json j;
        try {
            j = nlohmann::json::parse(result.body);
        } catch (...) {
            result.target = ForwardTarget::Backend;
            return result;
        }

        const auto alias = ModelAliasMapper::rewrite_model_if_alias(j, options.model_aliases);
        result.matched_alias = alias.matched_alias;

        const auto thinking = ThinkingTransformer::transform(j, options.thinking);
        result.thinking_enabled = thinking.thinking_enabled;

        bool modified = alias.matched_alias || thinking.modified;
        if (options.strip_cache_control && ThinkingTransformer::strip_cache_control(j)) modified = true;

        // Untouched requests keep the client's exact bytes; serializing again would reorder keys.
        if (modified) result.body = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);

        if (vercel_config.is_active() && ThinkingTransformer::is_claude_model(j) && !result.matched_alias) {
            result.target = ForwardTarget::Vercel;
            result.path = "/v1/messages";
            return result;
        }
    }

    result.target = ForwardTarget::Backend;
    return result;
}

} // namespace axproxy
