#include "axproxy/config_composer.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <cctype>

#include "axproxy/paths.hpp"
#include "axproxy/string_utils.hpp"

namespace axproxy {
namespace {

nlohmann::json parse_scalar(const std::string& raw) {
    const auto v = trim(raw);
    if (v == "true") return true;
    if (v == "false") return false;
    if (v == "null") return nullptr;

    // Strict signed-integer check: optional single leading '-' followed by at
    // least one digit, digits only thereafter. Rejects "-", "--", "1-2", etc.
    bool is_int = false;
    {
        size_t i = (!v.empty() && v[0] == '-') ? 1 : 0;
        if (i < v.size()) {
            is_int = true;
            for (; i < v.size(); ++i) {
                if (!std::isdigit(static_cast<unsigned char>(v[i]))) {
                    is_int = false;
                    break;
                }
            }
        }
    }
    if (is_int) {
        try {
            return std::stoll(v);
        } catch (...) {
            // Out of long long range: fall through and keep as string.
        }
    }

    if (v.size() >= 2 &&
        ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\''))) {
        return v.substr(1, v.size() - 2);
    }

    return v;
}

bool parse_yaml_like_to_json(const std::string& path, nlohmann::json& out, std::string& /*error*/) {
    std::ifstream in(path);
    if (!in.is_open()) {
        out = nlohmann::json::object();
        return true;
    }

    out = nlohmann::json::object();
    std::string line;

    bool in_api_keys = false;
    bool in_oauth_excluded = false;
    bool in_openai_compat = false;
    nlohmann::json openai_compat = nlohmann::json::array();
    nlohmann::json* current_provider = nullptr;

    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const auto t = trim(line);
        if (t.empty() || t[0] == '#') continue;

        if (t == "api-keys:") {
            in_api_keys = true;
            in_oauth_excluded = false;
            in_openai_compat = false;
            out["api-keys"] = nlohmann::json::array();
            continue;
        }

        if (t == "oauth-excluded-models:") {
            in_api_keys = false;
            in_oauth_excluded = true;
            in_openai_compat = false;
            out["oauth-excluded-models"] = nlohmann::json::object();
            continue;
        }

        if (t == "openai-compatibility:") {
            in_api_keys = false;
            in_openai_compat = true;
            in_oauth_excluded = false;
            current_provider = nullptr;
            continue;
        }

        if (in_api_keys) {
            if (line.rfind("  ", 0) != 0) {
                in_api_keys = false;
            } else {
                const auto item = trim(line);
                if (starts_with(item, "- ")) {
                    auto value = trim(item.substr(2));
                    if ((starts_with(value, "\"") && ends_with(value, "\"")) || (starts_with(value, "'") && ends_with(value, "'"))) {
                        value = value.substr(1, value.size() - 2);
                    }
                    if (!value.empty()) {
                        out["api-keys"].push_back(value);
                    }
                    continue;
                }
            }
        }

        if (in_oauth_excluded) {
            if (line.rfind("  ", 0) != 0) {
                in_oauth_excluded = false;
            } else {
                const auto kv = trim(line);
                const auto sep = kv.find(':');
                if (sep != std::string::npos) {
                    const auto key = trim(kv.substr(0, sep));
                    const auto val = trim(kv.substr(sep + 1));
                    if (val == "[*]" || val == "['*']" || val == "[\"*\"]") {
                        out["oauth-excluded-models"][key] = nlohmann::json::array({"*"});
                    } else if (!val.empty() && val[0] == '[' && val.back() == ']') {
                        auto inner = trim(val.substr(1, val.size() - 2));
                        nlohmann::json arr = nlohmann::json::array();
                        std::stringstream ss(inner);
                        std::string token;
                        while (std::getline(ss, token, ',')) {
                            auto parsed = parse_scalar(token);
                            arr.push_back(parsed);
                        }
                        out["oauth-excluded-models"][key] = arr;
                    } else if (!val.empty()) {
                        out["oauth-excluded-models"][key] = nlohmann::json::array({parse_scalar(val)});
                    }
                    continue;
                }
            }
        }

        if (in_openai_compat) {
            if (starts_with(t, "- ")) {
                openai_compat.push_back(nlohmann::json::object());
                current_provider = &openai_compat.back();
                const auto rest = trim(t.substr(2));
                if (!rest.empty()) {
                    const auto sep = rest.find(':');
                    if (sep != std::string::npos) {
                        (*current_provider)[trim(rest.substr(0, sep))] = parse_scalar(rest.substr(sep + 1));
                    }
                }
                continue;
            }

            if (line.rfind("    ", 0) == 0 && current_provider != nullptr) {
                const auto kv = trim(line);
                const auto sep = kv.find(':');
                if (sep != std::string::npos) {
                    (*current_provider)[trim(kv.substr(0, sep))] = parse_scalar(kv.substr(sep + 1));
                }
                continue;
            }

            if (line.rfind("  ", 0) != 0) {
                in_openai_compat = false;
                current_provider = nullptr;
            }
        }

        if (in_api_keys || in_oauth_excluded || in_openai_compat) {
            continue;
        }

        const auto sep = t.find(':');
        if (sep != std::string::npos) {
            const auto key = trim(t.substr(0, sep));
            const auto val = trim(t.substr(sep + 1));
            if (!val.empty()) {
                out[key] = parse_scalar(val);
            }
        }
    }

    if (!openai_compat.empty()) {
        out["openai-compatibility"] = openai_compat;
    }

    return true;
}

