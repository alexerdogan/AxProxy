#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>

namespace axproxy {

struct ProviderCatalog {
    static constexpr const char* managed_zai_provider_name = "zai";

    static const std::unordered_map<std::string, std::string>& oauth_provider_keys();
    static const std::unordered_set<std::string>& reserved_custom_provider_keys();
};

} // namespace axproxy
