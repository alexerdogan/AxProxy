#include "axproxy/config_store.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <vector>

namespace axproxy {

std::string ConfigStore::generate_local_api_key() {
    static constexpr char alphabet[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    constexpr size_t alphabet_len = sizeof(alphabet) - 1;

    unsigned char entropy[32];
    FILE* urandom = std::fopen("/dev/urandom", "rb");
    if (!urandom || std::fread(entropy, 1, sizeof(entropy), urandom) != sizeof(entropy)) {
        if (urandom) std::fclose(urandom);
        return {};
    }
    std::fclose(urandom);

    std::string key = "axp_";
    key.reserve(36);
    for (int i = 0; i < 32; ++i) {
        key.push_back(alphabet[entropy[i] % alphabet_len]);
    }
    return key;
}

bool ConfigStore::load() {
    values_.clear();
    ensure_runtime_dirs();

    std::ifstream in(runtime_config_path());
    if (!in.is_open()) {
        return true;
    }

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        auto idx = line.find('=');
        if (idx == std::string::npos) {
            continue;
        }
        values_[line.substr(0, idx)] = line.substr(idx + 1);
    }

    return true;
}

bool ConfigStore::save() const {
    ensure_runtime_dirs();

    std::vector<std::string> keys;
    keys.reserve(values_.size());
    for (const auto& [k, _] : values_) keys.push_back(k);
    std::sort(keys.begin(), keys.end());

    std::string content;
    for (const auto& k : keys) {
        content += k;
        content += '=';
        content += values_.at(k);
        content += '\n';
    }
    return write_file_atomic(runtime_config_path(), content);
}

void ConfigStore::set(const std::string& key, const std::string& value) {
    values_[key] = value;
}

bool ConfigStore::erase(const std::string& key) {
    return values_.erase(key) > 0;
}

bool ConfigStore::has(const std::string& key) const {
    return values_.find(key) != values_.end();
}

std::string ConfigStore::get(const std::string& key, const std::string& fallback) const {
    auto it = values_.find(key);
    if (it == values_.end()) {
        return fallback;
    }
    return it->second;
}

bool ConfigStore::get_bool(const std::string& key, bool fallback) const {
    const auto value = lowercase(trim(get(key, "")));
    if (value == "1" || value == "true" || value == "yes" || value == "on") return true;
    if (value == "0" || value == "false" || value == "no" || value == "off") return false;
    return fallback;
}

int ConfigStore::get_int(const std::string& key, int fallback, int min_value, int max_value) const {
    const auto value = trim(get(key, ""));
    if (value.empty()) return fallback;
    int parsed = 0;
    const auto* end = value.data() + value.size();
    const auto [ptr, ec] = std::from_chars(value.data(), end, parsed);
    if (ec != std::errc() || ptr != end || parsed < min_value || parsed > max_value) return fallback;
    return parsed;
}

const std::unordered_map<std::string, std::string>& ConfigStore::all() const {
    return values_;
}

} // namespace axproxy
