#include "axproxy/daemon.hpp"
#include "axproxy/backend_probe.hpp"
#include "axproxy/http_proxy_server.hpp"
#include "axproxy/http_utils.hpp"
#include "axproxy/logger.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/pid_file.hpp"
#include "axproxy/process_manager.hpp"
#include "axproxy/proxy_settings.hpp"
#include "axproxy/runtime_context.hpp"
#include "axproxy/version.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace axproxy {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr int kMaxRetryDelayMs = 30000;

std::atomic<Daemon*> g_daemon{nullptr};

void on_signal(int signal) {
    if (Daemon* daemon = g_daemon.load()) daemon->handle_signal(signal);
}

struct Timings {
    int startup_timeout_ms = 15000;
    int shutdown_grace_ms = 5000;
    int restart_drain_ms = 30000;
    int backend_stop_grace_ms = 5000;
};

Timings load_timings(const ConfigStore& config) {
    Timings t;
    t.startup_timeout_ms = config.get_int("daemon.startup_timeout_ms", t.startup_timeout_ms, 1000, 600000);
    t.shutdown_grace_ms = config.get_int("daemon.shutdown_grace_ms", t.shutdown_grace_ms, 0, 600000);
    t.restart_drain_ms = config.get_int("daemon.restart_drain_ms", t.restart_drain_ms, 0, 3600000);
    t.backend_stop_grace_ms = config.get_int("backend.stop_grace_ms", t.backend_stop_grace_ms, 100, 600000);
    return t;
}

std::string join_args(const std::vector<std::string>& args) {
    std::string out;
    for (const auto& arg : args) {
        if (!out.empty()) out += ' ';
        out += arg;
    }
    return out;
}

// Atomic replacements create a new inode, so the inode is part of the stamp:
// two writes within one timestamp tick would otherwise look identical.
std::string file_stamp(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return path + "=missing";
    return path + "=" + std::to_string(st.st_dev) + ":" + std::to_string(st.st_ino) + ":" +
           std::to_string(st.st_size) + ":" + std::to_string(st.st_mtim.tv_sec) + "." +
           std::to_string(st.st_mtim.tv_nsec);
}

std::vector<std::string> watched_file_stamps() {
    ConfigStore config;
    config.load();
    const auto paths = resolve_config_paths(config);
    return {
        file_stamp(runtime_config_path().string()),
        file_stamp(auth_db_path().string()),
        file_stamp(paths.base_config),
        file_stamp(paths.user_config.value_or((config_dir() / "config.yaml").string())),
    };
}

// Reports startup success or failure to `axproxy start`, which waits on a pipe
// whose write end it passes in AXPROXY_NOTIFY_FD.
class StartupNotifier {
public:
    StartupNotifier() {
        const char* value = std::getenv("AXPROXY_NOTIFY_FD");
        if (value == nullptr) return;
        char* end = nullptr;
        const long fd = std::strtol(value, &end, 10);
        const bool valid = end != value && *end == '\0' && fd > 2 && fd < 65536;
        ::unsetenv("AXPROXY_NOTIFY_FD");
        if (valid && ::fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC) == 0) fd_ = static_cast<int>(fd);
    }
    ~StartupNotifier() {
        if (fd_ >= 0) ::close(fd_);
    }
    StartupNotifier(const StartupNotifier&) = delete;
    StartupNotifier& operator=(const StartupNotifier&) = delete;

    void ready() { send("READY\n"); }
    void failed(std::string message) {
        std::replace(message.begin(), message.end(), '\n', ' ');
        send("ERROR " + message + "\n");
    }

private:
    void send(const std::string& line) {
        if (fd_ < 0) return;
        const char* data = line.data();
        size_t left = line.size();
        while (left > 0) {
            const ssize_t n = ::write(fd_, data, left);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            data += n;
            left -= static_cast<size_t>(n);
        }
        ::close(fd_);
        fd_ = -1;
    }

    int fd_ = -1;
};

// Must only be started from the daemon's main thread: the child gets SIGTERM
// when the thread that forked it exits.
class BackendProcess {
public:
    explicit BackendProcess(Logger& log) : log_(log) {}
    ~BackendProcess() { stop(milliseconds(5000)); }
    BackendProcess(const BackendProcess&) = delete;
    BackendProcess& operator=(const BackendProcess&) = delete;

