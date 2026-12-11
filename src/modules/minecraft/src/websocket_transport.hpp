#pragma once

#include "rpc.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace ix {
class WebSocket;
}

namespace latibot::minecraft {

/// Whether the TLS handshake checks the server's name against its
/// certificate. Not when `certificate_pem` pins a certificate and the URL's
/// host is an IP address: ixwebsocket would compare the address with the
/// certificate's DNS names, never its IP addresses, and fail. The pinned
/// certificate is then the only one trusted, so the check adds nothing
/// (src/modules/minecraft/docs/Minecraft.md §5.1).
auto checks_server_name(std::string_view url, std::string_view certificate_pem) -> bool;

/// The connection to the management server: a WebSocket that authenticates
/// with the server's secret, trusts the certificate it was given, and
/// reconnects by itself, waiting longer each time up to half a minute
/// (src/modules/minecraft/docs/Minecraft.md §5.1).
class websocket_transport final : public rpc_transport {
public:
    struct options {
        /// `wss://host:port` or `ws://host:port`.
        std::string url;
        /// The management server's secret, sent as a bearer token.
        std::string secret;
        /// The certificate to trust, as PEM; empty for the system's.
        std::string certificate_pem;
    };

    /// One text frame from the server.
    using text_handler = std::function<void(std::string_view text)>;
    /// The connection opened (true) or closed (false). Both run on the
    /// WebSocket's own thread.
    using state_handler = std::function<void(bool open)>;

    websocket_transport(options settings, text_handler on_text, state_handler on_state);
    ~websocket_transport() override;

    websocket_transport(const websocket_transport&) = delete;
    auto operator=(const websocket_transport&) -> websocket_transport& = delete;
    websocket_transport(websocket_transport&&) = delete;
    auto operator=(websocket_transport&&) -> websocket_transport& = delete;

    /// Connects, and keeps reconnecting until destroyed.
    auto start() -> void;

    auto send(std::string text) -> bool override;

private:
    std::unique_ptr<ix::WebSocket> socket_;
    /// Whether the last attempt failed, so a server that is down is logged
    /// once rather than on every retry.
    bool failing_ = false;
};

} // namespace latibot::minecraft
