# Architecture decisions

One short record per decision of the rewrite ([architecture.md](../../architecture.md)
§15, made on 2026-12-17). Each says what was decided, why, and what it costs.
A record is not edited when a decision changes: its status says what replaced
it, and a new record explains the new decision.

| # | Decision | Status |
| --- | --- | --- |
| [0001](0001-manifest-formats.md) | Manifests in TOML, JSON or YAML, one per package | Accepted |
| [0002](0002-glaze-serializer.md) | glaze is the kernel's serializer | Accepted |
| [0003](0003-package-directory.md) | A package is a directory; archives after 1.0 | Superseded in part: 0015 |
| [0004](0004-development-mode.md) | Bare plugin files load only in development mode | Accepted |
| [0005](0005-grant-persistence.md) | Grants are kept by plugin id and signing key | Accepted |
| [0006](0006-permission-names.md) | Permissions are spelled by their full names | Accepted |
| [0007](0007-lua-errors-raise.md) | A failed call raises a `forge.error` in Lua | Accepted |
| [0008](0008-core-wasm-abi.md) | Forge's own core-wasm ABI, no Component Model before 1.0 | Accepted |
| [0009](0009-compile-time-schema.md) | The schema is made at compile time; `forge-bindgen` is removed | Accepted |
| [0010](0010-no-python.md) | No Python backend for now | Accepted |
| [0011](0011-http-permission.md) | `net.http`, with a per-host allowlist and no private addresses | Accepted |
| [0012](0012-http-on-glaze.md) | The HTTP module runs on glaze's client; DNS rebinding is a documented gap | Accepted |
| [0013](0013-opt-in-modules.md) | Modules are opt-in, HTTP first, no UI | Superseded in part: the ImGui module |
| [0014](0014-forge-encoding.md) | Composite values use the Forge encoding, not BEVE | Accepted |
| [0015](0015-package-archives.md) | A package may be one file, loaded from memory | Accepted |
