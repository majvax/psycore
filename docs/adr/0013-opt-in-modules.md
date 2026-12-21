# 0013. Modules are opt-in, HTTP first, no UI

- Status: Superseded in part (the ImGui module)
- Date: 2026-12-17

## Context

Some capabilities most hosts need are easy to get wrong security-wise
(networking first). Forge can ship them as ready-made services. But each one
brings dependencies (asio and OpenSSL for HTTP) that many hosts don't want.

## Decision

- Modules are ordinary services, through the same registry, call path and
  permissions as any other, compiled only when their CMake option is on
  (off by default) and registered only if the host asks.
- The first one, HTTP, comes right after permissions and signing, so it
  ships with real enforcement.
- A UI module was not planned.

## Consequences

- Hosts pay only for the modules they use.
- Superseded in part: the ImGui module (`FORGE_MODULE_IMGUI`,
  docs/imgui.md) was added after the roadmap. It follows the rest of this
  decision: opt-in, its own target, gated by permissions, and nothing about
  UI in the kernel.
