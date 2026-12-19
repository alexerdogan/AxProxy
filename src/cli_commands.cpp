#include "axproxy/cli_commands.hpp"
#include "axproxy/auth_command_runner.hpp"
#include "axproxy/auth_store.hpp"
#include "axproxy/backend_probe.hpp"
#include "axproxy/config_composer.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/daemon.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/pid_file.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/provider_catalog.hpp"
#include "axproxy/runtime_context.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <poll.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <unordered_set>

namespace axproxy {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Commands that only report state must not write config files.
constexpr RuntimeContextOptions kReadOnly{.write_merged_config = false, .persist_generated_key = false};

bool is_oauth_managed_provider(const std::string& provider) {
    // Covers login aliases such as "copilot" that are not catalog keys.
    if (AuthCommandRunner::parse(provider, std::nullopt).has_value()) return true;
    const auto& oauth_map = ProviderCatalog::oauth_provider_keys();
    if (oauth_map.count(provider) > 0) return true;
    for (const auto& [service_key, oauth_key] : oauth_map) {
        (void)service_key;
        if (oauth_key == provider) return true;
    }
    return false;
}

std::optional<std::string> find_executable(const std::string& name) {
    if (name.empty()) return std::nullopt;
    if (name.find('/') != std::string::npos) {
        return ::access(name.c_str(), X_OK) == 0 ? std::optional<std::string>(name) : std::nullopt;
    }
    const char* path_env = std::getenv("PATH");
    const std::string path = path_env ? path_env : "";
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = path.find(':', start);
        const std::string dir = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const auto candidate = (std::filesystem::path(dir.empty() ? "." : dir) / name).string();
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return std::nullopt;
}

std::filesystem::path expand_home(const std::string& path) {
    if (path == "~") return home_dir();
    if (starts_with(path, "~/")) return home_dir() / path.substr(2);
    return path;
}

MergedConfigInspection inspect_composed(const RuntimeContext& ctx) {
    return ctx.merged_config_content.empty() ? ConfigComposer::inspect_config(ctx.active_config_path)
                                             : ConfigComposer::inspect_config_text(ctx.merged_config_content);
}

std::string read_secret_line(const std::string& prompt) {
    std::string line;
    if (::isatty(STDIN_FILENO)) {
        std::cerr << prompt << std::flush;
        termios saved{};
        const bool have_attrs = ::tcgetattr(STDIN_FILENO, &saved) == 0;
        if (have_attrs) {
            termios quiet = saved;
            quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
            ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
        }
        std::getline(std::cin, line);
        if (have_attrs) ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
        std::cerr << "\n";
    } else {
        std::getline(std::cin, line);
    }
    return trim(line);
}

int start_background(const std::string& self_path) {
    ConfigStore config;
    config.load();
    const int wait_ms = config.get_int("daemon.startup_timeout_ms", 15000, 1000, 600000) + 5000;

    int notify[2] = {-1, -1};
    if (::pipe2(notify, O_CLOEXEC) != 0) {
        std::cerr << "cannot start daemon: " << std::strerror(errno) << "\n";
        return 1;
    }

    LaunchSpec spec;
    spec.executable = self_path.empty() ? "axproxy" : self_path;
    spec.args = {"start", "--foreground"};
    spec.output_path = log_file_path().string();
    spec.stdin_from_devnull = true;
    spec.new_session = true;
    spec.inherit_fd = notify[1];
    ::setenv("AXPROXY_NOTIFY_FD", std::to_string(notify[1]).c_str(), 1);
    const pid_t pid = ProcessManager{}.launch(spec);
    const int launch_errno = errno;
    ::unsetenv("AXPROXY_NOTIFY_FD");
    ::close(notify[1]);
    if (pid < 0) {
        ::close(notify[0]);
        std::cerr << "cannot start daemon: " << spec.executable << ": " << std::strerror(launch_errno) << "\n";
        return 1;
    }

    // The daemon writes READY or ERROR <reason>; EOF without either means it died.
    std::string message;
    const auto deadline = Clock::now() + milliseconds(wait_ms);
    while (message.find('\n') == std::string::npos) {
        const auto remaining = std::chrono::duration_cast<milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) break;
        pollfd p{notify[0], POLLIN, 0};
        const int ready = ::poll(&p, 1, static_cast<int>(remaining));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) break;
        char buf[512];
        const ssize_t n = ::read(notify[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        message.append(buf, static_cast<size_t>(n));
    }
    ::close(notify[0]);

    if (starts_with(message, "READY")) {
        std::cout << "started daemon pid=" << pid << "\n";
        return 0;
    }
    if (starts_with(message, "ERROR ")) {
        std::cerr << "daemon failed to start: " << trim(message.substr(6)) << "\n";
        return 1;
    }
    for (int i = 0; i < 20; ++i) {
        if (const auto status = ProcessManager::try_reap(pid)) {
            std::cerr << "daemon exited during startup (" << ProcessManager::describe_exit(*status)
                      << "); see `axproxy logs`\n";
            return 1;
        }
        std::this_thread::sleep_for(milliseconds(50));
    }
    std::cerr << "daemon pid=" << pid << " did not report readiness within " << wait_ms / 1000
              << " s; see `axproxy logs`\n";
    return 1;
}

} // namespace

