#include "axproxy/auth_command_runner.hpp"

#include <iostream>

int main() {
    using namespace axproxy;

    auto claude = AuthCommandRunner::parse("claude", std::nullopt);
    auto qwen = AuthCommandRunner::parse("qwen", std::string("u@example.com"));
    auto bad = AuthCommandRunner::parse("unknown", std::nullopt);

    if (!claude.has_value() || !qwen.has_value() || bad.has_value()) {
        std::cerr << "parse mapping failed\n";
        return 1;
    }

    auto claude_args = AuthCommandRunner::build_arguments("/tmp/cfg.yaml", *claude);
    if (claude_args.size() != 3 || claude_args[2] != "-claude-login") {
        std::cerr << "claude args failed\n";
        return 1;
    }

    auto qwen_args = AuthCommandRunner::build_arguments("/tmp/cfg.yaml", *qwen);
    if (qwen_args.size() != 3 || qwen_args[2] != "-qwen-login") {
        std::cerr << "qwen args failed\n";
        return 1;
    }

    auto code = AuthCommandRunner::extract_copilot_device_code("please enter the code: ABCD-EFGH\n");
    if (!code.has_value() || *code != "ABCD-EFGH") {
        std::cerr << "copilot code extraction failed\n";
        return 1;
    }

    auto code2 = AuthCommandRunner::extract_copilot_device_code("Device code: WXYZ-1234\n");
    if (!code2.has_value() || *code2 != "WXYZ-1234") {
        std::cerr << "copilot device-code extraction variant failed\n";
        return 1;
    }

    auto code3 = AuthCommandRunner::extract_copilot_device_code("AXPROXY_DEVICE_CODE: ZXCV-9999\n");
    if (!code3.has_value() || *code3 != "ZXCV-9999") {
        std::cerr << "copilot marker extraction failed\n";
        return 1;
    }

    auto no_code = AuthCommandRunner::extract_copilot_device_code("no device code here\n");
    if (no_code.has_value()) {
        std::cerr << "unexpected code extraction\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
