#include "axproxy/daemon.hpp"
#include "axproxy/auth_store.hpp"
#include "axproxy/backend_probe.hpp"
#include "axproxy/config_composer.hpp"
#include "axproxy/config_store.hpp"
#include "axproxy/http_proxy_server.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/provider_catalog.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace axproxy {

namespace {
std::atomic<Daemon*> g_daemon{nullptr};

std::string fingerprint_secret(const std::string& secret) {
    if (secret.empty()) {
        return "0";
    }
    const auto digest = std::hash<std::string>{}(secret);
    return std::to_string(secret.size()) + ":" + std::to_string(digest);
}

void signal_handler(int signal) {
    Daemon* d = g_daemon.load(std::memory_order_acquire);
    if (d) {
        d->handle_signal(signal);
    }
}
} // namespace

int Daemon::run_foreground() {
    ensure_runtime_dirs();
    g_daemon.store(this, std::memory_order_release);
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    write_pid();
    std::ofstream log(log_file_path(), std::ios::app);
    log << "axproxy daemon started\n";

    ProcessManager pm;
    pid_t backend_pid = -1;
    std::string applied_fingerprint;

    std::shared_ptr<HttpProxyServer> active_proxy;
    std::atomic<bool> proxy_cycle_running{false};
    std::thread proxy_thread;

    auto stop_cycle = [&]() {
        if (proxy_cycle_running.exchange(false) && proxy_thread.joinable()) {
            proxy_thread.join();
        } else if (proxy_thread.joinable()) {
            proxy_thread.join();
        }

        if (backend_pid > 0 && pm.is_running(backend_pid)) {
            pm.terminate(backend_pid);
            waitpid(backend_pid, nullptr, 0);
        }
        backend_pid = -1;
        active_proxy.reset();
    };

    while (running_.load()) {
        ConfigStore config;
        config.load();

        const std::string configured_base_config = load_string(config, "config.base", "");
        const std::string base_config = configured_base_config.empty() ? base_config_path().string() : configured_base_config;
        const std::string configured_user_config = load_string(config, "config.user", "");
        std::optional<std::string> user_config_path;
        if (!configured_user_config.empty()) {
            user_config_path = configured_user_config;
        } else {
            const auto default_user = (config_dir() / "config.yaml").string();
            if (std::filesystem::exists(default_user)) {
                user_config_path = default_user;
            }
        }

        const bool backend_dead = backend_pid > 0 && !pm.is_running(backend_pid);
        const bool files_changed = config_files_changed(base_config, user_config_path);

        if (!backend_dead && !files_changed && !applied_fingerprint.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        last_runtime_mtime_ = safe_mtime(runtime_config_path());
        last_auth_mtime_ = safe_mtime(auth_db_path());
        last_base_mtime_ = safe_mtime(base_config);
        last_user_mtime_ = user_config_path.has_value() ? safe_mtime(*user_config_path) : file_time{};

        const int listen_port = load_port(config, "proxy.port", 8317);
        const int backend_port = load_port(config, "backend.port", 8318);
        const bool vercel_enabled = load_bool(config, "vercel.enabled", false);
        const std::string vercel_api_key = load_string(config, "vercel.api_key", "");
        const auto probe_config = load_probe_config(config);

        AuthStore auth_store;
        auth_store.load();

        const std::vector<std::string> disabled_oauth_keys = axproxy::split_csv(load_string(config, "provider.disabled_oauth", ""));
        const std::vector<std::string> disabled_custom_provider_ids = axproxy::split_csv(load_string(config, "provider.disabled_custom", ""));

        auto local_client_api_key = load_string(config, "proxy.local_api_key", "");
        if (local_client_api_key.empty()) {
            local_client_api_key = ConfigStore::generate_local_api_key();
            config.set("proxy.local_api_key", local_client_api_key);
            if (!config.save()) {
                log << "warning: failed to persist proxy.local_api_key to runtime config\n";
            } else {
                log << "generated local client API key in runtime config\n";
            }
        }
        const std::vector<std::string> local_client_api_keys = {local_client_api_key};

        const auto zai_api_keys = load_zai_api_keys(auth_store);
        const auto custom_provider_auth_records = load_custom_provider_auth_records(auth_store);

        const auto compose_result = ConfigComposer::compose_runtime_config(
            base_config,
            user_config_path,
            to_sorted_vector(ProviderCatalog::reserved_custom_provider_keys()),
            disabled_oauth_keys,
            disabled_custom_provider_ids,
            local_client_api_keys,
            zai_api_keys,
            custom_provider_auth_records,
            true,
            ProviderCatalog::managed_zai_provider_name,
            backend_port,
            merged_config_path().string()
        );

        if (!compose_result.ok) {
            log << "failed to compose merged config: " << compose_result.error << "\n";
            stop_cycle();
            remove_pid();
            return 1;
        }

        std::string backend_executable = load_string(config, "backend.executable", "");
        if (backend_executable.empty()) {
            const auto provisioned = provisioned_backend_path();
            const auto bundled = bundled_backend_path();
            if (std::filesystem::exists(provisioned)) {
                backend_executable = provisioned.string();
            } else if (std::filesystem::exists(bundled)) {
                backend_executable = bundled.string();
                log << "using deprecated bundled fallback backend: " << bundled.string() << "\n";
            }
        }
        std::vector<std::string> backend_args = split_args(load_string(config, "backend.args", ""));

        bool has_explicit_config = false;
        for (size_t i = 0; i < backend_args.size(); ++i) {
            if (backend_args[i] == "--config" || backend_args[i] == "-config") {
                has_explicit_config = true;
            }
            if (backend_args[i].rfind("--config=", 0) == 0 || backend_args[i].rfind("-config=", 0) == 0) {
                has_explicit_config = true;
            }
        }

        if (!has_explicit_config) {
            backend_args.push_back("--config");
            backend_args.push_back(compose_result.active_config_path);
        }

        std::string auth_fingerprint;
        auth_fingerprint += "local:" + fingerprint_secret(local_client_api_key) + ";";
        for (const auto& rec : custom_provider_auth_records) {
            auth_fingerprint += rec.provider_id + ":" + fingerprint_secret(rec.api_key) + ":" + (rec.is_disabled ? "1" : "0") + ";";
        }
        for (const auto& key : zai_api_keys) {
            auth_fingerprint += "zai:" + fingerprint_secret(key) + ";";
        }

        const std::string fingerprint =
            std::to_string(listen_port) + "|" + std::to_string(backend_port) + "|" +
            (vercel_enabled ? "1" : "0") + "|" + fingerprint_secret(vercel_api_key) + "|" +
            compose_result.active_config_path + "|" + backend_executable + "|" + join_args_for_log(backend_args) + "|" +
            probe_config.health_path + "|" + std::to_string(probe_config.timeout_ms) + "|" +
            (probe_config.require_version ? "1" : "0") + "|" + probe_config.version_header + "|" +
            auth_fingerprint;

        if (backend_dead) {
            log << "backend died; restarting cycle\n";
            applied_fingerprint.clear();
        }

        if (fingerprint != applied_fingerprint) {
            stop_cycle();

            if (!backend_executable.empty()) {
                LaunchSpec spec{backend_executable, backend_args};
                backend_pid = pm.launch(spec);
                if (backend_pid <= 0) {
                    log << "failed to launch backend executable: " << backend_executable << "\n";
                    remove_pid();
                    return 1;
                }

                log << "launched backend pid=" << backend_pid << " cmd=" << backend_executable;
                if (!backend_args.empty()) {
                    log << " " << join_args_for_log(backend_args);
                }
                log << "\n";

                if (!wait_for_backend_ready(backend_pid, static_cast<uint16_t>(backend_port), probe_config, 4000, log)) {
                    log << "backend failed readiness probe before proxy startup\n";
                    pm.terminate(backend_pid);
                    remove_pid();
                    return 1;
                }
            } else {
                log << "backend.executable not configured; expecting external backend on port " << backend_port << "\n";
            }

            log << "active config: " << compose_result.active_config_path << "\n";
            log << "proxy listening on 127.0.0.1:" << listen_port << " forwarding to 127.0.0.1:" << backend_port << "\n";

            VercelGatewayConfig vercel_config{vercel_enabled, vercel_api_key};
            active_proxy = std::make_shared<HttpProxyServer>(static_cast<uint16_t>(listen_port), static_cast<uint16_t>(backend_port), vercel_config);
            proxy_cycle_running.store(true);
            auto proxy_ref = active_proxy;
            proxy_thread = std::thread([proxy_ref, &proxy_cycle_running]() {
                proxy_ref->run(proxy_cycle_running);
            });

            applied_fingerprint = fingerprint;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    stop_cycle();
    log << "axproxy daemon stopped\n";
    remove_pid();
    return 0;
}

void Daemon::write_pid() const {
    std::ofstream out(pid_file_path(), std::ios::trunc);
    out << ::getpid() << "\n";
}

void Daemon::remove_pid() const {
    std::error_code ec;
    std::filesystem::remove(pid_file_path(), ec);
}

int Daemon::load_port(ConfigStore& config, const char* key, int fallback) const {
    const auto value = config.get(key, "");
    if (value.empty()) {
        return fallback;
    }

    try {
        const int parsed = std::stoi(value);
        if (parsed > 0 && parsed <= 65535) {
            return parsed;
        }
    } catch (...) {
    }

    return fallback;
}

std::string Daemon::load_string(ConfigStore& config, const char* key, const std::string& fallback) const {
    return config.get(key, fallback);
}

BackendProbeConfig Daemon::load_probe_config(ConfigStore& config) const {
    BackendProbeConfig probe;

    probe.health_path = load_string(config, "backend.health.path", "/healthz");
    if (probe.health_path.empty()) {
        probe.health_path = "/healthz";
    }

    try {
        probe.timeout_ms = std::stoi(load_string(config, "backend.health.timeout_ms", "1500"));
    } catch (...) {
        probe.timeout_ms = 1500;
    }
    if (probe.timeout_ms <= 0) {
        probe.timeout_ms = 1500;
    }

    probe.require_version = load_bool(config, "backend.health.require_version", false);
    probe.version_header = load_string(config, "backend.health.version_header", "x-cpa-version");
    if (probe.version_header.empty()) {
        probe.version_header = "x-cpa-version";
    }

    return probe;
}

bool Daemon::load_bool(ConfigStore& config, const char* key, bool fallback) const {
    const auto raw = config.get(key, fallback ? "true" : "false");
    std::string v = raw;
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

std::vector<std::string> Daemon::split_args(const std::string& raw) const {
    std::istringstream ss(raw);
    std::vector<std::string> out;
    std::string token;
    while (ss >> token) {
        out.push_back(token);
    }
    return out;
}

std::string Daemon::join_args_for_log(const std::vector<std::string>& args) const {
    std::ostringstream out;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            out << ' ';
        }
        out << args[i];
    }
    return out.str();
}

std::vector<ConfigProviderAuthRecord> Daemon::load_custom_provider_auth_records(AuthStore& auth_store) const {
    std::vector<ConfigProviderAuthRecord> out;
    const auto reserved = ProviderCatalog::reserved_custom_provider_keys();

    for (const auto& account : auth_store.list()) {
        if (account.provider.empty() || account.token.empty()) {
            continue;
        }
        if (account.provider == ProviderCatalog::managed_zai_provider_name) {
            continue;
        }
        if (reserved.count(account.provider) > 0) {
            continue;
        }

        out.push_back(ConfigProviderAuthRecord{
            account.provider,
            account.token,
            account.is_disabled,
        });
    }

    return out;
}

std::vector<std::string> Daemon::load_zai_api_keys(AuthStore& auth_store) const {
    std::vector<std::string> out;
    for (const auto& account : auth_store.list()) {
        if (account.provider != ProviderCatalog::managed_zai_provider_name) {
            continue;
        }
        if (!account.token.empty()) {
            out.push_back(account.token);
        }
    }
    return out;
}

std::vector<std::string> Daemon::to_sorted_vector(const std::unordered_set<std::string>& values) const {
    std::vector<std::string> out(values.begin(), values.end());
    std::sort(out.begin(), out.end());
    return out;
}

bool Daemon::wait_for_backend_ready(pid_t pid, uint16_t backend_port, const BackendProbeConfig& probe_config, int timeout_ms, std::ostream& log) const {
    constexpr int poll_ms = 100;
    int elapsed = 0;
    bool observed_health = false;

    while (elapsed < timeout_ms) {
        ProcessManager pm;
        if (!pm.is_running(pid)) {
            log << "backend exited during readiness wait\n";
            return false;
        }

        const auto probe = BackendProbe::probe_localhost(backend_port, probe_config);
        if (probe.ok) {
            observed_health = true;
            if (!probe.version.empty()) {
                log << "backend ready on 127.0.0.1:" << backend_port << " version=" << probe.version << "\n";
            } else {
                log << "backend ready on 127.0.0.1:" << backend_port << "\n";
            }
            return true;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms));
        elapsed += poll_ms;
    }

    if (!observed_health) {
        const auto final_probe = BackendProbe::probe_localhost(backend_port, probe_config);
        if (!final_probe.error.empty()) {
            log << "backend probe failed: " << final_probe.error << "\n";
        } else {
            log << "backend probe failed: status=" << final_probe.status_code << "\n";
        }
    }

    return false;
}

void Daemon::handle_signal(int) {
    running_.store(false);
}

Daemon::file_time Daemon::safe_mtime(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return file_time{};
    }
    auto t = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return file_time{};
    }
    return t;
}

bool Daemon::config_files_changed(const std::string& base_config, const std::optional<std::string>& user_config) const {
    auto runtime_mt = safe_mtime(runtime_config_path());
    auto auth_mt = safe_mtime(auth_db_path());
    auto base_mt = safe_mtime(base_config);
    auto user_mt = user_config.has_value() ? safe_mtime(*user_config) : file_time{};

    return runtime_mt != last_runtime_mtime_ ||
           auth_mt != last_auth_mtime_ ||
           base_mt != last_base_mtime_ ||
           user_mt != last_user_mtime_;
}

} // namespace axproxy
