// What the module keeps: jobs, who is blocked, and the caps
// (src/modules/imagegen/docs/Image_Generation.md §6).

#include "store.hpp"

#include "core/db/database.hpp"
#include "core/db/schema_versions.hpp"

#include "support/schema.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <variant>

using namespace latibot::imagegen;
using namespace std::chrono_literals;

namespace {

constexpr dpp::snowflake guild{1000};
constexpr dpp::snowflake alice{1};
constexpr dpp::snowflake bob{2};

struct store_fixture {
    latibot::db::database db{":memory:"};
    job_store jobs{db};
    block_store blocks{db};
    cap_store caps{db};

    store_fixture() {
        latibot::testing::create_schema(db);
        latibot::db::apply_schema(db, {.module = "imagegen", .steps = imagegen_steps()});
    }
};

auto at(std::int64_t seconds) -> std::chrono::sys_seconds {
    return std::chrono::sys_seconds{std::chrono::seconds{seconds}};
}

auto asked(dpp::snowflake by, std::string prompt = "a cat") -> image_job {
    image_job job;
    job.guild_id = guild;
    job.channel_id = dpp::snowflake{50};
    job.user_id = by;
    job.model = "zimage-turbo";
    job.shape = "square";
    job.prompt = std::move(prompt);
    return job;
}

auto reserve(job_store& jobs, dpp::snowflake by, const caps& limits, std::chrono::sys_seconds now) -> std::variant<reserved, over_cap> {
    return jobs.reserve(asked(by), limits, now);
}

/// A job that is finished, so it no longer counts as being made.
auto finish(job_store& jobs, std::int64_t id, std::string state, bool counts, std::chrono::sys_seconds now) -> void {
    image_job job = *jobs.find(id);
    job.state = std::move(state);
    job.counts = counts;
    jobs.update(job, now);
}

} // namespace

TEST_CASE("the caps are ten an hour and two at once until a server sets its own", "[imagegen]") {
    const caps limits = effective_caps({}, {});
    CHECK_FALSE(limits.per_minute.has_value());
    CHECK(limits.per_hour == 10);
    CHECK_FALSE(limits.per_day.has_value());
    CHECK(limits.at_once == 2);

    // A person's over the server's, and 0 is no limit.
    const caps set = effective_caps({.per_minute = 3, .per_hour = 0}, {.per_minute = 1});
    CHECK(set.per_minute == 1);
    CHECK_FALSE(set.per_hour.has_value());
}

TEST_CASE("a cap is checked and the job written down together", "[imagegen]") {
    store_fixture test;
    const caps two_an_hour{.per_minute = std::nullopt, .per_hour = 2, .per_day = std::nullopt, .at_once = std::nullopt};

    const auto first = reserve(test.jobs, alice, two_an_hour, at(1000));
    REQUIRE(std::holds_alternative<reserved>(first));
    const std::int64_t id = std::get<reserved>(first).id;
    CHECK(test.jobs.find(id)->state == submitting);

    REQUIRE(std::holds_alternative<reserved>(reserve(test.jobs, alice, two_an_hour, at(1100))));
    const auto third = reserve(test.jobs, alice, two_an_hour, at(1200));
    REQUIRE(std::holds_alternative<over_cap>(third));
    CHECK(std::get<over_cap>(third).window == "hour");
    // Free again an hour after the first.
    CHECK(std::get<over_cap>(third).free_at == at(1000 + 3600));

    // Somebody else's are theirs.
    CHECK(std::holds_alternative<reserved>(reserve(test.jobs, bob, two_an_hour, at(1200))));

    // A refund gives the slot back.
    finish(test.jobs, id, "failed", false, at(1200));
    CHECK(std::holds_alternative<reserved>(reserve(test.jobs, alice, two_an_hour, at(1300))));

    // An hour on, the window has moved past them.
    CHECK(test.jobs.counted_since(guild, alice, at(1300 - 3600)) == 2);
    CHECK(std::holds_alternative<reserved>(reserve(test.jobs, alice, two_an_hour, at(1100 + 3601))));
}

TEST_CASE("only so many are made at once, and a finished one makes room", "[imagegen]") {
    store_fixture test;
    const caps two_at_once{.per_minute = std::nullopt, .per_hour = std::nullopt, .per_day = std::nullopt, .at_once = 2};

    const std::int64_t first = std::get<reserved>(reserve(test.jobs, alice, two_at_once, at(1))).id;
    const std::int64_t second = std::get<reserved>(reserve(test.jobs, alice, two_at_once, at(2))).id;
    test.jobs.taken(second, "laptop-2", at(2));
    CHECK(test.jobs.find(second)->state == "filtering");
    CHECK(test.jobs.find_job("laptop-2")->id == second);

    const auto third = reserve(test.jobs, alice, two_at_once, at(3));
    REQUIRE(std::holds_alternative<over_cap>(third));
    CHECK(std::get<over_cap>(third).window == "at once");

    finish(test.jobs, first, "done", true, at(4));
    CHECK(std::holds_alternative<reserved>(reserve(test.jobs, alice, two_at_once, at(5))));

    // A held image isn't being made any more either.
    finish(test.jobs, second, "held", false, at(6));
    CHECK(test.jobs.held(at(0)).size() == 1);
    CHECK(test.jobs.held(at(10)).empty());
    CHECK(std::holds_alternative<reserved>(reserve(test.jobs, alice, two_at_once, at(7))));
}

