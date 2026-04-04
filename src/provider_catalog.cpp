#include "axproxy/provider_catalog.hpp"

namespace axproxy {

const std::unordered_map<std::string, std::string>& ProviderCatalog::oauth_provider_keys() {
    static const std::unordered_map<std::string, std::string> value = {
        {"claude", "claude"},
        {"codex", "codex"},
        {"gemini", "gemini-cli"},
        {"github-copilot", "github-copilot"},
        {"antigravity", "antigravity"},
        {"qwen", "qwen"},
    };
    return value;
}

const std::unordered_set<std::string>& ProviderCatalog::reserved_custom_provider_keys() {
    static const std::unordered_set<std::string> value = [] {
        std::unordered_set<std::string> out;
        for (const auto& [service_key, oauth_key] : oauth_provider_keys()) {
            out.insert(service_key);
            out.insert(oauth_key);
        }
        out.insert(managed_zai_provider_name);
        return out;
    }();
    return value;
}

} // namespace axproxy
