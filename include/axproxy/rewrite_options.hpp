#pragma once

#include <string>
#include <utility>
#include <vector>

namespace axproxy {

using ModelAliases = std::vector<std::pair<std::string, std::string>>;

const ModelAliases& default_model_aliases();

struct ThinkingOptions {
    // Upper bound for max_tokens when a "-thinking-<budget>" model suffix sets a thinking budget.
    int max_tokens = 32000;
    // Model id substrings that take {"type":"adaptive"} thinking instead of a fixed budget.
    std::vector<std::string> adaptive_models{"opus-4-6", "opus-4.6", "opus-4-7", "opus-4.7"};
};

struct RewriteOptions {
    // Prompt-caching markers are forwarded unless an upstream rejects them.
    bool strip_cache_control = false;
    ThinkingOptions thinking;
    ModelAliases model_aliases = default_model_aliases();
};

} // namespace axproxy
