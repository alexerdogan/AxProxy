#pragma once

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>

namespace axproxy::test {

inline int& failure_count() {
    static int count = 0;
    return count;
}

inline int finish(const char* name) {
    if (failure_count() > 0) {
        std::cerr << name << ": " << failure_count() << " check(s) failed\n";
        return 1;
    }
    std::cout << name << ": ok\n";
    return 0;
}

// Points HOME at a new empty directory for the rest of the process, so a test
// can never read or change the real ~/.config/axproxy.
class TempHome {
public:
    TempHome() {
        std::string pattern = (std::filesystem::temp_directory_path() / "axproxy-test-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            std::perror("mkdtemp");
            std::exit(1);
        }
        path_ = pattern;
        ::setenv("HOME", path_.c_str(), 1);
    }
    ~TempHome() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempHome(const TempHome&) = delete;
    TempHome& operator=(const TempHome&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

} // namespace axproxy::test

// Unlike assert(), these stay active in release (NDEBUG) builds, so the checked
// expression and its side effects always run.
#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            std::cerr << __FILE__ << ":" << __LINE__ << ": check failed: " << #condition << "\n"; \
            ++::axproxy::test::failure_count();                                                \
        }                                                                                      \
    } while (false)

#define REQUIRE(condition)                                                                          \
    do {                                                                                            \
        if (!(condition)) {                                                                         \
            std::cerr << __FILE__ << ":" << __LINE__ << ": requirement failed: " << #condition << "\n"; \
            std::exit(1);                                                                           \
        }                                                                                           \
    } while (false)
