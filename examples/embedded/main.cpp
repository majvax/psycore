// Embedded services: the whole plugin API lives in the application.
//
// No shared libraries, no reflection: the application registers its own
// objects as services with the C++20 builder API, and plugins call them in a
// sandbox. Builds with any C++20 compiler, and with FORGE_SHARED_LIBRARIES=OFF.
//
//   forge-example-embedded [plugin_dir]       run
//   forge-example-embedded --bindings <out.rs>   write the plugins' Rust bindings

#include <forge/forge.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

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

// The scoreboard, read and written by plugins.
class scores_service {
public:
    explicit scores_service(app_state& app) : app_(app) { }

    int64_t add(std::string_view player, int64_t points)
    {
        if (points < 0) {
            throw std::invalid_argument("points must not be negative"); // an Err for the plugin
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

private:
    app_state& app_;
};

// Pure functions: safe from any thread, so plugin workers may call them.
struct text_service {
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

// All of the plugin API, in one place.
void register_app(forge::registrar& r, app_state& app)
{
    r.service<console_service>("console", app) //
        .method<&console_service::print>("print");
    r.service<scores_service>("scores", app)
        .method<&scores_service::add>("add", {"player", "points"})
        .method<&scores_service::get>("get", {"player"})
        .method<&scores_service::leader>("leader");
    r.service<text_service>("text") //
        .method<&text_service::upper>("upper", {"s"}, forge::any_thread);
}

int write_bindings(const std::filesystem::path& out)
{
    app_state app;
    forge::Registry registry;
    registry.add_library("app", [&](forge::registrar& r) { register_app(r, app); });
    forge::write_rust_bindings(registry, out);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    if (args.size() == 2 && std::string_view(args[0]) == "--bindings") {
        return write_bindings(args[1]);
    }
    const std::filesystem::path plugin_dir = !args.empty() ? args[0] : FORGE_EXAMPLE_PLUGIN_DIR;

    app_state app;

    forge::Config config;
    config.log = forge::stderr_sink(forge::log_level::info);
    config.limits.call_timeout = std::chrono::milliseconds(250); // a stuck plugin is interrupted
    config.limits.max_memory_bytes = 16ull << 20; // 16 MiB per plugin
    config.allow_service = [](std::string_view plugin, std::string_view service) {
        return service != "scores" || plugin == "greeter"; // only the greeter keeps score
    };

    forge::Runtime runtime(config);
    runtime.registry().add_library("app", [&](forge::registrar& r) { register_app(r, app); });

    // The host listens to plugins too.
    int welcomed = 0;
    auto on_welcome = runtime.events().subscribe("greeter.welcomed", [&](const forge::args& a) {
        std::println("[host] {} was welcomed, score {}", a.get<std::string_view>(0), a.get<int64_t>(1));
        ++welcomed;
        return 0;
    });

    std::println("[host] loading plugins from {}", plugin_dir.string());
    runtime.load_plugins(plugin_dir);
    runtime.start();

    for (const char* player : {"ada", "grace", "linus"}) {
        runtime.events().send("app.player_joined", player);
    }
    for (int64_t tick = 0; tick < 3; ++tick) {
        runtime.events().send("app.tick", tick);
        runtime.pump();
    }

    // Workers' results come back as events: pump until they are in.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (welcomed < 3 && std::chrono::steady_clock::now() < deadline) {
        runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    runtime.stop();
    std::println("[host] leader: {}, {} console lines, {} welcomes", scores_service(app).leader(), app.console_lines,
                 welcomed);
    return welcomed == 3 ? 0 : 1;
}
