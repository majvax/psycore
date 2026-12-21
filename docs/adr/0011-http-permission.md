# 0011. `net.http`, with a per-host allowlist and no private addresses

- Status: Accepted
- Date: 2026-12-17

## Context

Plugins reaching the network is the most common capability hosts need, and
the easiest to get wrong: a plugin that can reach any address can reach the
host's local services and cloud metadata (SSRF).

## Decision

- The permission is `net.http`. Its arguments in the manifest list the hosts
  the plugin reaches (`hosts = ["api.example.com", "*.example.com"]`).
- A request goes out only to a host in the manifest's list and in the host
  application's `allowed_hosts` ceiling, granted by the policy.
- Loopback, private, link-local and metadata addresses are refused unless
  the host allows them; every redirect hop is checked the same way. HTTPS
  only by default.

## Consequences

- A UI can tell the user exactly which hosts a plugin wants.
- Plugins reaching a local service need the host to allow its address
  explicitly.
- Permission arguments became a kernel feature, reused by later modules.
