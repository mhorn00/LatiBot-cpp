// Linked accounts and watches (src/modules/minecraft/docs/Minecraft.md §3.3, §3.4).

#include "accounts.hpp"

#include "core/db/database.hpp"
#include "core/db/schema_versions.hpp"

#include "support/schema.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace latibot::minecraft;

namespace {

constexpr dpp::snowflake alice{100};
constexpr dpp::snowflake bob{200};
constexpr std::string_view steve_id = "c29b7b1f-ff1e-31fc-9889-ff5d887d66f1";
constexpr std::string_view alex_id = "11111111-2222-3333-4444-555555555555";

struct store_harness {
    latibot::db::database data{":memory:"};
    account_store accounts{data};
    watch_store watches{data};

    store_harness() {
        latibot::testing::create_builtin_schema(data);
        latibot::db::apply_schema(data, {.module = "minecraft", .steps = minecraft_schema()});
    }
};

auto account(dpp::snowflake user, std::string_view id, std::string_view name) -> linked_account {
    return {.user_id = user,
            .uuid = std::string(id),
            .name = std::string(name),
            .linked_at = std::chrono::sys_seconds(std::chrono::seconds{1'765'000'000}),
            .linked_by = user};
}

} // namespace

TEST_CASE("a user may link several accounts, found by name in any case or by id", "[minecraft]") {
    store_harness test;
    CHECK_FALSE(test.accounts.link(account(alice, steve_id, "Steve")).has_value());
    CHECK_FALSE(test.accounts.link(account(alice, alex_id, "Alex")).has_value());

    const auto mine = test.accounts.of(alice);
    REQUIRE(mine.size() == 2);
    CHECK(mine[0].name == "Alex");
    CHECK(mine[1].name == "Steve");
    CHECK(test.accounts.find("STEVE")->uuid == steve_id);
    CHECK(test.accounts.find(steve_id)->name == "Steve");
    CHECK_FALSE(test.accounts.find("Herobrine").has_value());
    CHECK(test.accounts.of(bob).empty());
}

TEST_CASE("an account belongs to one user: linking someone else's says whose it is", "[minecraft]") {
    store_harness test;
    REQUIRE_FALSE(test.accounts.link(account(alice, steve_id, "Steve")).has_value());
    CHECK(test.accounts.link(account(bob, steve_id, "Steve")) == alice);
    CHECK(test.accounts.find("Steve")->user_id == alice);
    // Linking your own again is fine, and takes its new name.
    CHECK_FALSE(test.accounts.link(account(alice, steve_id, "Steve2")).has_value());
    CHECK(test.accounts.find(steve_id)->name == "Steve2");
}

TEST_CASE("unlinking takes only your own, unless nobody's named", "[minecraft]") {
    store_harness test;
    REQUIRE_FALSE(test.accounts.link(account(alice, steve_id, "Steve")).has_value());
    CHECK_FALSE(test.accounts.unlink("Steve", bob).has_value());
    CHECK(test.accounts.find("Steve").has_value());

    const auto removed = test.accounts.unlink("steve", std::nullopt);
    REQUIRE(removed.has_value());
    CHECK(removed->user_id == alice);
    CHECK(test.accounts.all().empty());
}

TEST_CASE("an account seen joining under a new name is renamed", "[minecraft]") {
    store_harness test;
    REQUIRE_FALSE(test.accounts.link(account(alice, steve_id, "Steve")).has_value());
    test.accounts.rename("C29B7B1F-FF1E-31FC-9889-FF5D887D66F1", "Steve_Renamed");
    CHECK(test.accounts.find(steve_id)->name == "Steve_Renamed");
}

TEST_CASE("watches: by name in any case, or anyone", "[minecraft]") {
    store_harness test;
    CHECK(test.watches.add(alice, "Steve"));
    CHECK_FALSE(test.watches.add(alice, "steve"));
    CHECK(test.watches.add(bob, ""));

    CHECK(test.watches.watchers("STEVE") == std::vector<dpp::snowflake>{alice, bob});
    CHECK(test.watches.watchers("Alex") == std::vector<dpp::snowflake>{bob});
    CHECK(test.watches.of(alice) == std::vector<std::string>{"steve"});

    CHECK(test.watches.remove(alice, "Steve"));
    CHECK_FALSE(test.watches.remove(alice, "Steve"));
    CHECK(test.watches.watchers("Steve") == std::vector<dpp::snowflake>{bob});
}
