#pragma once

#include "axproxy/rewrite_options.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace axproxy {

struct AliasRewriteResult {
    bool matched_alias = false;
};

class ModelAliasMapper {
public:
    static AliasRewriteResult rewrite_model_if_alias(nlohmann::json& j);
    static AliasRewriteResult rewrite_model_if_alias(nlohmann::json& j, const ModelAliases& aliases);
};

} // namespace axproxy
