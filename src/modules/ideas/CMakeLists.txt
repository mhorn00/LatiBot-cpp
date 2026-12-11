# The ideas module (README.md).
latibot_module(ideas
    SOURCES
        src/module.cpp
        src/ideas.cpp
        src/idea_command.cpp
    TESTS
        tests/idea_store_test.cpp
        tests/idea_command_test.cpp
        tests/ideas_module_test.cpp
)
