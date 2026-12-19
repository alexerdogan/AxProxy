#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

// Runs every unit test executable from the build directory. CMake supplies the
// list (AXPROXY_UNIT_TESTS), so it always matches the registered tests.
int main(int argc, char** argv) {
    namespace fs = std::filesystem;

    std::vector<std::string> tests;
    std::istringstream list(AXPROXY_UNIT_TESTS);
    for (std::string name; std::getline(list, name, ',');) {
        if (!name.empty()) tests.push_back(name);
    }

    fs::path bin_dir = fs::current_path();
    if (argc > 0 && argv[0]) {
        fs::path self(argv[0]);
        if (self.has_parent_path()) bin_dir = fs::absolute(self.parent_path());
    }

    int failures = 0;
    for (const auto& test : tests) {
        std::cout << "[RUN] " << test << std::endl;
        const auto command = "\"" + (bin_dir / test).string() + "\"";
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
    std::cout << "all " << tests.size() << " test executables passed" << std::endl;
    return 0;
}
