#pragma once

#include "axproxy/rewrite_options.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace axproxy {

struct ThinkingTransformResult {
    bool thinking_enabled = false;
    // The JSON was changed and has to be serialized again.
    bool modified = false;
};

class ThinkingTransformer {
public:
    static bool is_claude_model(const nlohmann::json& j);
    // Returns true when at least one cache_control field was removed.
    static bool strip_cache_control(nlohmann::json& j);
    static ThinkingTransformResult transform(nlohmann::json& j);
    static ThinkingTransformResult transform(nlohmann::json& j, const ThinkingOptions& options);
};

} // namespace axproxy
