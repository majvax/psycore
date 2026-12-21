# 0012. The HTTP module runs on glaze's client; DNS rebinding is a documented gap

- Status: Accepted
- Date: 2026-12-17

## Context

The HTTP module needs a client. glaze, already a dependency
([0002](0002-glaze-serializer.md)), has one (asio, OpenSSL), with certificate
verification on by default. But it has no timeout on ordinary calls, follows
redirects without checking where they go, and has no hook to approve the
address it connects to.

## Decision

- The module uses `glz::http_client`, and does itself what glaze doesn't:
  deadlines, redirects (glaze's `max_redirects(0)`, each hop checked), size
  and concurrency limits.
- Forge resolves each name and checks its addresses before the request. For
  plain http it connects to the address it checked, which closes the gap
  there.
- For https, glaze resolves the name again to connect: a DNS server that
  answers differently the second time (DNS rebinding) can steer it to an
  address Forge never checked. This gap is documented (docs/http.md), not
  closed. No upstream glaze hook will be asked for.

## Consequences

- No second HTTP dependency.
- The rebinding risk is limited to hosts the plugin declared and the user
  granted, but it remains for https.
- If the risk matters, the implementation can move to a client with a
  connect hook (libcurl's `CURLOPT_OPENSOCKETFUNCTION`, for instance) without
  changing the module's interface.
