// Internal: the WebAssembly backend. Plugins are .wasm modules, each run in its
// own wasmtime store (see plugin.hpp for the guest ABI, docs/security.md for
// the sandbox). It owns the engine, the thread that times calls out
// (Limits::call_timeout) and the compiled-code cache (Config::code_cache).
#pragma once

#include <forge/backend.hpp>

#include <forge/config.hpp>

#include <memory>

namespace forge::detail {

[[nodiscard]] std::unique_ptr<backend> make_wasm_backend(const Config& config);

} // namespace forge::detail