    bool start(const RuntimeContext& ctx, const BackendProbeConfig& probe, const Timings& timings,
               const std::atomic<bool>& running, std::string& error) {
        const auto port = static_cast<uint16_t>(ctx.backend_port);
        if (loopback_port_accepts_connections(port)) {
            error = "backend port " + std::to_string(port) +
                    " is already in use, possibly by a backend left over from an earlier run; stop that process or change backend.port";
            return false;
        }

        LaunchSpec spec;
        spec.executable = ctx.backend_executable;
        spec.args = ctx.backend_args;
        spec.stdin_from_devnull = true;
        spec.terminate_with_parent = true;
        const pid_t pid = ProcessManager{}.launch(spec);
        if (pid < 0) {
            error = "cannot run backend " + ctx.backend_executable + ": " + std::strerror(errno);
            return false;
        }
        pid_ = pid;
        started_at_ = Clock::now();
        log_.info("started backend pid ", pid, ": ", ctx.backend_executable, " ", join_args(ctx.backend_args));

        const auto deadline = started_at_ + milliseconds(timings.startup_timeout_ms);
        BackendProbeResult last;
        while (running.load()) {
            if (const auto status = ProcessManager::try_reap(pid_)) {
                pid_ = -1;
                error = "backend exited during startup (" + ProcessManager::describe_exit(*status) + ")";
                return false;
            }
            last = BackendProbe::probe_localhost(port, probe);
            if (last.ok) {
                log_.info("backend ready on 127.0.0.1:", port, last.version.empty() ? std::string() : " (version " + last.version + ")");
                return true;
            }
            if (Clock::now() >= deadline) break;
            std::this_thread::sleep_for(milliseconds(100));
        }
        stop(milliseconds(timings.backend_stop_grace_ms));
        if (!running.load()) {
            error = "stopped while waiting for the backend to start";
            return false;
        }
        error = "backend did not pass its health check (" + probe.health_path + ") within " +
                std::to_string(timings.startup_timeout_ms) + " ms: " +
                (last.error.empty() ? "HTTP " + std::to_string(last.status_code) : last.error);
        return false;
    }

    void stop(milliseconds grace) {
        if (pid_ <= 0) return;
        const pid_t pid = std::exchange(pid_, -1);
        if (ProcessManager::stop_child(pid, grace)) {
            log_.info("backend pid ", pid, " stopped");
        } else {
            log_.warn("backend pid ", pid, " ignored SIGTERM for ", grace.count(), " ms and was killed");
        }
    }

    // Reaps the backend if it exited and describes how.
    std::optional<std::string> poll_exit() {
        if (pid_ <= 0) return std::nullopt;
        const auto status = ProcessManager::try_reap(pid_);
        if (!status) return std::nullopt;
        const pid_t pid = std::exchange(pid_, -1);
        last_uptime_ = std::chrono::duration_cast<milliseconds>(Clock::now() - started_at_);
        return "backend pid " + std::to_string(pid) + " exited (" + ProcessManager::describe_exit(*status) + ")";
    }

    milliseconds last_uptime() const { return last_uptime_; }

private:
    Logger& log_;
    pid_t pid_ = -1;
    Clock::time_point started_at_{};
    milliseconds last_uptime_{0};
};

} // namespace

Daemon::Daemon(std::string self_path) : self_path_(std::move(self_path)) {}

void Daemon::handle_signal(int signal) {
    if (signal == SIGHUP) {
        reload_requested_.store(true);
    } else {
        running_.store(false);
    }
}

