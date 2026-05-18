#pragma once

#include <filesystem>
#include <string>

namespace axproxy {

std::filesystem::path home_dir();
std::filesystem::path state_dir();
std::filesystem::path config_dir();
std::filesystem::path pid_file_path();
std::filesystem::path log_file_path();
std::filesystem::path runtime_config_path();
std::filesystem::path base_config_path();
std::filesystem::path merged_config_path();
std::filesystem::path auth_db_path();
std::filesystem::path backend_dir();
std::filesystem::path bundled_backend_path();
std::filesystem::path provisioned_backend_path();

void set_owner_only_permissions(const std::filesystem::path& path, bool is_dir);
void ensure_private_file_permissions(const std::filesystem::path& path);
void ensure_runtime_dirs();

} // namespace axproxy
