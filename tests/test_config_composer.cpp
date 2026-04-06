#include "axproxy/config_composer.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main() {
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "axproxy_config_composer_test";
    fs::create_directories(tmp);

    const fs::path base = tmp / "base.yaml";
    const fs::path user = tmp / "config.yaml";
    const fs::path merged = tmp / "merged.yaml";

    {
        std::ofstream out(base);
        out << "proxy-port: 8317\n";
        out << "openai-compatibility:\n";
        out << "  - name: custom1\n";
        out << "    base-url: https://example.com\n";
        out << "    api-key-entries: [{api-key: inline1}]\n";
        out << "  - name: zai\n";
        out << "    base-url: https://api.z.ai/api/coding/paas/v4\n";
    }

    {
        std::ofstream out(user);
        out << "proxy-port: 9000\n";
        out << "openai-compatibility:\n";
        out << "  - name: custom1\n";
        out << "    help-text: from-user\n";
    }

    std::vector<std::string> reserved = {"claude", "codex", "gemini", "github-copilot", "antigravity", "qwen", "zai"};
    std::vector<std::string> disabled_oauth = {"codex"};
    std::vector<std::string> disabled_custom = {"custom2"};
    std::vector<std::string> local_client_keys = {"local-key-1"};
    std::vector<std::string> zai_keys = {"zai-key-1"};
    std::vector<axproxy::ConfigProviderAuthRecord> auth_records = {
        {"custom1", "auth1", false},
        {"custom1", "auth2", false},
        {"custom1", "auth2", false},
        {"custom1", "disabled", true},
    };

    auto result = axproxy::ConfigComposer::compose_runtime_config(
        base.string(),
        user.string(),
        reserved,
        disabled_oauth,
        disabled_custom,
        local_client_keys,
        zai_keys,
        auth_records,
        true,
        "zai",
        8318,
        merged.string()
    );

    if (!result.ok) {
        std::cerr << "compose failed: " << result.error << "\n";
        return 1;
    }

    std::ifstream in(merged);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    if (content.find("oauth-excluded-models") == std::string::npos || content.find("codex: [*]") == std::string::npos) {
        std::cerr << "oauth excluded models missing\n";
        return 1;
    }

    {
        std::ofstream out(user, std::ios::app);
        out << "oauth-excluded-models:\n";
        out << "  qwen: [a, b]\n";
    }

    auto result2 = axproxy::ConfigComposer::compose_runtime_config(
        base.string(),
        user.string(),
        reserved,
        disabled_oauth,
        disabled_custom,
        local_client_keys,
        zai_keys,
        auth_records,
        true,
        "zai",
        8318,
        merged.string()
    );

    if (!result2.ok) {
        std::cerr << "second compose failed: " << result2.error << "\n";
        return 1;
    }

    if (content.find("proxy-port: 9000") == std::string::npos) {
        std::cerr << "user config overlay missing\n";
        return 1;
    }

    if (content.find("name: custom1") == std::string::npos || content.find("api-key-entries") == std::string::npos) {
        std::cerr << "custom provider merged output missing\n";
        return 1;
    }

    if (content.find("api-keys:\n  - local-key-1") == std::string::npos) {
        std::cerr << "local api key injection missing\n";
        return 1;
    }

    if (content.find("port: 8318") == std::string::npos) {
        std::cerr << "backend port injection missing\n";
        return 1;
    }

    if (content.find("name: zai") == std::string::npos) {
        std::cerr << "zai provider missing\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
