#include "axproxy/auth_command_runner.hpp"
#include "axproxy/auth_store.hpp"
#include "axproxy/config_composer.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/daemon.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/provider_catalog.hpp"

#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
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

        auto executable = cfg.get("backend.executable", "");
        if (executable.empty()) {
            const auto provisioned = axproxy::provisioned_backend_path();
            const auto bundled = axproxy::bundled_backend_path();
            if (std::filesystem::exists(provisioned)) {
                executable = provisioned.string();
            } else if (std::filesystem::exists(bundled)) {
                executable = bundled.string();
                std::cerr << "warning: using deprecated bundled fallback backend: " << bundled.string() << "\n";
            } else {
                const auto self_dir = std::filesystem::path(self_path).parent_path();
                const auto sibling = self_dir / "cli-proxy-api-plus";
                if (!self_dir.empty() && std::filesystem::exists(sibling)) {
                    executable = sibling.string();
                } else {
                    executable = "cli-proxy-api-plus";
                }
            }
        }

        const std::string configured_base_config = cfg.get("config.base", "");
        const std::string base_config = configured_base_config.empty() ? axproxy::base_config_path().string() : configured_base_config;

        const std::string configured_user_config = cfg.get("config.user", "");
        std::optional<std::string> user_config_path;
        if (!configured_user_config.empty()) {
            user_config_path = configured_user_config;
        } else {
            const auto default_user = (axproxy::config_dir() / "config.yaml").string();
            if (std::filesystem::exists(default_user)) {
                user_config_path = default_user;
            }
        }

        auto local_client_api_key = cfg.get("proxy.local_api_key", "");
        if (local_client_api_key.empty()) {
            local_client_api_key = generate_local_api_key();
            cfg.set("proxy.local_api_key", local_client_api_key);
            cfg.save();
        }
        const std::vector<std::string> local_client_api_keys = {local_client_api_key};

        std::vector<std::string> disabled_oauth_keys;
        {
            std::istringstream ss(cfg.get("provider.disabled_oauth", ""));
            std::string item;
            while (std::getline(ss, item, ',')) {
                while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front()))) item.erase(item.begin());
                while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back()))) item.pop_back();
                if (!item.empty()) disabled_oauth_keys.push_back(item);
            }
        }

        std::vector<std::string> disabled_custom_provider_ids;
        {
            std::istringstream ss(cfg.get("provider.disabled_custom", ""));
            std::string item;
            while (std::getline(ss, item, ',')) {
                while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front()))) item.erase(item.begin());
                while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back()))) item.pop_back();
                if (!item.empty()) disabled_custom_provider_ids.push_back(item);
            }
        }

        std::vector<std::string> zai_api_keys;
        for (const auto& account : store.list()) {
            if (account.is_disabled) continue;
            if (account.provider == axproxy::ProviderCatalog::managed_zai_provider_name) {
                zai_api_keys.push_back(account.token);
            }
        }

        std::vector<axproxy::ConfigProviderAuthRecord> custom_provider_auth_records;
        const auto& reserved = axproxy::ProviderCatalog::reserved_custom_provider_keys();
        for (const auto& account : store.list()) {
            if (account.provider.empty() || account.token.empty()) continue;
            if (reserved.count(account.provider)) continue;
            custom_provider_auth_records.push_back({account.provider, account.token, account.is_disabled});
        }

        int backend_port = 8318;
        try {
            const int parsed = std::stoi(cfg.get("backend.port", "8318"));
            if (parsed > 0 && parsed <= 65535) backend_port = parsed;
        } catch (...) {
        }

        const auto compose = axproxy::ConfigComposer::compose_runtime_config(
            base_config,
            user_config_path,
            std::vector<std::string>(reserved.begin(), reserved.end()),
            disabled_oauth_keys,
            disabled_custom_provider_ids,
            local_client_api_keys,
            zai_api_keys,
            custom_provider_auth_records,
            true,
            axproxy::ProviderCatalog::managed_zai_provider_name,
            backend_port,
            axproxy::merged_config_path().string()
        );

        if (!compose.ok) {
            std::cerr << "failed to compose runtime config: " << compose.error << "\n";
            return 1;
        }

        std::string message;
        int code = axproxy::AuthCommandRunner::run(executable, compose.active_config_path, *request, message);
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
              << "  axproxy config [set <k> <v> | get <k>]\n"
              << "  axproxy auth [add <provider> <label> <token> | remove <provider> <label> | disable <provider> <label> | enable <provider> <label> | next <provider> | login <provider> [email-for-qwen]]\n";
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

    print_usage();
    return 1;
}
