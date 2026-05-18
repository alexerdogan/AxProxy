#include "axproxy/daemon.hpp"
#include "axproxy/backend_probe.hpp"
#include "axproxy/http_proxy_server.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/runtime_context.hpp"
#include "axproxy/string_utils.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace axproxy {

namespace {
std::atomic<Daemon*> g_daemon{nullptr};

std::string fingerprint_secret(const std::string& secret) {
    if (secret.empty()) return "0";
    const auto digest = std::hash<std::string>{}(secret);
    return std::to_string(secret.size()) + ":" + std::to_string(digest);
}

void signal_handler(int signal) {
    Daemon* d = g_daemon.load(std::memory_order_acquire);
    if (d) d->handle_signal(signal);
}

std::string join_args(const std::vector<std::string>& args) {
    std::ostringstream out;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) out << ' ';
        out << args[i];
    }
    return out.str();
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
        // Quick mtime check: resolve config paths to determine if reload needed
        ConfigStore config;
        config.load();
        const std::string configured_base = config.get("config.base", "");
        const std::string base_config = configured_base.empty() ? base_config_path().string() : configured_base;
        const std::string configured_user = config.get("config.user", "");
        std::optional<std::string> user_config_path;
        if (!configured_user.empty()) {
            user_config_path = configured_user;
        } else {
            const auto default_user = (config_dir() / "config.yaml").string();
            if (std::filesystem::exists(default_user)) user_config_path = default_user;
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

        // Build runtime context (shared with CLI commands)
        RuntimeContext ctx;
        std::string build_error;
        if (!build_runtime_context(ctx, "", build_error)) {
            log << "failed to compose merged config: " << build_error << "\n";
            stop_cycle();
            remove_pid();
            return 1;
        }

        // Daemon-specific config
        const bool vercel_enabled = lowercase(ctx.config.get("vercel.enabled", "false")) == "true" ||
                                     ctx.config.get("vercel.enabled", "false") == "1";
        const std::string vercel_api_key = ctx.config.get("vercel.api_key", "");
        const auto probe_config = load_probe_config(ctx.config);

        const std::string fingerprint = compute_fingerprint(ctx, ctx.config, probe_config);

        if (backend_dead) {
            log << "backend died; restarting cycle\n";
            applied_fingerprint.clear();
        }

        if (fingerprint != applied_fingerprint) {
            stop_cycle();

            if (!ctx.backend_executable.empty()) {
                LaunchSpec spec{ctx.backend_executable, ctx.backend_args};
                backend_pid = pm.launch(spec);
                if (backend_pid <= 0) {
                    log << "failed to launch backend executable: " << ctx.backend_executable << "\n";
                    remove_pid();
                    return 1;
                }

                log << "launched backend pid=" << backend_pid << " cmd=" << ctx.backend_executable;
                if (!ctx.backend_args.empty()) log << " " << join_args(ctx.backend_args);
                log << "\n";

                if (!wait_for_backend_ready(backend_pid, static_cast<uint16_t>(ctx.backend_port), probe_config, 4000, log)) {
                    log << "backend failed readiness probe before proxy startup\n";
                    pm.terminate(backend_pid);
                    remove_pid();
                    return 1;
                }
            } else {
                log << "backend.executable not configured; expecting external backend on port " << ctx.backend_port << "\n";
            }

            log << "active config: " << ctx.active_config_path << "\n";
            log << "proxy listening on 127.0.0.1:" << ctx.proxy_port << " forwarding to 127.0.0.1:" << ctx.backend_port << "\n";

            VercelGatewayConfig vercel_config{vercel_enabled, vercel_api_key};
            active_proxy = std::make_shared<HttpProxyServer>(
                static_cast<uint16_t>(ctx.proxy_port),
                static_cast<uint16_t>(ctx.backend_port),
                vercel_config);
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

BackendProbeConfig Daemon::load_probe_config(ConfigStore& config) const {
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

std::string Daemon::compute_fingerprint(const RuntimeContext& ctx, ConfigStore& config,
                                         const BackendProbeConfig& probe_config) const {
    const bool vercel_enabled = lowercase(config.get("vercel.enabled", "false")) == "true" ||
                                 config.get("vercel.enabled", "false") == "1";
    const std::string vercel_api_key = config.get("vercel.api_key", "");

    std::string auth_fp;
    if (!ctx.local_client_api_keys.empty())
        auth_fp += "local:" + fingerprint_secret(ctx.local_client_api_keys[0]) + ";";
    for (const auto& rec : ctx.custom_provider_auth_records)
        auth_fp += rec.provider_id + ":" + fingerprint_secret(rec.api_key) + ":" + (rec.is_disabled ? "1" : "0") + ";";
    for (const auto& key : ctx.zai_api_keys)
        auth_fp += "zai:" + fingerprint_secret(key) + ";";

    return std::to_string(ctx.proxy_port) + "|" + std::to_string(ctx.backend_port) + "|" +
        (vercel_enabled ? "1" : "0") + "|" + fingerprint_secret(vercel_api_key) + "|" +
        ctx.active_config_path + "|" + ctx.backend_executable + "|" + join_args(ctx.backend_args) + "|" +
        probe_config.health_path + "|" + std::to_string(probe_config.timeout_ms) + "|" +
        (probe_config.require_version ? "1" : "0") + "|" + probe_config.version_header + "|" +
        auth_fp;
}

bool Daemon::wait_for_backend_ready(pid_t pid, uint16_t backend_port, const BackendProbeConfig& probe_config, int timeout_ms, std::ostream& log) const {
    constexpr int poll_ms = 100;
    int elapsed = 0;

    while (elapsed < timeout_ms) {
        ProcessManager pm;
        if (!pm.is_running(pid)) {
            log << "backend exited during readiness wait\n";
            return false;
        }
        const auto probe = BackendProbe::probe_localhost(backend_port, probe_config);
        if (probe.ok) {
            log << "backend ready on 127.0.0.1:" << backend_port;
            if (!probe.version.empty()) log << " version=" << probe.version;
            log << "\n";
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms));
        elapsed += poll_ms;
    }

    const auto final_probe = BackendProbe::probe_localhost(backend_port, probe_config);
    if (!final_probe.error.empty()) {
        log << "backend probe failed: " << final_probe.error << "\n";
    } else {
        log << "backend probe failed: status=" << final_probe.status_code << "\n";
    }
    return false;
}

void Daemon::write_pid() const {
    std::ofstream out(pid_file_path(), std::ios::trunc);
    out << ::getpid() << "\n";
}

void Daemon::remove_pid() const {
    std::error_code ec;
    std::filesystem::remove(pid_file_path(), ec);
}

void Daemon::handle_signal(int) {
    running_.store(false);
}

Daemon::file_time Daemon::safe_mtime(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return file_time{};
    auto t = std::filesystem::last_write_time(path, ec);
    return ec ? file_time{} : t;
}

bool Daemon::config_files_changed(const std::string& base_config, const std::optional<std::string>& user_config) const {
    return safe_mtime(runtime_config_path()) != last_runtime_mtime_ ||
           safe_mtime(auth_db_path()) != last_auth_mtime_ ||
           safe_mtime(base_config) != last_base_mtime_ ||
           (user_config.has_value() ? safe_mtime(*user_config) : file_time{}) != last_user_mtime_;
}

} // namespace axproxy
