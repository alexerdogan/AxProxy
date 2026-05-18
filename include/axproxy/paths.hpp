#pragma once

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>

namespace axproxy {

inline std::filesystem::path home_dir() {
    if (const char* home = std::getenv("HOME"); home && std::string(home).size() > 0) {
        auto p = std::filesystem::path(home);
        if (p.is_absolute()) return p;
    }
    if (const char* pw_dir = std::getenv("USERPROFILE"); pw_dir && std::string(pw_dir).size() > 0) {
        auto p = std::filesystem::path(pw_dir);
        if (p.is_absolute()) return p;
    }
    std::cerr << "fatal: HOME environment variable is not set or not absolute\n";
    std::exit(1);
}

inline std::filesystem::path state_dir() {
    return home_dir() / ".local" / "state" / "axproxy";
}

inline std::filesystem::path config_dir() {
    return home_dir() / ".config" / "axproxy";
}

inline std::filesystem::path pid_file_path() {
    return state_dir() / "axproxy.pid";
}

inline std::filesystem::path log_file_path() {
    return state_dir() / "axproxy.log";
}

inline std::filesystem::path runtime_config_path() {
    return config_dir() / "runtime.conf";
}

inline std::filesystem::path base_config_path() {
    return config_dir() / "base-config.yaml";
}

inline std::filesystem::path merged_config_path() {
    return config_dir() / "merged-config.yaml";
}

inline std::filesystem::path auth_db_path() {
    return config_dir() / "auth.db";
}

inline std::filesystem::path backend_dir() {
    return home_dir() / ".local" / "lib" / "axproxy";
}

inline std::filesystem::path bundled_backend_path() {
    return backend_dir() / "backend" / "cli-proxy-api-plus";
}

inline std::filesystem::path provisioned_backend_path() {
    return backend_dir() / "cli-proxy-api-plus";
}

inline void set_owner_only_permissions(const std::filesystem::path& path, bool is_dir) {
    std::error_code ec;
    const auto perms = is_dir
        ? (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec)
        : (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    std::filesystem::permissions(path, perms, std::filesystem::perm_options::replace, ec);
}

inline void ensure_private_file_permissions(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        set_owner_only_permissions(path, false);
    }
}

inline void ensure_runtime_dirs() {
    std::filesystem::create_directories(state_dir());
    std::filesystem::create_directories(config_dir());
    std::filesystem::create_directories(backend_dir());
    std::filesystem::create_directories(backend_dir() / "backend");

    set_owner_only_permissions(state_dir(), true);
    set_owner_only_permissions(config_dir(), true);
    set_owner_only_permissions(backend_dir(), true);
    set_owner_only_permissions(backend_dir() / "backend", true);

    ensure_private_file_permissions(runtime_config_path());
    ensure_private_file_permissions(auth_db_path());
    ensure_private_file_permissions(base_config_path());
    ensure_private_file_permissions(merged_config_path());
    ensure_private_file_permissions(log_file_path());
    ensure_private_file_permissions(pid_file_path());
}

} // namespace axproxy
