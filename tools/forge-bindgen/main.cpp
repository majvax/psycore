// forge-bindgen: typed Rust bindings (or Lua definitions) for the services of Forge libraries.
//
//   forge-bindgen [--lua] [-o out.rs|out.lua] <library|directory>...
//
// Library authors can ship the generated .rs next to their library; plugin
// authors can generate it themselves from any library. Point the plugin build
// at the result with FORGE_BINDINGS (a path list of .rs files or directories).
// With --lua it writes definitions of the services for lua-language-server
// instead (see docs/lua.md).
//
// Libraries are loaded and initialized to read their signatures, so their
// services are constructed (and destroyed) once: only run it on libraries you
// trust, as you would to load them in your application.
//
// Services linked into an application (Registry::add_library) have no shared
// object to read: the application writes their bindings itself with
// forge::write_rust_bindings (see examples/embedded).

#include <forge/bindgen.hpp>
#include <forge/registry.hpp>
#include <forge/version.hpp>

#include <cstdio>
#include <filesystem>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <vector>

namespace {

void usage(std::FILE* to)
{
    std::println(to, "usage: forge-bindgen [--lua] [-o out.rs|out.lua] <library|directory>...\n"
                     "       forge-bindgen --version");
}

} // namespace

int main(int argc, char** argv)
{
    std::optional<std::filesystem::path> output;
    bool lua = false;
    std::vector<std::filesystem::path> inputs;

    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (arg == "-h" || arg == "--help") {
            usage(stdout);
            return 0;
        }
        if (arg == "--version") {
            std::println("forge-bindgen {} (ABI {})", FORGE_VERSION_STRING, FORGE_ABI_VERSION);
            return 0;
        }
        if (arg == "--lua") {
            lua = true;
        } else if (arg == "-o") {
            if (++i == args.size()) {
                usage(stderr);
                return 2;
            }
            output = args[i];
        } else {
            inputs.emplace_back(arg);
        }
    }
    if (inputs.empty()) {
        usage(stderr);
        return 2;
    }
    if (!forge::Registry::supports_shared_libraries()) {
        std::println(stderr, "forge-bindgen: this build has no shared library support (FORGE_SHARED_LIBRARIES=OFF)");
        return 1;
    }

    try {
        forge::Registry registry;
        for (const auto& input : inputs) {
            if (std::filesystem::is_directory(input)) {
                registry.load_directory(input);
            } else {
                registry.load_library(input);
            }
        }
        if (!output) {
            std::print("{}", lua ? forge::lua_definitions(registry) : forge::rust_bindings(registry));
            return 0;
        }
        if (lua) {
            forge::write_lua_definitions(registry, *output);
        } else {
            forge::write_rust_bindings(registry, *output);
        }
    } catch (const std::exception& e) {
        std::println(stderr, "forge-bindgen: {}", e.what());
        return 1;
    }
    return 0;
}