int cmd_start(bool foreground, const std::string& self_path) {
    ensure_runtime_dirs();
    const auto status = query_daemon_status(pid_file_path());
    if (status.running) {
        std::cerr << "axproxy is already running";
        if (status.pid > 0) std::cerr << " (pid " << status.pid << ")";
        std::cerr << "\n";
        return 1;
    }
    if (foreground) {
        Daemon daemon(self_path);
        return daemon.run_foreground();
    }
    return start_background(self_path);
}

int cmd_stop() {
    const auto status = query_daemon_status(pid_file_path());
    if (!status.running) {
        if (status.stale_file) {
            std::error_code ec;
            std::filesystem::remove(pid_file_path(), ec);
            std::cerr << "not running (removed stale pid file for pid=" << status.pid << ")\n";
        } else {
            std::cerr << "not running\n";
        }
        return 1;
    }
    if (status.pid <= 0) {
        std::cerr << "daemon is running but its pid is unknown\n";
        return 1;
    }
    if (::kill(status.pid, SIGTERM) != 0) {
        std::cerr << "failed to stop pid=" << status.pid << ": " << std::strerror(errno) << "\n";
        return 1;
    }
    std::cout << "stopping pid=" << status.pid << std::endl;

    ConfigStore config;
    config.load();
    const int wait_ms = config.get_int("daemon.shutdown_grace_ms", 5000, 0, 600000) +
                        config.get_int("backend.stop_grace_ms", 5000, 100, 600000) + 5000;
    const auto deadline = Clock::now() + milliseconds(wait_ms);
    while (Clock::now() < deadline) {
        if (!query_daemon_status(pid_file_path()).running) {
            std::cout << "stopped\n";
            return 0;
        }
        std::this_thread::sleep_for(milliseconds(100));
    }
    std::cerr << "pid=" << status.pid << " is still running after " << wait_ms / 1000
              << " s; see `axproxy logs`, or force it with `kill -KILL " << status.pid << "`\n";
    return 1;
}

int cmd_status() {
    const auto status = query_daemon_status(pid_file_path());
    if (status.running) {
        std::cout << "running pid=" << status.pid << "\n";
    } else if (status.stale_file) {
        std::cout << "stopped (stale pid file for pid=" << status.pid << ")\n";
    } else {
        std::cout << "stopped\n";
    }
    return 0;
}

int cmd_logs() {
    std::ifstream in(log_file_path());
    if (!in.is_open()) { std::cerr << "log file not found\n"; return 1; }
    std::cout << in.rdbuf();
    return 0;
}

int cmd_health(const std::string& self_path) {
    RuntimeContext ctx;
    load_runtime_context(ctx, self_path);
    const auto probe_cfg = load_probe_config(ctx.config);

    const auto result = BackendProbe::probe_localhost(static_cast<uint16_t>(ctx.backend_port), probe_cfg);
    if (!result.ok) {
        std::cerr << "health: backend not ready on 127.0.0.1:" << ctx.backend_port;
        if (!result.error.empty()) std::cerr << " (" << result.error << ")";
        std::cerr << "\n";
        return 1;
    }
    std::cout << "health: ok backend=127.0.0.1:" << ctx.backend_port;
    if (!result.version.empty()) std::cout << " version=" << result.version;
    std::cout << "\n";
    return 0;
}

int cmd_providers(const std::string& self_path) {
    RuntimeContext ctx;
    std::string error;
    std::filesystem::path auth_dir = home_dir() / ".cli-proxy-api";
    if (build_runtime_context(ctx, self_path, error, kReadOnly)) {
        const auto inspection = inspect_composed(ctx);
        if (inspection.auth_dir && !inspection.auth_dir->empty()) auth_dir = expand_home(*inspection.auth_dir);
    } else {
        std::cerr << "providers: config error: " << error << "\n";
        load_runtime_context(ctx, self_path);
    }

    std::unordered_set<std::string> oauth_present;
    std::error_code ec;
    if (std::filesystem::is_directory(auth_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(auth_dir, ec)) {
            if (!entry.is_regular_file()) continue;
            const auto name = entry.path().filename().string();
            for (const auto& [skey, _] : ProviderCatalog::oauth_provider_keys()) {
                if (name.rfind(skey, 0) == 0) oauth_present.insert(skey);
            }
        }
    }

    std::cout << "providers:\n";
    for (const auto& [service_key, oauth_key] : ProviderCatalog::oauth_provider_keys()) {
        (void)oauth_key;
        std::cout << "  " << service_key << ": " << (oauth_present.count(service_key) ? "connected" : "not_connected") << "\n";
    }

    size_t custom_count = 0;
    for (const auto& rec : ctx.custom_provider_auth_records) { if (!rec.is_disabled) custom_count++; }
    std::cout << "  custom_openai_compat: " << custom_count << " active key(s)\n";
    std::cout << "  zai: " << ctx.zai_api_keys.size() << " key(s)\n";
    return 0;
}

