#include "rcon.hpp"

#include "core/util/text.hpp"

#include <ixwebsocket/IXCancellationRequest.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXSocket.h>
#include <ixwebsocket/IXSocketFactory.h>
#include <ixwebsocket/IXSocketTLSOptions.h>

#include <array>
#include <atomic>
#include <charconv>
#include <format>
#include <memory>

namespace latibot::minecraft {
namespace {

/// The most a packet may say it holds: Minecraft's own limit is 4096 bytes
/// of body each way, and this leaves room.
constexpr std::int32_t longest_packet = 64 * 1024;
/// The id, the type, and the two zero bytes.
constexpr std::int32_t shortest_packet = 10;

auto put_int(std::string& out, std::int32_t value) -> void {
    const auto bits = static_cast<std::uint32_t>(value);
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<char>((bits >> static_cast<unsigned>(shift)) & 0xFFU));
    }
}

auto get_int(std::string_view from) -> std::int32_t {
    std::uint32_t bits = 0;
    for (std::size_t at = 0; at < 4; ++at) {
        bits |= static_cast<std::uint32_t>(static_cast<unsigned char>(from[at])) << (8U * at);
    }
    return static_cast<std::int32_t>(bits);
}

} // namespace

auto encode_rcon(const rcon_packet& packet) -> std::string {
    std::string out;
    out.reserve(packet.body.size() + 14);
    put_int(out, static_cast<std::int32_t>(packet.body.size()) + shortest_packet);
    put_int(out, packet.id);
    put_int(out, packet.type);
    out += packet.body;
    out.push_back('\0');
    out.push_back('\0');
    return out;
}

auto decode_rcon(std::string_view buffer) -> std::expected<std::optional<rcon_read>, std::string> {
    if (buffer.size() < 4) return std::nullopt;
    const std::int32_t length = get_int(buffer);
    if (length < shortest_packet || length > longest_packet) return std::unexpected(std::format("a packet of {} bytes", length));
    const auto whole = static_cast<std::size_t>(length) + 4;
    if (buffer.size() < whole) return std::nullopt;

    rcon_read read;
    read.packet.id = get_int(buffer.substr(4));
    read.packet.type = get_int(buffer.substr(8));
    std::string_view body = buffer.substr(12, static_cast<std::size_t>(length) - 8);
    // The body ends in a zero, and a zero pads the packet.
    while (!body.empty() && body.back() == '\0') {
        body.remove_suffix(1);
    }
    read.packet.body = std::string(body);
    read.used = whole;
    return read;
}

auto parse_endpoint(std::string_view address) -> std::optional<rcon_endpoint> {
    const std::size_t colon = address.rfind(':');
    if (colon == std::string_view::npos || colon == 0) return std::nullopt;
    int port = 0;
    const std::string_view digits = address.substr(colon + 1);
    const auto [stop, error] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
    if (error != std::errc{} || stop != digits.data() + digits.size() || port <= 0 || port > 65535) return std::nullopt;
    return rcon_endpoint{.host = std::string(address.substr(0, colon)), .port = port};
}

auto strip_formatting(std::string_view text) -> std::string {
    // § is C2 A7 in UTF-8, and the code is the one character after it.
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size(); ++at) {
        if (text[at] == '\xC2' && at + 1 < text.size() && text[at + 1] == '\xA7') {
            at += 2;
            continue;
        }
        out.push_back(text[at]);
    }
    return std::string(util::trim(out));
}

auto run_rcon(const rcon_endpoint& where, const std::string& password, std::string_view command, std::chrono::seconds timeout)
    -> std::expected<std::string, std::string> {
    ix::initNetSystem();
    std::atomic<bool> stop{false};
    const ix::CancellationRequest give_up = ix::makeCancellationRequestWithTimeout(static_cast<int>(timeout.count()), stop);

    std::string error;
    const std::unique_ptr<ix::Socket> socket = ix::createSocket(false, -1, error, ix::SocketTLSOptions{});
    if (!socket) return std::unexpected(std::format("couldn't make a socket: {}", error));
    if (!socket->connect(where.host, where.port, error, give_up)) {
        return std::unexpected(std::format("couldn't reach RCON at {}:{}: {}", where.host, where.port, error));
    }

    // ixwebsocket reads exactly as many bytes as it is asked for, so a packet
    // is read as its length, then the rest.
    const auto read_exactly = [&](std::size_t count) -> std::expected<std::string, std::string> {
        const auto [ok, bytes] = socket->readBytes(count, nullptr, nullptr, give_up);
        if (!ok || bytes.size() != count) return std::unexpected(std::string("RCON closed the connection, or took too long"));
        return bytes;
    };
    const auto next_packet = [&]() -> std::expected<rcon_packet, std::string> {
        auto length = read_exactly(4);
        if (!length) return std::unexpected(length.error());
        const std::int32_t size = get_int(*length);
        if (size < shortest_packet || size > longest_packet) return std::unexpected(std::format("RCON sent a packet of {} bytes", size));
        auto rest = read_exactly(static_cast<std::size_t>(size));
        if (!rest) return std::unexpected(rest.error());
        auto read = decode_rcon(*length + *rest);
        if (!read || !read->has_value()) return std::unexpected(std::string("RCON sent something that isn't a packet"));
        return std::move((*read)->packet);
    };

    constexpr std::int32_t login_id = 1;
    constexpr std::int32_t command_id = 2;
    constexpr std::int32_t end_id = 3;

    if (!socket->writeBytes(encode_rcon({.id = login_id, .type = rcon_types::login, .body = password}), give_up)) {
        return std::unexpected(std::string("couldn't send RCON the password"));
    }
    auto login = next_packet();
    if (!login) return std::unexpected(login.error());
    // A wrong password is answered with the id -1.
    if (login->id != login_id) return std::unexpected(std::string("RCON refused the password: check MINECRAFT_RCON_PASSWORD_<NAME>"));

    if (!socket->writeBytes(encode_rcon({.id = command_id, .type = rcon_types::command, .body = std::string(command)}), give_up) ||
        !socket->writeBytes(encode_rcon({.id = end_id, .type = rcon_types::end_marker, .body = {}}), give_up)) {
        return std::unexpected(std::string("couldn't send RCON the command"));
    }

    std::string output;
    while (true) {
        auto packet = next_packet();
        if (!packet) return std::unexpected(packet.error());
        if (packet->id == end_id) break;
        if (packet->id == command_id) output += packet->body;
    }
    socket->close();
    return strip_formatting(output);
}

} // namespace latibot::minecraft
