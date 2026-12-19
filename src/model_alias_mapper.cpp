#include "axproxy/model_alias_mapper.hpp"

namespace axproxy {

const ModelAliases& default_model_aliases() {
    static const ModelAliases aliases = {
        {"ghcp-op-46", "claude-opus-4.6"},
        {"ghcp-son-46", "claude-sonnet-4.6"},
        {"ghcp-haik-45", "claude-haiku-4.5"},
    };
    return aliases;
}

AliasRewriteResult ModelAliasMapper::rewrite_model_if_alias(nlohmann::json& j) {
    return rewrite_model_if_alias(j, default_model_aliases());
}

AliasRewriteResult ModelAliasMapper::rewrite_model_if_alias(nlohmann::json& j, const ModelAliases& aliases) {
    AliasRewriteResult result{};

    if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
        return result;
    }

    const auto model = j["model"].get<std::string>();
    for (const auto& [alias, target] : aliases) {
        if (alias == model) {
            j["model"] = target;
            result.matched_alias = true;
            break;
        }
    }
    return result;
}

} // namespace axproxy