int cmd_doctor(const std::string& self_path) {
    bool ok = true;
    std::cout << "doctor:\n";

    RuntimeContext ctx;
    std::string error;
    const bool composed = build_runtime_context(ctx, self_path, error, kReadOnly);
    if (composed) {
        std::cout << "  config: ok\n";
    } else {
        std::cout << "  config: error: " << error << "\n";
        load_runtime_context(ctx, self_path);
        ok = false;
    }

    const auto paths = resolve_config_paths(ctx.config);
    std::error_code ec;
    if (std::filesystem::exists(paths.base_config, ec)) {
        std::cout << "  base_config: ok (" << paths.base_config << ")\n";
    } else if (paths.base_is_explicit) {
        std::cout << "  base_config: missing (" << paths.base_config << ")\n";
    } else {
        std::cout << "  base_config: none (" << paths.base_config << " does not exist; backend defaults apply)\n";
    }
    if (paths.user_config) std::cout << "  user_config: " << *paths.user_config << "\n";

    const auto executable = find_executable(ctx.backend_executable);
    std::cout << "  backend_executable: " << (executable ? "ok" : "missing") << " ("
              << executable.value_or(ctx.backend_executable) << ")\n";
    if (!executable) ok = false;

    const auto daemon = query_daemon_status(pid_file_path());
    std::cout << "  daemon: " << (daemon.running ? "running pid=" + std::to_string(daemon.pid) : std::string("stopped")) << "\n";

    if (composed) {
        const auto inspection = inspect_composed(ctx);
        if (!inspection.parsed) {
            std::cout << "  merged_config: unreadable: " << inspection.error << "\n";
            ok = false;
        } else {
            if (ctx.local_client_api_keys.empty()) {
                std::cout << "  merged_api_keys: no local key yet (generated on first start)\n";
            } else {
                const bool has_key = std::find(inspection.api_keys.begin(), inspection.api_keys.end(),
                                               ctx.local_client_api_keys.front()) != inspection.api_keys.end();
                std::cout << "  merged_api_keys: " << (has_key ? "ok" : "missing the local key") << "\n";
                if (!has_key) ok = false;
            }
            const bool port_ok = inspection.port && *inspection.port == ctx.backend_port;
            std::cout << "  merged_backend_port: " << (port_ok ? "ok" : "mismatch") << " (config "
                      << (inspection.port ? std::to_string(*inspection.port) : std::string("unset"))
                      << ", backend.port " << ctx.backend_port << ")\n";
            if (!port_ok) ok = false;
        }

        if (!ctx.merged_config_content.empty()) {
            std::ifstream in(merged_config_path(), std::ios::binary);
            const bool exists = in.is_open();
            const std::string on_disk = exists ? std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()) : std::string();
            // The backend adds its server-id to this file, so compare content rather than bytes.
            const bool current = exists && ConfigComposer::same_config(on_disk, ctx.merged_config_content);
            std::cout << "  merged_config_file: " << (current ? "up to date" : exists ? "outdated" : "not written yet")
                      << " (" << merged_config_path().string() << ")\n";
            if (!current && daemon.running) ok = false;
        }
    }

    if (daemon.running) {
        const bool listening = loopback_port_accepts_connections(static_cast<uint16_t>(ctx.proxy_port));
        std::cout << "  proxy: " << (listening ? "listening" : "not listening") << " on 127.0.0.1:" << ctx.proxy_port << "\n";
        if (!listening) ok = false;
    }

    const auto probe = BackendProbe::probe_localhost(static_cast<uint16_t>(ctx.backend_port), load_probe_config(ctx.config));
    std::cout << "  backend_health: " << (probe.ok ? "ok" : "not ready") << " (127.0.0.1:" << ctx.backend_port;
    if (!probe.version.empty()) std::cout << " version=" << probe.version;
    if (!probe.ok && !probe.error.empty()) std::cout << ": " << probe.error;
    std::cout << ")\n";
    if (!probe.ok) ok = false;

    std::cout << (ok ? "doctor: ok\n" : "doctor: issues detected\n");
    return ok ? 0 : 1;
}

