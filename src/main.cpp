#include "axproxy/cli_commands.hpp"

#include <curl/curl.h>
#include <iostream>
#include <string>
#include <vector>

namespace {
struct CurlGlobalGuard {
    CurlGlobalGuard() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobalGuard() { curl_global_cleanup(); }
};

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
              << "  axproxy auth [add|remove|disable|enable|next|login] ...\n";
}
} // namespace

int main(int argc, char** argv) {
    CurlGlobalGuard curl_guard;

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

    if (args.empty()) { print_usage(); return 0; }

    const auto& cmd = args[0];
    const std::string self_path = (argc > 0 && argv[0]) ? argv[0] : "";

    if (cmd == "start")     return axproxy::cmd_start(args.size() > 1 && args[1] == "--foreground", self_path);
    if (cmd == "stop")      return axproxy::cmd_stop();
    if (cmd == "status")    return axproxy::cmd_status();
    if (cmd == "logs")      return axproxy::cmd_logs();
    if (cmd == "config")    return axproxy::cmd_config(args);
    if (cmd == "auth")      return axproxy::cmd_auth(args, self_path);
    if (cmd == "health")    return axproxy::cmd_health(self_path);
    if (cmd == "providers") return axproxy::cmd_providers(self_path);
    if (cmd == "doctor")    return axproxy::cmd_doctor(self_path);

    print_usage();
    return 1;
}
