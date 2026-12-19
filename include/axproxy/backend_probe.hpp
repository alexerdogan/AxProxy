#pragma once

#include <cstdint>
#include <string>

namespace axproxy {

class ConfigStore;

struct BackendProbeConfig {
    std::string health_path{"/healthz"};
    int timeout_ms{1500};
    bool require_version{false};
    std::string version_header{"x-cpa-version"};
};

BackendProbeConfig load_probe_config(const ConfigStore& config);

struct BackendProbeResult {
    bool ok{false};
    int status_code{0};
    std::string version;
    std::string body;
    std::string error;
};

class BackendProbe {
public:
    static BackendProbeResult probe_localhost(uint16_t port, const BackendProbeConfig& config);
};

} // namespace axproxy
