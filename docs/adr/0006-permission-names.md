# 0006. Permissions are spelled by their full names

- Status: Accepted
- Date: 2026-12-17

## Context

Permissions are either a service's own (`user.write`) or global, declared by
the host (`networking`). Allowing short forms (`write` inside service `user`)
would make the same permission appear under two spellings in manifests,
code, logs and dialogs.

## Decision

Everywhere a permission is named, it is its full name: `user.write`, never
`write`. Plugins check them with the same spelling (`perm.has("user.write")`).

## Consequences

- Slightly longer to write, but one spelling to search for, to show to the
  user and to grant.
- Service annotations can still say `forge::perm::scoped("write")` on service
  `user`: that declares `user.write`, and the name the plugin sees is the
  full one.
