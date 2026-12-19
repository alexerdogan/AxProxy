#include "axproxy/amp_forwarder.hpp"
#include "axproxy/http_request_parser.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/model_alias_mapper.hpp"
#include "axproxy/proxy_settings.hpp"
#include "axproxy/string_utils.hpp"
#include "axproxy/thinking_proxy_logic.hpp"
#include "axproxy/thinking_transformer.hpp"
#include "axproxy/vercel_forwarder.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace {

using Strings = std::vector<std::string>;

bool contains(const Strings& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

void test_string_utils() {
    CHECK(axproxy::starts_with("hello world", "hello"));
    CHECK(!axproxy::starts_with("hello", "world"));
    CHECK(axproxy::ends_with("hello.txt", ".txt"));
    CHECK(!axproxy::ends_with("hello", ".txt"));
    CHECK(axproxy::trim("  hello  ") == "hello");
    CHECK(axproxy::trim("").empty());
    CHECK(axproxy::lowercase("Hello World") == "hello world");
    CHECK(axproxy::split_csv("a, b , c") == (Strings{"a", "b", "c"}));
    CHECK(axproxy::split_csv("").empty());
}

void test_backend_routing_keeps_body() {
    nlohmann::json j = {{"model", "claude-sonnet-4"}, {"messages", nlohmann::json::array()}};
    const auto result = axproxy::ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", j.dump(), {});
    CHECK(result.target == axproxy::ForwardTarget::Backend);
    CHECK(result.body == j.dump());
}

void test_alias_mapper_json() {
    nlohmann::json j = {{"model", "ghcp-op-46"}, {"messages", nlohmann::json::array()}};
    CHECK(axproxy::ModelAliasMapper::rewrite_model_if_alias(j).matched_alias);
    CHECK(j["model"] == "claude-opus-4.6");

    nlohmann::json j2 = {{"model", "gpt-4o"}, {"messages", nlohmann::json::array()}};
    CHECK(!axproxy::ModelAliasMapper::rewrite_model_if_alias(j2).matched_alias);
    CHECK(j2["model"] == "gpt-4o");
}

void test_thinking_transformer_json() {
    nlohmann::json j = {{"model", "claude-sonnet-4-thinking-8000"}, {"messages", nlohmann::json::array()}};
    const auto result = axproxy::ThinkingTransformer::transform(j);
    CHECK(result.thinking_enabled);
    CHECK(result.modified);
    CHECK(j["model"] == "claude-sonnet-4");
    CHECK(j["thinking"]["type"] == "enabled");
    CHECK(j["thinking"]["budget_tokens"] == 8000);

    nlohmann::json plain = {{"model", "claude-sonnet-4"}};
    const auto untouched = axproxy::ThinkingTransformer::transform(plain);
    CHECK(!untouched.thinking_enabled);
    CHECK(!untouched.modified);
}

void test_strip_cache_control_json() {
    nlohmann::json j = {
        {"model", "claude-sonnet-4"},
        {"cache_control", "no-cache"},
        {"messages", {{{"role", "user"}, {"content", "hi"}, {"cache_control", "x"}}}},
    };
    CHECK(axproxy::ThinkingTransformer::strip_cache_control(j));
    CHECK(!j.contains("cache_control"));
    CHECK(!j["messages"][0].contains("cache_control"));
    CHECK(!axproxy::ThinkingTransformer::strip_cache_control(j));
}

void test_is_claude_model_json() {
    CHECK(axproxy::ThinkingTransformer::is_claude_model({{"model", "claude-sonnet-4"}}));
    CHECK(!axproxy::ThinkingTransformer::is_claude_model({{"model", "gpt-4o"}}));
}

void test_vercel_and_redirect_routing() {
    const axproxy::VercelGatewayConfig vercel{true, "test-key"};
    const nlohmann::json body = {{"model", "claude-sonnet-4"}, {"messages", nlohmann::json::array()}};
    auto result = axproxy::ThinkingProxyLogic::rewrite_request("POST", "/v1/messages", body.dump(), vercel);
    CHECK(result.target == axproxy::ForwardTarget::Vercel);
    CHECK(result.path == "/v1/messages");

    result = axproxy::ThinkingProxyLogic::rewrite_request("GET", "/auth/cli-login/github", "", {});
    CHECK(result.target == axproxy::ForwardTarget::Redirect);
    CHECK(axproxy::starts_with(result.redirect_location, "https://ampcode.com/auth/cli-login"));
}

void test_reason_phrases_and_headers() {
    CHECK(axproxy::reason_phrase(200) == "OK");
    CHECK(axproxy::reason_phrase(404) == "Not Found");
    CHECK(axproxy::reason_phrase(429) == "Too Many Requests");
    CHECK(axproxy::reason_phrase(502) == "Bad Gateway");
    CHECK(axproxy::reason_phrase(503) == "Service Unavailable");
    CHECK(axproxy::reason_phrase(504) == "Gateway Timeout");
    CHECK(axproxy::reason_phrase(499) == "Client Error");
    CHECK(axproxy::reason_phrase(599) == "Server Error");

    CHECK(axproxy::starts_with(axproxy::build_http_response(503, {}, "x"), "HTTP/1.1 503 Service Unavailable\r\n"));

    for (const char* name : {"connection", "keep-alive", "proxy-authorization", "te", "transfer-encoding", "upgrade"}) {
        CHECK(axproxy::is_hop_by_hop_header(name));
    }
    CHECK(!axproxy::is_hop_by_hop_header("content-type"));
    CHECK(!axproxy::is_hop_by_hop_header("authorization"));
}

void test_client_disconnected() {
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    CHECK(!axproxy::client_disconnected(fds[0]));
    REQUIRE(::write(fds[1], "x", 1) == 1);
    CHECK(!axproxy::client_disconnected(fds[0]));
    ::close(fds[1]);
    CHECK(axproxy::client_disconnected(fds[0]));
    ::close(fds[0]);
}

void test_amp_headers_never_carry_the_local_key() {
    axproxy::HttpRequest request;
    request.headers = {
        {"Authorization", "Bearer local-key"},
        {"X-Api-Key", "local-key"},
        {"Content-Type", "application/json"},
        {"Connection", "keep-alive"},
        {"Host", "localhost:8317"},
    };
    CHECK(axproxy::AmpForwarder({"local-key"}).build_upstream_headers(request) == (Strings{"Content-Type: application/json"}));
    CHECK(axproxy::AmpForwarder({"local-key"}, "amp-secret").build_upstream_headers(request) ==
          (Strings{"Content-Type: application/json", "Authorization: Bearer amp-secret"}));

    // A client that brings its own ampcode.com token keeps it.
    request.headers = {{"x-api-key", "local-key"}, {"Authorization", "Bearer users-amp-token"}};
    CHECK(axproxy::AmpForwarder({"local-key"}, "amp-secret").build_upstream_headers(request) ==
          (Strings{"Authorization: Bearer users-amp-token"}));
}

void test_vercel_headers() {
    axproxy::HttpRequest request;
    request.headers = {
        {"Authorization", "Bearer local-key"},
        {"x-api-key", "local-key"},
        {"anthropic-beta", "foo"},
        {"Transfer-Encoding", "chunked"},
    };
    const auto headers = axproxy::VercelForwarder("vercel-key").build_upstream_headers(request, true);
    CHECK(contains(headers, "x-api-key: vercel-key"));
    CHECK(contains(headers, "anthropic-beta: foo,interleaved-thinking-2025-05-14"));
    CHECK(contains(headers, "anthropic-version: 2023-06-01"));
    CHECK(contains(headers, "content-type: application/json"));
    for (const auto& line : headers) {
        CHECK(line.find("local-key") == std::string::npos);
        CHECK(axproxy::lowercase(line).find("transfer-encoding") == std::string::npos);
    }
}

void test_settings_from_runtime_config() {
    axproxy::ConfigStore config;
    const auto defaults = axproxy::load_rewrite_options(config);
    CHECK(!defaults.strip_cache_control);
    CHECK(defaults.thinking.max_tokens == 32000);
    CHECK(defaults.model_aliases == axproxy::default_model_aliases());

    config.set("proxy.strip_cache_control", "true");
    config.set("thinking.max_tokens", "64000");
    config.set("thinking.adaptive_models", "opus-5, sonnet-5");
    config.set("model.aliases", "fast = claude-haiku-4.5, broken, smart=claude-opus-4.6");
    const auto options = axproxy::load_rewrite_options(config);
    CHECK(options.strip_cache_control);
    CHECK(options.thinking.max_tokens == 64000);
    CHECK(options.thinking.adaptive_models == (Strings{"opus-5", "sonnet-5"}));
    CHECK(options.model_aliases == (axproxy::ModelAliases{{"fast", "claude-haiku-4.5"}, {"smart", "claude-opus-4.6"}}));

    config.set("thinking.max_tokens", "12");
    CHECK(axproxy::load_rewrite_options(config).thinking.max_tokens == 32000);

    axproxy::RuntimeContext ctx;
    ctx.backend_port = 18999;
    ctx.local_client_api_keys = {"k"};
    ctx.config.set("amp.api_key", " amp ");
    ctx.config.set("proxy.upstream_connect_timeout_ms", "2500");
    ctx.config.set("proxy.upstream_idle_timeout_ms", "abc");
    ctx.config.set("vercel.enabled", "yes");
    ctx.config.set("vercel.api_key", "v");
    const auto settings = axproxy::load_proxy_settings(ctx);
    CHECK(settings.backend_port == 18999);
    CHECK(settings.api_keys == (Strings{"k"}));
    CHECK(settings.amp_api_key == "amp");
    CHECK(settings.timeouts.connect_ms == 2500);
    CHECK(settings.timeouts.idle_ms == 600000);
    CHECK(settings.vercel.is_active());
}

// Feeds a raw request through read_request via a socketpair.
bool feed_and_read(const std::string& raw, std::string& out) {
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    REQUIRE(::write(fds[1], raw.data(), raw.size()) == static_cast<ssize_t>(raw.size()));
    ::close(fds[1]);
    const bool ok = axproxy::HttpRequestParser::read_request(fds[0], out);
    ::close(fds[0]);
    return ok;
}

void test_parse_header_trimming() {
    const std::string raw =
        "GET /v1/models HTTP/1.1\r\n"
        "Authorization:\tBearer abc123 \r\n"
        "X-Api-Key:   key-with-spaces   \r\n"
        "\r\n";
    axproxy::HttpRequest req;
    REQUIRE(axproxy::HttpRequestParser::parse(raw, req));
    bool saw_auth = false;
    bool saw_key = false;
    for (const auto& [k, v] : req.headers) {
        if (axproxy::lowercase(k) == "authorization") { CHECK(v == "Bearer abc123"); saw_auth = true; }
        if (axproxy::lowercase(k) == "x-api-key") { CHECK(v == "key-with-spaces"); saw_key = true; }
    }
    CHECK(saw_auth && saw_key);
}

void test_parse_body_truncation() {
    const std::string raw =
        "POST /v1/messages HTTP/1.1\r\n"
        "Content-Length: 5\r\n"
        "\r\n"
        "hello EXTRA-PIPELINED-BYTES";
    axproxy::HttpRequest req;
    REQUIRE(axproxy::HttpRequestParser::parse(raw, req));
    CHECK(req.body == "hello");
}

void test_read_request() {
    std::string out;
    CHECK(!feed_and_read("POST /v1/messages HTTP/1.1\r\nContent-Length: -1\r\n\r\n", out));
    CHECK(!feed_and_read("POST /v1/messages HTTP/1.1\r\nContent-Length: 12abc\r\n\r\n", out));
    CHECK(!feed_and_read("POST /v1/messages HTTP/1.1\r\nContent-Length: 3\r\nContent-Length: 5\r\n\r\nabc", out));

    REQUIRE(feed_and_read("POST /v1/messages HTTP/1.1\r\nContent-Length: 3\r\n\r\nabc", out));
    axproxy::HttpRequest req;
    REQUIRE(axproxy::HttpRequestParser::parse(out, req));
    CHECK(req.method == "POST");
    CHECK(req.body == "abc");
}

} // namespace

int main() {
    axproxy::test::TempHome home;
    try {
        test_string_utils();
        test_backend_routing_keeps_body();
        test_alias_mapper_json();
        test_thinking_transformer_json();
        test_strip_cache_control_json();
        test_is_claude_model_json();
        test_vercel_and_redirect_routing();
        test_reason_phrases_and_headers();
        test_client_disconnected();
        test_amp_headers_never_carry_the_local_key();
        test_vercel_headers();
        test_settings_from_runtime_config();
        test_parse_header_trimming();
        test_parse_body_truncation();
        test_read_request();
    } catch (const std::exception& e) {
        std::cerr << "unexpected exception: " << e.what() << "\n";
        return 1;
    }
    return axproxy::test::finish("test_http_and_utils");
}
