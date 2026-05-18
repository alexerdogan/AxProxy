#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    namespace fs = std::filesystem;

    const std::vector<std::string> tests = {
        "test_config_store",
        "test_auth_store",
        "test_thinking_proxy_logic",
        "test_config_composer",
        "test_config_composer_validation",
        "test_auth_command_runner",
        "test_backend_probe",
        "test_http_and_utils"
    };

    fs::path bin_dir = fs::current_path();
    if (argc > 0 && argv[0]) {
        fs::path self(argv[0]);
        if (self.has_parent_path()) {
            bin_dir = fs::absolute(self.parent_path());
        }
    }

    int failures = 0;
    for (const auto& test : tests) {
        std::cout << "[RUN] " << test << std::endl;
        const auto command = std::string("cd \"") + bin_dir.string() + "\" && ./" + test;
        const int rc = std::system(command.c_str());
        if (rc != 0) {
            std::cerr << "[FAIL] " << test << " (exit=" << rc << ")" << std::endl;
            ++failures;
        } else {
            std::cout << "[PASS] " << test << std::endl;
        }
    }

    if (failures > 0) {
        std::cerr << failures << " test executable(s) failed" << std::endl;
        return 1;
    }

    std::cout << "all test executables passed" << std::endl;
    return 0;
}
