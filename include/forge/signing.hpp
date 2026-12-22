// Signed packages and libraries (docs/signing.md): Ed25519 (RFC 8032) keys,
// a package's forge.sig, and the keys a host trusts.
//
//     forge::TrustStore trust;
//     trust.add(forge::load_public_key("keys/studio.pub"));          // for plugins
//     const forge::signature_info s = forge::verify_package("plugins/com.studio.crm", trust);
//
// What is signed is a list of every file of the package (path, size,
// SHA-512): a missing, extra or changed file makes the signature invalid.
// Built with FORGE_SIGNING (Monocypher); without it, nothing is signed or
// verified: verify_* say signature_status::none, the rest throws.
#pragma once

#include <forge/archive.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

// A key could not be read or made, or a package could not be signed.
class signing_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The signature file of a package, at its root.
inline constexpr std::string_view signature_file_name = "forge.sig";

// Whether this build signs and verifies (FORGE_SIGNING).
[[nodiscard]] bool signing_supported();

// A public key: what a host trusts. Its id is 16 hex digits, the start of
// the SHA-512 of the key; `publisher` is who it belongs to, which a signed
// package's plugin.publisher must name.
struct public_key {
    std::string id;
    std::string publisher;
    std::array<uint8_t, 32> key{};

    bool operator==(const public_key&) const = default;
};

// A secret key: what signs. Keep it out of the repository (forge-sign
// keygen writes it readable by its owner only).
struct secret_key {
    std::string id;
    std::string publisher;
    std::array<uint8_t, 32> seed{}; // the Ed25519 seed

    secret_key() = default;
    secret_key(const secret_key&) = default;
    secret_key& operator=(const secret_key&) = default;
    secret_key(secret_key&&) = default;
    secret_key& operator=(secret_key&&) = default;
    ~secret_key(); // wipes the seed

    [[nodiscard]] public_key public_part() const;
};

// A new key for `publisher` (as plugin.publisher: 1 to 64 of [a-z0-9_-]),
// from the system's random source.
[[nodiscard]] secret_key generate_key(std::string publisher);

// Keys as text: "forge-public-key 1" / "forge-secret-key 1", then id,
// publisher and key lines. Reading checks them (the id against the key);
// throws signing_error.
[[nodiscard]] std::string to_text(const public_key& key);
[[nodiscard]] std::string to_text(const secret_key& key);
[[nodiscard]] public_key read_public_key(std::string_view text);
[[nodiscard]] secret_key read_secret_key(std::string_view text);
[[nodiscard]] public_key load_public_key(const std::filesystem::path& path);
[[nodiscard]] secret_key load_secret_key(const std::filesystem::path& path);

// What a key may vouch for.
enum class trust_scope : uint8_t {
    plugins = 1,
    libraries = 2,
    all = 3,
};

// The keys a host trusts, each for plugins, libraries, or both.
class TrustStore {
public:
    void add(public_key key, trust_scope scope = trust_scope::plugins);
    // The key with this id, trusted for `scope` and not revoked; null if none.
    [[nodiscard]] const public_key* find(std::string_view id, trust_scope scope) const;
    [[nodiscard]] bool empty() const { return keys_.empty(); }

    // Revocation, for a host that keeps a list: a key it returns true for is
    // not trusted. Null: none is revoked.
    std::function<bool(const public_key&)> is_revoked;

private:
    struct entry {
        public_key key;
        trust_scope scope = trust_scope::plugins;
    };
    std::vector<entry> keys_;
};

enum class signature_status : uint8_t {
    none, // not signed (or this build doesn't verify)
    trusted, // a valid signature, by a key the trust store has for this
    untrusted, // a valid signature, by a key it doesn't have (or revoked)
    invalid, // a signature that doesn't match: changed, missing or extra files...
};
[[nodiscard]] std::string_view to_string(signature_status status);

// One file of a signed package.
struct signed_file {
    std::string path; // relative, with '/'
    uint64_t size = 0;
    std::string sha512; // 128 hex digits
};

struct signature_info {
    signature_status status = signature_status::none;
    std::string key_id; // the key that signed it, if it is signed
    std::string publisher; // trusted: the key's publisher
    std::string problem; // why it is not trusted (untrusted, invalid)
    std::vector<signed_file> files; // trusted, untrusted: what was signed
};

// Signs package `dir`: writes dir/forge.sig over every file in it (regular
// files only: a symbolic link or anything else is refused). Throws
// signing_error.
void sign_package(const std::filesystem::path& dir, const secret_key& key);
// Signs one file (a shared library): writes <file>.sig.
void sign_file(const std::filesystem::path& file, const secret_key& key);

// Checks package `dir` against its forge.sig and `trust` (keys for plugins).
[[nodiscard]] signature_info verify_package(const std::filesystem::path& dir, const TrustStore& trust);
// The same for a package in memory (an archive's files, forge/archive.hpp).
// The format doesn't change: a package signed as a directory stays signed.
[[nodiscard]] signature_info verify_package(std::span<const package_file> package, const TrustStore& trust);
// Checks `file` against <file>.sig and `trust` (keys for `scope`).
[[nodiscard]] signature_info verify_file(const std::filesystem::path& file, const TrustStore& trust,
                                         trust_scope scope = trust_scope::libraries);

// The SHA-512 of `bytes`, as 128 hex digits.
[[nodiscard]] std::string sha512_hex(std::span<const uint8_t> bytes);

} // namespace forge
