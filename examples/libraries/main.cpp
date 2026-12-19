// Services in shared libraries: the host loads native libraries (written with
// C++26 reflection here, see log/ and store/), then sandboxed plugins that use
// them, in Rust (wasm) and Lua. The host itself only declares an event.
//
//   forge-example-libraries [library_dir] [plugin_dir]
//
// Each library's schema (<name>.forge.json) is written by the build, next to
// it: what plugins build against, and what whoever ships the library ships.

#include <forge/forge.hpp>

#include "app.hpp"

#include <filesystem>
#include <print>
#include <span>
#include <string_view>

namespace {

using libraries::call;

void register_app(forge::registrar& r)
{
    r.event(call);
}

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));

    try {
        forge::Config config;
        // Its plugins are signed by the examples' key, made by the build
        // (docs/signing.md); without signing support, development mode loads them.
        if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
            config.development_mode = true;
        } else {
            config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
        }
        config.log = forge::stderr_sink(forge::log_level::info);
        forge::Runtime runtime(config);

        runtime.registry().add_library("app", register_app);
        runtime.registry().load_directory(!args.empty() ? args[0] : FORGE_EXAMPLE_LIBRARY_DIR);
        runtime.load_plugins(args.size() > 1 ? args[1] : FORGE_EXAMPLE_PLUGIN_DIR);

        runtime.start();
        for (int32_t i = 1; i <= 3; ++i) {
            call.send(i);
        }
        runtime.stop();
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 1;
    }
    return 0;
}