int cmd_config(const std::vector<std::string>& args) {
    ConfigStore store;
    store.load();

    if (args.size() >= 2 && (args[1] == "set" || args[1] == "get" || args[1] == "unset") && args.size() < 3) {
        std::cerr << "usage: axproxy config " << args[1] << " <key>" << (args[1] == "set" ? " <value>" : "") << "\n";
        return 1;
    }
    if (args.size() >= 3 && args[1] == "set") {
        store.set(args[2], args.size() >= 4 ? args[3] : "");
        if (!store.save()) { std::cerr << "failed to save config\n"; return 1; }
        std::cout << "ok\n";
        return 0;
    }
    if (args.size() >= 3 && args[1] == "get") {
        std::cout << store.get(args[2], "") << "\n";
        return 0;
    }
    if (args.size() >= 3 && args[1] == "unset") {
        if (!store.erase(args[2])) { std::cerr << "not set: " << args[2] << "\n"; return 1; }
        if (!store.save()) { std::cerr << "failed to save config\n"; return 1; }
        std::cout << "ok\n";
        return 0;
    }

    std::vector<std::pair<std::string, std::string>> entries(store.all().begin(), store.all().end());
    std::sort(entries.begin(), entries.end());
    for (const auto& [k, v] : entries) std::cout << k << "=" << v << "\n";
    return 0;
}

int cmd_auth(const std::vector<std::string>& args, const std::string& self_path) {
    AuthStore store;
    store.load();

    if (args.size() >= 4 && args[1] == "add") {
        const auto& provider = args[2];
        const auto& label = args[3];
        if (is_oauth_managed_provider(provider)) {
            std::cerr << "provider is OAuth-managed; use 'axproxy auth login " << provider << "' instead\n";
            return 1;
        }
        std::string key;
        if (args.size() >= 5) {
            std::cerr << "warning: an API key on the command line is visible to other users in the process list "
                         "and stays in your shell history; omit it to be prompted or to pipe it on stdin\n";
            key = trim(args[4]);
        } else {
            key = read_secret_line("API key for " + provider + "/" + label + ": ");
        }
        if (key.empty()) {
            std::cerr << "no API key given\n";
            return 1;
        }
        store.upsert(AuthAccount{provider, label, key, false});
        if (!store.save()) { std::cerr << "failed to save auth store\n"; return 1; }
        std::cout << "ok\n";
        return 0;
    }
    if (args.size() >= 4 && args[1] == "remove") {
        if (!store.remove(args[2], args[3])) { std::cerr << "account not found\n"; return 1; }
        if (!store.save()) { std::cerr << "failed to save auth store\n"; return 1; }
        std::cout << "ok\n";
        return 0;
    }
    if (args.size() >= 4 && args[1] == "disable") {
        if (!store.set_disabled(args[2], args[3], true)) { std::cerr << "account not found\n"; return 1; }
        if (!store.save()) { std::cerr << "failed to save auth store\n"; return 1; }
        std::cout << "ok\n";
        return 0;
    }
    if (args.size() >= 4 && args[1] == "enable") {
        if (!store.set_disabled(args[2], args[3], false)) { std::cerr << "account not found\n"; return 1; }
        if (!store.save()) { std::cerr << "failed to save auth store\n"; return 1; }
        std::cout << "ok\n";
        return 0;
    }
    if (args.size() >= 3 && args[1] == "next") {
        auto account = store.next_active(args[2]);
        if (!account.has_value()) { std::cerr << "no active account\n"; return 1; }
        std::cout << account->provider << " " << account->label << "\n";
        return 0;
    }
    if (args.size() >= 3 && args[1] == "login") {
        const auto& provider = args[2];
        std::optional<std::string> qwen_email;
        if (provider == "qwen" && args.size() >= 4) qwen_email = args[3];

        auto request = AuthCommandRunner::parse(provider, qwen_email);
        if (!request.has_value()) { std::cerr << "unsupported provider login command\n"; return 1; }

        RuntimeContext ctx;
        std::string build_error;
        if (!build_runtime_context(ctx, self_path, build_error)) {
            std::cerr << "failed to compose runtime config: " << build_error << "\n";
            return 1;
        }

        std::string message;
        int code = AuthCommandRunner::run(ctx.backend_executable, ctx.active_config_path, *request, message);
        std::cout << message << "\n";
        return code;
    }
    if (args.size() >= 2 && args[1] != "list") {
        std::cerr << "unknown or incomplete auth command; run `axproxy --help`\n";
        return 1;
    }

    for (const auto& account : store.list())
        std::cout << account.provider << " " << account.label << (account.is_disabled ? " disabled" : " active") << "\n";
    return 0;
}

} // namespace axproxy
