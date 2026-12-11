# The minecraft module (README.md). Its WebSocket client, ixwebsocket, is
# found in the top-level CMakeLists.txt.

latibot_module(minecraft CONFIG
    SOURCES
        src/accounts.cpp
        src/control.cpp
        src/events.cpp
        src/minecraft_command.cpp
        src/module.cpp
        src/rcon.cpp
        src/render.cpp
        src/rpc.cpp
        src/server.cpp
        src/websocket_transport.cpp
    LINKS
        ixwebsocket::ixwebsocket
    TESTS
        tests/accounts_test.cpp
        tests/control_test.cpp
        tests/events_test.cpp
        tests/minecraft_module_test.cpp
        tests/rcon_test.cpp
        tests/render_test.cpp
        tests/rpc_test.cpp
        tests/server_test.cpp
        tests/websocket_transport_test.cpp
)
