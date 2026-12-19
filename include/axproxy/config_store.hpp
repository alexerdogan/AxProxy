#pragma once

#include <string>
#include <unordered_map>

namespace axproxy {

class ConfigStore {
public:
    bool load();
    bool save() const;

    void set(const std::string& key, const std::string& value);
    bool erase(const std::string& key);
    bool has(const std::string& key) const;
    std::string get(const std::string& key, const std::string& fallback = "") const;
    // Accepts 1/0, true/false, yes/no, on/off; anything else yields the fallback.
    bool get_bool(const std::string& key, bool fallback) const;
    // Falls back when the value is missing, not an integer, or outside [min_value, max_value].
    int get_int(const std::string& key, int fallback, int min_value, int max_value) const;
    const std::unordered_map<std::string, std::string>& all() const;

    static std::string generate_local_api_key();

private:
    std::unordered_map<std::string, std::string> values_;
};

} // namespace axproxy
