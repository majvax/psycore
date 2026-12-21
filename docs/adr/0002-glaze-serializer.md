# 0002. glaze is the kernel's serializer

- Status: Accepted
- Date: 2026-12-17

## Context

The kernel reads and writes structured text in several places: manifests,
schemas, grant files. Hand-written readers are a source of bugs on hostile
input, and C++26 reflection makes a reflection-based library cheap to use.

## Decision

glaze is a required kernel dependency, fetched by CPM at a pinned version.
It reads JSON and YAML manifests, writes and reads schemas, and keeps
`file_grant_store`'s file. It is linked privately: it is not part of Forge's
public interface.

## Consequences

- One more dependency of the runtime, header-only, and private, so it doesn't
  reach users' builds.
- glaze also gives the HTTP module its client ([0012](0012-http-on-glaze.md)).
- Its binary format, BEVE, was not chosen for plugin values
  ([0014](0014-forge-encoding.md)); glaze stays the text serializer.
