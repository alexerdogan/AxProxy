#include "axproxy/auth_command_runner.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <regex>
#include <thread>

namespace axproxy {

namespace {
constexpr int kGeminiLoginDelaySec = 3;
constexpr int kCodexLoginDelaySec = 12;
constexpr int kQwenLoginDelaySec = 10;
constexpr int kCopilotPollIntervalMs = 300;
constexpr int kCopilotMaxPolls = 20;

bool write_all(int fd, const std::string& data) {
    const char* ptr = data.data();
    size_t remaining = data.size();
    while (remaining > 0) {
        const ssize_t n = ::write(fd, ptr, remaining);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        ptr += n;
        remaining -= static_cast<size_t>(n);
    }
    return true;
}

std::string read_from(const std::filesystem::path& path, std::uintmax_t offset) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return {};
    in.seekg(static_cast<std::streamoff>(offset));
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
} // namespace

std::optional<AuthCommandRequest> AuthCommandRunner::parse(const std::string& provider, const std::optional<std::string>& email) {
    if (provider == "claude") return AuthCommandRequest{AuthCommandType::Claude, std::nullopt};
    if (provider == "codex") return AuthCommandRequest{AuthCommandType::Codex, std::nullopt};
    if (provider == "github-copilot" || provider == "copilot") return AuthCommandRequest{AuthCommandType::Copilot, std::nullopt};
    if (provider == "gemini" || provider == "gemini-cli") return AuthCommandRequest{AuthCommandType::Gemini, std::nullopt};
    if (provider == "qwen") return AuthCommandRequest{AuthCommandType::Qwen, email};
    if (provider == "antigravity") return AuthCommandRequest{AuthCommandType::Antigravity, std::nullopt};
    return std::nullopt;
}

std::vector<std::string> AuthCommandRunner::build_arguments(const std::string& config_path, const AuthCommandRequest& request) {
    std::vector<std::string> args = {"--config", config_path};
    switch (request.type) {
        case AuthCommandType::Claude:
            args.push_back("-claude-login");
            break;
        case AuthCommandType::Codex:
            args.push_back("-codex-login");
            break;
        case AuthCommandType::Copilot:
            args.push_back("-github-copilot-login");
            break;
        case AuthCommandType::Gemini:
            args.push_back("-login");
            break;
        case AuthCommandType::Qwen:
            args.push_back("-qwen-login");
            break;
        case AuthCommandType::Antigravity:
            args.push_back("-antigravity-login");
            break;
    }
    return args;
}

std::optional<std::string> AuthCommandRunner::extract_copilot_device_code(const std::string& output) {
    {
        static const std::regex marker("AXPROXY_DEVICE_CODE:\\s*([A-Z0-9-]{4,})", std::regex::icase);
        std::smatch m;
        if (std::regex_search(output, m, marker) && m.size() > 1) return m[1].str();
    }

    static const std::regex pattern("(?:(?:enter\\s+the\\s+code)|(?:device\\s+code)):\\s*([A-Z0-9-]{4,})", std::regex::icase);
    std::smatch match;
    if (std::regex_search(output, match, pattern) && match.size() > 1) {
        return match[1].str();
    }
    return std::nullopt;
}

int AuthCommandRunner::run(const std::string& executable, const std::string& config_path, const AuthCommandRequest& request, std::string& message) {
    ensure_runtime_dirs();
    // The helper keeps running after this command returns (it waits for the
    // browser login), so its output goes to a file: a pipe would break once
    // this process exits and the next write would kill the helper with SIGPIPE.
    const auto log_path = auth_login_log_path();
    std::error_code ec;
    const std::uintmax_t start_offset = std::filesystem::exists(log_path, ec) ? std::filesystem::file_size(log_path, ec) : 0;

    int stdin_pipe[2] = {-1, -1};
    if (::pipe2(stdin_pipe, O_CLOEXEC) != 0) {
        message = std::string("failed to create a pipe for the login helper: ") + std::strerror(errno);
        return 1;
    }

    LaunchSpec spec;
    spec.executable = executable;
    spec.args = build_arguments(config_path, request);
    spec.output_path = log_path.string();
    spec.stdin_fd = stdin_pipe[0];
    spec.new_session = true;
    const pid_t pid = ProcessManager{}.launch(spec);
    const int launch_errno = errno;
    ::close(stdin_pipe[0]);
    if (pid < 0) {
        ::close(stdin_pipe[1]);
        message = "cannot run " + executable + ": " + std::strerror(launch_errno);
        return 1;
    }

    if (request.type == AuthCommandType::Gemini || request.type == AuthCommandType::Codex) {
        std::this_thread::sleep_for(std::chrono::seconds(request.type == AuthCommandType::Gemini ? kGeminiLoginDelaySec : kCodexLoginDelaySec));
        (void)write_all(stdin_pipe[1], "\n");
    }

    if (request.type == AuthCommandType::Qwen && request.qwen_email.has_value()) {
        std::this_thread::sleep_for(std::chrono::seconds(kQwenLoginDelaySec));
        (void)write_all(stdin_pipe[1], *request.qwen_email + "\n");
    }

    ::close(stdin_pipe[1]);

    std::optional<int> exit_status;
    if (request.type == AuthCommandType::Copilot) {
        for (int i = 0; i < kCopilotMaxPolls; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kCopilotPollIntervalMs));
            if (extract_copilot_device_code(read_from(log_path, start_offset)).has_value()) break;
            exit_status = ProcessManager::try_reap(pid);
            if (exit_status) break;
        }
    } else {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    if (!exit_status) exit_status = ProcessManager::try_reap(pid);
    const std::string capture = read_from(log_path, start_offset);

    if (std::getenv("AXPROXY_DEBUG_AUTH") != nullptr && !capture.empty()) {
        std::cerr << "[axproxy-auth-debug] login helper output:\n" << capture << "\n";
    }

    if (!exit_status) {
        const std::string where = " The login helper keeps running in the background; its output is in " + log_path.string() + ".";
        if (request.type == AuthCommandType::Copilot) {
            if (auto code = extract_copilot_device_code(capture); code.has_value()) {
                message = "Browser opened for GitHub authentication. Device code: " + *code + "." + where;
            } else {
                message = "Browser opened for GitHub authentication, but the device code was not captured." + where;
            }
            return 0;
        }
        message = "Browser authentication started. Complete login in your browser." + where;
        return 0;
    }

    if (WIFEXITED(*exit_status) && WEXITSTATUS(*exit_status) == 0) {
        message = "Authentication process completed.";
        return 0;
    }

    if (capture.find("Opening browser") != std::string::npos || capture.find("Attempting to open URL") != std::string::npos) {
        message = "Browser authentication started. Complete login in your browser.";
        return 0;
    }

    message = capture.empty() ? "Authentication process failed early (" + ProcessManager::describe_exit(*exit_status) + ")." : capture;
    return 1;
}

} // namespace axproxy
