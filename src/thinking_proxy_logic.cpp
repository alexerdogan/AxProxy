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

    // Only the inference APIs carry a "model" field that means a model; other
    // backend endpoints (such as /v0/management) are forwarded untouched.
    const bool is_inference_path = starts_with(path, "/v1/") || starts_with(path, "/api/provider/");
    if (!is_inference_path || method != "POST" || result.body.empty()) return result;

    nlohmann::json j;
    try {
        j = nlohmann::json::parse(result.body);
    } catch (...) {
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
    }
    return result;
}

} // namespace axproxy
