// The host's decisions about plugins, where Forge's own rules leave a choice:
// what to do with a plugin made for another version, and with the parts of a
// manifest only the host understands. Phase 6 adds permissions here.
//
//     config.policy.on_incompatible = [](const forge::manifest& m, std::string_view why) {
//         return m.plugin.id.starts_with("com.mystudio.");          // ours: try anyway
//     };
//     config.policy.on_extension = [&](const forge::manifest& m, std::string_view name, std::string_view json) {
//         return name != "ui" || ui.accepts(m.plugin.id, json);     // false: not loaded
//     };
#pragma once

#include <forge/manifest.hpp>

#include <functional>
#include <string_view>

namespace forge {

struct Policy {
    // A package's [compatibility] doesn't match this Forge or Config::api_version
    // (`why` says how). true: load it anyway (logged as a warning). Null: refuse.
    std::function<bool(const manifest& m, std::string_view why)> on_incompatible;

    // A package has [extensions.<name>]: its table, as JSON text. Called for
    // each, in name order, before the plugin is loaded. false: it is not
    // loaded. Null: extensions are ignored.
    std::function<bool(const manifest& m, std::string_view name, std::string_view json)> on_extension;
};

} // namespace forge
