#include "axproxy/thinking_transformer.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <string>
#include <string_view>

namespace axproxy {
namespace {
constexpr int kMinimumHeadroom = 1024;
constexpr double kHeadroomRatio = 0.1;

bool contains(const std::string& value, const std::string& token) {
    return value.find(token) != std::string::npos;
}

bool strip_cache_control_recursive(nlohmann::json& node) {
    bool removed = false;
    if (node.is_object()) {
        removed = node.erase("cache_control") > 0;
        for (auto& [_, child] : node.items()) {
            removed = strip_cache_control_recursive(child) || removed;
        }
        return removed;
    }

    if (node.is_array()) {
        for (auto& child : node) {
            removed = strip_cache_control_recursive(child) || removed;
        }
    }
    return removed;
}
} // namespace

bool ThinkingTransformer::is_claude_model(const nlohmann::json& j) {
    if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
        return false;
    }
    const auto model = j["model"].get<std::string>();
    return starts_with(model, "claude-") || starts_with(model, "gemini-claude-");
}

bool ThinkingTransformer::strip_cache_control(nlohmann::json& j) {
    return strip_cache_control_recursive(j);
}

ThinkingTransformResult ThinkingTransformer::transform(nlohmann::json& j) {
    return transform(j, ThinkingOptions{});
}

ThinkingTransformResult ThinkingTransformer::transform(nlohmann::json& j, const ThinkingOptions& options) {
    ThinkingTransformResult result{};

    if (!j.is_object() || !j.contains("model") || !j["model"].is_string()) {
        return result;
    }

    const std::string model = j["model"].get<std::string>();
    if (!(starts_with(model, "claude-") || starts_with(model, "gemini-claude-"))) {
        return result;
    }

    constexpr std::string_view kThinkingSuffix = "-thinking";
    constexpr std::string_view kThinkingPrefix = "-thinking-";
    const auto pos = model.rfind(kThinkingPrefix);

    if (pos == std::string::npos) {
        if (ends_with(model, kThinkingSuffix)) {
            j["model"] = model.substr(0, model.size() - kThinkingSuffix.size());
            result.thinking_enabled = true;
            result.modified = true;
        }
        return result;
    }

    const auto number_start = pos + kThinkingPrefix.size();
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
    result.thinking_enabled = true;
    result.modified = true;

    int budget = 0;
    try {
        budget = std::stoi(budget_str);
    } catch (...) {
        return result;
    }

    if (budget <= 0) {
        return result;
    }

    const int token_cap = std::max(options.max_tokens, 2);
    const int effective_budget = std::min(budget, token_cap - 1);
    const bool adaptive_model = std::any_of(options.adaptive_models.begin(), options.adaptive_models.end(),
        [&](const std::string& token) { return !token.empty() && contains(clean_model, token); });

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
    int required_max_tokens = std::min(desired_max_tokens, token_cap);
    if (required_max_tokens <= effective_budget) {
        required_max_tokens = std::min(effective_budget + 1, token_cap);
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

    return result;
}

} // namespace axproxy
