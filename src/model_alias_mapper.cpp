#include "axproxy/model_alias_mapper.hpp"

#include <unordered_map>

namespace axproxy {

AliasRewriteResult ModelAliasMapper::rewrite_model_if_alias(nlohmann::json& j) {
    static const std::unordered_map<std::string, std::string> aliases = {
        {"ghcp-op-46", "claude-opus-4.6"},
        {"ghcp-son-46", "claude-sonnet-4.6"},
        {"ghcp-haik-45", "claude-haiku-4.5"},
    };

    AliasRewriteResult result{};

    if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
        return result;
    }

    const auto model = j["model"].get<std::string>();
    const auto it = aliases.find(model);
    if (it == aliases.end()) {
        return result;
    }

    j["model"] = it->second;
    result.matched_alias = true;
    return result;
}

} // namespace axproxy
