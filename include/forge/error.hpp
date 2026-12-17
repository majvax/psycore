// forge::error: what a service call fails with, a code and a message. Plugins
// see both, so they can tell "permission denied" from "the service failed":
// a Rust Err (forge_sdk::Error), a raised forge.error in Lua.
//
// A service reports one by returning std::expected<T, forge::error>, or by
// throwing it; any other exception is errc::failed.
//
//     std::expected<user, forge::error> get(int64_t id)
//     {
//         if (auto it = users_.find(id); it != users_.end()) {
//             return it->second;
//         }
//         return std::unexpected(forge::error(forge::errc::not_found, std::format("no user {}", id)));
//     }
#pragma once

#include <forge/abi.h>

#include <cstdint>
#include <string>
#include <utility>

namespace forge {

// The codes Forge uses; services may use their own from errc::user up.
enum class errc : int32_t {
    failed = FORGE_ERROR_FAILED, // the service failed (an exception...)
    denied = FORGE_ERROR_DENIED, // the plugin may not do this
    invalid_argument = FORGE_ERROR_INVALID_ARGUMENT, // the call doesn't fit the method
    not_found = FORGE_ERROR_NOT_FOUND,
    user = FORGE_ERROR_USER, // the first code of a service's own
};

struct error {
    int32_t code = FORGE_ERROR_FAILED;
    std::string message;

    error() = default;
    error(int32_t c, std::string m) : code(c), message(std::move(m)) { }
    error(errc c, std::string m) : code(static_cast<int32_t>(c)), message(std::move(m)) { }

    [[nodiscard]] bool is(errc c) const { return code == static_cast<int32_t>(c); }
    bool operator==(const error&) const = default;
};

} // namespace forge
