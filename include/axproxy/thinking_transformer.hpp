#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace axproxy {

struct ThinkingTransformResult {
    bool thinking_enabled = false;
};

class ThinkingTransformer {
public:
    static bool is_claude_model(const nlohmann::json& j);
    static void strip_cache_control(nlohmann::json& j);
    static ThinkingTransformResult transform(nlohmann::json& j);
};

} // namespace axproxy
