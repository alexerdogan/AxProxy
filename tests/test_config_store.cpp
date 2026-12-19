#include "axproxy/config_store.hpp"
#include "axproxy/paths.hpp"
#include "axproxy/string_utils.hpp"
#include "test_support.hpp"

#include <filesystem>
#include <fstream>
#include <sys/stat.h>

int main() {
    using axproxy::ConfigStore;
    axproxy::test::TempHome home;
    REQUIRE(axproxy::starts_with(axproxy::runtime_config_path().string(), home.path().string()));

    {
        ConfigStore store;
        CHECK(store.load());
        CHECK(store.all().empty());
        store.set("test.key", "value1");
        store.set("flag.on", "yes");
        store.set("flag.off", "Off");
        store.set("num", " 42 ");
        store.set("num.bad", "42x");
        store.set("with.equals", "a=b=c");
        REQUIRE(store.save());
    }

    struct stat st{};
    REQUIRE(::stat(axproxy::runtime_config_path().c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    int leftovers = 0;
    for (const auto& entry : std::filesystem::directory_iterator(axproxy::config_dir())) {
        if (entry.path().filename().string().rfind(".runtime.conf.", 0) == 0) ++leftovers;
    }
    CHECK(leftovers == 0);

    ConfigStore reloaded;
    CHECK(reloaded.load());
    CHECK(reloaded.get("test.key") == "value1");
    CHECK(reloaded.get("with.equals") == "a=b=c");
    CHECK(reloaded.get("missing", "fallback") == "fallback");
    CHECK(reloaded.get_bool("flag.on", false));
    CHECK(!reloaded.get_bool("flag.off", true));
    CHECK(reloaded.get_bool("test.key", true));
    CHECK(!reloaded.get_bool("missing", false));
    CHECK(reloaded.get_int("num", 7, 0, 100) == 42);
    CHECK(reloaded.get_int("num", 7, 0, 10) == 7);
    CHECK(reloaded.get_int("num.bad", 7, 0, 100) == 7);
    CHECK(reloaded.get_int("missing", 7, 0, 100) == 7);

    CHECK(reloaded.has("test.key"));
    CHECK(reloaded.erase("test.key"));
    CHECK(!reloaded.erase("test.key"));
    REQUIRE(reloaded.save());

    {
        std::ofstream out(axproxy::runtime_config_path(), std::ios::app);
        out << "# comment\nline-without-separator\n";
    }
    ConfigStore third;
    CHECK(third.load());
    CHECK(!third.has("test.key"));
    CHECK(third.all().size() == 5);

    const auto key1 = ConfigStore::generate_local_api_key();
    const auto key2 = ConfigStore::generate_local_api_key();
    CHECK(key1.size() == 36 && axproxy::starts_with(key1, "axp_"));
    CHECK(key1 != key2);

    return axproxy::test::finish("test_config_store");
}
