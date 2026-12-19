// Lua plugins: a tiny dungeon whose rules are scripted in Lua.
//
// The host owns the game (a hero, monsters killed each turn) and exposes it as
// services. Plugins, packages in plugins/<id>/ (a main.lua and a forge.toml
// saying what it uses and emits), react to the game's events: no build step,
// no Rust, and each runs in its own sandboxed Lua state.
//
//   example.quests  keeps state between events, rewards the hero, emits
//                   events, answers a custom hook the host calls
//   example.loot    appraises loot in tasks on worker threads, handles a service's errors
//   example.sloppy  misbehaves on purpose: the sandbox contains it
//   herald          a plugin loaded from a string, listening to another plugin
//
//   forge-example-lua [plugin_dir]

#include <forge/forge.hpp>

#include "game.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace game;

// The whole plugin API, bound by C++26 reflection: every public method of a
// class, every function of a namespace, with their parameters' names.
void register_game(forge::registrar& r, hero_state& hero)
{
    forge::bind<log_service>(r, "log");
    forge::bind<hero_service>(r, "hero", hero); // made with this constructor argument
    forge::bind<^^items>(r); // a namespace: its functions
    r.event(tick);
    r.event(kill);
}

// A plugin needs no package: this one, trusted, comes from a string (and has
// no manifest), and listens to another plugin's event.
constexpr std::string_view inline_plugin = R"lua(
    local log <const> = forge.service.log
    forge.events.on("quests.completed", function(quest, reward)
        log.print("hear ye! the hero completed '", quest, "' for ", reward, " gold")
    end)
    return {}
)lua";

struct monster {
    std::string_view name;
    int32_t level;
};

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    hero_state hero;

    const std::filesystem::path plugin_dir = !args.empty() ? args[0] : FORGE_EXAMPLE_PLUGIN_DIR;

    forge::Config config;
    // Its plugins are signed by the examples' key, made by the build
    // (docs/signing.md); without signing support, development mode loads them.
    if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
        config.development_mode = true;
    } else {
        config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
    }
    config.log = forge::stderr_sink(forge::log_level::info);
    config.limits.call_timeout = std::chrono::milliseconds(100); // per call into a plugin
    config.limits.max_memory_bytes = 8ull << 20; // 8 MiB per Lua state
    config.worker_threads = 2;

    forge::Runtime runtime(config);
    if (!runtime.supports("lua")) {
        std::println(stderr, "this build has no Lua support (FORGE_BACKEND_LUA=OFF)");
        return 1;
    }
    runtime.registry().add_library("game", [&](forge::registrar& r) { register_game(r, hero); });

    // Each plugin is a package: its manifest says which services it may
    // import (sloppy: only log) and which events it emits.
    std::println("[host] loading Lua plugins from {}", plugin_dir.string());
    runtime.load_plugins(plugin_dir);
    runtime.load_plugin("lua", "herald", inline_plugin);

    // The host hears plugins' events too, once their manifests declared them.
    int completed = 0;
    int collected = 0;
    auto on_quest = runtime.events().subscribe(quest_completed, [&](std::string_view, int64_t) { ++completed; });
    auto on_loot = runtime.events().subscribe(loot_collected, [&](std::string_view item, int64_t value) {
        std::println("[host] loot: {} worth {}", item, value);
        ++collected;
    });
    runtime.start();

    constexpr std::array<monster, 5> kills{{{"slime", 1}, {"goblin", 2}, {"slime", 1}, {"rat", 0}, {"slime", 1}}};
    for (int64_t turn = 1; turn <= static_cast<int64_t>(kills.size()); ++turn) {
        const monster& m = kills.at(static_cast<size_t>(turn - 1));
        std::println("[host] turn {}: the hero kills a {} (level {})", turn, m.name, m.level);
        tick.send(turn);
        kill.send(m.name, m.level);
        runtime.pump();
    }

    // Tasks' results come back to their continuations: pump until they are in.
    // The rat's loot is worthless, which hero.give_gold refuses: 4 of 5 are
    // collected.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (collected < 4 && std::chrono::steady_clock::now() < deadline) {
        runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // A custom hook: any function of a plugin's table.
    const std::optional<int32_t> quests_done = runtime.call("example.quests", "report");

    runtime.stop();
    std::println("[host] {} gold, {} quest(s) completed, {} loot collected", hero.gold, completed, collected);
    const int64_t expected_gold = 50 + (3 * 15) + 30; // the quest, then 3 slimes and a goblin
    const bool ok = completed == 1 && quests_done == 1 && collected == 4 && hero.gold == expected_gold;
    return ok ? 0 : 1;
}
