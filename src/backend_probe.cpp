#include "axproxy/backend_probe.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/string_utils.hpp"

#include <curl/curl.h>

#include <string>

namespace axproxy {

BackendProbeConfig load_probe_config(ConfigStore& config) {
    BackendProbeConfig probe;
    probe.health_path = config.get("backend.health.path", "/healthz");
    if (probe.health_path.empty()) probe.health_path = "/healthz";

    try { probe.timeout_ms = std::stoi(config.get("backend.health.timeout_ms", "1500")); }
    catch (...) { probe.timeout_ms = 1500; }
    if (probe.timeout_ms <= 0) probe.timeout_ms = 1500;

    const auto rv = lowercase(config.get("backend.health.require_version", "false"));
    probe.require_version = (rv == "1" || rv == "true" || rv == "yes" || rv == "on");

    probe.version_header = config.get("backend.health.version_header", "x-cpa-version");
    if (probe.version_header.empty()) probe.version_header = "x-cpa-version";

    return probe;
}

namespace {

size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

struct HeaderCapture {
    std::string target_header;
    std::string version;
};

size_t header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* capture = static_cast<HeaderCapture*>(userdata);
    std::string line(buffer, size * nitems);

    const auto sep = line.find(':');
    if (sep == std::string::npos) {
        return size * nitems;
    }

    std::string key = lowercase(line.substr(0, sep));
    if (key != capture->target_header) {
        return size * nitems;
    }

    capture->version = trim(line.substr(sep + 1));
    return size * nitems;
}

} // namespace

BackendProbeResult BackendProbe::probe_localhost(uint16_t port, const BackendProbeConfig& config) {
    BackendProbeResult result;

    CURL* curl = curl_easy_init();
    if (!curl) {
        result.error = "failed to initialize curl";
        return result;
    }

    std::string body;
    HeaderCapture capture{lowercase(config.version_header), ""};

    std::string path = config.health_path.empty() ? "/healthz" : config.health_path;
    if (path.front() != '/') {
        path.insert(path.begin(), '/');
    }
    const std::string url = "http://127.0.0.1:" + std::to_string(port) + path;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &capture);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(config.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(config.timeout_ms));

    const auto code = curl_easy_perform(curl);
    if (code != CURLE_OK) {
        result.error = curl_easy_strerror(code);
        curl_easy_cleanup(curl);
        return result;
    }

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    result.status_code = static_cast<int>(status);
    result.body = std::move(body);
    result.version = std::move(capture.version);

    if (result.status_code != 200) {
        result.error = "health endpoint returned non-200";
        return result;
    }

    if (config.require_version && result.version.empty()) {
        result.error = "version header missing";
        return result;
    }

    result.ok = true;
    return result;
}

} // namespace axproxy
