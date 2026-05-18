#include "axproxy/config_store.hpp"
#include "axproxy/paths.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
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
        auto key = line.substr(0, idx);
        auto value = line.substr(idx + 1);
        values_[key] = value;
    }

    return true;
}

bool ConfigStore::save() const {
    ensure_runtime_dirs();
    std::ofstream out(runtime_config_path(), std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    std::vector<std::string> keys;
    keys.reserve(values_.size());
    for (const auto& [k, _] : values_) keys.push_back(k);
    std::sort(keys.begin(), keys.end());

    for (const auto& k : keys) {
        out << k << "=" << values_.at(k) << "\n";
    }

    out.close();
    ensure_private_file_permissions(runtime_config_path());
    return true;
}

void ConfigStore::set(const std::string& key, const std::string& value) {
    values_[key] = value;
}

std::string ConfigStore::get(const std::string& key, const std::string& fallback) const {
    auto it = values_.find(key);
    if (it == values_.end()) {
        return fallback;
    }
    return it->second;
}

const std::unordered_map<std::string, std::string>& ConfigStore::all() const {
    return values_;
}

} // namespace axproxy
