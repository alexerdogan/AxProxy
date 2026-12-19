#include "axproxy/cli_commands.hpp"
#include "axproxy/version.hpp"

#include <algorithm>
#include <csignal>
#include <curl/curl.h>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

void print_usage(std::ostream& out) {
    out << "usage:\n"
        << "  axproxy start [--foreground]\n"
        << "  axproxy stop\n"
        << "  axproxy status\n"
        << "  axproxy logs\n"
        << "  axproxy health\n"
        << "  axproxy providers\n"
        << "  axproxy doctor\n"
        << "  axproxy config [set <key> <value> | get <key> | unset <key>]\n"
        << "  axproxy auth [list]\n"
        << "  axproxy auth add <provider> <label>     (prompts for the API key, or reads it from stdin)\n"
        << "  axproxy auth remove|disable|enable <provider> <label>\n"
        << "  axproxy auth next <provider>\n"
        << "  axproxy auth login <provider> [email]\n"
        << "  axproxy --version\n";
}

// argv[0] may be relative or a bare name found through PATH; the daemon and
// the backend lookup need the real location of this binary.
std::string resolve_self_path(const char* argv0) {
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !exe.empty()) return exe.string();
    return argv0 != nullptr ? argv0 : "";
}

} // namespace

int main(int argc, char** argv) {
    // A peer that disconnects must surface as an EPIPE error, not kill the process.
    std::signal(SIGPIPE, SIG_IGN);
    // Must run before any thread starts. curl_global_cleanup is deliberately never
    // called: detached proxy workers may still be inside libcurl when main returns.
    curl_global_init(CURL_GLOBAL_DEFAULT);

    const std::vector<std::string> args = argc > 1 ? std::vector<std::string>(argv + 1, argv + argc) : std::vector<std::string>{};
    if (args.empty()) { print_usage(std::cout); return 0; }

    const auto& cmd = args[0];
    if (cmd == "--version" || cmd == "-V" || cmd == "version") {
        std::cout << "axproxy " << axproxy::kVersion << "\n";
        return 0;
    }
    if (cmd == "--help" || cmd == "-h" || cmd == "help") { print_usage(std::cout); return 0; }

    const std::string self_path = resolve_self_path(argc > 0 ? argv[0] : nullptr);
    try {
        if (cmd == "start") {
            const bool foreground = std::find(args.begin() + 1, args.end(), "--foreground") != args.end();
            return axproxy::cmd_start(foreground, self_path);
        }
        if (cmd == "stop")      return axproxy::cmd_stop();
        if (cmd == "status")    return axproxy::cmd_status();
        if (cmd == "logs")      return axproxy::cmd_logs();
        if (cmd == "config")    return axproxy::cmd_config(args);
        if (cmd == "auth")      return axproxy::cmd_auth(args, self_path);
        if (cmd == "health")    return axproxy::cmd_health(self_path);
        if (cmd == "providers") return axproxy::cmd_providers(self_path);
        if (cmd == "doctor")    return axproxy::cmd_doctor(self_path);
    } catch (const std::exception& e) {
        std::cerr << "axproxy: " << e.what() << "\n";
        return 1;
    }

    print_usage(std::cerr);
    return 1;
}
