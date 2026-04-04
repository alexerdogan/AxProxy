#include "axproxy/auth_command_runner.hpp"
#include "axproxy/auth_store.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/daemon.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int cmd_start(bool foreground) {
    axproxy::ensure_runtime_dirs();

    if (foreground) {
        axproxy::Daemon daemon;
        return daemon.run_foreground();
    }

    axproxy::ProcessManager pm;
    axproxy::LaunchSpec spec;
    spec.executable = "axproxy";
    spec.args = {"start", "--foreground"};

    pid_t pid = pm.launch(spec);
    if (pid <= 0) {
        std::cerr << "failed to start daemon\n";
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

int cmd_auth(const std::vector<std::string>& args) {
    axproxy::AuthStore store;
    store.load();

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

        axproxy::ConfigStore cfg;
        cfg.load();
        const auto executable = cfg.get("backend.executable", "");
        if (executable.empty()) {
            std::cerr << "backend.executable is required for auth login\n";
            return 1;
        }

        const auto config_path = cfg.get("config.base", axproxy::base_config_path().string());
        std::string message;
        int code = axproxy::AuthCommandRunner::run(executable, config_path, *request, message);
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
        return cmd_start(foreground);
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
        return cmd_auth(args);
    }

    print_usage();
    return 1;
}
