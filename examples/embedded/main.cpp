// Embedded services: the whole plugin API lives in the application.
//
// No shared libraries: the application binds its own objects as services
// (forge::bind: every public method, by reflection), and plugins in Rust and
// Lua call them in a sandbox. Builds with FORGE_SHARED_LIBRARIES=OFF too.
//
//   forge-example-embedded [plugin_dir]
//
// What plugins build against (the services' schema) is written by the build,
// from services.hpp (forge_add_services): nothing about bindings here.

#include <forge/forge.hpp>

#include "services.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace embedded;

// All of the plugin API, in one place.
void register_app(forge::registrar& r, app_state& app)
{
    forge::bind<console_service>(r, "console", app);
    forge::bind<scores_service>(r, "scores", app);
    forge::bind<text_service>(r, "text");
    r.event(player_joined);
    r.event(tick);
}

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    const std::filesystem::path plugin_dir = !args.empty() ? args[0] : FORGE_EXAMPLE_PLUGIN_DIR;

    app_state app;

    forge::Config config;
    // Its plugins are signed by the examples' key, made by the build
    // (docs/signing.md); without signing support, development mode loads them.
    if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
        config.development_mode = true;
    } else {
        config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
    }
    config.log = forge::stderr_sink(forge::log_level::info);
    config.limits.call_timeout = std::chrono::milliseconds(250); // a stuck plugin is interrupted
    config.limits.max_memory_bytes = 16ull << 20; // 16 MiB per plugin
    config.api_version = "1.0.0"; // what the plugins' [compatibility] api ranges are checked against

    forge::Runtime runtime(config);
    runtime.registry().add_library("app", [&](forge::registrar& r) { register_app(r, app); });

    // What is there, before anything runs (what an installer would show).
    std::println("[host] plugins in {}:", plugin_dir.string());
    for (const forge::plugin_info& p : runtime.discover(plugin_dir)) {
        std::println("[host]   {} ({}, {}){}{}", p.id, p.type, forge::to_string(p.state), p.problem.empty() ? "" : ": ",
                     p.problem);
    }
    runtime.load_plugins(plugin_dir); // each package, as its manifest says

    // The host listens to plugins too, with typed handlers, to the events
    // their manifests declared.
    const auto declared = [&](std::string_view name) {
        return runtime.events().declaration(runtime.events().find(name)) != nullptr;
    };
    int welcomed_count = 0;
    int ranked_count = 0;
    int announced_count = 0;
    forge::Events::subscription on_ranked;
    forge::Events::subscription on_welcome;
    forge::Events::subscription on_announce;
    if (declared(welcomed.name())) {
        on_ranked = runtime.events().subscribe(ranked, [&](int64_t players) {
            std::println("[host] the greeter read a scoreboard of {} players", players);
            ++ranked_count;
        });
        on_welcome = runtime.events().subscribe(welcomed, [&](std::string_view player, int64_t score) {
            std::println("[host] {} was welcomed, score {}", player, score);
            ++welcomed_count;
        });
    }
    // ...whatever language they are written in (the announcer is in Lua).
    if (declared(announced.name())) {
        on_announce = runtime.events().subscribe(announced, [&](std::string_view banner) {
            std::println("[host] announced {}", banner);
            ++announced_count;
        });
    }
    runtime.start();

    for (const char* player : {"ada", "grace", "linus"}) {
        player_joined.send(player);
    }
    for (int64_t t = 0; t < 3; ++t) {
        tick.send(t);
        runtime.pump();
    }

    // Tasks' results come back to their continuations: pump until they are in.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const int expected_announcements = runtime.supports("lua") ? 3 : 0;
    while ((welcomed_count < 3 || announced_count < expected_announcements)
           && std::chrono::steady_clock::now() < deadline) {
        runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    runtime.stop();
    std::println("[host] leader: {}, {} console lines, {} welcomes, {} announcements", scores_service(app).leader(),
                 app.console_lines, welcomed_count, announced_count);
    return welcomed_count == 3 && ranked_count == 1 && announced_count == expected_announcements ? 0 : 1;
}
