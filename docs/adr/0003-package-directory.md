# 0003. A package is a directory; archives after 1.0

- Status: Superseded in part by [0015](0015-package-archives.md): archives
- Date: 2026-12-17

## Context

A plugin is its code plus a manifest, a signature and any assets. It needs
one canonical form that people and installers can read without running it,
and that a signature can cover file by file.

## Decision

- For 1.0, a package is a directory: the manifest, the entrypoint, assets,
  and `forge.sig` over all of them.
- An archive form (`.forgepkg`, a zip with the same content) comes after
  1.0, and will install into a directory.

## Consequences

- Distributing a plugin means shipping a folder (or zipping it by hand) until
  the archive exists.
- Signing and verification work on plain files, with no archive parser in
  the trust path.
- The planned custom section `forge.manifest`, for single-file wasm plugins,
  was left for later: packages came first.
