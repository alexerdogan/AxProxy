#pragma once

#include "axproxy/rewrite_options.hpp"

#include <string>

namespace axproxy {

enum class ForwardTarget {
    Backend = 0,
    Amp = 1,
    Vercel = 2,
    Redirect = 3,
    Count = 4,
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
    std::string redirect_location;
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
