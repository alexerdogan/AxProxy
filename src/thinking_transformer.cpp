#include "axproxy/thinking_transformer.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <string>

namespace axproxy {
namespace {
constexpr int kHardTokenCap = 32000;
constexpr int kMinimumHeadroom = 1024;
constexpr double kHeadroomRatio = 0.1;

bool contains(const std::string& value, const std::string& token) {
    return value.find(token) != std::string::npos;
}

void strip_cache_control_recursive(nlohmann::json& node) {
    if (node.is_object()) {
        node.erase("cache_control");
        for (auto& [_, child] : node.items()) {
            strip_cache_control_recursive(child);
        }
        return;
    }

    if (node.is_array()) {
        for (auto& child : node) {
            strip_cache_control_recursive(child);
        }
    }
}
} // namespace

bool ThinkingTransformer::is_claude_model(const nlohmann::json& j) {
    if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
        return false;
    }
    const auto model = j["model"].get<std::string>();
    return starts_with(model, "claude-") || starts_with(model, "gemini-claude-");
}

void ThinkingTransformer::strip_cache_control(nlohmann::json& j) {
    strip_cache_control_recursive(j);
}

ThinkingTransformResult ThinkingTransformer::transform(nlohmann::json& j) {
    ThinkingTransformResult result{};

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
            std::string clean = model.substr(0, model.size() - 9);
            j["model"] = clean;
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
        result.thinking_enabled = true;
        return result;
    }

    if (budget <= 0) {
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

    result.thinking_enabled = true;
    return result;
}

} // namespace axproxy
