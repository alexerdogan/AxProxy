#include "axproxy/backend_probe.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <string>

namespace axproxy {
namespace {

size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

void trim_inplace(std::string& s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.erase(s.begin());
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.pop_back();
    }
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

    std::string key = to_lower(line.substr(0, sep));
    if (key != capture->target_header) {
        return size * nitems;
    }

    auto value = line.substr(sep + 1);
    trim_inplace(value);
    capture->version = value;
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
    HeaderCapture capture{to_lower(config.version_header), ""};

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
