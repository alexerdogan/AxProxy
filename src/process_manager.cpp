#include "axproxy/process_manager.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace axproxy {

namespace {

int max_fd_hint() {
    rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY && limit.rlim_cur > 0) {
        return static_cast<int>(std::min<rlim_t>(limit.rlim_cur, 1 << 16));
    }
    return 1024;
}

// The functions below run in the forked child: async-signal-safe calls only.
void close_fd_range(unsigned first, unsigned last, int max_fd) {
    if (first > last) return;
#ifdef SYS_close_range
    if (::syscall(SYS_close_range, first, last, 0U) == 0) return;
#endif
    const unsigned limit = std::min(last, static_cast<unsigned>(max_fd));
    for (unsigned fd = first; fd <= limit; ++fd) ::close(static_cast<int>(fd));
}

// Closes every descriptor above 2 except keep_a and keep_b (either may be -1).
void close_fds_except(int keep_a, int keep_b, int max_fd) {
    unsigned next = 3;
    for (const int keep : {std::min(keep_a, keep_b), std::max(keep_a, keep_b)}) {
        if (keep < static_cast<int>(next)) continue;
        close_fd_range(next, static_cast<unsigned>(keep) - 1, max_fd);
        next = static_cast<unsigned>(keep) + 1;
    }
    close_fd_range(next, ~0U, max_fd);
}

} // namespace

pid_t ProcessManager::launch(const LaunchSpec& spec) const {
    // Everything the child touches is prepared before fork: the daemon forks
    // while worker threads run, and allocating in the child could deadlock on a
    // malloc lock that another thread held at fork time.
    std::vector<std::string> storage;
    storage.reserve(spec.args.size() + 1);
    storage.push_back(spec.executable);
    storage.insert(storage.end(), spec.args.begin(), spec.args.end());
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (auto& arg : storage) argv.push_back(arg.data());
    argv.push_back(nullptr);

    const char* output_path = spec.output_path.empty() ? nullptr : spec.output_path.c_str();
    const int max_fd = max_fd_hint();
    const pid_t parent = ::getpid();

    // Carries the exec errno back to the parent; closes itself on a successful exec.
    int status_pipe[2];
    if (::pipe2(status_pipe, O_CLOEXEC) != 0) return -1;

    const pid_t child = ::fork();
    if (child < 0) {
        const int saved = errno;
        ::close(status_pipe[0]);
        ::close(status_pipe[1]);
        errno = saved;
        return -1;
    }

    if (child == 0) {
        ::close(status_pipe[0]);
        if (spec.terminate_with_parent) {
            ::prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (::getppid() != parent) _exit(127);
        }
        if (spec.new_session) ::setsid();
        if (spec.stdin_fd >= 0) {
            if (spec.stdin_fd != STDIN_FILENO) ::dup2(spec.stdin_fd, STDIN_FILENO);
        } else if (spec.stdin_from_devnull) {
            const int fd = ::open("/dev/null", O_RDONLY);
            if (fd >= 0 && fd != STDIN_FILENO) {
                ::dup2(fd, STDIN_FILENO);
                ::close(fd);
            }
        }
        if (output_path != nullptr) {
            const int fd = ::open(output_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
            if (fd >= 0) {
                ::dup2(fd, STDOUT_FILENO);
                ::dup2(fd, STDERR_FILENO);
                if (fd > STDERR_FILENO) ::close(fd);
            }
        }
        if (spec.inherit_fd >= 0) ::fcntl(spec.inherit_fd, F_SETFD, 0);
        close_fds_except(status_pipe[1], spec.inherit_fd, max_fd);

        // Ignored dispositions and the blocked mask survive exec; give the child defaults.
        ::signal(SIGPIPE, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        ::sigprocmask(SIG_SETMASK, &none, nullptr);

        ::execvp(argv[0], argv.data());
        const int exec_errno = errno;
        ssize_t ignored = ::write(status_pipe[1], &exec_errno, sizeof(exec_errno));
        (void)ignored;
        _exit(127);
    }

    ::close(status_pipe[1]);
    int child_errno = 0;
    ssize_t n = 0;
    do {
        n = ::read(status_pipe[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    ::close(status_pipe[0]);

    if (n == static_cast<ssize_t>(sizeof(child_errno))) {
        while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
        errno = child_errno;
        return -1;
    }
    return child;
}

bool ProcessManager::terminate(pid_t pid) const {
    if (pid <= 0) return false;
    return ::kill(pid, SIGTERM) == 0;
}

bool ProcessManager::is_running(pid_t pid) const {
    if (pid <= 0) return false;
    return ::kill(pid, 0) == 0 || errno == EPERM;
}

std::optional<int> ProcessManager::try_reap(pid_t pid) {
    if (pid <= 0) return -1;
    int status = 0;
    pid_t result = 0;
    do {
        result = ::waitpid(pid, &status, WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result == pid) return status;
    if (result < 0) return -1;
    return std::nullopt;
}

bool ProcessManager::stop_child(pid_t pid, std::chrono::milliseconds grace) {
    if (pid <= 0 || try_reap(pid).has_value()) return true;
    ::kill(pid, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + grace;
    while (std::chrono::steady_clock::now() < deadline) {
        if (try_reap(pid).has_value()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::kill(pid, SIGKILL);
    while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    return false;
}

std::string ProcessManager::describe_exit(int wait_status) {
    if (wait_status < 0) return "exit status unknown";
    if (WIFEXITED(wait_status)) return "exit code " + std::to_string(WEXITSTATUS(wait_status));
    if (WIFSIGNALED(wait_status)) {
        const int sig = WTERMSIG(wait_status);
        const char* name = ::strsignal(sig);
        return "killed by signal " + std::to_string(sig) + (name ? std::string(" (") + name + ")" : std::string());
    }
    return "wait status " + std::to_string(wait_status);
}

} // namespace axproxy
