#pragma once

#include "axproxy/rewrite_options.hpp"

#include <string>

namespace axproxy {

enum class ForwardTarget {
    Backend = 0,
    Vercel = 1,
    Count = 2,
};

struct VercelGatewayConfig {
    bool enabled = false;
    std::string api_key;

    bool is_active() const { return enabled && !api_key.empty(); }
};

struct RewriteResult {
    ForwardTarget target = ForwardTarget::Backend;
    std::string path;
    std::string body;
    bool thinking_enabled = false;
    bool matched_alias = false;
};

class ThinkingProxyLogic {
public:
    static RewriteResult rewrite_request(
        const std::string& method,
        const std::string& path,
        const std::string& body,
        const VercelGatewayConfig& vercel_config,
        const RewriteOptions& options = RewriteOptions{}
    );
};

} // namespace axproxy
