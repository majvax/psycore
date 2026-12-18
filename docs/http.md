# The HTTP module

Plugins reach web APIs through service `http`, which a host adds with
`forge::modules::http::bind` (`<forge/modules/http.hpp>`). It is built with
`FORGE_MODULE_HTTP`, which is off by default because it brings in asio and
OpenSSL. The module's service goes through the same registry, permissions
and limits as any other.

```cpp
runtime.registry().add_library("forge", [](forge::registrar& r) {
    forge::modules::http::bind(r, {
        .timeout = std::chrono::seconds(10),
        .allowed_hosts = {"api.example.com", "*.example.org"},   // the most any plugin may reach
    });
});
```

## In a plugin

The manifest asks for permission `net.http` and lists the hosts:

```toml
[permissions]
optional = ["net.http"]

[permissions.net.http]
hosts = ["api.example.com"]          # names, *.suffix patterns, or IP addresses

[integration]
services = ["http"]
```

Its methods block on the network, so they are `worker_only`: a plugin calls
them from a task, never from its main instance.

```lua
local http <const> = forge.service.http
local plugin = { tasks = {} }

function plugin.tasks.fetch(url)
    local r = http.get(url)                                         -- { status, headers, body }
    return r.status, r.body
end

function plugin.on_load()
    forge.tasks.spawn("fetch", "https://api.example.com/v1/items"):then_(function(ok, status, body) ... end)
end
```

| method | |
| --- | --- |
| `get(url) -> http_response` | |
| `request(method, url, headers, body) -> http_response` | `method`: GET HEAD POST PUT PATCH DELETE OPTIONS; `headers`: a list of `{ name, value }` |

`http_response` is `{ status: i32, headers: list<http_header>, body: str }`.
A 404 is a response; a refused, failed or timed-out request is an error
(`denied` for what the rules refuse, `invalid_argument` for a malformed call,
`failed` for the rest). In Rust the body must be UTF-8; binary bodies reach
Lua intact.

## What is checked

Each request is checked before anything is sent, and so is each redirect
hop:

- **The URL.** It must be `http` or `https` (`http` only with
  `allow_plain_http`). It must not contain user info, spaces, controls,
  non-ASCII characters (international names must be punycode) or
  backslashes. Host names are strict: numbers a resolver might read as an
  address (`127.1`, `2130706433`, `0x7f.0.0.1`) are neither names nor
  addresses.
- **The host.** It must match one of the manifest's `hosts` and, when the
  application sets `allowed_hosts`, one of those too. `*.example.com` matches
  any subdomain, not `example.com` itself. The permission must also be
  granted, as any permission (docs/permissions.md).
- **The addresses.** Every address the name resolves to must be public.
  Refused unless the host allows them: loopback, private (RFC 1918, CGNAT,
  ULA), link-local (169.254.0.0/16, which holds the cloud metadata service),
  unspecified, multicast and reserved addresses. IPv6 addresses that carry
  an IPv4 one (mapped, NAT64, 6to4) are judged as that address.
  `allowed_addresses` lets specific addresses or ranges through, for an
  intranet API (`{"10.1.2.0/24"}`). `allow_private_addresses` lets every
  non-public address through.
- **The request.** At most 64 headers and 32 KiB of them. Names must be
  tokens, values must not contain line breaks or NULs, and the headers the
  client writes itself (`Host`, `Content-Length`, `Transfer-Encoding`,
  `Connection`, `Proxy-*`...) are refused. The body is limited to
  `max_request_bytes`.
- **Redirects** are followed by the module, up to `max_redirects`, and each
  hop is checked as above. A 303, or a 301/302 after a POST, becomes a GET
  without the body. `Authorization` and `Cookie` are dropped when a redirect
  leaves the origin.
- **Limits.** `timeout` covers the whole request, redirects included.
  Because the methods are `worker_only`, the task's own `call_timeout`
  doesn't count that time. `max_response_bytes` caps the response body, and
  `max_concurrent` caps how many requests a plugin has running at once.

HTTPS certificates are verified against the system's trust store, plus
`ca_file` if you set it. Plugins can't turn verification off.

## DNS rebinding

For plain `http`, the module connects to the address it checked and sends
the name in `Host`, so the name is resolved only once.

For `https`, the certificate has to be checked against the name, so the
module hands the URL to glaze's client, which resolves the name again to
connect. A DNS server that answers with a public address to the module's
check and with `127.0.0.1` to the connection (DNS rebinding) gets a
connection the check would have refused. The host allowlist limits this to
names the plugin declared and the user granted, but it is a real gap. It
closes when glaze's client gains a hook to approve the endpoint it connects
to. Until then, if this matters to you, keep `allowed_hosts` to names whose
DNS you trust.

## Options

| option | default | |
| --- | --- | --- |
| `timeout` | 10 s | the whole request, redirects included |
| `max_response_bytes` | 4 MiB | larger: the request fails |
| `max_request_bytes` | 1 MiB | |
| `max_redirects` | 5 | |
| `max_concurrent` | 4 | per plugin |
| `allowed_hosts` | none (no ceiling) | patterns, as in manifests |
| `allow_plain_http` | false | |
| `allowed_addresses` | none | addresses or ranges allowed though not public |
| `allow_private_addresses` | false | every non-public address |
| `resolve` | the system's | `host -> addresses`, for the check (and the connection, for plain http) |
| `ca_file` | none | extra CA certificates (PEM) |

The rules are public functions too (`parse_url`, `host_matches`,
`classify_address`, `address_in`), for hosts that check URLs themselves.

## Example

`examples/http`: a Lua plugin fetches a forecast from a task. Without
arguments the host serves the API itself on 127.0.0.1 and allows that
address. With a URL (`https://api.open-meteo.com/v1/forecast?...`) it calls
the real one.
