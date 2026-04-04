#include "axproxy/config_store.hpp"

#include <cstdlib>
#include <iostream>

int main() {
    axproxy::ConfigStore store;
    if (!store.load()) {
        std::cerr << "load failed\n";
        return 1;
    }

    store.set("test.key", "value1");
    if (!store.save()) {
        std::cerr << "save failed\n";
        return 1;
    }

    axproxy::ConfigStore reloaded;
    reloaded.load();
    if (reloaded.get("test.key") != "value1") {
        std::cerr << "unexpected value\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
