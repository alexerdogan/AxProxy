#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace axproxy {

std::filesystem::path home_dir();
std::filesystem::path state_dir();
std::filesystem::path config_dir();
std::filesystem::path pid_file_path();
std::filesystem::path log_file_path();
std::filesystem::path auth_login_log_path();
std::filesystem::path runtime_config_path();
std::filesystem::path base_config_path();
std::filesystem::path merged_config_path();
std::filesystem::path auth_db_path();
std::filesystem::path auth_cursor_path();
std::filesystem::path bundled_backend_path();
std::filesystem::path provisioned_backend_path();

void ensure_private_file_permissions(const std::filesystem::path& path);
void ensure_runtime_dirs();

// Replaces `path` via a temporary file and rename, with owner-only permissions:
// readers (including the backend's config watcher) see either the old or the
// new content, never a truncated file.
bool write_file_atomic(const std::filesystem::path& path, std::string_view content, std::string* error = nullptr);

} // namespace axproxy
