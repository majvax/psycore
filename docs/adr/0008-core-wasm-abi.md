# 0008. Forge's own core-wasm ABI, no Component Model before 1.0

- Status: Accepted
- Date: 2026-12-17

## Context

The WebAssembly Component Model has records, lists and results natively, and
generated bindings. But Forge's types are shared by every backend (wasm, Lua,
native), not only wasm.

## Decision

Keep Forge's own core-wasm ABI (docs/guest-abi.md) up to 1.0. Revisit the
Component Model after 1.0.

## Consequences

- The type system stays independent of wasm, so Lua and native plugins get
  the same types.
- Plugin builds don't need wit-bindgen, and wasmtime is built without the
  Component Model, for a smaller attack surface.
- Forge maintains its own guest ABI and Rust SDK instead of using standard
  tooling.
