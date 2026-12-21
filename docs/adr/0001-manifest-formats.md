# 0001. Manifests in TOML, JSON or YAML, one per package

- Status: Accepted
- Date: 2026-12-17

## Context

A plugin needs an identity, a version, compatibility ranges, permissions and
the services it uses, readable by installers without loading its code. Hosts
differ in what their users already write: TOML for most, JSON when manifests
are generated, YAML where it is the house format.

## Decision

- The manifest is one C++ struct, `forge::manifest`. Each format is parsed
  into a schema-less tree, then read strictly into that struct, so the
  formats can never disagree on a field or a type.
- Each format is behind a CMake option; only TOML is on by default, and the
  documentation uses it.
- A package has exactly one of `forge.toml`, `forge.json` or `forge.yaml`.
  Two is an error, so a signed package never has ambiguous content.
- Parsing is strict: unknown keys are errors (except in permission arguments
  and `extensions`), with size and depth limits. A manifest is untrusted
  input, and the loader is fuzzed in every format.

## Consequences

- Three parsers to keep correct and fuzzed instead of one.
- YAML's implicit typing (`no` is false, `1.0` a number) can surprise
  authors. Fields where it matters are strings in the struct, so a YAML
  number there is refused with a clear message instead of converted.
- Changed since: TOML is read by toml++, not glaze, whose TOML reader refuses
  the free-form tables `[permissions.<name>]` and `[extensions.<name>]` need.
  toml++ is pinned past 3.4.0, which asserted on input the fuzz tests found.
