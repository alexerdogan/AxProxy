#include "axproxy/auth_command_runner.hpp"
#include "axproxy/auth_store.hpp"
#include "axproxy/backend_probe.hpp"
#include "axproxy/config_composer.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/daemon.hpp"
#include "axproxy/http_proxy_server.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/provider_catalog.hpp"

#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

std::string generate_local_api_key() {
    static constexpr char alphabet[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<size_t> dist(0, sizeof(alphabet) - 2);

    std::string key = "axp_";
    key.reserve(36);
    for (int i = 0; i < 32; ++i) {
        key.push_back(alphabet[dist(gen)]);
    }
    return key;
}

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

std::vector<std::string> split_csv(const std::string& raw) {
    std::vector<std::string> out;
    std::istringstream ss(raw);
    std::string item;
    while (std::getline(ss, item, ',')) {
        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front()))) item.erase(item.begin());
        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back()))) item.pop_back();
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

struct RuntimeContext {
    axproxy::ConfigStore config;
    axproxy::AuthStore auth;

    int proxy_port = 8317;
    int backend_port = 8318;

    std::string backend_executable;
    std::vector<std::string> backend_args;

    std::string active_config_path;
    std::vector<std::string> local_client_api_keys;
    std::vector<std::string> zai_api_keys;
    std::vector<axproxy::ConfigProviderAuthRecord> custom_provider_auth_records;
};

bool build_runtime_context(RuntimeContext& ctx, const std::string& self_path, std::string& error) {
    ctx.config.load();
    ctx.auth.load();

    ctx.proxy_port = 8317;
    ctx.backend_port = 8318;
    try {
        const int pp = std::stoi(ctx.config.get("proxy.port", "8317"));
        if (pp > 0 && pp <= 65535) ctx.proxy_port = pp;
    } catch (...) {
    }
    try {
        const int bp = std::stoi(ctx.config.get("backend.port", "8318"));
        if (bp > 0 && bp <= 65535) ctx.backend_port = bp;
    } catch (...) {
    }

    ctx.backend_executable = ctx.config.get("backend.executable", "");
    if (ctx.backend_executable.empty()) {
        const auto provisioned = axproxy::provisioned_backend_path();
        const auto bundled = axproxy::bundled_backend_path();
        if (std::filesystem::exists(provisioned)) {
            ctx.backend_executable = provisioned.string();
        } else if (std::filesystem::exists(bundled)) {
            ctx.backend_executable = bundled.string();
        } else {
            const auto self_dir = std::filesystem::path(self_path).parent_path();
            const auto sibling = self_dir / "cli-proxy-api-plus";
            if (!self_dir.empty() && std::filesystem::exists(sibling)) {
                ctx.backend_executable = sibling.string();
            } else {
                ctx.backend_executable = "cli-proxy-api-plus";
            }
        }
    }

    const std::string configured_base_config = ctx.config.get("config.base", "");
    const std::string base_config = configured_base_config.empty() ? axproxy::base_config_path().string() : configured_base_config;

    const std::string configured_user_config = ctx.config.get("config.user", "");
    std::optional<std::string> user_config_path;
    if (!configured_user_config.empty()) {
        user_config_path = configured_user_config;
    } else {
        const auto default_user = (axproxy::config_dir() / "config.yaml").string();
        if (std::filesystem::exists(default_user)) {
            user_config_path = default_user;
        }
    }

    auto local_client_api_key = ctx.config.get("proxy.local_api_key", "");
    if (local_client_api_key.empty()) {
        local_client_api_key = generate_local_api_key();
        ctx.config.set("proxy.local_api_key", local_client_api_key);
        ctx.config.save();
    }
    ctx.local_client_api_keys = {local_client_api_key};

    const auto disabled_oauth_keys = split_csv(ctx.config.get("provider.disabled_oauth", ""));
    const auto disabled_custom_provider_ids = split_csv(ctx.config.get("provider.disabled_custom", ""));

    const auto& reserved = axproxy::ProviderCatalog::reserved_custom_provider_keys();
    for (const auto& account : ctx.auth.list()) {
        if (account.provider.empty() || account.token.empty()) continue;
        if (account.provider == axproxy::ProviderCatalog::managed_zai_provider_name && !account.is_disabled) {
            ctx.zai_api_keys.push_back(account.token);
            continue;
        }
        if (reserved.count(account.provider)) continue;
        ctx.custom_provider_auth_records.push_back({account.provider, account.token, account.is_disabled});
    }

    const auto compose = axproxy::ConfigComposer::compose_runtime_config(
        base_config,
        user_config_path,
        std::vector<std::string>(reserved.begin(), reserved.end()),
        disabled_oauth_keys,
        disabled_custom_provider_ids,
        ctx.local_client_api_keys,
        ctx.zai_api_keys,
        ctx.custom_provider_auth_records,
        true,
        axproxy::ProviderCatalog::managed_zai_provider_name,
        ctx.backend_port,
        axproxy::merged_config_path().string()
    );

    if (!compose.ok) {
        error = compose.error;
        return false;
    }

    ctx.active_config_path = compose.active_config_path;

    ctx.backend_args.clear();
    {
        std::istringstream ss(ctx.config.get("backend.args", ""));
        std::string token;
        while (ss >> token) {
            ctx.backend_args.push_back(token);
        }
    }

    bool has_explicit_config = false;
    for (const auto& arg : ctx.backend_args) {
        if (arg == "--config" || arg == "-config" || arg.rfind("--config=", 0) == 0 || arg.rfind("-config=", 0) == 0) {
            has_explicit_config = true;
            break;
        }
    }
    if (!has_explicit_config) {
        ctx.backend_args.push_back("--config");
        ctx.backend_args.push_back(ctx.active_config_path);
    }

    return true;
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

    axproxy::ProcessManager pm;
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
    RuntimeContext ctx;
    std::string error;
    if (!build_runtime_context(ctx, self_path, error)) {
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
    RuntimeContext ctx;
    std::string error;
    if (!build_runtime_context(ctx, self_path, error)) {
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

        RuntimeContext ctx;
        std::string build_error;
        if (!build_runtime_context(ctx, self_path, build_error)) {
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
