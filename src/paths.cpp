#include "axproxy/paths.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace axproxy {

namespace {

std::filesystem::path backend_dir() { return home_dir() / ".local" / "lib" / "axproxy"; }

void set_owner_only_permissions(const std::filesystem::path& path, bool is_dir) {
    std::error_code ec;
    const auto perms = is_dir
        ? (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec)
        : (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    std::filesystem::permissions(path, perms, std::filesystem::perm_options::replace, ec);
}

} // namespace

std::filesystem::path home_dir() {
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = std::filesystem::path(home);
        if (p.is_absolute()) return p;
    }
    throw std::runtime_error("fatal: HOME environment variable is not set or not absolute");
}

std::filesystem::path state_dir()             { return home_dir() / ".local" / "state" / "axproxy"; }
std::filesystem::path config_dir()            { return home_dir() / ".config" / "axproxy"; }
std::filesystem::path pid_file_path()         { return state_dir() / "axproxy.pid"; }
std::filesystem::path log_file_path()         { return state_dir() / "axproxy.log"; }
std::filesystem::path auth_login_log_path()   { return state_dir() / "auth-login.log"; }
std::filesystem::path runtime_config_path()   { return config_dir() / "runtime.conf"; }
std::filesystem::path base_config_path()      { return config_dir() / "base-config.yaml"; }
std::filesystem::path merged_config_path()    { return config_dir() / "merged-config.yaml"; }
std::filesystem::path auth_db_path()          { return config_dir() / "auth.db"; }
std::filesystem::path auth_cursor_path()      { return config_dir() / "auth.cursor"; }
std::filesystem::path bundled_backend_path()  { return backend_dir() / "backend" / "cli-proxy-api-plus"; }
std::filesystem::path provisioned_backend_path() { return backend_dir() / "cli-proxy-api-plus"; }

void ensure_private_file_permissions(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) set_owner_only_permissions(path, false);
}

void ensure_runtime_dirs() {
    std::filesystem::create_directories(state_dir());
    std::filesystem::create_directories(config_dir());

    set_owner_only_permissions(state_dir(), true);
    set_owner_only_permissions(config_dir(), true);

    ensure_private_file_permissions(runtime_config_path());
    ensure_private_file_permissions(auth_db_path());
    ensure_private_file_permissions(auth_cursor_path());
    ensure_private_file_permissions(base_config_path());
    ensure_private_file_permissions(merged_config_path());
    ensure_private_file_permissions(log_file_path());
    ensure_private_file_permissions(auth_login_log_path());
    ensure_private_file_permissions(pid_file_path());
}

bool write_file_atomic(const std::filesystem::path& path, std::string_view content, std::string* error) {
    std::error_code ec;
    std::filesystem::path target = path;
    if (std::filesystem::is_symlink(target, ec)) {
        // Renaming over a symlink would replace the link itself and detach it from its target.
        auto resolved = std::filesystem::weakly_canonical(target, ec);
        if (!ec) target = resolved;
    }

    const auto fail = [&](const std::string& what, int err) {
        if (error) *error = what + ": " + std::strerror(err);
        return false;
    };

    std::string tmp = (target.parent_path() / ("." + target.filename().string() + ".XXXXXX")).string();
    const int fd = ::mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) return fail("cannot create a temporary file next to " + target.string(), errno);

    const char* data = content.data();
    size_t left = content.size();
    while (left > 0) {
        const ssize_t n = ::write(fd, data, left);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int saved = errno;
            ::close(fd);
            ::unlink(tmp.c_str());
            return fail("cannot write " + target.string(), saved);
        }
        data += n;
        left -= static_cast<size_t>(n);
    }

    const int sync_result = ::fsync(fd);
    const int sync_errno = errno;
    const int close_result = ::close(fd);
    const int close_errno = errno;
    if (sync_result != 0 || close_result != 0) {
        ::unlink(tmp.c_str());
        return fail("cannot write " + target.string(), sync_result != 0 ? sync_errno : close_errno);
    }
    if (::rename(tmp.c_str(), target.c_str()) != 0) {
        const int saved = errno;
        ::unlink(tmp.c_str());
        return fail("cannot replace " + target.string(), saved);
    }
    return true;
}

} // namespace axproxy
