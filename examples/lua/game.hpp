// The game's services and events: what Lua plugins can call and handle.
// forge_add_services reads this header for their definitions (game.lua, for
// lua-language-server: see plugins/.luarc.json), at compile time.
#pragma once

#include <forge/service.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>

namespace game {

// ---------------------------------------------------------------- the game

struct hero_state {
    int64_t gold = 0;
    int64_t hp = 20;
};

// Where plugins print.
struct[[= forge::name("log")]] FORGE_SERVICE log_service {
    void print(const forge::args& args)
    {
        std::string line;
        for (const forge::value& v : args) {
            line += forge::to_string(v);
        }
        std::println("  [{}] {}", args.caller(), line);
    }
};

// The hero, which plugins read and reward.
class[[= forge::name("hero")]] FORGE_SERVICE hero_service {
public:
    explicit hero_service(hero_state& hero) : hero_(hero) { }

    [[nodiscard]] int64_t gold() const { return hero_.gold; }
    [[nodiscard]] int64_t hp() const { return hero_.hp; }

    int64_t give_gold(int64_t amount)
    {
        if (amount <= 0 || amount > 1000) {
            throw std::invalid_argument(std::format("cannot give {} gold (1 to 1000)", amount)); // a Lua error
        }
        return hero_.gold += amount;
    }

private:
    hero_state& hero_;
};

// Pure functions: a service of its own, with no object behind it. They are
// safe from any thread (FORGE_ANY_THREAD), so plugin workers may call them.
namespace FORGE_SERVICE FORGE_ANY_THREAD items {

inline std::string name(int32_t level)
{
    static constexpr std::array<std::string_view, 4> names{"bent spoon", "rusty dagger", "silver ring", "dragon scale"};
    return std::string(names.at(static_cast<size_t>(std::clamp(level, 0, 3))));
}

inline int32_t value(int32_t level)
{
    return level * 15; // level 0: worthless
}

} // namespace FORGE_SERVICEFORGE_ANY_THREAD items

// The game's events, which it declares (FORGE_EVENT: in its schema), and the
// plugins', which their manifests declare (forge.toml): handlers get their
// arguments, checked.
FORGE_EVENT inline constexpr forge::event<int64_t> tick{"game.tick", {"turn"}};
FORGE_EVENT inline constexpr forge::event<std::string_view, int32_t> kill{"game.kill", {"monster", "level"}};
inline constexpr forge::event<std::string_view, int64_t> quest_completed{"quests.completed", {"quest", "reward"}};
inline constexpr forge::event<std::string_view, int64_t> loot_collected{"loot.collected", {"item", "value"}};

} // namespace game
