# 0014. Composite values use the Forge encoding, not BEVE

- Status: Accepted
- Date: 2026-12-17

## Context

Lists, records and options cross the C ABI, wasm memory, events and tasks as
bytes. glaze's BEVE was the obvious candidate, free on the C++ side. A spike
(architecture.md §5.1) measured it in a Rust plugin: the `beve` crate decodes
and validates well, but adds about 135 KB to a release wasm plugin (16.8 KB
to 151.5 KB), when the example plugins are 23 to 50 KB and every worker
instance loads its own copy.

## Decision

Use the Forge encoding (docs/encoding.md): schema-driven, little-endian,
length-prefixed, no field names on the wire, generated per type in the Rust
SDK (plain Rust, no serde).

## Consequences

- A few KB per plugin, and faster in the spike's benchmark: decoding 1000
  records 1.3 times faster than `beve`, encoding them 2.9 times faster,
  100 000 `f64` 11 times faster, and 49 KB on the wire instead of 63 KB.
- Forge owns and maintains the codec in C++ and Rust, and validates hostile
  input itself.
- The codec stays behind one interface, so it can be replaced. BEVE could
  still serve where size doesn't matter (native libraries, host tooling).
