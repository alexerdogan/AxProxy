#include "axproxy/auth_store.hpp"
#include "axproxy/paths.hpp"

#include <algorithm>
#include <fstream>

namespace axproxy {

namespace {

std::string escape_field(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        if (c == '|') {
            out += "\\|";
        } else if (c == '\\') {
            out += "\\\\";
        } else {
            out += c;
        }
    }
    return out;
}

std::string unescape_field(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            out += value[i + 1];
            ++i;
        } else {
            out += value[i];
        }
    }
    return out;
}

std::vector<std::string> split_record(const std::string& line) {
    std::vector<std::string> fields;
    std::string current;
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\\' && i + 1 < line.size()) {
            current += line[i];
            current += line[i + 1];
            ++i;
        } else if (line[i] == '|') {
            fields.push_back(unescape_field(current));
            current.clear();
        } else {
            current += line[i];
        }
    }
    fields.push_back(unescape_field(current));
    return fields;
}

} // namespace

bool AuthStore::load() {
    accounts_.clear();
    ensure_runtime_dirs();

    std::ifstream in(auth_db_path());
    if (!in.is_open()) {
        return true;
    }

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }

        auto fields = split_record(line);
        if (fields.size() < 3) {
            continue;
        }

        AuthAccount account;
        account.provider = fields[0];
        account.label = fields[1];
        account.token = fields[2];
        account.is_disabled = false;

        if (fields.size() >= 4) {
            const auto& flag = fields[3];
            account.is_disabled = (flag == "1" || flag == "true");
        }

        accounts_.push_back(account);
    }

    return true;
}

bool AuthStore::save() const {
    ensure_runtime_dirs();
    std::ofstream out(auth_db_path(), std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    for (const auto& account : accounts_) {
        out << escape_field(account.provider) << "|"
            << escape_field(account.label) << "|"
            << escape_field(account.token) << "|"
            << (account.is_disabled ? "1" : "0") << "\n";
    }

    out.close();
    ensure_private_file_permissions(auth_db_path());
    return true;
}

void AuthStore::upsert(const AuthAccount& account) {
    for (auto& current : accounts_) {
        if (current.provider == account.provider && current.label == account.label) {
            current.token = account.token;
            current.is_disabled = account.is_disabled;
            return;
        }
    }
    accounts_.push_back(account);
}

bool AuthStore::remove(const std::string& provider, const std::string& label) {
    for (auto it = accounts_.begin(); it != accounts_.end(); ++it) {
        if (it->provider == provider && it->label == label) {
            accounts_.erase(it);
            rr_cursor_by_provider_.erase(provider);
            return true;
        }
    }
    return false;
}

bool AuthStore::set_disabled(const std::string& provider, const std::string& label, bool is_disabled) {
    for (auto& account : accounts_) {
        if (account.provider == provider && account.label == label) {
            account.is_disabled = is_disabled;
            return true;
        }
    }
    return false;
}

std::optional<AuthAccount> AuthStore::next_active(const std::string& provider) {
    std::vector<size_t> indexes;
    for (size_t i = 0; i < accounts_.size(); ++i) {
        if (accounts_[i].provider == provider && !accounts_[i].is_disabled && !accounts_[i].token.empty()) {
            indexes.push_back(i);
        }
    }

    if (indexes.empty()) {
        return std::nullopt;
    }

    // Seed from the persisted cursor so rotation continues across separate
    // CLI invocations, not just within one long-lived process.
    if (rr_cursor_by_provider_.find(provider) == rr_cursor_by_provider_.end()) {
        rr_cursor_by_provider_ = load_cursors();
    }

    size_t& cursor = rr_cursor_by_provider_[provider];
    if (cursor >= indexes.size()) {
        cursor = 0;
    }

    const auto selected = accounts_[indexes[cursor]];
    cursor = (cursor + 1) % indexes.size();
    save_cursors();
    return selected;
}

std::vector<AuthAccount> AuthStore::list() const {
    return accounts_;
}

std::unordered_map<std::string, size_t> AuthStore::load_cursors() const {
    std::unordered_map<std::string, size_t> out;
    std::ifstream in(auth_cursor_path());
    if (!in.is_open()) return out;

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto fields = split_record(line);
        if (fields.size() < 2) continue;
        try {
            out[fields[0]] = static_cast<size_t>(std::stoull(fields[1]));
        } catch (...) {
        }
    }
    return out;
}

void AuthStore::save_cursors() const {
    ensure_runtime_dirs();
    std::ofstream out(auth_cursor_path(), std::ios::trunc);
    if (!out.is_open()) return;
    for (const auto& [provider, cursor] : rr_cursor_by_provider_) {
        out << escape_field(provider) << "|" << cursor << "\n";
    }
    out.close();
    ensure_private_file_permissions(auth_cursor_path());
}

} // namespace axproxy
