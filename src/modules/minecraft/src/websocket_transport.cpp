#include "websocket_transport.hpp"

#include "core/util/log.hpp"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXSocketTLSOptions.h>
#include <ixwebsocket/IXWebSocket.h>

#include <algorithm>
#include <cctype>
#include <utility>

namespace latibot::minecraft {
namespace {

/// How long between attempts to reconnect, at least and at most.
constexpr std::uint32_t first_retry_ms = 1000;
constexpr std::uint32_t longest_retry_ms = 30'000;

/// Pings keep the connection open through anything that drops idle ones, and
/// find a dead one sooner.
constexpr int ping_seconds = 30;

/// The host in `scheme://host:port/path`: an IPv6 address keeps its brackets.
auto url_host(std::string_view url) -> std::string_view {
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) url.remove_prefix(scheme + 3);
    if (url.starts_with('[')) {
        const auto close = url.find(']');
        return close == std::string_view::npos ? url : url.substr(0, close + 1);
    }
    return url.substr(0, url.find_first_of(":/?#"));
}

/// Four dot-separated numbers from 0 to 255.
auto is_ipv4(std::string_view host) -> bool {
    int parts = 0;
    while (true) {
        const auto dot = host.find('.');
        const auto part = host.substr(0, dot);
        if (part.empty() || part.size() > 3 ||
            !std::ranges::all_of(part, [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
            return false;
        }
        int value = 0;
        for (const char c : part)
            value = value * 10 + (c - '0');
        if (value > 255) return false;
        ++parts;
        if (dot == std::string_view::npos) break;
        host.remove_prefix(dot + 1);
    }
    return parts == 4;
}

} // namespace

auto checks_server_name(std::string_view url, std::string_view certificate_pem) -> bool {
    if (certificate_pem.empty()) return true;
    const auto host = url_host(url);
    return !(host.starts_with('[') || is_ipv4(host));
}

websocket_transport::websocket_transport(options settings, text_handler on_text, state_handler on_state)
    : socket_(std::make_unique<ix::WebSocket>()) {
    ix::initNetSystem();

    socket_->setUrl(settings.url);
    socket_->setExtraHeaders({{"Authorization", "Bearer " + settings.secret}});
    if (settings.url.starts_with("wss://")) {
        ix::SocketTLSOptions tls;
        // PEM text rather than a path: ixwebsocket reads it as certificates
        // to trust when it starts with "-----BEGIN CERTIFICATE-----".
        if (!settings.certificate_pem.empty()) tls.caFile = settings.certificate_pem;
        tls.disable_hostname_validation = !checks_server_name(settings.url, settings.certificate_pem);
        socket_->setTLSOptions(tls);
    }
    socket_->setPingInterval(ping_seconds);
    socket_->setHandshakeTimeout(10);
    socket_->enableAutomaticReconnection();
    socket_->setMinWaitBetweenReconnectionRetries(first_retry_ms);
    socket_->setMaxWaitBetweenReconnectionRetries(longest_retry_ms);

    socket_->setOnMessageCallback([this, on_text = std::move(on_text), on_state = std::move(on_state),
                                   url = settings.url](const ix::WebSocketMessagePtr& message) {
        switch (message->type) {
        case ix::WebSocketMessageType::Message:
            on_text(message->str);
            break;
        case ix::WebSocketMessageType::Open:
            util::log().info("connected to the Minecraft management server at {}", url);
            failing_ = false;
            on_state(true);
            break;
        case ix::WebSocketMessageType::Close:
            util::log().info("the Minecraft management server closed the connection ({} {})", message->closeInfo.code,
                             message->closeInfo.reason);
            on_state(false);
            break;
        case ix::WebSocketMessageType::Error:
            if (message->errorInfo.http_status == 401) {
                util::log().warn("the Minecraft management server refused the secret: check MINECRAFT_SECRET_<NAME>");
            } else if (!failing_) {
                util::log().warn("can't reach the Minecraft management server at {}: {}; retrying quietly", url, message->errorInfo.reason);
            } else {
                util::log().debug("still can't reach the Minecraft management server: {}", message->errorInfo.reason);
            }
            failing_ = true;
            on_state(false);
            break;
        default:
            break;
        }
    });
}

websocket_transport::~websocket_transport() {
    socket_->stop();
}

auto websocket_transport::start() -> void {
    socket_->start();
}

auto websocket_transport::send(std::string text) -> bool {
    if (socket_->getReadyState() != ix::ReadyState::Open) return false;
    return socket_->sendText(text).success;
}

} // namespace latibot::minecraft
