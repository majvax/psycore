// Native plugins: shared libraries, run in the host's process at native
// speed, and not sandboxed (docs/native.md).
//
// The host runs a little world (frames, a canvas to draw on) and opts in to
// native plugins (Config::native_plugins). They load only from packages
// signed by a key it trusts: the examples' key, made by the build.
//
//   example.particles  C++ (forge/native.hpp): moves particles each frame,
//                      seeds them in a task on a worker, emits an event
//   example.hello_c    C, on the bare ABI (forge/native.h): hears that event
//
//   forge-example-native [plugin_dir]

#include <forge/forge.hpp>

#include "world.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <print>
#include <span>
#include <string_view>
#include <thread>

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    const std::filesystem::path plugin_dir = !args.empty() ? args[0] : FORGE_EXAMPLE_PLUGIN_DIR;
    world::state state;

    forge::Config config;
    config.native_plugins = true; // the host's choice: native code is not sandboxed
    config.log = forge::stderr_sink(forge::log_level::info);
    config.worker_threads = 1;
    if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
        // No signing support in this build: development mode doesn't relax
        // the rule for native code, so the host's policy accepts its own.
        config.policy.on_verify = [](const forge::manifest& m, const forge::signature_info&) {
            return m.plugin.publisher == "forge-examples";
        };
    } else {
        config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
    }

    forge::Runtime runtime(config);
    if (!runtime.supports("native")) {
        std::println(stderr, "this build has no native backend (FORGE_BACKEND_NATIVE=OFF)");
        return 1;
    }
    runtime.registry().add_library("world", [&](forge::registrar& r) {
        forge::bind<world::canvas_service>(r, "canvas", state);
        forge::bind<^^world::noise>(r);
        r.event(world::frame);
    });

    std::println("[host] loading native plugins from {}", plugin_dir.string());
    runtime.load_plugins(plugin_dir);
    int64_t burst = 0;
    auto on_burst = runtime.events().subscribe(world::burst, [&](int64_t count) { burst = count; });
    runtime.start();

    // Frames until the particles have flown a while (their seeds come from a
    // task: the first frames may have none).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((burst == 0 || state.frame < 60) && std::chrono::steady_clock::now() < deadline) {
        ++state.frame;
        world::frame.send(1.0 / 60);
        runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    runtime.stop();
    std::println("[host] {} frames, a burst of {}, {} sparks drawn", state.frame, burst, state.sparks);
    return burst == 64 && state.sparks > 0 ? 0 : 1;
}
