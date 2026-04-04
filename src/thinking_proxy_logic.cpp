#include "axproxy/thinking_proxy_logic.hpp"

#include "axproxy/model_alias_mapper.hpp"
#include "axproxy/thinking_transformer.hpp"

namespace axproxy {
namespace {
bool starts_with(const std::string& value, const std::string& prefix) {
    return value.rfind(prefix, 0) == 0;
}
} // namespace

RewriteResult ThinkingProxyLogic::rewrite_request(
    const std::string& method,
    const std::string& path,
    const std::string& body,
    const VercelGatewayConfig& vercel_config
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
        auto alias = ModelAliasMapper::rewrite_model_if_alias(result.body);
        result.body = alias.body;
        result.matched_alias = alias.matched_alias;

        auto thinking = ThinkingTransformer::transform(result.body);
        result.body = thinking.body;
        result.thinking_enabled = thinking.thinking_enabled;

        result.body = ThinkingTransformer::strip_cache_control(result.body);
    }

    if (vercel_config.is_active() && method == "POST" && ThinkingTransformer::is_claude_model_request(result.body) && !result.matched_alias) {
        result.target = ForwardTarget::Vercel;
        result.path = "/v1/messages";
        return result;
    }

    result.target = ForwardTarget::Backend;
    return result;
}

} // namespace axproxy
