#include "axproxy/thinking_proxy_logic.hpp"
#include "test_support.hpp"

#include <exception>
#include <nlohmann/json.hpp>
#include <string>

using namespace axproxy;

namespace {

const VercelGatewayConfig kVercelOff{false, ""};

nlohmann::json parse(const std::string& body) {
    auto j = nlohmann::json::parse(body, nullptr, false);
    REQUIRE(!j.is_discarded());
    return j;
}

RewriteResult post(const std::string& path, const std::string& body, const RewriteOptions& options = {}) {
    return ThinkingProxyLogic::rewrite_request("POST", path, body, kVercelOff, options);
}

void test_routing() {
    // Every path goes to the backend unchanged.
    for (const std::string path : {"/auth/cli-login?foo=1", "/provider/test", "/dashboard", "/v1beta/models", "/"}) {
        const auto r = ThinkingProxyLogic::rewrite_request("GET", path, "", kVercelOff);
        CHECK(r.target == ForwardTarget::Backend);
        CHECK(r.path == path);
    }

    // Bodies are rewritten on the inference paths only.
    const std::string aliased = R"({"model":"ghcp-son-46","messages":[]})";
    CHECK(parse(post("/api/provider/anthropic/v1/messages", aliased).body)["model"] == "claude-sonnet-4.6");
    CHECK(post("/v0/management/config", aliased).body == aliased);
    CHECK(post("/api/v1/messages", aliased).body == aliased);

    const VercelGatewayConfig vercel{true, "k"};
    auto r = ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", R"({"model":"claude-sonnet-4-6","messages":[]})", vercel);
    CHECK(r.target == ForwardTarget::Vercel);
    CHECK(r.path == "/v1/messages");

    r = ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", R"({"model":"ghcp-son-46","messages":[]})", vercel);
    CHECK(r.matched_alias);
    CHECK(r.target == ForwardTarget::Backend);
    CHECK(parse(r.body)["model"] == "claude-sonnet-4.6");
}

void test_untouched_body_is_forwarded_verbatim() {
    // Serializing again would reorder keys and change whitespace and number formatting.
    const std::string body = R"({ "model": "gpt-4o",  "messages": [ {"role": "user", "content": "hi"} ], "a": 1.50 })";
    CHECK(post("/v1/chat/completions", body).body == body);

    const std::string cached = R"({"model":"claude-sonnet-4","system":[{"type":"text","text":"s","cache_control":{"type":"ephemeral"}}],"messages":[]})";
    CHECK(post("/v1/messages", cached).body == cached);

    const std::string invalid = "{not json";
    const auto r = post("/v1/messages", invalid);
    CHECK(r.body == invalid);
    CHECK(r.target == ForwardTarget::Backend);
}

void test_cache_control() {
    const std::string body = R"({"model":"claude-opus-4-5-20251101-thinking-10000","max_tokens":50,"messages":[{"content":[{"type":"text","text":"x","cache_control":{"type":"ephemeral"}}]}]})";
    const auto kept = post("/v1/messages", body);
    CHECK(kept.target == ForwardTarget::Backend);
    CHECK(kept.thinking_enabled);
    auto j = parse(kept.body);
    CHECK(j["model"] == "claude-opus-4-5-20251101");
    CHECK(j["thinking"]["type"] == "enabled");
    CHECK(j["thinking"]["budget_tokens"] == 10000);
    CHECK(j["max_tokens"].get<int>() > 10000);
    CHECK(j["messages"][0]["content"][0].contains("cache_control"));

    RewriteOptions strip;
    strip.strip_cache_control = true;
    j = parse(post("/v1/messages", body, strip).body);
    CHECK(!j["messages"][0]["content"][0].contains("cache_control"));
    CHECK(j.contains("thinking"));

    // Stripping alone is a change that must reach the upstream.
    const std::string plain = R"({"model":"gpt-4o","cache_control":{"type":"ephemeral"},"messages":[]})";
    CHECK(!parse(post("/v1/chat/completions", plain, strip).body).contains("cache_control"));
}

void test_thinking_options() {
    const std::string body = R"({"model":"claude-sonnet-4-thinking-50000","messages":[]})";
    auto j = parse(post("/v1/messages", body).body);
    CHECK(j["thinking"]["budget_tokens"] == 31999);
    CHECK(j["max_tokens"] == 32000);

    RewriteOptions options;
    options.thinking.max_tokens = 64000;
    j = parse(post("/v1/messages", body, options).body);
    CHECK(j["thinking"]["budget_tokens"] == 50000);
    CHECK(j["max_tokens"] == 55000);

    const std::string adaptive = R"({"model":"claude-opus-4-6-thinking-8000","messages":[]})";
    j = parse(post("/v1/messages", adaptive).body);
    CHECK(j["thinking"] == nlohmann::json({{"type", "adaptive"}}));

    options = RewriteOptions{};
    options.thinking.adaptive_models.clear();
    j = parse(post("/v1/messages", adaptive, options).body);
    CHECK(j["thinking"]["type"] == "enabled");
    CHECK(j["thinking"]["budget_tokens"] == 8000);
}

void test_configured_aliases() {
    RewriteOptions options;
    options.model_aliases = {{"fast", "claude-haiku-4.5"}};
    auto r = post("/v1/messages", R"({"model":"fast","messages":[]})", options);
    CHECK(r.matched_alias);
    CHECK(parse(r.body)["model"] == "claude-haiku-4.5");

    // Configured aliases replace the built-in ones.
    r = post("/v1/messages", R"({"model":"ghcp-op-46","messages":[]})", options);
    CHECK(!r.matched_alias);
}

} // namespace

int main() {
    axproxy::test::TempHome home;
    try {
        test_routing();
        test_untouched_body_is_forwarded_verbatim();
        test_cache_control();
        test_thinking_options();
        test_configured_aliases();
    } catch (const std::exception& e) {
        std::cerr << "unexpected exception: " << e.what() << "\n";
        return 1;
    }
    return axproxy::test::finish("test_thinking_proxy_logic");
}
