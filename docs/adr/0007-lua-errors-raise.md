# 0007. A failed call raises a `forge.error` in Lua

- Status: Accepted
- Date: 2026-12-17

## Context

A Lua plugin calling a service may fail: denied, wrong arguments, not found,
or the service failing. Lua has two conventions: raising an error, or
returning `nil, err`. Plugins need to tell "permission denied" from "the
service failed".

## Decision

A failed call raises a `forge.error` value with a `code` and a `message`
(and `__tostring`). Plugins that want to handle it catch it with `pcall`.

## Consequences

- Calls read naturally (`local u = users.get(id)`), and an unhandled failure
  stops the handler instead of leaving a nil to fail later.
- Handling an error costs a `pcall`, and `code` tells the cases apart.
- The same codes reach Rust plugins as `forge_sdk::Error`.
