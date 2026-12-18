#include "axproxy/config_composer.hpp"

#include <yaml-cpp/yaml.h>

#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Strings = std::vector<std::string>;

namespace {

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++failures;
    }
}

void write_file(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

Strings strings_of(const YAML::Node& node) {
    Strings out;
    if (!node.IsDefined() || !node.IsSequence()) return out;
    for (const auto& item : node) out.push_back(item.as<std::string>());
    return out;
}

Strings api_keys_of(const YAML::Node& entries) {
    Strings out;
    if (!entries.IsDefined() || !entries.IsSequence()) return out;
    for (const auto& entry : entries) out.push_back(entry["api-key"].as<std::string>());
    return out;
}

YAML::Node find_provider(const YAML::Node& providers, const std::string& name) {
    if (providers.IsDefined() && providers.IsSequence()) {
        for (const auto& provider : providers) {
            if (provider["name"].as<std::string>() == name) return provider;
        }
    }
    return YAML::Node(YAML::NodeType::Undefined);
}

axproxy::ComposeConfigResult compose(
    const fs::path& base,
    const std::optional<std::string>& user,
    const Strings& disabled_oauth,
    const Strings& local_keys,
    const Strings& zai_keys,
    const std::vector<axproxy::ConfigProviderAuthRecord>& auth_records,
    const fs::path& merged
) {
    const Strings reserved = {"claude", "codex", "gemini", "github-copilot", "antigravity", "qwen", "zai"};
    return axproxy::ConfigComposer::compose_runtime_config(
        base.string(), user, reserved, disabled_oauth, {"custom2"}, local_keys, zai_keys, auth_records,
        true, "zai", 8318, merged.string());
}

void test_overlay_and_managed_sections(const fs::path& tmp) {
    const fs::path base = tmp / "base.yaml";
    const fs::path user = tmp / "config.yaml";
    const fs::path merged = tmp / "merged.yaml";

    write_file(base,
        "proxy-port: 8317\n"
        "openai-compatibility:\n"
        "  - name: custom1\n"
        "    base-url: https://example.com\n"
        "    api-key-entries: [{api-key: inline1}]\n"
        "  - name: zai\n"
        "    base-url: https://api.z.ai/api/coding/paas/v4\n");
    write_file(user,
        "proxy-port: 9000\n"
        "openai-compatibility:\n"
        "  - name: custom1\n"
        "    help-text: from-user\n");

    const std::vector<axproxy::ConfigProviderAuthRecord> auth_records = {
        {"custom1", "auth1", false},
        {"custom1", "auth2", false},
        {"custom1", "auth2", false},
        {"custom1", "disabled", true},
    };

    auto result = compose(base, user.string(), {"codex"}, {"local-key-1"}, {"zai-key-1"}, auth_records, merged);
    expect(result.ok, "compose failed: " + result.error);
    expect(result.active_config_path == merged.string(), "merged config is not the active config");

    {
        const YAML::Node out = YAML::LoadFile(merged.string());
        expect(strings_of(out["oauth-excluded-models"]["codex"]) == Strings{"*"}, "disabled oauth provider not excluded");
        expect(out["proxy-port"].as<int>() == 9000, "user config overlay missing");
        expect(out["port"].as<int>() == 8318 && out["port"].Tag() == "?", "backend port not injected as a plain integer");
        expect(strings_of(out["api-keys"]) == Strings{"local-key-1"}, "local api key injection missing");

        const YAML::Node custom1 = find_provider(out["openai-compatibility"], "custom1");
        expect(custom1.IsDefined(), "custom provider missing");
        if (custom1.IsDefined()) {
            expect(custom1["help-text"].as<std::string>() == "from-user", "user provider fields not merged");
            expect(custom1["base-url"].as<std::string>() == "https://example.com", "base provider fields lost");
            expect(api_keys_of(custom1["api-key-entries"]) == Strings{"inline1", "auth1", "auth2"},
                   "custom provider api-key-entries wrong");
        }

        const YAML::Node zai = find_provider(out["openai-compatibility"], "zai");
        expect(zai.IsDefined(), "zai provider missing");
        if (zai.IsDefined()) {
            expect(api_keys_of(zai["api-key-entries"]) == Strings{"zai-key-1"}, "zai api-key-entries wrong");
        }
    }

    {
        std::ofstream append(user, std::ios::app);
        append << "oauth-excluded-models:\n";
        append << "  qwen: [a, b]\n";
    }

    result = compose(base, user.string(), {"codex"}, {"local-key-1"}, {"zai-key-1"}, auth_records, merged);
    expect(result.ok, "second compose failed: " + result.error);

    const YAML::Node out = YAML::LoadFile(merged.string());
    expect(strings_of(out["oauth-excluded-models"]["qwen"]) == Strings{"a", "b"}, "user oauth exclusions lost");
    expect(strings_of(out["oauth-excluded-models"]["codex"]) == Strings{"*"}, "disabled provider exclusion lost");
}

void test_nested_sections_pass_through(const fs::path& tmp) {
    const fs::path base = tmp / "nested-base.yaml";
    const fs::path user = tmp / "nested-user.yaml";
    const fs::path merged = tmp / "nested-merged.yaml";

    write_file(base, R"YAML(host: '127.0.0.1'
port: 8317
tls:
  enable: false
  cert: ''
  key: ''
remote-management:
  allow-remote: false
  secret-key: 'mgmt-key'
pprof:
  enable: true
  addr: '127.0.0.1:8316'
quota-exceeded:
  switch-project: true # trailing comment
routing:
  strategy: 'fill-first'
api-keys:
  - 'user-key'
claude-header-defaults:
  user-agent: "claude-cli/2.1.321 (external, cli)"
  timeout: "600"
claude-api-key:
  - api-key: "sk-1"
    models:
      - name: "claude-opus-5.5"
        alias: "opus"
ampcode:
  upstream-api-keys:
    - upstream-api-key: "amp-a"
      api-keys:
        - "client-a"
payload:
  default:
    - models:
        - name: "gemini-*"
      params:
        "generationConfig.thinkingConfig.thinkingBudget": 32768
        "label": "123"
oauth-excluded-models:
  github-copilot:
    - "raptor-mini"
openai-compatibility:
  - name: "openrouter"
    base-url: "https://openrouter.ai/api/v1"
    headers:
      X-Custom-Header: "custom-value"
    api-key-entries:
      - api-key: "or-1"
        proxy-url: "socks5://proxy.example.com:1080"
    models:
      - name: "moonshotai/kimi-k2:free"
        alias: "kimi-k2"
)YAML");
    write_file(user, "tls:\n  cert: '/etc/axproxy/cert.pem'\n");

    const auto result = compose(base, user.string(), {"codex"}, {"local-key"}, {}, {{"openrouter", "or-2", false}}, merged);
    expect(result.ok, "nested compose failed: " + result.error);

    const YAML::Node out = YAML::LoadFile(merged.string());

    for (const char* key : {"enable", "allow-remote", "secret-key", "strategy", "user-agent", "upstream-api-key", "name"}) {
        expect(!out[key].IsDefined(), std::string("nested key flattened to top level: ") + key);
    }

    expect(out["host"].as<std::string>() == "127.0.0.1", "host lost");
    expect(out["port"].as<int>() == 8318, "backend port not injected");
    expect(!out["tls"]["enable"].as<bool>(), "tls.enable lost");
    expect(out["tls"]["cert"].as<std::string>() == "/etc/axproxy/cert.pem", "user override of nested key lost");
    expect(out["tls"]["key"].IsScalar() && out["tls"]["key"].Scalar().empty() && out["tls"]["key"].Tag() == "!",
           "empty quoted string in nested section lost");
    expect(out["remote-management"]["secret-key"].as<std::string>() == "mgmt-key", "remote-management lost");
    expect(out["pprof"]["enable"].as<bool>() && out["pprof"]["addr"].as<std::string>() == "127.0.0.1:8316", "pprof lost");
    expect(out["quota-exceeded"]["switch-project"].as<bool>(), "quota-exceeded lost");
    expect(out["routing"]["strategy"].as<std::string>() == "fill-first", "routing lost");
    expect(out["claude-header-defaults"]["user-agent"].as<std::string>() == "claude-cli/2.1.321 (external, cli)",
           "claude-header-defaults lost");
    expect(out["claude-header-defaults"]["timeout"].Tag() == "!", "quoted numeric string lost its quotes");
    expect(out["claude-api-key"][0]["models"][0]["alias"].as<std::string>() == "opus", "claude-api-key models lost");
    expect(strings_of(out["ampcode"]["upstream-api-keys"][0]["api-keys"]) == Strings{"client-a"}, "ampcode api-keys lost");
    expect(strings_of(out["api-keys"]) == Strings{"user-key", "local-key"}, "top-level api-keys wrong");

    const YAML::Node params = out["payload"]["default"][0]["params"];
    const YAML::Node budget = params["generationConfig.thinkingConfig.thinkingBudget"];
    expect(budget.Tag() == "?" && budget.as<int>() == 32768, "payload integer changed type");
    expect(params["label"].Tag() == "!" && params["label"].as<std::string>() == "123", "payload string changed type");

    expect(strings_of(out["oauth-excluded-models"]["github-copilot"]) == Strings{"raptor-mini"}, "block-style oauth exclusions lost");
    expect(strings_of(out["oauth-excluded-models"]["codex"]) == Strings{"*"}, "disabled provider exclusion missing");

    const YAML::Node openrouter = find_provider(out["openai-compatibility"], "openrouter");
    expect(openrouter.IsDefined(), "openai-compatibility provider missing");
    if (openrouter.IsDefined()) {
        expect(openrouter["headers"]["X-Custom-Header"].as<std::string>() == "custom-value", "provider headers lost");
        expect(openrouter["models"][0]["alias"].as<std::string>() == "kimi-k2", "provider models lost");
        expect(api_keys_of(openrouter["api-key-entries"]) == Strings{"or-1", "or-2"}, "provider api-key-entries wrong");
        expect(openrouter["api-key-entries"][0]["proxy-url"].as<std::string>() == "socks5://proxy.example.com:1080",
               "per-key proxy-url lost");
    }
}

void test_invalid_yaml_is_rejected(const fs::path& tmp) {
    const fs::path base = tmp / "invalid-base.yaml";
    const fs::path merged = tmp / "invalid-merged.yaml";

    write_file(merged, "previous: content\n");
    write_file(base, "tls:\n  enable: [unclosed\n");

    const auto result = compose(base, std::nullopt, {}, {"local-key"}, {}, {}, merged);
    expect(!result.ok, "invalid YAML was accepted");
    expect(result.error.find("invalid-base.yaml") != std::string::npos, "parse error does not name the file: " + result.error);
    expect(read_file(merged) == "previous: content\n", "merged config overwritten after a parse failure");
}

} // namespace

int main() {
    const fs::path tmp = fs::temp_directory_path() / "axproxy_config_composer_test";
    fs::create_directories(tmp);

    const std::vector<std::pair<const char*, std::function<void(const fs::path&)>>> tests = {
        {"overlay_and_managed_sections", test_overlay_and_managed_sections},
        {"nested_sections_pass_through", test_nested_sections_pass_through},
        {"invalid_yaml_is_rejected", test_invalid_yaml_is_rejected},
    };
    for (const auto& [name, test] : tests) {
        try {
            test(tmp);
        } catch (const std::exception& e) {
            std::cerr << "FAIL: " << name << " threw: " << e.what() << "\n";
            ++failures;
        }
    }

    if (failures > 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "ok\n";
    return 0;
}
