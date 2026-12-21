# 0004. Bare plugin files load only in development mode

- Status: Accepted
- Date: 2026-12-17

## Context

A bare `.wasm` or `.lua` file is convenient for modding and quick scripts,
but it has no manifest, no identity and no signature. Loading such files by
default would make every host accept unsigned code.

## Decision

A bare file loads only if the host sets `Config::development_mode` (default
off, in every build type), with id `local.<stem>`. It is unsigned and gets no
permissions except those the policy grants explicitly.

## Consequences

- Hosts have to opt in to quick scripts; the default is safe to ship.
- Not tied to the build type, so a debug build doesn't silently accept
  unsigned code.
- Native plugins, which are not sandboxed, never load as bare files, and need
  a trusted signature even in development mode (docs/native.md).
