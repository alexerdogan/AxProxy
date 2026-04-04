#pragma once

#include <string>

namespace axproxy {

struct AliasRewriteResult {
    std::string body;
    bool matched_alias = false;
};

class ModelAliasMapper {
public:
    static AliasRewriteResult rewrite_model_if_alias(const std::string& json_body);
};

} // namespace axproxy
