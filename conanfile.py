import os

from conan import ConanFile
from conan.tools.cmake import CMakeDeps, CMakeToolchain


class LatiBotConan(ConanFile):
    name = "latibot"
    version = "0.1.0"
    package_type = "application"
    settings = "os", "compiler", "build_type", "arch"

    # FTS5 backs the LLM long-term memory search (plan v4 §14.5).
    default_options = {
        "sqlite3/*:enable_fts5": True,
        # DPP linked into LatiBot.exe rather than beside it as dpp.dll
        # (docs/modules/Module_Plan_Final.md §9.1, I2).
        "dpp/*:shared": False,
        # Only the 8-bit library, for trigger patterns; pcre2grep would bring
        # zlib and bzip2 for nothing.
        "pcre2/*:build_pcre2_16": False,
        "pcre2/*:build_pcre2_32": False,
        "pcre2/*:build_pcre2grep": False,
        # The Minecraft module's WebSocket client: TLS through the same
        # OpenSSL as everything else, rather than mbedTLS, and no
        # permessage-deflate, which the management server does not offer.
        "ixwebsocket/*:tls": "openssl",
        "ixwebsocket/*:with_zlib": False,
    }

    def requirements(self):
        # DPP, built from the third_party/DPP submodule by conan/dpp; export it
        # first with `conan export conan/dpp`. It brings zlib and opus.
        self.requires("dpp/10.1.6")
        # The same OpenSSL DPP links; LatiBot hashes emoji images with it.
        # Forced, since ixwebsocket's recipe asks for 3.5.x, and one OpenSSL
        # serves both.
        self.requires("openssl/3.6.4", force=True)
        self.requires("sqlite3/3.53.4")
        # Compile-time regular expressions, used by the URL scanner (plan v4 §9.1).
        self.requires("ctre/3.11.0")
        # Run-time regular expressions, for trigger patterns: unlike std::regex
        # it has match limits and does not recurse on the stack.
        self.requires("pcre2/10.47")
        # A WebSocket client, for the Minecraft server's management protocol
        # (src/modules/minecraft/docs/Minecraft.md §5): DPP's own cannot send
        # the Authorization header it needs.
        self.requires("ixwebsocket/11.4.6")

    def build_requirements(self):
        self.test_requires("catch2/3.16.0")

    def layout(self):
        # Every build folder is under build/, and they all share these files
        # (docs/modules/Module_Plan_Final.md §9.2). Debug and Release are
        # installed side by side, for the multi-config generator.
        self.folders.generators = os.path.join("build", "conan")

    def generate(self):
        toolchain = CMakeToolchain(self, generator="Ninja Multi-Config")
        # CMakePresets.json is ours; Conan's presets would only shadow it.
        toolchain.user_presets_path = False
        toolchain.generate()
        CMakeDeps(self).generate()
