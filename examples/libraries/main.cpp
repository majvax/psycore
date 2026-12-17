// Services in shared libraries: the host loads native libraries (written with
// C++26 reflection here, see log/ and store/), then sandboxed plugins that use
// them, in Rust (wasm) and Lua.
//
//   forge-example-libraries [library_dir] [plugin_dir]

#include <forge/forge.hpp>

#include <print>
#include <span>

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));

    try {
        forge::Config config;
        config.log = forge::stderr_sink(forge::log_level::info);
        forge::Runtime runtime(config);

        runtime.registry().load_directory(!args.empty() ? args[0] : FORGE_EXAMPLE_LIBRARY_DIR);
        runtime.load_plugins(args.size() > 1 ? args[1] : FORGE_EXAMPLE_PLUGIN_DIR);

        runtime.start();
        for (int i = 0; i < 3; ++i) {
            runtime.events().send("app.call");
        }
        runtime.stop();
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 1;
    }
    return 0;
}
