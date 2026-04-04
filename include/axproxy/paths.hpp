#pragma once

#include <filesystem>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace axproxy {

inline std::filesystem::path home_dir() {
    if (const char* home = std::getenv("HOME"); home && std::string(home).size() > 0) {
        return std::filesystem::path(home);
    }
    throw std::runtime_error("HOME environment variable is not set");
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

inline void ensure_runtime_dirs() {
    std::filesystem::create_directories(state_dir());
    std::filesystem::create_directories(config_dir());
}

} // namespace axproxy
