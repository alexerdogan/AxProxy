#include "axproxy/pid_file.hpp"
#include "axproxy/process_manager.hpp"
#include "test_support.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using axproxy::LaunchSpec;
using axproxy::ProcessManager;

namespace {

std::optional<int> wait_for_exit(pid_t pid, std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (const auto status = ProcessManager::try_reap(pid)) return status;
        std::this_thread::sleep_for(10ms);
    }
    return std::nullopt;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string read_line(int fd) {
    std::string line;
    char c = 0;
    while (::read(fd, &c, 1) == 1) {
        line += c;
        if (c == '\n') break;
    }
    return line;
}

LaunchSpec shell(const std::string& script) {
    LaunchSpec spec;
    spec.executable = "/bin/sh";
    spec.args = {"-c", script};
    return spec;
}

void test_output_and_exit_status(const fs::path& dir) {
    auto spec = shell("echo out; echo err >&2; exit 3");
    spec.output_path = (dir / "output.log").string();
    spec.stdin_from_devnull = true;
    const pid_t pid = ProcessManager{}.launch(spec);
    REQUIRE(pid > 0);
    const auto status = wait_for_exit(pid, 5s);
    REQUIRE(status.has_value());
    CHECK(ProcessManager::describe_exit(*status) == "exit code 3");
    CHECK(read_file(dir / "output.log") == "out\nerr\n");
    CHECK(ProcessManager::try_reap(pid) == -1);
}

void test_exec_failure_sets_errno() {
    LaunchSpec spec;
    spec.executable = "/nonexistent/axproxy-test-program";
    errno = 0;
    CHECK(ProcessManager{}.launch(spec) == -1);
    CHECK(errno == ENOENT);
}

void test_descriptors(const fs::path& dir) {
    int inherited[2];
    REQUIRE(::pipe2(inherited, O_CLOEXEC) == 0);
    int other[2];
    REQUIRE(::pipe(other) == 0);  // not close-on-exec, yet it must not reach the child
    int input[2];
    REQUIRE(::pipe2(input, O_CLOEXEC) == 0);

    auto spec = shell("echo hello >&" + std::to_string(inherited[1]) + "; " +
                      "if [ -e /proc/$$/fd/" + std::to_string(other[1]) + " ]; then echo leaked; else echo closed; fi; cat");
    spec.output_path = (dir / "fds.log").string();
    spec.inherit_fd = inherited[1];
    spec.stdin_fd = input[0];
    const pid_t pid = ProcessManager{}.launch(spec);
    REQUIRE(pid > 0);
    ::close(inherited[1]);
    ::close(other[1]);
    ::close(input[0]);
    REQUIRE(::write(input[1], "typed\n", 6) == 6);
    ::close(input[1]);

    CHECK(read_line(inherited[0]) == "hello\n");
    const auto status = wait_for_exit(pid, 5s);
    CHECK(status.has_value() && ProcessManager::describe_exit(*status) == "exit code 0");
    CHECK(read_file(dir / "fds.log") == "closed\ntyped\n");
    ::close(inherited[0]);
    ::close(other[0]);
}

void test_stop_child_escalates_to_sigkill() {
    int ready[2];
    REQUIRE(::pipe2(ready, O_CLOEXEC) == 0);
    auto spec = shell("trap '' TERM; echo ready >&" + std::to_string(ready[1]) + "; exec sleep 30");
    spec.inherit_fd = ready[1];
    const pid_t pid = ProcessManager{}.launch(spec);
    REQUIRE(pid > 0);
    ::close(ready[1]);
    REQUIRE(read_line(ready[0]) == "ready\n");
    ::close(ready[0]);

    const auto start = Clock::now();
    CHECK(!ProcessManager::stop_child(pid, 300ms));
    const auto elapsed = Clock::now() - start;
    CHECK(elapsed >= 300ms && elapsed < 3s);
    CHECK(ProcessManager::try_reap(pid) == -1);
}

void test_stop_child_graceful() {
    const pid_t pid = ProcessManager{}.launch(shell("exec sleep 30"));
    REQUIRE(pid > 0);
    const auto start = Clock::now();
    CHECK(ProcessManager::stop_child(pid, 5s));
    CHECK(Clock::now() - start < 2s);
}

void test_child_terminated_with_launching_thread() {
    pid_t pid = -1;
    std::thread([&pid] {
        auto spec = shell("exec sleep 30");
        spec.terminate_with_parent = true;
        pid = ProcessManager{}.launch(spec);
    }).join();
    REQUIRE(pid > 0);
    const auto status = wait_for_exit(pid, 5s);
    if (!status) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
    }
    CHECK(status.has_value() && WIFSIGNALED(*status) && WTERMSIG(*status) == SIGTERM);
}

