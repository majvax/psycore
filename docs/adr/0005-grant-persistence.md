# 0005. Grants are kept by plugin id and signing key

- Status: Accepted
- Date: 2026-12-17

## Context

A user grants a plugin permissions once; the host should remember them across
runs and updates. Keying by version would ask again on every update. Keying
by id alone would let anyone ship a plugin with the same id and inherit its
grants.

## Decision

Grants are stored (`GrantStore`) under the plugin's id and its signing key,
not its version. An update from the same publisher keeps its grants. If it
requests permissions that weren't granted before, `Policy::on_install` runs
again with only the new ones. A different key, or an unsigned development
plugin, never matches stored grants.

## Consequences

- Updates don't nag the user, and impersonation by id doesn't work.
- A publisher that changes its key loses its users' grants: they are asked
  again.
- `Config::allow_service` was removed; `on_install` and
  `integration.services` do its job.
