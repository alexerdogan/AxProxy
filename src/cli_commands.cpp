#include "axproxy/cli_commands.hpp"
#include "axproxy/auth_command_runner.hpp"
#include "axproxy/auth_store.hpp"
#include "axproxy/backend_probe.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/daemon.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/provider_catalog.hpp"
#include "axproxy/runtime_context.hpp"
#include "axproxy/string_utils.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <thread>
#include <unordered_set>

namespace axproxy {

namespace {
bool is_oauth_managed_provider(const std::string& provider) {
    const auto& oauth_map = ProviderCatalog::oauth_provider_keys();
    if (oauth_map.count(provider) > 0) return true;
    for (const auto& [service_key, oauth_key] : oauth_map) {
        (void)service_key;
        if (oauth_key == provider) return true;
    }
    return false;
}
} // namespace

int cmd_start(bool foreground, const std::string& self_path) {
    ensure_runtime_dirs();
    if (foreground) {
        Daemon daemon;
        return daemon.run_foreground();
    }

    ProcessManager pm;
    LaunchSpec spec;
    const auto self_dir = std::filesystem::path(self_path).parent_path();
    const auto sibling = self_dir / "axproxy";
    spec.executable = (!self_dir.empty() && std::filesystem::exists(sibling)) ? sibling.string() : "axproxy";
    spec.args = {"start", "--foreground"};

    pid_t pid = pm.launch(spec);
    if (pid <= 0) { std::cerr << "failed to start daemon\n"; return 1; }

    // Poll for actual readiness rather than a fixed sleep: the daemon only binds
    // the proxy after the backend passes its readiness probe (up to a few seconds),
    // so a bare is_running() check can report success before the proxy is usable.
    RuntimeContext ctx;
    std::string ctx_error;
    const bool have_ctx = build_runtime_context(ctx, self_path, ctx_error);
    const auto probe_cfg = have_ctx ? load_probe_config(ctx.config) : BackendProbeConfig{};

    constexpr int poll_ms = 200;
    constexpr int max_wait_ms = 6000;
    for (int elapsed = 0; elapsed < max_wait_ms; elapsed += poll_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms));
        if (!pm.is_running(pid)) {
            std::cerr << "daemon exited right after start (likely port conflict or backend launch failure). Check axproxy logs.\n";
            return 1;
        }
        if (have_ctx) {
            const auto probe = BackendProbe::probe_localhost(static_cast<uint16_t>(ctx.backend_port), probe_cfg);
            if (probe.ok) break;
        } else {
            break;
        }
    }

    if (!pm.is_running(pid)) {
        std::cerr << "daemon exited right after start (likely port conflict or backend launch failure). Check axproxy logs.\n";
        return 1;
    }
    std::cout << "started daemon pid=" << pid << "\n";
    return 0;
}

int cmd_stop() {
    std::ifstream in(pid_file_path());
    if (!in.is_open()) { std::cerr << "not running\n"; return 1; }

    pid_t pid = 0;
    in >> pid;
    in.close();

    ProcessManager pm;
    if (!pm.is_running(pid)) {
        std::cerr << "stale pid file (pid=" << pid << " not running), removing\n";
        std::error_code ec;
        std::filesystem::remove(pid_file_path(), ec);
        return 1;
    }
    if (!pm.terminate(pid)) { std::cerr << "failed to stop pid=" << pid << "\n"; return 1; }
    std::cout << "stopping pid=" << pid << "\n";
    return 0;
}

int cmd_status() {
    std::ifstream in(pid_file_path());
    if (!in.is_open()) { std::cout << "stopped\n"; return 0; }

    pid_t pid = 0;
    in >> pid;
    ProcessManager pm;
    std::cout << (pm.is_running(pid) ? "running" : "stale pid file") << " pid=" << pid << "\n";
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
    std::string error;
    if (!build_runtime_context(ctx, self_path, error)) {
        std::cerr << "health: config error: " << error << "\n";
        return 1;
    }

    auto probe_cfg = load_probe_config(ctx.config);

    auto result = BackendProbe::probe_localhost(static_cast<uint16_t>(ctx.backend_port), probe_cfg);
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
    if (!build_runtime_context(ctx, self_path, error)) {
        std::cerr << "providers: config error: " << error << "\n";
        return 1;
    }

    std::unordered_set<std::string> oauth_present;
    const auto auth_dir = home_dir() / ".cli-proxy-api";
    if (std::filesystem::exists(auth_dir) && std::filesystem::is_directory(auth_dir)) {
        for (const auto& entry : std::filesystem::directory_iterator(auth_dir)) {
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
    RuntimeContext ctx;
    std::string error;
    if (!build_runtime_context(ctx, self_path, error)) {
        std::cerr << "doctor: config compose failed: " << error << "\n";
        return 1;
    }

    bool ok = true;
    std::cout << "doctor:\n";
    std::cout << "  merged_config: " << (std::filesystem::exists(ctx.active_config_path) ? "ok" : "missing") << " (" << ctx.active_config_path << ")\n";
    if (!std::filesystem::exists(ctx.active_config_path)) ok = false;

    std::cout << "  backend_executable: " << (std::filesystem::exists(ctx.backend_executable) ? "ok" : "missing") << " (" << ctx.backend_executable << ")\n";

    std::ifstream in(ctx.active_config_path);
    std::string merged((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const bool has_api_keys = merged.find("api-keys:") != std::string::npos;
    const bool has_port = merged.find("port: " + std::to_string(ctx.backend_port)) != std::string::npos;
    std::cout << "  merged_api_keys: " << (has_api_keys ? "ok" : "missing") << "\n";
    std::cout << "  merged_backend_port: " << (has_port ? "ok" : "missing") << "\n";
    if (!has_api_keys || !has_port) ok = false;

    if (cmd_health(self_path) != 0) ok = false;
    std::cout << (ok ? "doctor: ok\n" : "doctor: issues detected\n");
    return ok ? 0 : 1;
}

int cmd_config(const std::vector<std::string>& args) {
    ConfigStore store;
    store.load();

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
    for (const auto& [k, v] : store.all()) std::cout << k << "=" << v << "\n";
    return 0;
}

int cmd_auth(const std::vector<std::string>& args, const std::string& self_path) {
    AuthStore store;
    store.load();

    if (args.size() >= 5 && args[1] == "add") {
        if (is_oauth_managed_provider(args[2])) {
            std::cerr << "provider is OAuth-managed; use 'axproxy auth login " << args[2] << "' instead\n";
            return 1;
        }
        store.upsert(AuthAccount{args[2], args[3], args[4], false});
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

    for (const auto& account : store.list())
        std::cout << account.provider << " " << account.label << (account.is_disabled ? " disabled" : " active") << "\n";
    return 0;
}

} // namespace axproxy
