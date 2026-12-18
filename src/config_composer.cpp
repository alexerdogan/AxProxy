#include "axproxy/config_composer.hpp"

#include <yaml-cpp/yaml.h>

#include <cstddef>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "axproxy/paths.hpp"
#include "axproxy/string_utils.hpp"

namespace axproxy {
namespace {

// yaml-cpp tags scalars written plain in the source as "?" and quoted or block
// scalars as "!". Emitting each kind the same way it was written keeps the
// types the backend resolves: "600" stays a string, 32768 stays an integer.
constexpr const char* kPlainTag = "?";
constexpr const char* kNonPlainTag = "!";

std::optional<YAML::Node> load_yaml_mapping(const std::string& path, std::string& error) {
    std::ifstream in(path);
    if (!in.is_open()) {
        return YAML::Node(YAML::NodeType::Map);
    }

    YAML::Node root;
    try {
        root = YAML::Load(in);
    } catch (const YAML::Exception& e) {
        error = path + ": " + e.what();
        return std::nullopt;
    }

    if (root.IsNull()) {
        return YAML::Node(YAML::NodeType::Map);
    }
    if (!root.IsMap()) {
        error = path + ": top-level YAML value must be a mapping";
        return std::nullopt;
    }
    return root;
}

std::optional<YAML::Node> find_key(const YAML::Node& map, const std::string& key) {
    if (!map.IsMap()) return std::nullopt;
    const YAML::Node value = map[key];
    if (!value.IsDefined()) return std::nullopt;
    return value;
}

std::optional<std::string> scalar_at(const YAML::Node& map, const std::string& key) {
    const auto value = find_key(map, key);
    if (!value || !value->IsScalar()) return std::nullopt;
    return value->Scalar();
}

// Tagged like a quoted scalar so it is emitted quoted and values such as
// "123" or "true" still reach the backend as strings.
YAML::Node string_node(const std::string& value) {
    YAML::Node node(value);
    node.SetTag(kNonPlainTag);
    return node;
}

void emit_tag(YAML::Emitter& out, const std::string& tag) {
    if (!tag.empty() && tag != kPlainTag && tag != kNonPlainTag) {
        out << YAML::VerbatimTag(tag);
    }
}

void emit_node(YAML::Emitter& out, const YAML::Node& node) {
    switch (node.Type()) {
    case YAML::NodeType::Undefined:
    case YAML::NodeType::Null:
        out << YAML::Null;
        return;
    case YAML::NodeType::Scalar:
        emit_tag(out, node.Tag());
        if (node.Tag() == kNonPlainTag) out << YAML::DoubleQuoted;
        out << node.Scalar();
        return;
    case YAML::NodeType::Sequence:
        emit_tag(out, node.Tag());
        if (node.Style() == YAML::EmitterStyle::Flow) out << YAML::Flow;
        out << YAML::BeginSeq;
        for (const auto& item : node) emit_node(out, item);
        out << YAML::EndSeq;
        return;
    case YAML::NodeType::Map:
        emit_tag(out, node.Tag());
        if (node.Style() == YAML::EmitterStyle::Flow) out << YAML::Flow;
        out << YAML::BeginMap;
        for (const auto& kv : node) {
            out << YAML::Key;
            emit_node(out, kv.first);
            out << YAML::Value;
            emit_node(out, kv.second);
        }
        out << YAML::EndMap;
        return;
    }
}

std::optional<std::string> to_yaml(const YAML::Node& root, std::string& error) {
    YAML::Emitter out;
    out.SetIndent(2);
    emit_node(out, root);
    if (!out.good()) {
        error = out.GetLastError();
        return std::nullopt;
    }
    return std::string(out.c_str()) + "\n";
}

void merge_openai_compatibility(YAML::Node& providers, const YAML::Node& user_providers) {
    std::unordered_map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < providers.size(); ++i) {
        if (const auto name = scalar_at(providers[i], "name")) index[*name] = i;
    }