std::string scalar_to_yaml(const nlohmann::json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "true" : "false";
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<long long>());
    }
    if (value.is_null()) {
        return "null";
    }
    return value.dump();
}

std::string to_yaml_like(const nlohmann::json& root) {
    std::string out;

    auto append_string_array = [&](const std::string& key) {
        if (!root.contains(key) || !root[key].is_array()) {
            return;
        }
        out += key + ":\n";
        for (const auto& entry : root[key]) {
            if (entry.is_string()) {
                out += "  - " + entry.get<std::string>() + "\n";
            }
        }
    };

    auto append_simple_keys = [&](const nlohmann::json& src) {
        for (auto it = src.begin(); it != src.end(); ++it) {
            if (it.key() == "oauth-excluded-models" || it.key() == "openai-compatibility") {
                continue;
            }
            if (it.value().is_primitive()) {
                out += it.key() + ": " + scalar_to_yaml(it.value()) + "\n";
            }
        }
    };

    append_simple_keys(root);
    append_string_array("api-keys");

    if (root.contains("oauth-excluded-models") && root["oauth-excluded-models"].is_object()) {
        out += "oauth-excluded-models:\n";
        for (auto it = root["oauth-excluded-models"].begin(); it != root["oauth-excluded-models"].end(); ++it) {
            if (it.value().is_array()) {
                out += "  " + it.key() + ": [";
                for (size_t i = 0; i < it.value().size(); ++i) {
                    if (i > 0) out += ", ";
                    out += scalar_to_yaml(it.value()[i]);
                }
                out += "]\n";
            }
        }
    }

    if (root.contains("openai-compatibility") && root["openai-compatibility"].is_array()) {
        out += "openai-compatibility:\n";
        for (const auto& provider : root["openai-compatibility"]) {
            if (!provider.is_object()) continue;
            bool first = true;
            for (auto it = provider.begin(); it != provider.end(); ++it) {
                if (it.value().is_array()) {
                    continue;
                }
                if (first) {
                    out += "  - " + it.key() + ": " + scalar_to_yaml(it.value()) + "\n";
                    first = false;
                } else {
                    out += "    " + it.key() + ": " + scalar_to_yaml(it.value()) + "\n";
                }
            }

            if (provider.contains("api-key-entries") && provider["api-key-entries"].is_array()) {
                for (const auto& entry : provider["api-key-entries"]) {
                    if (!entry.is_object() || !entry.contains("api-key")) continue;
                    if (first) {
                        out += "  - name: " + provider.value("name", std::string("")) + "\n";
                        first = false;
                    }
                    out += "    api-key-entries: [{api-key: " + entry["api-key"].get<std::string>() + "}]\n";
                }
            }
        }
    }

    return out;
}

std::vector<nlohmann::json> parse_api_key_entries(const nlohmann::json& provider) {
    std::vector<nlohmann::json> out;
    if (!provider.is_object() || !provider.contains("api-key-entries") || !provider["api-key-entries"].is_array()) {
        return out;
    }
    std::set<std::string> seen;
    for (const auto& entry : provider["api-key-entries"]) {
        if (!entry.is_object() || !entry.contains("api-key") || !entry["api-key"].is_string()) {
            continue;
        }
        const auto key = entry["api-key"].get<std::string>();
        if (key.empty() || seen.count(key)) continue;
        seen.insert(key);
        out.push_back(nlohmann::json::object({{"api-key", key}}));
    }
    return out;
}

} // namespace

