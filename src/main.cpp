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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

bool is_oauth_managed_provider(const std::string& provider) {
    const auto& oauth_map = axproxy::ProviderCatalog::oauth_provider_keys();
    if (oauth_map.count(provider) > 0) {
        return true;
    }
    for (const auto& [service_key, oauth_key] : oauth_map) {
        (void)service_key;
        if (oauth_key == provider) {
            return true;
        }
    }
    return false;
}

int cmd_start(bool foreground, const std::string& self_path) {
    axproxy::ensure_runtime_dirs();

    if (foreground) {
        axproxy::Daemon daemon;
        return daemon.run_foreground();
    }

    axproxy::ProcessManager pm;
    axproxy::LaunchSpec spec;

    const auto self_dir = std::filesystem::path(self_path).parent_path();
    const auto sibling = self_dir / "axproxy";
    if (!self_dir.empty() && std::filesystem::exists(sibling)) {
        spec.executable = sibling.string();
    } else {
        spec.executable = "axproxy";
    }

    spec.args = {"start", "--foreground"};

    pid_t pid = pm.launch(spec);
    if (pid <= 0) {
        std::cerr << "failed to start daemon\n";
        return 1;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    if (!pm.is_running(pid)) {
        std::cerr << "daemon exited right after start (likely port conflict or backend launch failure). Check axproxy logs.\n";
        return 1;
    }

    std::cout << "started daemon pid=" << pid << "\n";
    return 0;
}

int cmd_stop() {
    std::ifstream in(axproxy::pid_file_path());
    if (!in.is_open()) {
        std::cerr << "not running\n";
        return 1;
    }

    pid_t pid = 0;
    in >> pid;
    in.close();

    axproxy::ProcessManager pm;
    if (!pm.is_running(pid)) {
        std::cerr << "stale pid file (pid=" << pid << " not running), removing\n";
        std::error_code ec;
        std::filesystem::remove(axproxy::pid_file_path(), ec);
        return 1;
    }

    if (!pm.terminate(pid)) {
        std::cerr << "failed to stop pid=" << pid << "\n";
        return 1;
    }

    std::cout << "stopping pid=" << pid << "\n";
    return 0;
}

int cmd_status() {
    std::ifstream in(axproxy::pid_file_path());
    if (!in.is_open()) {
        std::cout << "stopped\n";
        return 0;
    }

    pid_t pid = 0;
    in >> pid;
    axproxy::ProcessManager pm;

    if (pm.is_running(pid)) {
        std::cout << "running pid=" << pid << "\n";
    } else {
        std::cout << "stale pid file pid=" << pid << "\n";
    }

    return 0;
}

int cmd_logs() {
    std::ifstream in(axproxy::log_file_path());
    if (!in.is_open()) {
        std::cerr << "log file not found\n";
        return 1;
    }

    std::cout << in.rdbuf();
    return 0;
}

int cmd_health(const std::string& self_path) {
    axproxy::RuntimeContext ctx;
    std::string error;
    if (!axproxy::build_runtime_context(ctx, self_path, error)) {
        std::cerr << "health: config error: " << error << "\n";
        return 1;
    }

    axproxy::BackendProbeConfig probe_cfg;
    probe_cfg.health_path = ctx.config.get("backend.health.path", "/healthz");
    try {
        probe_cfg.timeout_ms = std::stoi(ctx.config.get("backend.health.timeout_ms", "1500"));
    } catch (...) {
        probe_cfg.timeout_ms = 1500;
    }
    const auto require_version_raw = ctx.config.get("backend.health.require_version", "false");
    std::string lower = require_version_raw;
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    probe_cfg.require_version = (lower == "1" || lower == "true" || lower == "yes" || lower == "on");
    probe_cfg.version_header = ctx.config.get("backend.health.version_header", "x-cpa-version");

    auto result = axproxy::BackendProbe::probe_localhost(static_cast<uint16_t>(ctx.backend_port), probe_cfg);
    if (!result.ok) {
        std::cerr << "health: backend not ready on 127.0.0.1:" << ctx.backend_port;
        if (!result.error.empty()) {
            std::cerr << " (" << result.error << ")";
        }
        std::cerr << "\n";
        return 1;
    }

    std::cout << "health: ok backend=127.0.0.1:" << ctx.backend_port;
    if (!result.version.empty()) {
        std::cout << " version=" << result.version;
    }
    std::cout << "\n";
    return 0;
}

int cmd_providers(const std::string& self_path) {
    axproxy::RuntimeContext ctx;
    std::string error;
    if (!axproxy::build_runtime_context(ctx, self_path, error)) {
        std::cerr << "providers: config error: " << error << "\n";
        return 1;
    }

    std::unordered_set<std::string> oauth_present;
    const auto auth_dir = axproxy::home_dir() / ".cli-proxy-api";
    if (std::filesystem::exists(auth_dir) && std::filesystem::is_directory(auth_dir)) {
        for (const auto& entry : std::filesystem::directory_iterator(auth_dir)) {
            if (!entry.is_regular_file()) continue;
            const auto name = entry.path().filename().string();
            if (name.rfind("github-copilot", 0) == 0) oauth_present.insert("github-copilot");
            if (name.rfind("codex", 0) == 0) oauth_present.insert("codex");
            if (name.rfind("claude", 0) == 0) oauth_present.insert("claude");
            if (name.rfind("gemini", 0) == 0) oauth_present.insert("gemini");
            if (name.rfind("qwen", 0) == 0) oauth_present.insert("qwen");
            if (name.rfind("antigravity", 0) == 0) oauth_present.insert("antigravity");
        }
    }

    std::cout << "providers:\n";
    for (const auto& [service_key, oauth_key] : axproxy::ProviderCatalog::oauth_provider_keys()) {
        (void)oauth_key;
        std::cout << "  " << service_key << ": " << (oauth_present.count(service_key) ? "connected" : "not_connected") << "\n";
    }

    size_t custom_count = 0;
    size_t zai_count = 0;
    for (const auto& rec : ctx.custom_provider_auth_records) {
        if (!rec.is_disabled) custom_count++;
    }
    zai_count = ctx.zai_api_keys.size();

    std::cout << "  custom_openai_compat: " << custom_count << " active key(s)\n";
    std::cout << "  zai: " << zai_count << " key(s)\n";
    return 0;
}

int cmd_doctor(const std::string& self_path) {
    axproxy::RuntimeContext ctx;
    std::string error;
    if (!axproxy::build_runtime_context(ctx, self_path, error)) {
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

    if (cmd_health(self_path) != 0) {
        ok = false;
    }

    std::cout << (ok ? "doctor: ok\n" : "doctor: issues detected\n");
    return ok ? 0 : 1;
}

int cmd_config(const std::vector<std::string>& args) {
    axproxy::ConfigStore store;
    store.load();

    if (args.size() >= 3 && args[1] == "set") {
        store.set(args[2], args.size() >= 4 ? args[3] : "");
        if (!store.save()) {
            std::cerr << "failed to save config\n";
            return 1;
        }
        std::cout << "ok\n";
        return 0;
    }

    if (args.size() >= 3 && args[1] == "get") {
        std::cout << store.get(args[2], "") << "\n";
        return 0;
    }

    for (const auto& [k, v] : store.all()) {
        std::cout << k << "=" << v << "\n";
    }
    return 0;
}

int cmd_auth(const std::vector<std::string>& args, const std::string& self_path) {
    axproxy::AuthStore store;
    store.load();

    axproxy::ConfigStore cfg;
    cfg.load();

    if (args.size() >= 5 && args[1] == "add") {
        if (is_oauth_managed_provider(args[2])) {
            std::cerr << "provider is OAuth-managed; use 'axproxy auth login " << args[2] << "' instead of storing token in auth.db\n";
            return 1;
        }

        store.upsert(axproxy::AuthAccount{args[2], args[3], args[4], false});
        if (!store.save()) {
            std::cerr << "failed to save auth store\n";
            return 1;
        }
        std::cout << "ok\n";
        return 0;
    }

    if (args.size() >= 4 && args[1] == "remove") {
        if (!store.remove(args[2], args[3])) {
            std::cerr << "account not found\n";
            return 1;
        }
        if (!store.save()) {
            std::cerr << "failed to save auth store\n";
            return 1;
        }
        std::cout << "ok\n";
        return 0;
    }

    if (args.size() >= 4 && args[1] == "disable") {
        if (!store.set_disabled(args[2], args[3], true)) {
            std::cerr << "account not found\n";
            return 1;
        }
        if (!store.save()) {
            std::cerr << "failed to save auth store\n";
            return 1;
        }
        std::cout << "ok\n";
        return 0;
    }

    if (args.size() >= 4 && args[1] == "enable") {
        if (!store.set_disabled(args[2], args[3], false)) {
            std::cerr << "account not found\n";
            return 1;
        }
        if (!store.save()) {
            std::cerr << "failed to save auth store\n";
            return 1;
        }
        std::cout << "ok\n";
        return 0;
    }

    if (args.size() >= 3 && args[1] == "next") {
        auto account = store.next_active(args[2]);
        if (!account.has_value()) {
            std::cerr << "no active account\n";
            return 1;
        }
        std::cout << account->provider << " " << account->label << "\n";
        return 0;
    }

    if (args.size() >= 3 && args[1] == "login") {
        const auto& provider = args[2];
        std::optional<std::string> qwen_email;
        if (provider == "qwen" && args.size() >= 4) {
            qwen_email = args[3];
        }

        auto request = axproxy::AuthCommandRunner::parse(provider, qwen_email);
        if (!request.has_value()) {
            std::cerr << "unsupported provider login command\n";
            return 1;
        }

        axproxy::RuntimeContext ctx;
        std::string build_error;
        if (!axproxy::build_runtime_context(ctx, self_path, build_error)) {
            std::cerr << "failed to compose runtime config: " << build_error << "\n";
            return 1;
        }

        std::string message;
        int code = axproxy::AuthCommandRunner::run(ctx.backend_executable, ctx.active_config_path, *request, message);
        if (code == 0) {
            std::cout << message << "\n";
            return 0;
        }
        std::cerr << message << "\n";
        return 1;
    }

    for (const auto& account : store.list()) {
        std::cout << account.provider << " " << account.label << (account.is_disabled ? " disabled" : " active") << "\n";
    }
    return 0;
}

void print_usage() {
    std::cout << "usage:\n"
              << "  axproxy start [--foreground]\n"
              << "  axproxy stop\n"
              << "  axproxy status\n"
              << "  axproxy logs\n"
              << "  axproxy health\n"
              << "  axproxy providers\n"
              << "  axproxy doctor\n"
              << "  axproxy config [set <k> <v> | get <k>]\n"
              << "  axproxy auth [add <provider> <label> <token> | remove <provider> <label> | disable <provider> <label> | enable <provider> <label> | next <provider> | login <provider> [email-for-qwen]]\n"
              << "    note: OAuth providers (claude/codex/github-copilot/gemini/qwen/antigravity) should use 'auth login' and are not stored via 'auth add'.\n";
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    if (args.empty()) {
        print_usage();
        return 0;
    }

    const auto& command = args[0];

    if (command == "start") {
        bool foreground = args.size() > 1 && args[1] == "--foreground";
        const std::string self_path = (argc > 0 && argv[0]) ? argv[0] : "";
        return cmd_start(foreground, self_path);
    }
    if (command == "stop") {
        return cmd_stop();
    }
    if (command == "status") {
        return cmd_status();
    }
    if (command == "logs") {
        return cmd_logs();
    }
    if (command == "config") {
        return cmd_config(args);
    }
    if (command == "auth") {
        const std::string self_path = (argc > 0 && argv[0]) ? argv[0] : "";
        return cmd_auth(args, self_path);
    }
    if (command == "health") {
        const std::string self_path = (argc > 0 && argv[0]) ? argv[0] : "";
        return cmd_health(self_path);
    }
    if (command == "providers") {
        const std::string self_path = (argc > 0 && argv[0]) ? argv[0] : "";
        return cmd_providers(self_path);
    }
    if (command == "doctor") {
        const std::string self_path = (argc > 0 && argv[0]) ? argv[0] : "";
        return cmd_doctor(self_path);
    }

    print_usage();
    return 1;
}
