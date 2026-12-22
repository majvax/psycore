# 0015. A package may be one file, loaded from memory

- Status: Accepted
- Date: 2026-12-22
- Replaces: the archive part of [0003](0003-package-directory.md)

## Context

[0003](0003-package-directory.md) left archives for after 1.0, to be
installed into a directory. An application with a plugin marketplace needs
them now, and unpacking brings its own trouble: packages half installed, a
tool to unpack with, files changed between verifying and loading.

## Decision

- A package is a directory or an archive: a zip of that directory,
  `forge.sig` included. The signature format doesn't change.
- An archive is read once, verified and loaded from memory. Nothing is
  unpacked to disk.
- Its extension is the host's (`Config::archive_extension`), `.forgepkg` by
  default.
- miniz reads and writes the zip (`FORGE_ARCHIVES`, on by default), behind
  strict rules: bounded sizes and number of files, plain files only, no path
  twice or out of the package.

## Consequences

- One file to download, replace or delete. What runs is what was verified:
  there is no file to swap in between.
- A parser now runs on data nobody has vouched for yet. The rules above and
  a fuzz test (`tests/core/archive_test.cpp`) bound what it can do, and
  `FORGE_ARCHIVES=OFF` removes it.
- An archive is held in memory whole while it loads
  (`Limits::max_archive_bytes`). Its assets are not files on disk: a plugin
  whose host opens them by path stays a directory.
