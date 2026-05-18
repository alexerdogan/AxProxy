#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace axproxy {

struct AliasRewriteResult {
    bool matched_alias = false;
};

class ModelAliasMapper {
public:
    static AliasRewriteResult rewrite_model_if_alias(nlohmann::json& j);
};

} // namespace axproxy
