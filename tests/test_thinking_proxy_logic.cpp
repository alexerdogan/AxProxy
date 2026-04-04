#include "axproxy/thinking_proxy_logic.hpp"

#include <iostream>

int main() {
    using namespace axproxy;

    VercelGatewayConfig off{false, ""};

    {
        auto r = ThinkingProxyLogic::rewrite_request("GET", "/auth/cli-login?foo=1", "", off);
        if (r.target != ForwardTarget::Redirect || r.redirect_location != "https://ampcode.com/auth/cli-login?foo=1") {
            std::cerr << "redirect rewrite failed\n";
            return 1;
        }
    }

    {
        auto r = ThinkingProxyLogic::rewrite_request("GET", "/provider/test", "", off);
        if (r.path != "/api/provider/test") {
            std::cerr << "provider path rewrite failed\n";
            return 1;
        }
    }

    {
        auto r = ThinkingProxyLogic::rewrite_request("GET", "/dashboard", "", off);
        if (r.target != ForwardTarget::Amp) {
            std::cerr << "amp routing failed\n";
            return 1;
        }
    }

    {
        const std::string body = R"({"model":"claude-opus-4-5-20251101-thinking-10000","max_tokens":50,"messages":[{"content":[{"type":"text","text":"x","cache_control":{"type":"ephemeral"}}]}]})";
        auto r = ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", body, off);
        if (r.target != ForwardTarget::Backend || !r.thinking_enabled) {
            std::cerr << "thinking transform target failed\n";
            return 1;
        }
        if (r.body.find("\"thinking\"") == std::string::npos || r.body.find("cache_control") != std::string::npos) {
            std::cerr << "thinking body rewrite failed\n";
            return 1;
        }
    }

    {
        VercelGatewayConfig on{true, "k"};
        const std::string body = R"({"model":"claude-sonnet-4-6","messages":[]})";
        auto r = ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", body, on);
        if (r.target != ForwardTarget::Vercel || r.path != "/v1/messages") {
            std::cerr << "vercel routing failed\n";
            return 1;
        }
    }

    {
        VercelGatewayConfig on{true, "k"};
        const std::string body = R"({"model":"ghcp-son-46","messages":[]})";
        auto r = ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", body, on);
        if (!r.matched_alias || r.target != ForwardTarget::Backend) {
            std::cerr << "alias routing behavior failed\n";
            return 1;
        }
    }

    std::cout << "ok\n";
    return 0;
}
