// When the TLS handshake checks the server's name
// (src/modules/minecraft/docs/Minecraft.md §5.1).

#include "websocket_transport.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace latibot::minecraft;

namespace {
constexpr auto pem = "-----BEGIN CERTIFICATE-----\n...\n-----END CERTIFICATE-----\n";
}

TEST_CASE("a pinned certificate and an IP address skip the name check", "[minecraft]") {
    CHECK_FALSE(checks_server_name("wss://192.168.1.54:25585", pem));
    CHECK_FALSE(checks_server_name("wss://192.168.1.54", pem));
    CHECK_FALSE(checks_server_name("wss://10.0.0.1/path", pem));
    CHECK_FALSE(checks_server_name("wss://[fd00::54]:25585", pem));
}

TEST_CASE("a DNS name is always checked", "[minecraft]") {
    CHECK(checks_server_name("wss://minecraft.home.example:25585", pem));
    CHECK(checks_server_name("wss://192.168.1.54.example:25585", pem));
    CHECK(checks_server_name("wss://1.2.3:25585", pem));
    CHECK(checks_server_name("wss://256.1.1.1:25585", pem));
}

TEST_CASE("without a pinned certificate the name is always checked", "[minecraft]") {
    CHECK(checks_server_name("wss://192.168.1.54:25585", ""));
    CHECK(checks_server_name("wss://minecraft.home.example:25585", ""));
}