TEST_CASE("what is pending, what the gallery shows, and what a refusal forgets", "[imagegen]") {
    store_fixture test;
    const caps none{};
    const std::int64_t made = std::get<reserved>(reserve(test.jobs, alice, none, at(1))).id;
    const std::int64_t refused = std::get<reserved>(reserve(test.jobs, alice, none, at(2))).id;
    const std::int64_t waiting = std::get<reserved>(reserve(test.jobs, bob, none, at(3))).id;

    finish(test.jobs, made, "done", true, at(4));
    test.jobs.set_reply(made, dpp::snowflake{777});
    test.jobs.forget(refused);
    test.jobs.taken(waiting, "laptop-3", at(5));

    CHECK_FALSE(test.jobs.find(refused).has_value());
    REQUIRE(test.jobs.pending().size() == 1);
    CHECK(test.jobs.pending().front().id == waiting);

    REQUIRE(test.jobs.gallery(guild, std::nullopt).size() == 1);
    CHECK(test.jobs.gallery(guild, std::nullopt).front().reply_message_id == dpp::snowflake{777});
    CHECK(test.jobs.gallery(guild, bob).empty());
    CHECK(test.jobs.gallery(dpp::snowflake{9}, std::nullopt).empty());

    test.jobs.add_note(made, dpp::snowflake{60}, dpp::snowflake{61});
    test.jobs.add_note(made, dpp::snowflake{60}, dpp::snowflake{61});
    CHECK(test.jobs.notes(made).size() == 1);
}

TEST_CASE("the blacklist and the caps a server sets", "[imagegen]") {
    store_fixture test;
    CHECK(test.blocks.add(guild, alice, bob, at(1)));
    CHECK_FALSE(test.blocks.add(guild, alice, bob, at(2)));
    CHECK(test.blocks.blocks(guild, alice));
    CHECK_FALSE(test.blocks.blocks(dpp::snowflake{9}, alice));
    CHECK(test.blocks.list(guild) == std::vector<dpp::snowflake>{alice});
    CHECK(test.blocks.remove(guild, alice));
    CHECK_FALSE(test.blocks.remove(guild, alice));

    // Each set changes only what it names.
    test.caps.set(guild, dpp::snowflake{}, {.per_hour = 5});
    test.caps.set(guild, dpp::snowflake{}, {.per_day = 20});
    CHECK(test.caps.get(guild, dpp::snowflake{}) == cap_settings{.per_hour = 5, .per_day = 20});
    test.caps.set(guild, alice, {.per_hour = 0});
    CHECK(test.caps.effective(guild, bob).per_hour == 5);
    CHECK_FALSE(test.caps.effective(guild, alice).per_hour.has_value());
    CHECK(test.caps.effective(guild, alice).per_day == 20);
    CHECK(test.caps.people(guild) == std::vector<dpp::snowflake>{alice});

    CHECK(test.caps.clear(guild, alice));
    CHECK_FALSE(test.caps.clear(guild, alice));
    CHECK(test.caps.effective(guild, alice).per_hour == 5);
}

TEST_CASE("who may ask for NSFW images: the server's setting, and a denial always wins", "[imagegen]") {
    CHECK_FALSE(nsfw_allowed(nsfw_policy::off, std::nullopt));
    CHECK_FALSE(nsfw_allowed(nsfw_policy::off, true));
    CHECK(nsfw_allowed(nsfw_policy::everyone, std::nullopt));
    CHECK(nsfw_allowed(nsfw_policy::everyone, true));
    CHECK_FALSE(nsfw_allowed(nsfw_policy::everyone, false));
    CHECK_FALSE(nsfw_allowed(nsfw_policy::listed, std::nullopt));
    CHECK(nsfw_allowed(nsfw_policy::listed, true));
    CHECK_FALSE(nsfw_allowed(nsfw_policy::listed, false));

    CHECK(parse_nsfw_policy("listed") == nsfw_policy::listed);
    CHECK_FALSE(parse_nsfw_policy("sometimes").has_value());

    store_fixture test;
    nsfw_store people{test.db};
    CHECK_FALSE(people.get(guild, alice).has_value());
    people.set(guild, alice, true);
    people.set(guild, bob, false);
    people.set(guild, alice, false);
    CHECK(people.get(guild, alice) == false);
    CHECK(people.list(guild).size() == 2);
    CHECK(people.reset(guild, alice));
    CHECK_FALSE(people.reset(guild, alice));
    CHECK_FALSE(people.get(dpp::snowflake{9}, bob).has_value());
}

TEST_CASE("a job keeps its mode, and the gallery leaves NSFW ones out unless asked", "[imagegen]") {
    store_fixture test;
    image_job safe = asked(alice, "a cat");
    image_job adult = asked(alice, "something else");
    adult.mode = "nsfw";
    const std::int64_t safe_id = std::get<reserved>(test.jobs.reserve(safe, caps{}, at(1))).id;
    const std::int64_t adult_id = std::get<reserved>(test.jobs.reserve(adult, caps{}, at(2))).id;
    CHECK(test.jobs.find(adult_id)->mode == "nsfw");
    CHECK(is_nsfw(*test.jobs.find(adult_id)));
    finish(test.jobs, safe_id, "done", true, at(3));
    finish(test.jobs, adult_id, "done", true, at(4));

    CHECK(test.jobs.gallery(guild, std::nullopt).size() == 1);
    CHECK(test.jobs.gallery(guild, std::nullopt, true).size() == 2);
    CHECK(test.jobs.gallery(guild, alice, false).size() == 1);
    CHECK(test.jobs.gallery(guild, bob, true).empty());
}
