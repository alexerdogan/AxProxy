#pragma once

#include "axproxy/config_store.hpp"
#include "axproxy/http_proxy_server.hpp"
#include "axproxy/runtime_context.hpp"

namespace axproxy {

RewriteOptions load_rewrite_options(const ConfigStore& config);
ProxySettings load_proxy_settings(const RuntimeContext& ctx);

} // namespace axproxy
