#pragma once

#include <optional>
#include <string>
#include <vector>

namespace axproxy {

enum class AuthCommandType {
    Claude,
    Codex,
    Copilot,
    Gemini,
    Qwen,
    Antigravity,
};

struct AuthCommandRequest {
    AuthCommandType type;
    std::optional<std::string> qwen_email;
};

class AuthCommandRunner {
public:
    static std::optional<AuthCommandRequest> parse(const std::string& provider, const std::optional<std::string>& email);
    static std::vector<std::string> build_arguments(const std::string& config_path, const AuthCommandRequest& request);
    static std::optional<std::string> extract_copilot_device_code(const std::string& output);
    static int run(const std::string& executable, const std::string& config_path, const AuthCommandRequest& request, std::string& message);
};

} // namespace axproxy