    for (const auto& entry : user_providers) {
        const auto name = scalar_at(entry, "name");
        if (!name) {
            providers.push_back(YAML::Clone(entry));
            continue;
        }

        const auto it = index.find(*name);
        if (it == index.end()) {
            index[*name] = providers.size();
            providers.push_back(YAML::Clone(entry));
            continue;
        }

        YAML::Node existing = providers[it->second];
        for (const auto& field : entry) {
            if (field.first.IsScalar()) existing[field.first.Scalar()] = YAML::Clone(field.second);
        }
    }
}

void overlay_user_config(YAML::Node& root, const YAML::Node& user_root) {
    for (const auto& kv : user_root) {
        if (!kv.first.IsScalar()) continue;
        const std::string key = kv.first.Scalar();
        const YAML::Node& value = kv.second;
        const auto existing = find_key(root, key);

        if (key == "openai-compatibility" && value.IsSequence() && existing && existing->IsSequence()) {
            YAML::Node merged = YAML::Clone(*existing);
            merge_openai_compatibility(merged, value);
            root[key] = merged;
        } else if (value.IsMap() && existing && existing->IsMap()) {
            YAML::Node merged = YAML::Clone(*existing);
            for (const auto& field : value) {
                if (field.first.IsScalar()) merged[field.first.Scalar()] = YAML::Clone(field.second);
            }
            root[key] = merged;
        } else {
            root[key] = YAML::Clone(value);
        }
    }
}

// Only a plain integer counts: a quoted "8318" would reach the backend as a string.
bool has_backend_port(const YAML::Node& root, int backend_port) {
    const auto port = find_key(root, "port");
    if (!port || !port->IsScalar() || port->Tag() != kPlainTag) return false;
    try {
        return port->as<int>() == backend_port;
    } catch (const YAML::Exception&) {
        return false;
    }
}

// Keeps each configured entry whole so per-key fields such as proxy-url survive.
YAML::Node collect_api_key_entries(const YAML::Node& provider, std::set<std::string>& seen) {
    YAML::Node entries(YAML::NodeType::Sequence);
    const auto configured = find_key(provider, "api-key-entries");
    if (!configured || !configured->IsSequence()) return entries;

    for (const auto& entry : *configured) {
        const auto key = scalar_at(entry, "api-key");
        if (!key || key->empty() || !seen.insert(*key).second) continue;
        entries.push_back(YAML::Clone(entry));
    }
    return entries;
}

void append_api_key_entry(YAML::Node& entries, std::set<std::string>& seen, const std::string& key) {
    if (key.empty() || !seen.insert(key).second) return;
    YAML::Node entry(YAML::NodeType::Map);
    entry["api-key"] = string_node(key);
    entries.push_back(entry);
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

    std::string parse_error;
    const auto bundled_root = load_yaml_mapping(bundled_config_path, parse_error);
    if (!bundled_root) {
        result.ok = false;
        result.error = "failed to parse bundled config: " + parse_error;
        return result;
    }

    YAML::Node root = *bundled_root;
    bool has_user_config = false;

    if (user_config_path.has_value()) {
        std::string user_error;
        const auto user_root = load_yaml_mapping(*user_config_path, user_error);
        if (!user_root) {
            result.ok = false;
            result.error = "failed to parse user config: " + user_error;
            return result;
        }

        has_user_config = true;
        overlay_user_config(root, *user_root);
    }

    const std::unordered_set<std::string> reserved(reserved_provider_ids.begin(), reserved_provider_ids.end());
    if (const auto compat = find_key(root, "openai-compatibility"); compat && compat->IsSequence()) {
        std::unordered_set<std::string> seen_provider;
        for (const auto& entry : *compat) {
            if (!entry.IsMap()) {
                result.ok = false;
                result.error = "openai-compatibility entries must be mappings";
                return result;
            }

            const auto raw_name = scalar_at(entry, "name");
            const auto provider_id = raw_name ? trim(*raw_name) : std::string();
            if (provider_id.empty()) {
                result.ok = false;
                result.error = "openai-compatibility provider must define non-empty name";
                return result;
            }

            if (!seen_provider.insert(provider_id).second) {
                result.ok = false;
                result.error = "duplicate openai-compatibility provider: " + provider_id;
                return result;
            }

            if (reserved.count(provider_id) > 0 && provider_id != managed_zai_provider_name) {
                result.ok = false;
                result.error = "reserved provider cannot be declared under openai-compatibility: " + provider_id;
                return result;
            }

            const auto base_url = scalar_at(entry, "base-url");
            const bool has_base_url = base_url && !trim(*base_url).empty();
            if (provider_id != managed_zai_provider_name) {
                if (!has_base_url) {
                    result.ok = false;
                    result.error = "custom provider missing non-empty base-url: " + provider_id;
                    return result;
                }
            } else if (find_key(entry, "base-url") && !has_base_url) {
                // The managed provider may omit base-url (a default is injected), but
                // an explicitly declared base-url must still be a non-empty string.
                result.ok = false;
                result.error = "custom provider missing non-empty base-url: " + provider_id;
                return result;
            }
        }
    }

    bool normalized_defaults = false;

    const auto auth_dir = scalar_at(root, "auth-dir");
    if (!auth_dir || trim(*auth_dir).empty()) {
        root["auth-dir"] = string_node("~/.cli-proxy-api");
        normalized_defaults = true;
    }

    if (!has_backend_port(root, backend_port)) {
        root["port"] = backend_port;
        normalized_defaults = true;
    }

    {
        std::set<std::string> seen;
        YAML::Node merged_api_keys(YAML::NodeType::Sequence);
        auto add_key = [&](const std::string& raw) {
            const auto key = trim(raw);
            if (key.empty() || !seen.insert(key).second) return;
            merged_api_keys.push_back(string_node(key));
        };

        if (const auto api_keys = find_key(root, "api-keys"); api_keys && api_keys->IsSequence()) {
            for (const auto& entry : *api_keys) {
                if (entry.IsScalar()) add_key(entry.Scalar());
            }
        }
        for (const auto& key : local_client_api_keys) add_key(key);

        if (merged_api_keys.size() > 0) {
            root["api-keys"] = merged_api_keys;
        }
    }

    {
        const auto existing = find_key(root, "oauth-excluded-models");
        YAML::Node oauth_excluded = existing && existing->IsMap()
            ? YAML::Clone(*existing)
            : YAML::Node(YAML::NodeType::Map);
        for (const auto& provider_key : disabled_oauth_provider_keys) {
            YAML::Node all_models(YAML::NodeType::Sequence);
            all_models.push_back(string_node("*"));
            oauth_excluded[provider_key] = all_models;
        }
        if (oauth_excluded.size() > 0) {
            root["oauth-excluded-models"] = oauth_excluded;
        } else {
            root.remove("oauth-excluded-models");
        }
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

    const std::set<std::string> disabled_custom(disabled_custom_provider_ids.begin(), disabled_custom_provider_ids.end());

    std::unordered_map<std::string, std::vector<std::string>> auth_by_provider;
    for (const auto& rec : custom_provider_auth_records) {
        if (rec.is_disabled || rec.provider_id.empty() || rec.api_key.empty()) {
            continue;
        }
        auth_by_provider[rec.provider_id].push_back(rec.api_key);
    }

    YAML::Node providers(YAML::NodeType::Sequence);
    std::optional<YAML::Node> managed_zai_base;

    if (const auto compat = find_key(root, "openai-compatibility"); compat && compat->IsSequence()) {
        for (const auto& entry : *compat) {
            const auto provider_id = scalar_at(entry, "name");
            if (!provider_id) continue;

            if (*provider_id == managed_zai_provider_name) {
                managed_zai_base = YAML::Clone(entry);
                continue;
            }
            if (disabled_custom.count(*provider_id)) {
                continue;
            }

            YAML::Node provider = YAML::Clone(entry);
            std::set<std::string> seen;
            YAML::Node keys = collect_api_key_entries(provider, seen);
            if (const auto auth = auth_by_provider.find(*provider_id); auth != auth_by_provider.end()) {
                for (const auto& key : auth->second) append_api_key_entry(keys, seen, key);
            }

            if (keys.size() > 0) {
                provider["api-key-entries"] = keys;
                providers.push_back(provider);
            }
        }
    }

    if (include_managed_zai_provider) {
        YAML::Node zai = managed_zai_base ? *managed_zai_base : YAML::Node(YAML::NodeType::Map);
        zai["name"] = string_node(managed_zai_provider_name);
        const auto base_url = scalar_at(zai, "base-url");
        if (!base_url || base_url->empty()) {
            zai["base-url"] = string_node("https://api.z.ai/api/coding/paas/v4");
        }

        std::set<std::string> seen;
        YAML::Node keys = collect_api_key_entries(zai, seen);
        for (const auto& key : zai_api_keys) append_api_key_entry(keys, seen, key);
        if (keys.size() > 0) {
            zai["api-key-entries"] = keys;
            providers.push_back(zai);
        }
    }

    if (providers.size() > 0) {
        root["openai-compatibility"] = providers;
    } else {
        root.remove("openai-compatibility");
    }

    std::string emit_error;
    const auto yaml = to_yaml(root, emit_error);
    if (!yaml) {
        result.ok = false;
        result.error = "failed to render merged config: " + emit_error;
        return result;
    }

    std::ofstream out(output_path, std::ios::trunc);
    if (!out.is_open()) {
        result.ok = false;
        result.error = "failed to open merged config output path";
        return result;
    }

    out << *yaml;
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
