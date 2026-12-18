// The host's decisions about plugins, where Forge's own rules leave a choice:
// which signatures it accepts (docs/signing.md), which permissions a plugin gets (docs/permissions.md), what to do with a
// plugin made for another version, and with the parts of a manifest only the
// host understands.
//
//     config.policy.on_verify = [&](const forge::manifest& m, const forge::signature_info& s) {
//         return s.status == forge::signature_status::trusted || dialog.ask_unsigned(m.plugin.name);
//     };
//     config.policy.on_install = [&](const forge::manifest& m, std::span<const std::string> required,
//                                    std::span<const std::string> optional) {
//         return dialog.ask(m.plugin.name, required, optional);    // those the user ticked
//     };
//     config.policy.on_permission_request = [&](const forge::manifest& m, std::string_view permission,
//                                               std::function<void(bool)> reply) {
//         dialog.ask_later(m.plugin.name, permission, std::move(reply));   // answered later, from the UI
//     };
//     config.policy.on_incompatible = [](const forge::manifest& m, std::string_view why) {
//         return m.plugin.id.starts_with("com.mystudio.");          // ours: try anyway
//     };
//     config.policy.on_extension = [&](const forge::manifest& m, std::string_view name, std::string_view json) {
//         return name != "ui" || ui.accepts(m.plugin.id, json);     // false: not loaded
//     };
#pragma once

#include <forge/manifest.hpp>
#include <forge/signing.hpp>

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

struct Policy {
    // A package is being discovered: whether to accept it, given its
    // signature (docs/signing.md). Not asked for an invalid signature (a
    // changed, added or missing file), nor for a trusted key whose publisher
    // isn't the manifest's plugin.publisher: those are always refused. Null:
    // signed by a trusted key; unsigned only in development mode; an
    // untrusted key, never.
    std::function<bool(const manifest& m, const signature_info& signature)> on_verify;

    // A package is being loaded, and its manifest asks for permissions
    // (`required` and `optional`: those of them the grant store has no
    // decision about yet). Returns the ones granted; a required one left out
    // and the plugin is not loaded. Called on the main thread, before the
    // plugin runs. Null: every required one, no optional one.
    std::function<std::vector<std::string>(const manifest& m, std::span<const std::string> required,
                                           std::span<const std::string> optional)>
        on_install;

    // A running plugin asks for a permission its manifest lists that it
    // doesn't hold (forge.permissions.request). Call `reply` once, now or
    // later, from any thread: true grants it (and the grant store keeps
    // it). The plugin hears the answer on a later Runtime::pump. Null:
    // refused.
    std::function<void(const manifest& m, std::string_view permission, std::function<void(bool granted)> reply)>
        on_permission_request;

    // A package's [compatibility] doesn't match this Forge or Config::api_version
    // (`why` says how). true: load it anyway (logged as a warning). Null: refuse.
    std::function<bool(const manifest& m, std::string_view why)> on_incompatible;

    // A package has [extensions.<name>]: its table, as JSON text. Called for
    // each, in name order, before the plugin is loaded. false: it is not
    // loaded. Null: extensions are ignored.
    std::function<bool(const manifest& m, std::string_view name, std::string_view json)> on_extension;
};

} // namespace forge
