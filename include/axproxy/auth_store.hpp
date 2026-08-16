#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace axproxy {

struct AuthAccount {
    std::string provider;
    std::string label;
    std::string token;
    bool is_disabled = false;
};

class AuthStore {
public:
    bool load();
    bool save() const;

    void upsert(const AuthAccount& account);
    bool remove(const std::string& provider, const std::string& label);
    bool set_disabled(const std::string& provider, const std::string& label, bool is_disabled);
    std::optional<AuthAccount> next_active(const std::string& provider);
    std::vector<AuthAccount> list() const;

private:
    std::unordered_map<std::string, size_t> load_cursors() const;
    void save_cursors() const;

    std::vector<AuthAccount> accounts_;
    std::unordered_map<std::string, size_t> rr_cursor_by_provider_;
};

} // namespace axproxy
