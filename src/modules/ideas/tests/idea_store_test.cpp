#include "core/db/database.hpp"
#include "ideas.hpp"

#include "support/schema.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

using latibot::events::idea;
using latibot::events::idea_filter;
using latibot::events::idea_status;
using latibot::events::idea_store;

namespace {

constexpr dpp::snowflake guild{1000};
constexpr dpp::snowflake other_guild{2000};

struct store_fixture {
    latibot::db::database db{":memory:"};
    idea_store store{db};

    store_fixture() {
        latibot::testing::create_schema(db);
        latibot::db::apply_schema(db, latibot::events::ideas_schema());
    }
};

auto at(std::int64_t seconds) -> std::chrono::sys_seconds {
    return std::chrono::sys_seconds{std::chrono::seconds{seconds}};
}

auto suggestion(std::string text, dpp::snowflake in = guild) -> idea {
    return {.id = 0,
            .guild_id = in,
            .author_id = dpp::snowflake{42},
            .author_name = "Lati",
            .text = std::move(text),
            .status = idea_status::open,
            .note = {},
            .created_at = at(1'800'000'000),
            .updated_at = {}};
}

} // namespace

TEST_CASE("an idea comes back as it went in, open and unchanged", "[ideas]") {
    store_fixture fixture;
    const std::int64_t id = fixture.store.add(suggestion("play a sound when someone joins"));
    REQUIRE(id > 0);

    const auto read = fixture.store.find(id, guild);
    REQUIRE(read);
    CHECK(read->id == id);
    CHECK(read->author_id == dpp::snowflake{42});
    CHECK(read->author_name == "Lati");
    CHECK(read->text == "play a sound when someone joins");
    CHECK(read->status == idea_status::open);
    CHECK(read->note.empty());
    CHECK(read->created_at == at(1'800'000'000));
    CHECK(read->updated_at == read->created_at);
}

TEST_CASE("another server's ideas cannot be read, changed or removed", "[ideas]") {
    store_fixture fixture;
    const std::int64_t id = fixture.store.add(suggestion("theirs", other_guild));

    CHECK_FALSE(fixture.store.find(id, guild));
    CHECK(fixture.store.list(guild, idea_filter::all).empty());

    idea changed = *fixture.store.find(id, other_guild);
    changed.guild_id = guild;
    changed.status = idea_status::done;
    CHECK_FALSE(fixture.store.update(changed, at(1'800'000'100)));
    CHECK_FALSE(fixture.store.remove(id, guild));
    CHECK(fixture.store.find(id, other_guild)->status == idea_status::open);
}

TEST_CASE("an update keeps the status, note and text, and when it happened", "[ideas]") {
    store_fixture fixture;
    const std::int64_t id = fixture.store.add(suggestion("a thing"));

    idea changed = *fixture.store.find(id, guild);
    changed.status = idea_status::declined;
    changed.note = "already does this";
    changed.text = "a better thing";
    REQUIRE(fixture.store.update(changed, at(1'800'000'500)));

    const idea read = *fixture.store.find(id, guild);
    CHECK(read.status == idea_status::declined);
    CHECK(read.note == "already does this");
    CHECK(read.text == "a better thing");
    CHECK(read.created_at == at(1'800'000'000));
    CHECK(read.updated_at == at(1'800'000'500));
}

TEST_CASE("a list shows what its filter asks for, oldest first", "[ideas]") {
    store_fixture fixture;
    const auto add = [&](std::string text, idea_status status) {
        const std::int64_t id = fixture.store.add(suggestion(std::move(text)));
        idea changed = *fixture.store.find(id, guild);
        changed.status = status;
        fixture.store.update(changed, at(1'800'000'001));
        return id;
    };
    const std::int64_t open = add("one", idea_status::open);
    const std::int64_t planned = add("two", idea_status::planned);
    const std::int64_t done = add("three", idea_status::done);
    const std::int64_t declined = add("four", idea_status::declined);

    const auto ids = [&](idea_filter filter) {
        std::vector<std::int64_t> found;
        for (const idea& each : fixture.store.list(guild, filter)) {
            found.push_back(each.id);
        }
        return found;
    };
    CHECK(ids(idea_filter::active) == std::vector{open, planned});
    CHECK(ids(idea_filter::open) == std::vector{open});
    CHECK(ids(idea_filter::planned) == std::vector{planned});
    CHECK(ids(idea_filter::done) == std::vector{done});
    CHECK(ids(idea_filter::declined) == std::vector{declined});
    CHECK(ids(idea_filter::all) == std::vector{open, planned, done, declined});

    CHECK(fixture.store.counts(guild) == latibot::events::idea_counts{1, 1, 1, 1});
    CHECK(fixture.store.counts(other_guild) == latibot::events::idea_counts{});
}

TEST_CASE("a removed idea is gone", "[ideas]") {
    store_fixture fixture;
    const std::int64_t id = fixture.store.add(suggestion("short lived"));

    CHECK(fixture.store.remove(id, guild));
    CHECK_FALSE(fixture.store.find(id, guild));
    CHECK_FALSE(fixture.store.remove(id, guild));
}

TEST_CASE("statuses and filters read back from their names, in any case", "[ideas]") {
    for (const idea_status status : latibot::events::every_idea_status) {
        CHECK(latibot::events::parse_idea_status(latibot::events::to_string(status)) == status);
    }
    for (const idea_filter filter : latibot::events::every_idea_filter) {
        CHECK(latibot::events::parse_idea_filter(latibot::events::to_string(filter)) == filter);
    }
    CHECK(latibot::events::parse_idea_status(" Planned ") == idea_status::planned);
    CHECK_FALSE(latibot::events::parse_idea_status("maybe"));
    CHECK_FALSE(latibot::events::parse_idea_filter(""));
}
