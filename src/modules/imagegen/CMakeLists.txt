# The imagegen module (README.md).

latibot_module(imagegen CONFIG
    SOURCES
        src/api.cpp
        src/commands.cpp
        src/gpu.cpp
        src/module.cpp
        src/render.cpp
        src/service.cpp
        src/store.cpp
    TESTS
        tests/api_test.cpp
        tests/gpu_test.cpp
        tests/imagegen_module_test.cpp
        tests/render_test.cpp
        tests/service_test.cpp
        tests/store_test.cpp
)
