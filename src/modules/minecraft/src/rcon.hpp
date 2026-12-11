#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace latibot::minecraft {

// RCON (src/modules/minecraft/docs/Minecraft.md §5.3): Source's remote
// console protocol, which Minecraft speaks. Each packet is a little-endian
// length, then a request id, a type, the body, and two zero bytes.

namespace rcon_types {
inline constexpr std::int32_t response = 0;
inline constexpr std::int32_t command = 2;
inline constexpr std::int32_t login = 3;
/// A type the server doesn't know, which it answers "Unknown request" to.
/// Sent after a command, its answer marks where the command's output ends,
/// however many packets that output took.
inline constexpr std::int32_t end_marker = 200;
} // namespace rcon_types

struct rcon_packet {
    std::int32_t id = 0;
    std::int32_t type = 0;
    std::string body;
};

/// A packet as it goes on the wire.
[[nodiscard]] auto encode_rcon(const rcon_packet& packet) -> std::string;

/// What reading a packet from the start of a buffer gave.
struct rcon_read {
    rcon_packet packet;
    /// How many bytes of the buffer it took.
    std::size_t used = 0;
};

/// The first packet in `buffer`: nothing while it is incomplete, or an error
/// when what's there can't be a packet.
[[nodiscard]] auto decode_rcon(std::string_view buffer) -> std::expected<std::optional<rcon_read>, std::string>;

/// A host and port, from "host:port".
struct rcon_endpoint {
    std::string host;
    int port = 0;
};

[[nodiscard]] auto parse_endpoint(std::string_view address) -> std::optional<rcon_endpoint>;

/// The output with Minecraft's § formatting codes taken out, and the spaces
/// at its ends.
[[nodiscard]] auto strip_formatting(std::string_view text) -> std::string;

/// Runs one console command: connects, logs in, sends it, reads all it
/// says, and disconnects. Blocks, for at most `timeout` in all; run it off
/// Discord's threads. The error says why, for whoever ran it.
[[nodiscard]] auto run_rcon(const rcon_endpoint& where, const std::string& password, std::string_view command, std::chrono::seconds timeout)
    -> std::expected<std::string, std::string>;

} // namespace latibot::minecraft
