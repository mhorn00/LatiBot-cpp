// RCON's packets (src/modules/minecraft/docs/Minecraft.md §5.3).

#include "rcon.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace latibot::minecraft;

TEST_CASE("a packet is its length, id, type, body and two zero bytes, little-endian", "[minecraft]") {
    const std::string wire = encode_rcon({.id = 1, .type = rcon_types::login, .body = "pw"});
    REQUIRE(wire.size() == 4 + 4 + 4 + 2 + 2);
    // 12 = id + type + "pw" + the two zeros.
    CHECK(wire.substr(0, 4) == std::string("\x0C\x00\x00\x00", 4));
    CHECK(wire.substr(4, 4) == std::string("\x01\x00\x00\x00", 4));
    CHECK(wire.substr(8, 4) == std::string("\x03\x00\x00\x00", 4));
    CHECK(wire.substr(12, 2) == "pw");
    CHECK(wire.substr(14) == std::string("\0\0", 2));
}

TEST_CASE("a packet reads back as it was written", "[minecraft]") {
    const rcon_packet sent{.id = -1, .type = rcon_types::response, .body = "There are 2 of a max of 20 players online: Steve, Alex"};
    const std::string wire = encode_rcon(sent) + "the next packet";

    const auto read = decode_rcon(wire);
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK((*read)->packet.id == -1);
    CHECK((*read)->packet.type == rcon_types::response);
    CHECK((*read)->packet.body == sent.body);
    CHECK((*read)->used == wire.size() - std::string("the next packet").size());
}

TEST_CASE("a packet still arriving is nothing yet, and one that can't be a packet is an error", "[minecraft]") {
    const std::string wire = encode_rcon({.id = 2, .type = rcon_types::command, .body = "list"});
    for (std::size_t cut = 0; cut < wire.size(); ++cut) {
        const auto read = decode_rcon(std::string_view(wire).substr(0, cut));
        REQUIRE(read.has_value());
        CHECK_FALSE(read->has_value());
    }
    CHECK_FALSE(decode_rcon(std::string("\x02\x00\x00\x00", 4) + std::string(8, '\0')).has_value());
    CHECK_FALSE(decode_rcon(std::string("\xFF\xFF\xFF\x7F", 4)).has_value());
}

TEST_CASE("an address is a host and a port", "[minecraft]") {
    const auto read = parse_endpoint("192.168.1.54:25575");
    REQUIRE(read.has_value());
    CHECK(read->host == "192.168.1.54");
    CHECK(read->port == 25575);
    CHECK_FALSE(parse_endpoint("").has_value());
    CHECK_FALSE(parse_endpoint("192.168.1.54").has_value());
    CHECK_FALSE(parse_endpoint(":25575").has_value());
    CHECK_FALSE(parse_endpoint("host:0").has_value());
    CHECK_FALSE(parse_endpoint("host:70000").has_value());
    CHECK_FALSE(parse_endpoint("host:25575x").has_value());
}

TEST_CASE("the output loses Minecraft's formatting codes", "[minecraft]") {
    CHECK(strip_formatting("\xC2\xA7"
                           "6There are \xC2\xA7"
                           "c2\xC2\xA7"
                           "6 players\n") == "There are 2 players");
    CHECK(strip_formatting("plain") == "plain");
    CHECK(strip_formatting("ends in \xC2\xA7") == "ends in");
}
