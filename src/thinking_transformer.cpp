#include "axproxy/thinking_transformer.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <string>

namespace axproxy {
namespace {
constexpr int kHardTokenCap = 32000;
constexpr int kMinimumHeadroom = 1024;
constexpr double kHeadroomRatio = 0.1;

bool starts_with(const std::string& value, const std::string& prefix) {
    return value.rfind(prefix, 0) == 0;
}

bool contains(const std::string& value, const std::string& token) {
    return value.find(token) != std::string::npos;
}

void strip_cache_control_recursive(nlohmann::json& node, bool& modified) {
    if (node.is_object()) {
        auto it = node.find("cache_control");
        if (it != node.end()) {
            node.erase(it);
            modified = true;
        }
        for (auto& [_, child] : node.items()) {
            strip_cache_control_recursive(child, modified);
        }
        return;
    }

    if (node.is_array()) {
        for (auto& child : node) {
            strip_cache_control_recursive(child, modified);
        }
    }
}
} // namespace

bool ThinkingTransformer::is_claude_model_request(const std::string& body) {
    try {
        auto j = nlohmann::json::parse(body);
        if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
            return false;
        }
        const auto model = j["model"].get<std::string>();
        return starts_with(model, "claude-") || starts_with(model, "gemini-claude-");
    } catch (...) {
        return false;
    }
}

std::string ThinkingTransformer::strip_cache_control(const std::string& body) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(body);
    } catch (...) {
        return body;
    }

    bool modified = false;
    strip_cache_control_recursive(j, modified);
    if (!modified) {
        return body;
    }

    return j.dump();
}

ThinkingTransformResult ThinkingTransformer::transform(const std::string& body) {
    ThinkingTransformResult result{body, false};

    nlohmann::json j;
    try {
        j = nlohmann::json::parse(body);
    } catch (...) {
        return result;
    }

    if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
        return result;
    }

    const std::string model = j["model"].get<std::string>();
    if (!(starts_with(model, "claude-") || starts_with(model, "gemini-claude-"))) {
        return result;
    }

    constexpr const char* kThinkingPrefix = "-thinking-";
    const auto pos = model.rfind(kThinkingPrefix);

    if (pos == std::string::npos) {
        if (model.size() >= 9 && model.rfind("-thinking") == model.size() - 9) {
            result.thinking_enabled = true;
        }
        if (contains(model, "-thinking(")) {
            result.thinking_enabled = true;
        }
        return result;
    }

    const auto number_start = pos + std::string(kThinkingPrefix).size();
    if (number_start >= model.size()) {
        return result;
    }

    const std::string budget_str = model.substr(number_start);
    std::string clean_model;

    if (starts_with(model, "gemini-claude-")) {
        clean_model = model.substr(0, number_start - 1);
    } else {
        clean_model = model.substr(0, pos);
    }
    j["model"] = clean_model;

    int budget = 0;
    try {
        budget = std::stoi(budget_str);
    } catch (...) {
        result.body = j.dump();
        result.thinking_enabled = true;
        return result;
    }

    if (budget <= 0) {
        result.body = j.dump();
        result.thinking_enabled = true;
        return result;
    }

    const int effective_budget = std::min(budget, kHardTokenCap - 1);
    const bool adaptive_model = contains(clean_model, "opus-4-6") || contains(clean_model, "opus-4-7");

    if (adaptive_model) {
        j["thinking"] = {
            {"type", "adaptive"}
        };
    } else {
        j["thinking"] = {
            {"type", "enabled"},
            {"budget_tokens", effective_budget}
        };
    }

    int token_headroom = std::max(kMinimumHeadroom, static_cast<int>(effective_budget * kHeadroomRatio));
    int desired_max_tokens = effective_budget + token_headroom;
    int required_max_tokens = std::min(desired_max_tokens, kHardTokenCap);
    if (required_max_tokens <= effective_budget) {
        required_max_tokens = std::min(effective_budget + 1, kHardTokenCap);
    }

    bool adjusted = false;

    if (j.contains("max_tokens") && j["max_tokens"].is_number_integer()) {
        if (j["max_tokens"].get<int>() <= effective_budget) {
            j["max_tokens"] = required_max_tokens;
        }
        adjusted = true;
    }

    if (j.contains("max_output_tokens") && j["max_output_tokens"].is_number_integer()) {
        if (j["max_output_tokens"].get<int>() <= effective_budget) {
            j["max_output_tokens"] = required_max_tokens;
        }
        adjusted = true;
    }

    if (!adjusted) {
        if (j.contains("max_output_tokens")) {
            j["max_output_tokens"] = required_max_tokens;
        } else {
            j["max_tokens"] = required_max_tokens;
        }
    }

    result.body = j.dump();
    result.thinking_enabled = true;
    return result;
}

} // namespace axproxy