ComposeConfigResult ConfigComposer::compose_runtime_config(
    const std::string& bundled_config_path,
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
    const std::string& output_path
) {
    ComposeConfigResult result;

    nlohmann::json bundled_root;
    std::string parse_error;
    if (!parse_yaml_like_to_json(bundled_config_path, bundled_root, parse_error)) {
        result.ok = false;
        result.error = parse_error.empty() ? "failed to parse bundled config" : parse_error;
        return result;
    }

    nlohmann::json root = bundled_root;
    bool has_user_config = false;

    if (user_config_path.has_value()) {
        nlohmann::json user_root;
        std::string user_error;
        if (!parse_yaml_like_to_json(*user_config_path, user_root, user_error)) {
            result.ok = false;
            result.error = user_error.empty() ? "failed to parse user config" : user_error;
            return result;
        }

        has_user_config = true;

        for (auto it = user_root.begin(); it != user_root.end(); ++it) {
            if (it.key() == "openai-compatibility" && it.value().is_array() && root.contains("openai-compatibility") && root["openai-compatibility"].is_array()) {
                nlohmann::json merged = root["openai-compatibility"];
                std::unordered_map<std::string, size_t> index;
                for (size_t i = 0; i < merged.size(); ++i) {
                    if (merged[i].is_object() && merged[i].contains("name") && merged[i]["name"].is_string()) {
                        index[merged[i]["name"].get<std::string>()] = i;
                    }
                }

                for (const auto& entry : it.value()) {
                    if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) {
                        merged.push_back(entry);
                        continue;
                    }
                    const auto name = entry["name"].get<std::string>();
                    if (!index.count(name)) {
                        index[name] = merged.size();
                        merged.push_back(entry);
                        continue;
                    }

                    auto existing = merged[index[name]];
                    for (auto eit = entry.begin(); eit != entry.end(); ++eit) {
                        existing[eit.key()] = eit.value();
                    }
                    merged[index[name]] = existing;
                }

                root["openai-compatibility"] = merged;
                continue;
            }

            if (it.value().is_object() && root.contains(it.key()) && root[it.key()].is_object()) {
                auto merged_obj = root[it.key()];
                for (auto eit = it.value().begin(); eit != it.value().end(); ++eit) {
                    merged_obj[eit.key()] = eit.value();
                }
                root[it.key()] = merged_obj;
            } else {
                root[it.key()] = it.value();
            }
        }
    }

    const std::unordered_set<std::string> reserved(reserved_provider_ids.begin(), reserved_provider_ids.end());
    if (root.contains("openai-compatibility") && root["openai-compatibility"].is_array()) {
        std::unordered_set<std::string> seen_provider;
        for (const auto& entry : root["openai-compatibility"]) {
            if (!entry.is_object()) {
                result.ok = false;
                result.error = "openai-compatibility entries must be mappings";
                return result;
            }

            if (!entry.contains("name") || !entry["name"].is_string() || trim(entry["name"].get<std::string>()).empty()) {
                result.ok = false;
                result.error = "openai-compatibility provider must define non-empty name";
                return result;
            }

            const auto provider_id = trim(entry["name"].get<std::string>());
            if (seen_provider.count(provider_id)) {
                result.ok = false;
                result.error = "duplicate openai-compatibility provider: " + provider_id;
                return result;
            }
            seen_provider.insert(provider_id);

            if (reserved.count(provider_id) > 0 && provider_id != managed_zai_provider_name) {
                result.ok = false;
                result.error = "reserved provider cannot be declared under openai-compatibility: " + provider_id;
                return result;
            }

            if (provider_id != managed_zai_provider_name) {
                if (!entry.contains("base-url") || !entry["base-url"].is_string() || trim(entry["base-url"].get<std::string>()).empty()) {
                    result.ok = false;
                    result.error = "custom provider missing non-empty base-url: " + provider_id;
                    return result;
                }
            } else if (entry.contains("base-url")) {
                // The managed provider may omit base-url (a default is injected), but
                // an explicitly declared base-url must still be a non-empty string.
                if (!entry["base-url"].is_string() || trim(entry["base-url"].get<std::string>()).empty()) {
                    result.ok = false;
                    result.error = "custom provider missing non-empty base-url: " + provider_id;
                    return result;
                }
            }
        }
    }

    bool normalized_defaults = false;

    if (!root.contains("auth-dir") || !root["auth-dir"].is_string() || trim(root["auth-dir"].get<std::string>()).empty()) {
        root["auth-dir"] = "~/.cli-proxy-api";
        normalized_defaults = true;
    }

    if (!root.contains("port") || !root["port"].is_number_integer() || root["port"].get<int>() != backend_port) {
        root["port"] = backend_port;
        normalized_defaults = true;
    }

    nlohmann::json api_keys = root.value("api-keys", nlohmann::json::array());
    if (!api_keys.is_array()) {
        api_keys = nlohmann::json::array();
    }
    {
        std::set<std::string> seen;
        nlohmann::json merged_api_keys = nlohmann::json::array();

        for (const auto& entry : api_keys) {
            if (!entry.is_string()) {
                continue;
            }
            const auto key = trim(entry.get<std::string>());
            if (key.empty() || !seen.insert(key).second) {
                continue;
            }
            merged_api_keys.push_back(key);
        }

        for (const auto& key_raw : local_client_api_keys) {
            const auto key = trim(key_raw);
            if (key.empty() || !seen.insert(key).second) {
                continue;
            }
            merged_api_keys.push_back(key);
        }

        if (!merged_api_keys.empty()) {
            root["api-keys"] = merged_api_keys;
        }
    }

    nlohmann::json oauth_excluded = root.value("oauth-excluded-models", nlohmann::json::object());
    if (!oauth_excluded.is_object()) {
        oauth_excluded = nlohmann::json::object();
    }
    for (const auto& provider_key : disabled_oauth_provider_keys) {
        oauth_excluded[provider_key] = nlohmann::json::array({"*"});
    }
    if (!oauth_excluded.empty()) {
        root["oauth-excluded-models"] = oauth_excluded;
    }

    const bool needs_merged_config = has_user_config ||
        normalized_defaults ||
        !disabled_oauth_provider_keys.empty() ||
        !disabled_custom_provider_ids.empty() ||
        !local_client_api_keys.empty() ||
        !zai_api_keys.empty() ||
        !custom_provider_auth_records.empty();

    if (!needs_merged_config) {
        result.ok = true;
        result.active_config_path = bundled_config_path;
        return result;
    }

    std::set<std::string> disabled_custom(disabled_custom_provider_ids.begin(), disabled_custom_provider_ids.end());

    std::unordered_map<std::string, std::vector<std::string>> auth_by_provider;
    for (const auto& rec : custom_provider_auth_records) {
        if (rec.is_disabled || rec.provider_id.empty() || rec.api_key.empty()) {
            continue;
        }
        auth_by_provider[rec.provider_id].push_back(rec.api_key);
    }

    nlohmann::json merged = nlohmann::json::array();
    nlohmann::json managed_zai_base;
    bool have_managed_zai_base = false;

    if (root.contains("openai-compatibility") && root["openai-compatibility"].is_array()) {
        for (const auto& entry : root["openai-compatibility"]) {
            if (!entry.is_object()) continue;
            auto provider = entry;
            if (!provider.contains("name") || !provider["name"].is_string()) {
                continue;
            }
            const auto provider_id = provider["name"].get<std::string>();
            if (provider_id == managed_zai_provider_name) {
                managed_zai_base = provider;
                have_managed_zai_base = true;
                continue;
            }

            if (disabled_custom.count(provider_id)) {
                continue;
            }

            auto keys = parse_api_key_entries(provider);
            if (auth_by_provider.count(provider_id)) {
                std::set<std::string> seen;
                for (const auto& j : keys) {
                    seen.insert(j["api-key"].get<std::string>());
                }
                for (const auto& k : auth_by_provider[provider_id]) {
                    if (!seen.count(k)) {
                        keys.push_back(nlohmann::json::object({{"api-key", k}}));
                        seen.insert(k);
                    }
                }
            }

            if (!keys.empty()) {
                provider["api-key-entries"] = nlohmann::json::array();
                for (const auto& j : keys) {
                    provider["api-key-entries"].push_back(j);
                }
                merged.push_back(provider);
            }
        }
    }

    if (include_managed_zai_provider) {
        nlohmann::json zai = have_managed_zai_base ? managed_zai_base : nlohmann::json::object();
        zai["name"] = managed_zai_provider_name;
        if (!zai.contains("base-url") || !zai["base-url"].is_string() || zai["base-url"].get<std::string>().empty()) {
            zai["base-url"] = "https://api.z.ai/api/coding/paas/v4";
        }

        std::set<std::string> seen;
        std::vector<nlohmann::json> keys;
        for (const auto& j : parse_api_key_entries(zai)) {
            const auto k = j["api-key"].get<std::string>();
            if (seen.insert(k).second) keys.push_back(j);
        }
        for (const auto& k : zai_api_keys) {
            if (!k.empty() && seen.insert(k).second) {
                keys.push_back(nlohmann::json::object({{"api-key", k}}));
            }
        }
        if (!keys.empty()) {
            zai["api-key-entries"] = nlohmann::json::array();
            for (const auto& j : keys) {
                zai["api-key-entries"].push_back(j);
            }
            merged.push_back(zai);
        }
    }

    if (!merged.empty()) {
        root["openai-compatibility"] = merged;
    } else {
        root.erase("openai-compatibility");
    }

    std::ofstream out(output_path, std::ios::trunc);
    if (!out.is_open()) {
        result.ok = false;
        result.error = "failed to open merged config output path";
        return result;
    }

    out << to_yaml_like(root);
    if (!out.good()) {
        result.ok = false;
        result.error = "failed to write merged config";
        return result;
    }

    out.close();
    ensure_private_file_permissions(output_path);

    result.ok = true;
    result.active_config_path = output_path;
    return result;
}

} // namespace axproxy
