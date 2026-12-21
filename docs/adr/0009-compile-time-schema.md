# 0009. The schema is made at compile time; `forge-bindgen` is removed

- Status: Accepted
- Date: 2026-12-17

## Context

`forge-bindgen` loaded a shared library and ran its init to learn its
services. That ran native code at build time (constructing every service),
couldn't work when cross-compiling, didn't cover services linked into the
application (hence `forge::write_rust_bindings` in hosts' `main`), and was
one more tool to version with the ABI. Everything it extracted is known at
compile time.

## Decision

- A schema (`<name>.forge.json`) is the only artifact; every emitter (Rust
  `build.rs`, Lua definitions) reads only the schema.
- The schema is made by a consteval walk over annotated declarations. CMake
  (`forge_add_services`) drives it from the headers that declare the
  services.
- `forge-bindgen`, its Rust emitter and the bindings functions in the public
  API are removed.

## Consequences

- No service code runs at build time, cross-compiling works, and hosts have
  no bindings code in `main`.
- Services registered by hand at run time are invisible to the walk:
  annotate them, or write the schema from the registry (`schema::of`).
- Changed since: instead of compiling and running a throwaway program, the
  schema is written into an object file as text, which a CMake script reads
  out. Nothing runs, so a cross build needs no host compiler, and gives the
  same files byte for byte (`tests/cross`).
