// Embedded services: the whole plugin API lives in the application.
//
// No shared libraries: the application binds its own objects as services
// (forge::bind: every public method, by reflection), and plugins in Rust and
// Lua call them in a sandbox. Builds with FORGE_SHARED_LIBRARIES=OFF too.
//
//   forge-example-embedded [plugin_dir]       run
//   forge-example-embedded --rust-bindings <out.rs>     write the Rust plugins' bindings
//   forge-example-embedded --lua-definitions <out.lua>   and the Lua plugins' definitions

#include <forge/forge.hpp>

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

// ---------------------------------------------------------------- the application

// State the application owns; plugins only reach it through the services below.
struct app_state {
    std::map<std::string, int64_t, std::less<>> scores;
    int64_t console_lines = 0;
};

// ---------------------------------------------------------------- services

// Where plugins print (the host decides where it goes).
class console_service {
public:
    explicit console_service(app_state& app) : app_(app) { }

    void print(const forge::args& args)
    {
        std::string line;
        for (const forge::value& v : args) {
            line += forge::to_string(v);
        }
        std::println("  [{}] {}", args.caller(), line);
        ++app_.console_lines;
    }

private:
    app_state& app_;
};

// A line of the scoreboard: a record, which plugins get as a struct (Rust)
// or a table (Lua).
struct entry {
    std::string player;
    int64_t score = 0;
};

// The scoreboard, read and written by plugins.
class scores_service {
public:
    explicit scores_service(app_state& app) : app_(app) { }

    int64_t add(std::string_view player, int64_t points)
    {
        if (points < 0) {
            // An Err for the plugin, with a code it can check (forge_sdk::code::INVALID_ARGUMENT).
            throw forge::error(forge::errc::invalid_argument, "points must not be negative");
        }
        auto it = app_.scores.find(player);
        if (it == app_.scores.end()) {
            it = app_.scores.emplace(std::string(player), 0).first;
        }
        return it->second += points;
    }

    int64_t get(std::string_view player) const
    {
        auto it = app_.scores.find(player);
        if (it == app_.scores.end()) {
            throw std::out_of_range(std::format("no player named {}", player));
        }
        return it->second;
    }

    std::string leader() const
    {
        std::string best;
        int64_t top = -1;
        for (const auto& [name, score] : app_.scores) {
            if (score > top) {
                best = name;
                top = score;
            }
        }
        return best;
    }

    // The scoreboard, best first.
    std::vector<entry> table() const
    {
        std::vector<entry> out;
        for (const auto& [name, score] : app_.scores) {
            out.push_back({name, score});
        }
        std::ranges::stable_sort(out, std::greater{}, &entry::score);
        return out;
    }

    // Whether `table` is the scoreboard as it is: plugins send structured
    // values too.
    bool matches(const std::vector<entry>& table) const
    {
        return table.size() == app_.scores.size() && std::ranges::all_of(table, [&](const entry& e) {
                   auto it = app_.scores.find(e.player);
                   return it != app_.scores.end() && it->second == e.score;
               });
    }

private:
    app_state& app_;
};

// Pure functions: safe from any thread (FORGE_ANY_THREAD), so plugin workers
// may call them.
struct FORGE_ANY_THREAD text_service {
    [[nodiscard]] std::string upper(std::string_view s) const
    {
        std::string out(s);
        for (char& c : out) {
            if (c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 'a' + 'A');
            }
        }
        return out;
    }
};

// ---------------------------------------------------------------- events

// Every event is declared, with the types of its arguments: plugins get typed
// handlers and emits from them, and the kernel refuses anything else.
// The application's, declared in register_app...
inline constexpr forge::event<std::string_view> player_joined{"app.player_joined", {"player"}};
inline constexpr forge::event<int64_t> tick{"app.tick", {"tick"}};
// ...and the plugins', which their manifests declare (forge.toml): what the
// host expects of them, checked when it subscribes.
inline constexpr forge::event<int64_t> ranked{"greeter.ranked", {"players"}};
inline constexpr forge::event<std::string_view, int64_t> welcomed{"greeter.welcomed", {"player", "score"}};
inline constexpr forge::event<std::string_view> announced{"announcer.announced", {"banner"}};

// All of the plugin API, in one place.
void register_app(forge::registrar& r, app_state& app)
{
    forge::bind<console_service>(r, "console", app);
    forge::bind<scores_service>(r, "scores", app);
    forge::bind<text_service>(r, "text");
    r.event(player_joined);
    r.event(tick);
}

int write_bindings(const std::filesystem::path& out, bool lua)
{
    app_state app;
    forge::Registry registry;
    registry.add_library("app", [&](forge::registrar& r) { register_app(r, app); });
    if (lua) {
        forge::write_lua_definitions(registry, out);
    } else {
        forge::write_rust_bindings(registry, out);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    const std::string_view command = !args.empty() ? std::string_view(args[0]) : "";
    if (args.size() == 2 && (command == "--rust-bindings" || command == "--lua-definitions")) {
        return write_bindings(args[1], command == "--lua-definitions");
    }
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
