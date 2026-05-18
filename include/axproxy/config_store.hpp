#pragma once

#include <string>
#include <unordered_map>

namespace axproxy {

class ConfigStore {
public:
    bool load();
    bool save() const;

    void set(const std::string& key, const std::string& value);
    std::string get(const std::string& key, const std::string& fallback = "") const;
    const std::unordered_map<std::string, std::string>& all() const;

    static std::string generate_local_api_key();

private:
    std::unordered_map<std::string, std::string> values_;
};

} // namespace axproxy
