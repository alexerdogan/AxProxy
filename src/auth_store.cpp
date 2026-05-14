#include "axproxy/auth_store.hpp"
#include "axproxy/paths.hpp"

#include <algorithm>
#include <fstream>

namespace axproxy {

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

        auto p1 = line.find('|');
        auto p2 = p1 == std::string::npos ? std::string::npos : line.find('|', p1 + 1);
        auto p3 = p2 == std::string::npos ? std::string::npos : line.find('|', p2 + 1);
        if (p1 == std::string::npos || p2 == std::string::npos) {
            continue;
        }

        AuthAccount account;
        account.provider = line.substr(0, p1);
        account.label = line.substr(p1 + 1, p2 - p1 - 1);

        if (p3 == std::string::npos) {
            account.token = line.substr(p2 + 1);
            account.is_disabled = false;
        } else {
            account.token = line.substr(p2 + 1, p3 - p2 - 1);
            const auto disabled_flag = line.substr(p3 + 1);
            account.is_disabled = (disabled_flag == "1" || disabled_flag == "true");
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
        out << account.provider << "|" << account.label << "|" << account.token << "|" << (account.is_disabled ? "1" : "0") << "\n";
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

    size_t& cursor = rr_cursor_by_provider_[provider];
    if (cursor >= indexes.size()) {
        cursor = 0;
    }

    const auto selected = accounts_[indexes[cursor]];
    cursor = (cursor + 1) % indexes.size();
    return selected;
}

std::vector<AuthAccount> AuthStore::list() const {
    return accounts_;
}

} // namespace axproxy
