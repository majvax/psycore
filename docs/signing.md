# Signed packages and libraries

A host decides which plugins it runs by the key that signed them, not by
where it found them. Packages and service libraries are signed with Ed25519
(RFC 8032), using [Monocypher](https://monocypher.org) compiled into the
runtime. Signing support is controlled by `FORGE_SIGNING`, on by default.

```cpp
forge::Config config;
config.trust.add(forge::load_public_key("keys/studio.pub"));                 // packages
config.trust.add(forge::load_public_key("keys/vendor.pub"), forge::trust_scope::libraries);
forge::Runtime runtime(config);
runtime.registry().load_directory("libraries");   // each signed: store.so + store.so.sig
runtime.load_plugins("plugins");                  // each signed: forge.sig in the package
```

## Keys

```sh
forge-sign keygen --publisher studio keys/studio      # keys/studio.key (secret), keys/studio.pub
```

A key has an **id** (16 hex digits, the start of the SHA-512 of the public
key) and a **publisher**, a name with the same rules as `plugin.publisher`
(`[a-z0-9_-]`, at most 64 bytes). Both files are text. The `.key` file is
written readable by its owner only. Keep it out of the repository and out of
what you ship.

```
forge-public-key 1
id 38d4e6c653277e77
publisher studio
key <64 hex digits>
```

In C++: `forge::generate_key(publisher)`, `to_text`, `read_public_key`,
`read_secret_key`, `load_public_key` and `load_secret_key`
(`<forge/signing.hpp>`).

## What is signed

`forge-sign sign <package> --key <file.key>` writes `forge.sig` at the
package's root:

```
forge-signature 1
key 38d4e6c653277e77
file 318 <sha512> forge.toml
file 1437 <sha512> main.lua
signature <128 hex digits>
```

The list holds every regular file of the package except `forge.sig` itself,
sorted by path (bytes, `/` separators), with each file's size and SHA-512.
The signature covers every byte before the `signature` line. Verification
hashes every file again and fails on:

- a changed file,
- a missing file,
- an extra file,
- a symbolic link or any other special file,
- a signature that doesn't match the key.

So a package can't be extended after it is signed, for example with a Lua
file that a later version of the plugin would `require`.

Libraries use `forge-sign sign-file <file> --key <file.key>`, which writes
`<file>.sig` with the same format, listing one file.

## Outcomes

`verify_package(dir, trust)` and `verify_file(file, trust, scope)` return a
`signature_info`: a `status`, the `key_id` that signed, the key's
`publisher` when it is trusted, a `problem` explaining why it is not trusted,
and the list of `files`.

| status | meaning |
| --- | --- |
| `none` | no `forge.sig` (or a build without `FORGE_SIGNING`) |
| `trusted` | a valid signature by a key the trust store has for this scope |
| `untrusted` | signed by a key the store doesn't have, has for the other scope only, or that `is_revoked` refuses (the signature is not checked, since there is no key to check it with) |
| `invalid` | something doesn't match: see the list above |

## What a runtime loads

`Runtime::discover` (and `load_plugin`, `load_plugins`) verifies each package
against `Config::trust`, so `plugin_info::signature` shows the outcome before
anything runs. Then:

- **invalid** is always refused;
- **trusted** whose key's publisher isn't the manifest's `plugin.publisher` is
  always refused (a signed package names its publisher);
- otherwise `Policy::on_verify(manifest, signature)` decides, if the host set
  it;
- without it: trusted is loaded, unsigned only in development mode, and an
  untrusted key never.

Both checks happen in order: the manifest is read, then the package is
verified, and the manifest bytes that were read must be the ones that were
signed. When the plugin loads, the entrypoint's bytes, the code that will
run, are checked against the signed hash again. A file swapped between
`discover` and `load` is refused.

Grants (docs/permissions.md) are kept under the plugin's id and the key id
of a trusted signer. An update signed by the same key keeps its grants. The
same id signed by another key, or unsigned, starts over.

## Libraries

With `Config::require_signed_libraries` (on by default when the build has
`FORGE_SIGNING`), the runtime's `Registry::load_library` loads only
libraries with a `<file>.sig` by a key the trust store has for libraries
(`trust_scope::libraries` or `all`). In development mode an unsigned library
loads too, with a warning. An invalid or untrusted signature is still
refused. A `Registry` made on its own checks nothing
unless you call `require_signed_libraries(trust, allow_unsigned)` on it.

The file is verified, then loaded by its path. Someone who can write the
directory between the two steps can swap the file. Load libraries from a
directory that only your installer can write.

## Building signed packages with CMake

```cmake
forge_add_signing_key(dev_key "${CMAKE_BINARY_DIR}/keys/dev" PUBLISHER studio)   # made once, when missing
get_target_property(dev_key_file dev_key FORGE_SECRET_KEY)

forge_add_plugin(quests TYPE lua SOURCES plugins/quests/main.lua MANIFEST plugins/quests/forge.toml
                 SIGN_KEY ${dev_key_file})
forge_add_plugin(crm TYPE wasm CARGO plugins/crm/Cargo.toml MANIFEST plugins/crm/forge.toml
                 SIGN_KEY keys/release.key)
forge_add_services(store SHARED HEADERS store.hpp SOURCES store.cpp SIGN_KEY ${dev_key_file})   # store.so.sig
```

`SIGN_KEY` signs once every file is in place, and again whenever they
change. The examples sign everything with a key the build makes
(`<build>/forge/keys/examples.key`), and their hosts trust its `.pub`.

## Checking by hand

```sh
forge-sign verify plugins/com.studio.crm --trust keys/studio.pub
# plugins/com.studio.crm: trusted (key 38d4e6c653277e77, studio)
#   forge.toml 318 bytes
#   plugin.wasm 90211 bytes
forge-sign verify libraries/store.so --trust keys/vendor.pub --libraries
```

`verify` also takes a package archive ([packages.md](packages.md#one-file)).
It exits with 0 only for a trusted signature.

## Revocation

`TrustStore::is_revoked` is a hook: return true for a key you no longer
trust (from a list you download, for example) and its signatures become
untrusted. Forge has no revocation list or timestamping of its own.
