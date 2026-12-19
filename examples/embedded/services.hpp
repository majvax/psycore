// The application's services, events and the state they reach: what plugins
// can call. forge_add_services reads this header for the services' schema
// (bindings/app.forge.json, app.lua), at compile time: the host binds them
// itself, in main.cpp, on its own objects.
#pragma once

#include <forge/service.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// Library "app": every FORGE_SERVICE, FORGE_EVENT and FORGE_PERMISSION in
// this namespace, which the host registers with add_library<^^embedded>.
namespace[[= forge::library("app")]] embedded {

// ---------------------------------------------------------------- the application

// State the application owns; plugins only reach it through the services below.
struct app_state {
    std::map<std::string, int64_t, std::less<>> scores;
    int64_t console_lines = 0;
};

// ---------------------------------------------------------------- services

// Where plugins print (the host decides where it goes).
class[[= forge::name("console")]] FORGE_SERVICE console_service {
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
class[[= forge::name("scores")]] FORGE_SERVICE scores_service {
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
struct[[= forge::name("text")]] FORGE_SERVICE FORGE_ANY_THREAD text_service {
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
// The application's (FORGE_EVENT: in its schema, and declared by add_library)...
FORGE_EVENT inline constexpr forge::event<std::string_view> player_joined{"app.player_joined", {"player"}};
FORGE_EVENT inline constexpr forge::event<int64_t> tick{"app.tick", {"tick"}};
// ...and the plugins', which their manifests declare (forge.toml): what the
// host expects of them, checked when it subscribes.
inline constexpr forge::event<int64_t> ranked{"greeter.ranked", {"players"}};
inline constexpr forge::event<std::string_view, int64_t> welcomed{"greeter.welcomed", {"player", "score"}};
inline constexpr forge::event<std::string_view> announced{"announcer.announced", {"banner"}};

} // namespace embedded