void test_pid_file_lock(const fs::path& dir) {
    const fs::path path = dir / "lock.pid";
    auto status = axproxy::query_daemon_status(path);
    CHECK(!status.running && !status.stale_file && status.pid == 0);

    axproxy::PidFileLock first(path);
    pid_t holder = -1;
    std::string error;
    REQUIRE(first.acquire(holder, error));
    CHECK(read_file(path) == std::to_string(::getpid()) + "\n");
    status = axproxy::query_daemon_status(path);
    CHECK(status.running && status.pid == ::getpid());

    axproxy::PidFileLock second(path);
    CHECK(!second.acquire(holder, error));
    CHECK(holder == ::getpid());
    CHECK(error == "another axproxy daemon is running");

    first.release();
    CHECK(!fs::exists(path));
    status = axproxy::query_daemon_status(path);
    CHECK(!status.running && !status.stale_file);
    CHECK(second.acquire(holder, error));
    second.release();
}

void test_stale_pid_file(const fs::path& dir) {
    const fs::path path = dir / "stale.pid";
    const pid_t gone = ProcessManager{}.launch(shell("exit 0"));
    REQUIRE(gone > 0);
    REQUIRE(wait_for_exit(gone, 5s).has_value());
    {
        std::ofstream out(path);
        out << gone << "\n";
    }

    const auto status = axproxy::query_daemon_status(path);
    CHECK(!status.running && status.stale_file && status.pid == gone);

    axproxy::PidFileLock lock(path);
    pid_t holder = -1;
    std::string error;
    CHECK(lock.acquire(holder, error));
    CHECK(read_file(path) == std::to_string(::getpid()) + "\n");
}

void test_unlocked_daemon_from_older_version(const fs::path& dir) {
    // Older versions wrote the PID file without locking it; their daemon is
    // recognized by its command line ("axproxy ... start").
    const fs::path fake = dir / "axproxy";
    fs::create_symlink("/bin/sh", fake);
    LaunchSpec spec;
    spec.executable = fake.string();
    spec.args = {"-c", "sleep 30; :", "start"};
    spec.new_session = true;
    const pid_t pid = ProcessManager{}.launch(spec);
    REQUIRE(pid > 0);

    const fs::path path = dir / "legacy.pid";
    {
        std::ofstream out(path);
        out << pid << "\n";
    }
    const auto status = axproxy::query_daemon_status(path);
    CHECK(status.running && status.pid == pid);

    axproxy::PidFileLock lock(path);
    pid_t holder = 0;
    std::string error;
    CHECK(!lock.acquire(holder, error));
    CHECK(holder == pid);
    CHECK(error.find("older version") != std::string::npos);

    ::kill(-pid, SIGKILL);  // the shell and its sleep
    ::waitpid(pid, nullptr, 0);
}

} // namespace

int main() {
    axproxy::test::TempHome home;
    const fs::path dir = home.path();
    test_output_and_exit_status(dir);
    test_exec_failure_sets_errno();
    test_descriptors(dir);
    test_stop_child_escalates_to_sigkill();
    test_stop_child_graceful();
    test_child_terminated_with_launching_thread();
    test_pid_file_lock(dir);
    test_stale_pid_file(dir);
    test_unlocked_daemon_from_older_version(dir);
    return axproxy::test::finish("test_process_and_pid_file");
}
