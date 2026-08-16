#include "axproxy/config_composer.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "axproxy_config_composer_validation";
    fs::create_directories(tmp);

    const fs::path base = tmp / "base.yaml";
    const fs::path merged = tmp / "merged.yaml";

    {
        std::ofstream out(base);
        out << "openai-compatibility:\n";
        out << "  - name: codex\n";
        out << "    base-url: https://example.com\n";
    }

    std::vector<std::string> reserved = {"claude", "codex", "gemini", "github-copilot", "antigravity", "qwen", "zai"};

    auto result = axproxy::ConfigComposer::compose_runtime_config(
        base.string(),
        std::nullopt,
        reserved,
        {},
        {},
        {},
        {},
        {},
        true,
        "zai",
        8318,
        merged.string()
    );

    if (result.ok) {
        std::cerr << "expected validation failure for reserved provider\n";
        return 1;
    }

    // Managed zai provider declared with an explicitly empty base-url must fail,
    // consistent with the non-empty base-url requirement for other providers.
    {
        std::ofstream out(base);
        out << "openai-compatibility:\n";
        out << "  - name: zai\n";
        out << "    base-url: \"\"\n";
    }
    auto zai_result = axproxy::ConfigComposer::compose_runtime_config(
        base.string(), std::nullopt, reserved, {}, {}, {}, {}, {}, true, "zai", 8318, merged.string());
    if (zai_result.ok) {
        std::cerr << "expected validation failure for zai empty base-url\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
