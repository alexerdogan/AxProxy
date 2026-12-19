#include "axproxy/auth_store.hpp"
#include "axproxy/paths.hpp"
#include "test_support.hpp"

#include <filesystem>
#include <iostream>
#include <sys/stat.h>

int main() {
    using namespace axproxy;
    axproxy::test::TempHome home;

    AuthStore store;
    store.load();

    store.upsert(AuthAccount{"claude", "a1", "t1", false});
    store.upsert(AuthAccount{"claude", "a2", "t2", false});
    store.upsert(AuthAccount{"claude", "a3", "t3", true});
    if (!store.save()) {
        std::cerr << "save failed\n";
        return 1;
    }
    struct stat st{};
    if (::stat(auth_db_path().c_str(), &st) != 0 || (st.st_mode & 0777) != 0600) {
        std::cerr << "auth.db is not private (0600)\n";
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

    // Cursor persistence: rotation must continue across separate AuthStore
    // instances (as happens across CLI invocations), not restart each time.
    std::filesystem::remove(auth_db_path());
    std::filesystem::remove(auth_cursor_path());
    {
        AuthStore seed;
        seed.load();
        seed.upsert(AuthAccount{"codex", "c1", "t1", false});
        seed.upsert(AuthAccount{"codex", "c2", "t2", false});
        if (!seed.save()) { std::cerr << "seed save failed\n"; return 1; }
    }
    std::string first, second;
    {
        AuthStore s1;
        s1.load();
        auto sel = s1.next_active("codex");
        if (!sel) { std::cerr << "persist: no selection s1\n"; return 1; }
        first = sel->label;
    }
    {
        AuthStore s2;
        s2.load();
        auto sel = s2.next_active("codex");
        if (!sel) { std::cerr << "persist: no selection s2\n"; return 1; }
        second = sel->label;
    }
    if (first == second) {
        std::cerr << "cursor not persisted across instances (got " << first << " twice)\n";
        return 1;
    }

    std::cout << "ok\n";
    return 0;
}