int Daemon::run_foreground() {
    StartupNotifier notifier;
    ensure_runtime_dirs();
    Logger log(log_file_path());
    const auto fail = [&](const std::string& message) {
        log.error(message);
        notifier.failed(message);
        return 1;
    };

    PidFileLock pid_lock(pid_file_path());
    pid_t holder = 0;
    std::string error;
    if (!pid_lock.acquire(holder, error)) {
        return fail(holder > 0 ? error + " (pid " + std::to_string(holder) + ")" : error);
    }

    struct SignalScope {
        explicit SignalScope(Daemon* daemon) {
            g_daemon.store(daemon);
            struct sigaction action{};
            action.sa_handler = on_signal;
            sigemptyset(&action.sa_mask);
            for (const int sig : {SIGINT, SIGTERM, SIGHUP}) ::sigaction(sig, &action, nullptr);
            std::signal(SIGPIPE, SIG_IGN);
        }
        ~SignalScope() { g_daemon.store(nullptr); }
    } signal_scope(this);

    log.info("axproxy ", kVersion, " starting (pid ", ::getpid(), ")");

    // A first start saves a generated proxy.local_api_key. Doing that before the
    // files are stamped keeps the daemon's own write from looking like a change.
    {
        ConfigStore config;
        config.load();
        if (!ensure_local_api_key(config, error)) return fail("configuration error: " + error);
    }
    auto watched = watched_file_stamps();
    RuntimeContext ctx;
    if (!build_runtime_context(ctx, self_path_, error)) return fail("configuration error: " + error);
    Timings timings = load_timings(ctx.config);
    BackendProbeConfig probe = load_probe_config(ctx.config);

    // Bind before starting the backend so a port conflict fails fast.
    HttpProxyServer server(load_proxy_settings(ctx));
    if (!server.listen(static_cast<uint16_t>(ctx.proxy_port), error)) return fail(error);

    BackendProcess backend(log);
    if (!backend.start(ctx, probe, timings, running_, error)) {
        if (!running_.load()) {
            log.info("stopped during startup");
            return 0;
        }
        return fail(error);
    }

    std::atomic<bool> accepting{true};
    std::thread server_thread([&server, &accepting] { server.run(accepting); });

    log.info("proxy listening on 127.0.0.1:", ctx.proxy_port, ", backend on 127.0.0.1:", ctx.backend_port,
             ", backend config ", ctx.active_config_path);
    notifier.ready();

    bool backend_down = false;
    bool restart_pending = false;
    int retry_delay_ms = 0;
    Clock::time_point next_start_attempt{};

    while (running_.load()) {
        std::this_thread::sleep_for(milliseconds(250));

        if (const auto exit = backend.poll_exit()) {
            // Back off while the backend keeps crashing soon after starting.
            retry_delay_ms = backend.last_uptime() < std::chrono::seconds(60)
                ? std::clamp(retry_delay_ms * 2, 1000, kMaxRetryDelayMs)
                : 1000;
            log.error(*exit, "; restarting it in ", retry_delay_ms, " ms");
            backend_down = true;
            restart_pending = false;
            next_start_attempt = Clock::now() + milliseconds(retry_delay_ms);
        }

        auto stamps = watched_file_stamps();
        if (reload_requested_.exchange(false) || stamps != watched) {
            watched = std::move(stamps);
            RuntimeContext next;
            if (!build_runtime_context(next, self_path_, error)) {
                log.error("configuration reload failed; keeping the current configuration: ", error);
            } else {
                const bool restart_needed = next.backend_restart_key != ctx.backend_restart_key;
                if (next.proxy_port != ctx.proxy_port) {
                    if (server.listen(static_cast<uint16_t>(next.proxy_port), error)) {
                        log.info("proxy now listening on 127.0.0.1:", next.proxy_port);
                    } else {
                        log.error(error, "; still listening on 127.0.0.1:", ctx.proxy_port);
                        next.proxy_port = ctx.proxy_port;
                    }
                }
                auto settings = load_proxy_settings(next);
                if (restart_needed && !backend_down) {
                    // Requests keep going to the running backend until it is replaced.
                    settings.backend_port = static_cast<uint16_t>(ctx.backend_port);
                    restart_pending = true;
                }
                server.update_settings(std::move(settings));
                timings = load_timings(next.config);
                probe = load_probe_config(next.config);
                ctx = std::move(next);
                log.info("configuration reloaded", restart_needed ? "; the backend needs a restart" : "");
            }
        }

        if (restart_pending) {
            restart_pending = false;
            // New backend requests wait for the replacement instead of reaching the old backend.
            server.pause_backend();
            const auto deadline = Clock::now() + milliseconds(timings.restart_drain_ms);
            while (running_.load() && server.backend_requests_in_flight() > 0 && Clock::now() < deadline) {
                std::this_thread::sleep_for(milliseconds(100));
            }
            if (!running_.load()) break;
            if (const int in_flight = server.backend_requests_in_flight(); in_flight > 0) {
                log.warn(in_flight, " backend request(s) still running after ", timings.restart_drain_ms,
                         " ms; restarting the backend anyway");
            }
            log.info("restarting the backend to apply the new configuration");
            backend.stop(milliseconds(timings.backend_stop_grace_ms));
            backend_down = true;
            retry_delay_ms = 0;
            next_start_attempt = Clock::now();
        }

        if (backend_down && Clock::now() >= next_start_attempt) {
            if (backend.start(ctx, probe, timings, running_, error)) {
                backend_down = false;
                server.update_settings(load_proxy_settings(ctx));
                server.resume_backend();
            } else if (running_.load()) {
                retry_delay_ms = std::clamp(retry_delay_ms * 2, 1000, kMaxRetryDelayMs);
                log.error(error, "; retrying in ", retry_delay_ms, " ms");
                next_start_attempt = Clock::now() + milliseconds(retry_delay_ms);
            }
        }
    }

    log.info("shutting down");
    accepting.store(false);
    server_thread.join();
    if (const int aborted = server.drain(milliseconds(timings.shutdown_grace_ms)); aborted > 0) {
        log.warn("aborted ", aborted, " request(s) still running after ", timings.shutdown_grace_ms, " ms");
    }
    backend.stop(milliseconds(timings.backend_stop_grace_ms));
    log.info("axproxy stopped");
    return 0;
}

} // namespace axproxy
