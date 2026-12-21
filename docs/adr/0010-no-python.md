# 0010. No Python backend for now

- Status: Accepted
- Date: 2026-12-17

## Context

Python is a popular scripting language for plugins. But CPython can't be
sandboxed in-process, and restricted-Python approaches have a long history
of escapes. Forge's backends are sandboxed (wasm, Lua), except native
plugins, which are trusted and signed.

## Decision

No Python backend. A trusted-only one, like native, isn't worth maintaining
yet.

## Consequences

- Hosts that want Python write their own backend: the backend interface is
  public (`forge/backend.hpp`).
- If Python comes back, the likely route is CPython compiled to wasm, run by
  the wasm backend: the full sandbox, at the cost of size and start-up time.
