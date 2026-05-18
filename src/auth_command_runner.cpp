#include "axproxy/auth_command_runner.hpp"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <iostream>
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
    int stdin_pipe[2] = {-1, -1};
    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};

    auto close_pipes = [&]() {
        for (int fd : {stdin_pipe[0], stdin_pipe[1], stdout_pipe[0], stdout_pipe[1], stderr_pipe[0], stderr_pipe[1]}) {
            if (fd >= 0) close(fd);
        }
    };

    if (pipe2(stdin_pipe, O_CLOEXEC) != 0 || pipe2(stdout_pipe, O_CLOEXEC) != 0 || pipe2(stderr_pipe, O_CLOEXEC) != 0) {
        close_pipes();
        message = "failed to create auth pipes";
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close_pipes();
        message = "failed to fork auth process";
        return 1;
    }

    if (pid == 0) {
        setsid();
        dup2(stdin_pipe[0], STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);

        close(stdin_pipe[0]); close(stdin_pipe[1]);
        close(stdout_pipe[0]); close(stdout_pipe[1]);
        close(stderr_pipe[0]); close(stderr_pipe[1]);

        auto args = build_arguments(config_path, request);
        std::vector<std::vector<char>> arg_bufs;
        arg_bufs.reserve(args.size() + 1);
        arg_bufs.emplace_back(executable.begin(), executable.end());
        arg_bufs.back().push_back('\0');
        for (auto& arg : args) {
            arg_bufs.emplace_back(arg.begin(), arg.end());
            arg_bufs.back().push_back('\0');
        }

        std::vector<char*> argv;
        argv.reserve(arg_bufs.size() + 1);
        for (auto& buf : arg_bufs) {
            argv.push_back(buf.data());
        }
        argv.push_back(nullptr);

        execvp(executable.c_str(), argv.data());
        _exit(127);
    }

    close(stdin_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[1]);

    auto write_all = [](int fd, const void* data, size_t len) -> bool {
        const char* ptr = static_cast<const char*>(data);
        size_t remaining = len;
        while (remaining > 0) {
            ssize_t n = ::write(fd, ptr, remaining);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            ptr += n;
            remaining -= static_cast<size_t>(n);
        }
        return true;
    };

    if (request.type == AuthCommandType::Gemini || request.type == AuthCommandType::Codex) {
        std::this_thread::sleep_for(std::chrono::seconds(request.type == AuthCommandType::Gemini ? kGeminiLoginDelaySec : kCodexLoginDelaySec));
        const char nl = '\n';
        (void)write_all(stdin_pipe[1], &nl, 1);
    }

    if (request.type == AuthCommandType::Qwen && request.qwen_email.has_value()) {
        std::this_thread::sleep_for(std::chrono::seconds(kQwenLoginDelaySec));
        auto line = *request.qwen_email + "\n";
        (void)write_all(stdin_pipe[1], line.data(), line.size());
    }

    close(stdin_pipe[1]);

    std::string capture;
    const bool debug_auth = std::getenv("AXPROXY_DEBUG_AUTH") != nullptr;
    auto read_pipe_nonblocking = [&](int fd) {
        char buf[4096];
        ssize_t n = 0;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            capture.append(buf, static_cast<size_t>(n));
        }
    };

    int flags_out = fcntl(stdout_pipe[0], F_GETFL, 0);
    int flags_err = fcntl(stderr_pipe[0], F_GETFL, 0);
    if (flags_out >= 0) fcntl(stdout_pipe[0], F_SETFL, flags_out | O_NONBLOCK);
    if (flags_err >= 0) fcntl(stderr_pipe[0], F_SETFL, flags_err | O_NONBLOCK);

    if (request.type == AuthCommandType::Copilot) {
        for (int i = 0; i < kCopilotMaxPolls; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kCopilotPollIntervalMs));
            read_pipe_nonblocking(stdout_pipe[0]);
            read_pipe_nonblocking(stderr_pipe[0]);
            if (extract_copilot_device_code(capture).has_value()) break;
            int tmp_status = 0;
            pid_t w = waitpid(pid, &tmp_status, WNOHANG);
            if (w != 0) break;
        }
    } else {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        read_pipe_nonblocking(stdout_pipe[0]);
        read_pipe_nonblocking(stderr_pipe[0]);
    }

    int status = 0;
    pid_t wait_result = waitpid(pid, &status, WNOHANG);

    read_pipe_nonblocking(stdout_pipe[0]);
    read_pipe_nonblocking(stderr_pipe[0]);

    if (debug_auth && request.type == AuthCommandType::Copilot && !capture.empty()) {
        std::cerr << "[axproxy-auth-debug] copilot raw output:\n" << capture << "\n";
    }

    close(stdout_pipe[0]);
    close(stderr_pipe[0]);

    if (wait_result == 0) {
        if (request.type == AuthCommandType::Copilot) {
            if (auto code = extract_copilot_device_code(capture); code.has_value()) {
                message = "Browser opened for GitHub authentication. Device code: " + *code;
            } else {
                message = "Browser opened for GitHub authentication, but device code was not captured. Run with AXPROXY_DEBUG_AUTH=1 for raw output.";
            }
            return 0;
        }
        message = "Browser authentication started. Complete login in your browser.";
        return 0;
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        message = "Authentication process completed.";
        return 0;
    }

    if (capture.find("Opening browser") != std::string::npos || capture.find("Attempting to open URL") != std::string::npos) {
        message = "Browser authentication started. Complete login in your browser.";
        return 0;
    }

    message = capture.empty() ? "Authentication process failed early." : capture;
    return 1;
}

} // namespace axproxy
