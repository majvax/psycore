// forge-bindgen: generate typed Rust bindings for Forge libraries.
//
//   forge-bindgen [-o out.rs] <library.so|.dll|directory>...
//
// Library authors can ship the generated .rs next to their library; plugin
// authors can generate it themselves from any library. Point the plugin build
// at the result with FORGE_BINDINGS (a path list of .rs files or directories).
//
// Note: libraries are loaded and initialized to read their signatures, so
// their services are constructed (and destroyed) once.

#include "bindgen.hpp"
#include "registry.hpp"

#include <filesystem>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <vector>

static void usage(std::FILE* to)
{
    std::println(to, "usage: forge-bindgen [-o out.rs] <library|directory>...");
}

int main(int argc, char** argv)
{
    std::optional<std::filesystem::path> output;
    std::vector<std::filesystem::path> inputs;

    std::span<char*> args(argv + 1, argc - 1);
    for (size_t i = 0; i < args.size(); ++i) {
        std::string_view arg = args[i];
        if (arg == "-h" || arg == "--help") {
            usage(stdout);
            return 0;
        }
        if (arg == "-o") {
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

    try {
        forge::Registry registry(nullptr);
        for (const auto& input : inputs) {
            if (std::filesystem::is_directory(input)) {
                registry.load_directory(input);
            } else {
                registry.load_library(input);
            }
        }

        std::string code = forge::rust_bindings(registry);
        if (!output) {
            std::print("{}", code);
            return 0;
        }
        std::ofstream file(*output);
        if (!(file << code)) {
            throw std::runtime_error("cannot write " + output->string());
        }
    } catch (const std::exception& e) {
        std::println(stderr, "forge-bindgen: {}", e.what());
        return 1;
    }
    return 0;
}
