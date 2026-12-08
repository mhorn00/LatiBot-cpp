# The links module (README.md). url_rules.hpp, replacements.hpp and
# replacement_format.hpp are public: linkstats counts reactions on replacements
# and finds old ones by their rules and formats.
latibot_module(links
    SOURCES
        src/module.cpp
        src/url_rules.cpp
        src/replacements.cpp
        src/url_replacer.cpp
        src/embed_watch.cpp
        src/links_command.cpp
        src/link_tools.cpp
        src/replacement_format.cpp
    TESTS
        tests/url_rules_test.cpp
        tests/links_command_test.cpp
        tests/embed_watch_test.cpp
        tests/url_rule_store_test.cpp
        tests/replacement_store_test.cpp
        tests/links_panel_test.cpp
        tests/links_module_test.cpp
        tests/link_tools_test.cpp
        tests/replacement_format_test.cpp
)
