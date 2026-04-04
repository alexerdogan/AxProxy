#include "axproxy/auth_store.hpp"
#include "axproxy/paths.hpp"

#include <filesystem>
#include <iostream>

int main() {
    using namespace axproxy;

    std::filesystem::remove(auth_db_path());

    AuthStore store;
    store.load();

    store.upsert(AuthAccount{"claude", "a1", "t1", false});
    store.upsert(AuthAccount{"claude", "a2", "t2", false});
    store.upsert(AuthAccount{"claude", "a3", "t3", true});
    if (!store.save()) {
        std::cerr << "save failed\n";
        return 1;
    }

    AuthStore reload;
    reload.load();

    auto n1 = reload.next_active("claude");
    auto n2 = reload.next_active("claude");
    auto n3 = reload.next_active("claude");

    if (!n1 || !n2 || !n3) {
        std::cerr << "round robin failed\n";
        return 1;
    }

    if (n1->label == "a3" || n2->label == "a3" || n3->label == "a3") {
        std::cerr << "disabled account was selected\n";
        return 1;
    }

    if (!reload.set_disabled("claude", "a1", true)) {
        std::cerr << "disable failed\n";
        return 1;
    }

    auto only = reload.next_active("claude");
    if (!only || only->label != "a2") {
        std::cerr << "expected only a2 active\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
