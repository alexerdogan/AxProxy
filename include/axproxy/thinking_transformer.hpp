#pragma once

#include <string>

namespace axproxy {

struct ThinkingTransformResult {
    std::string body;
    bool thinking_enabled = false;
};

class ThinkingTransformer {
public:
    static bool is_claude_model_request(const std::string& body);
    static std::string strip_cache_control(const std::string& body);
    static ThinkingTransformResult transform(const std::string& body);
};

} // namespace axproxy
