// Signatures (forge/signing.hpp): Ed25519 and SHA-512 by Monocypher.
//
// forge.sig, a text file:
//
//     forge-signature 1
//     key 0123456789abcdef
//     file 1834 <sha512 hex> forge.toml
//     file 90211 <sha512 hex> plugin.wasm
//     signature <ed25519 signature hex>
//
// Files sorted by path (bytes), every regular file of the package but
// forge.sig. The signature is over every byte before the "signature " line.
#include <forge/signing.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>

#if FORGE_SIGNING
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"

#if defined(_WIN32)
// windows.h first: bcrypt.h needs its types (bcrypt is linked in CMake).
// clang-format off
#include <windows.h>
#include <bcrypt.h>
// clang-format on
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <stdlib.h>
#else
#include <sys/random.h>
#endif
#endif

namespace forge {

namespace {

[[noreturn]] void fail(const std::string& why)
{
    throw signing_error(why);
}

constexpr std::string_view hex_digits = "0123456789abcdef";

[[maybe_unused]] std::string to_hex(std::span<const uint8_t> bytes)
{
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const uint8_t b : bytes) {
        out += hex_digits[static_cast<unsigned>(b) >> 4U];
        out += hex_digits[static_cast<unsigned>(b) & 0xFU];
    }
    return out;
}

// Lowercase hex only, exactly out.size() bytes.
[[maybe_unused]] bool from_hex(std::string_view text, std::span<uint8_t> out)
{
    if (text.size() != out.size() * 2) {
        return false;
    }
    const auto digit = [](char c) -> int {
        const auto at = hex_digits.find(c);
        return at == std::string_view::npos ? -1 : static_cast<int>(at);
    };
    for (size_t i = 0; i < out.size(); ++i) {
        const int hi = digit(text[2 * i]);
        const int lo = digit(text[(2 * i) + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<uint8_t>((static_cast<unsigned>(hi) << 4U) | static_cast<unsigned>(lo));
    }
    return true;
}

[[maybe_unused]] bool valid_publisher(std::string_view name)
{
    // As plugin.publisher in a manifest.
    return !name.empty() && name.size() <= 64 && std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

[[maybe_unused]] std::string read_text(const std::filesystem::path& path, size_t max)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        fail(std::format("cannot read {}", path.string()));
    }
    std::string text;
    text.resize(max + 1);
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(in.gcount()));
    if (text.size() > max) {
        fail(std::format("{} is larger than {} bytes", path.string(), max));
    }
    return text;
}

[[maybe_unused]] void write_text(const std::filesystem::path& path, std::string_view text)
{
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) {
            fail(std::format("cannot write {}", tmp.string()));
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        fail(std::format("cannot write {}: {}", path.string(), ec.message()));
    }
}

// The lines of `text`, which must end with a newline; no '\r'.
[[maybe_unused]] std::vector<std::string_view> lines_of(std::string_view text, std::string_view what)
{
    if (text.empty() || text.back() != '\n' || text.contains('\r')) {
        fail(std::format("{}: lines must end with \\n", what));
    }
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        out.push_back(text.substr(0, end));
        text.remove_prefix(end + 1);
    }
    return out;
}

// `line` is "<field> <value>": the value.
[[maybe_unused]] std::string_view field(std::string_view line, std::string_view name, std::string_view what)
{
    if (!line.starts_with(name) || line.size() <= name.size() || line[name.size()] != ' ') {
        fail(std::format("{}: expected a '{}' line", what, name));
    }
    return line.substr(name.size() + 1);
}

} // namespace

std::string_view to_string(signature_status status)
{
    switch (status) {
    case signature_status::none: return "unsigned";
    case signature_status::trusted: return "trusted";
    case signature_status::untrusted: return "untrusted";
    case signature_status::invalid: return "invalid";
    }
    return "?";
}

void TrustStore::add(public_key key, trust_scope scope)
{
    for (entry& e : keys_) {
        if (e.key.id == key.id) {
            e.key = std::move(key);
            e.scope = scope;
            return;
        }
    }
    keys_.push_back({std::move(key), scope});
}

const public_key* TrustStore::find(std::string_view id, trust_scope scope) const
{
    for (const entry& e : keys_) {
        if (e.key.id == id && (static_cast<uint8_t>(e.scope) & static_cast<uint8_t>(scope)) != 0) {
            if (is_revoked && is_revoked(e.key)) {
                return nullptr;
            }
            return &e.key;
        }
    }
    return nullptr;
}

#if FORGE_SIGNING

namespace {

namespace mc = forge_monocypher;

// The id of a public key: the first 8 bytes of its SHA-512, in hex.
std::string key_id(std::span<const uint8_t, 32> key)
{
    std::array<uint8_t, 64> hash{};
    mc::crypto_sha512(hash.data(), key.data(), key.size());
    return to_hex(std::span(hash).first(8));
}

// The Ed25519 key pair of `seed`; the secret half is wiped by its destructor.
struct key_pair {
    std::array<uint8_t, 64> secret{};
    std::array<uint8_t, 32> pub{};

    explicit key_pair(const std::array<uint8_t, 32>& seed)
    {
        std::array<uint8_t, 32> copy = seed; // key_pair wipes its seed
        mc::crypto_ed25519_key_pair(secret.data(), pub.data(), copy.data());
    }
    ~key_pair() { mc::crypto_wipe(secret.data(), secret.size()); }
    key_pair(const key_pair&) = delete;
    key_pair& operator=(const key_pair&) = delete;
    key_pair(key_pair&&) = delete;
    key_pair& operator=(key_pair&&) = delete;
};

void random_bytes(std::span<uint8_t> out)
{
#if defined(_WIN32)
    if (BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        fail("the system's random source failed");
    }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    arc4random_buf(out.data(), out.size());
#else
    size_t done = 0;
    while (done < out.size()) {
        const ssize_t n = getrandom(out.data() + done, out.size() - done, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            fail("the system's random source failed");
        }
        done += static_cast<size_t>(n);
    }
#endif
}

// SHA-512 and size of a file, read in blocks.
signed_file hash_file(const std::filesystem::path& path, std::string relative)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        fail(std::format("cannot read {}", path.string()));
    }
    mc::crypto_sha512_ctx ctx;
    mc::crypto_sha512_init(&ctx);
    std::array<char, size_t{64} * 1024> block{};
    uint64_t size = 0;
    while (in) {
        in.read(block.data(), block.size());
        const auto n = static_cast<size_t>(in.gcount());
        mc::crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t*>(block.data()), n);
        size += n;
    }
    if (in.bad()) {
        fail(std::format("cannot read {}", path.string()));
    }
    std::array<uint8_t, 64> hash{};
    mc::crypto_sha512_final(&ctx, hash.data());
    return {std::move(relative), size, to_hex(hash)};
}

// Every file of package `dir` but forge.sig, sorted by path. Throws
// signing_error for anything but a regular file or a directory.
std::vector<signed_file> package_files(const std::filesystem::path& dir)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(dir, ec))) {
        fail(std::format("{} is not a directory", dir.string()));
    }
    std::vector<signed_file> out;
    std::filesystem::recursive_directory_iterator it(dir, std::filesystem::directory_options::none, ec);
    if (ec) {
        fail(std::format("cannot list {}: {}", dir.string(), ec.message()));
    }
    for (; it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) {
            fail(std::format("cannot list {}: {}", dir.string(), ec.message()));
        }
        const std::filesystem::path& p = it->path();
        const std::string relative = std::filesystem::relative(p, dir, ec).generic_string();
        const auto status = it->symlink_status(ec);
        if (std::filesystem::is_directory(status)) {
            continue;
        }
        if (!std::filesystem::is_regular_file(status)) {
            fail(std::format("{} is not a regular file (links and special files can't be signed)", relative));
        }
        if (relative == signature_file_name) {
            continue;
        }
        if (!valid_package_path(relative)) {
            fail(std::format("'{}' can't be signed: a path is relative, without control characters or "
                             "backslashes",
                             relative));
        }
        out.push_back(hash_file(p, relative));
    }
    std::ranges::sort(out, {}, &signed_file::path);
    return out;
}

// The signed part of a signature file for these files and key.
std::string signed_text(std::string_view key, const std::vector<signed_file>& files)
{
    std::string out = std::format("forge-signature 1\nkey {}\n", key);
    for (const signed_file& f : files) {
        out += std::format("file {} {} {}\n", f.size, f.sha512, f.path);
    }
    return out;
}

std::string signature_text(const secret_key& key, const std::vector<signed_file>& files)
{
    const std::string text = signed_text(key.id, files);
    const key_pair pair(key.seed);
    if (key_id(pair.pub) != key.id) {
        fail("the secret key's id doesn't match it");
    }
    std::array<uint8_t, 64> sig{};
    mc::crypto_ed25519_sign(sig.data(), pair.secret.data(), reinterpret_cast<const uint8_t*>(text.data()), text.size());
    return text + std::format("signature {}\n", to_hex(sig));
}

// A signature file, read: its key id, files, signed bytes and signature.
struct parsed_signature {
    std::string key;
    std::vector<signed_file> files;
    std::string_view signed_part;
    std::array<uint8_t, 64> signature{};
};

parsed_signature parse_signature(std::string_view text)
{
    constexpr std::string_view what = "forge.sig";
    parsed_signature out;
    const auto lines = lines_of(text, what);
    if (lines.size() < 4 || lines[0] != "forge-signature 1") {
        fail("forge.sig: not a version 1 signature file");
    }
    out.key = std::string(field(lines[1], "key", what));
    std::array<uint8_t, 8> id{};
    if (!from_hex(out.key, id)) {
        fail("forge.sig: invalid key id");
    }
    for (size_t i = 2; i + 1 < lines.size(); ++i) {
        const std::string_view rest = field(lines[i], "file", what);
        const size_t a = rest.find(' ');
        const size_t b = a == std::string_view::npos ? a : rest.find(' ', a + 1);
        if (b == std::string_view::npos) {
            fail("forge.sig: a file line is 'file <size> <sha512> <path>'");
        }
        signed_file f;
        const std::string_view size = rest.substr(0, a);
        const auto [end, ec] = std::from_chars(size.data(), size.data() + size.size(), f.size);
        std::array<uint8_t, 64> hash{};
        f.sha512 = std::string(rest.substr(a + 1, b - a - 1));
        f.path = std::string(rest.substr(b + 1));
        if (ec != std::errc() || end != size.data() + size.size() || size.empty() || !from_hex(f.sha512, hash)
            || !valid_package_path(f.path)) {
            fail(std::format("forge.sig: invalid file line {}", i + 1));
        }
        if (!out.files.empty() && !(out.files.back().path < f.path)) {
            fail("forge.sig: files must be sorted, each once");
        }
        out.files.push_back(std::move(f));
    }
    const std::string_view last = lines.back();
    if (!from_hex(field(last, "signature", what), out.signature)) {
        fail("forge.sig: invalid signature");
    }
    out.signed_part = text.substr(0, text.size() - last.size() - 1);
    return out;
}

// Most bytes of a signature file.
constexpr size_t max_signature_bytes = size_t{4} << 20U;

// Verifies the signature file `text` for `files` (what is there now).
signature_info verify_text(std::string_view text, const std::vector<signed_file>& files, const TrustStore& trust,
                           trust_scope scope)
{
    signature_info info;
    const auto invalid = [&](std::string why) {
        info.status = signature_status::invalid;
        info.problem = std::move(why);
        info.files.clear();
        return info;
    };
    parsed_signature p;
    try {
        p = parse_signature(text);
    } catch (const signing_error& e) {
        return invalid(e.what());
    }
    info.key_id = p.key;
    // The same list as what is there: no file missing, added or changed.
    for (const signed_file& f : p.files) {
        auto it = std::ranges::find(files, f.path, &signed_file::path);
        if (it == files.end()) {
            return invalid(std::format("{} is signed but missing", f.path));
        }
        if (it->size != f.size || it->sha512 != f.sha512) {
            return invalid(std::format("{} was changed after it was signed", f.path));
        }
    }
    for (const signed_file& f : files) {
        if (!std::ranges::contains(p.files, f.path, &signed_file::path)) {
            return invalid(std::format("{} is not signed (added after signing)", f.path));
        }
    }
    const public_key* key = trust.find(p.key, scope);
    if (key == nullptr) {
        info.status = signature_status::untrusted;
        info.problem = std::format("signed by key {}, which is not trusted for {}", p.key,
                                   scope == trust_scope::libraries ? "libraries" : "plugins");
        info.files = std::move(p.files);
        return info;
    }
    if (mc::crypto_ed25519_check(p.signature.data(), key->key.data(),
                                 reinterpret_cast<const uint8_t*>(p.signed_part.data()), p.signed_part.size())
        != 0) {
        return invalid(std::format("the signature by key {} ({}) doesn't match", p.key, key->publisher));
    }
    info.status = signature_status::trusted;
    info.publisher = key->publisher;
    info.files = std::move(p.files);
    return info;
}

// The same for the signature file at `sig`.
signature_info verify(const std::filesystem::path& sig, const std::vector<signed_file>& files, const TrustStore& trust,
                      trust_scope scope)
{
    std::string text;
    try {
        text = read_text(sig, max_signature_bytes);
    } catch (const signing_error& e) {
        return {signature_status::invalid, {}, {}, e.what(), {}};
    }
    return verify_text(text, files, trust, scope);
}

} // namespace

bool signing_supported()
{
    return true;
}

secret_key::~secret_key()
{
    mc::crypto_wipe(seed.data(), seed.size());
}

public_key secret_key::public_part() const
{
    const key_pair pair(seed);
    return {key_id(pair.pub), publisher, pair.pub};
}

secret_key generate_key(std::string publisher)
{
    if (!valid_publisher(publisher)) {
        fail(std::format("'{}' is not a publisher name: 1 to 64 of [a-z0-9_-], as plugin.publisher", publisher));
    }
    secret_key key;
    random_bytes(key.seed);
    key.publisher = std::move(publisher);
    key.id = key.public_part().id;
    return key;
}

std::string to_text(const public_key& key)
{
    return std::format("forge-public-key 1\nid {}\npublisher {}\nkey {}\n", key.id, key.publisher, to_hex(key.key));
}

std::string to_text(const secret_key& key)
{
    return std::format("forge-secret-key 1\nid {}\npublisher {}\nseed {}\n", key.id, key.publisher, to_hex(key.seed));
}

public_key read_public_key(std::string_view text)
{
    constexpr std::string_view what = "public key";
    const auto lines = lines_of(text, what);
    if (lines.size() != 4 || lines[0] != "forge-public-key 1") {
        fail("not a forge public key (forge-public-key 1)");
    }
    public_key key;
    key.id = std::string(field(lines[1], "id", what));
    key.publisher = std::string(field(lines[2], "publisher", what));
    if (!valid_publisher(key.publisher) || !from_hex(field(lines[3], "key", what), key.key)) {
        fail("public key: invalid publisher or key");
    }
    if (key_id(key.key) != key.id) {
        fail("public key: its id doesn't match the key");
    }
    return key;
}

secret_key read_secret_key(std::string_view text)
{
    constexpr std::string_view what = "secret key";
    const auto lines = lines_of(text, what);
    if (lines.size() != 4 || lines[0] != "forge-secret-key 1") {
        fail("not a forge secret key (forge-secret-key 1)");
    }
    secret_key key;
    key.id = std::string(field(lines[1], "id", what));
    key.publisher = std::string(field(lines[2], "publisher", what));
    if (!valid_publisher(key.publisher) || !from_hex(field(lines[3], "seed", what), key.seed)) {
        fail("secret key: invalid publisher or seed");
    }
    if (key.public_part().id != key.id) {
        fail("secret key: its id doesn't match the key");
    }
    return key;
}

public_key load_public_key(const std::filesystem::path& path)
{
    try {
        return read_public_key(read_text(path, 4096));
    } catch (const signing_error& e) {
        fail(std::format("{}: {}", path.string(), e.what()));
    }
}

secret_key load_secret_key(const std::filesystem::path& path)
{
    std::string text = read_text(path, 4096);
    try {
        secret_key key = read_secret_key(text);
        mc::crypto_wipe(text.data(), text.size());
        return key;
    } catch (const signing_error& e) {
        mc::crypto_wipe(text.data(), text.size());
        fail(std::format("{}: {}", path.string(), e.what()));
    }
}

void sign_package(const std::filesystem::path& dir, const secret_key& key)
{
    const std::vector<signed_file> files = package_files(dir);
    if (files.empty()) {
        fail(std::format("{} has no file to sign", dir.string()));
    }
    write_text(dir / signature_file_name, signature_text(key, files));
}

void sign_file(const std::filesystem::path& file, const secret_key& key)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(file, ec))) {
        fail(std::format("{} is not a regular file", file.string()));
    }
    const std::vector<signed_file> files{hash_file(file, file.filename().generic_string())};
    write_text(file.string() + ".sig", signature_text(key, files));
}

signature_info verify_package(const std::filesystem::path& dir, const TrustStore& trust)
{
    const std::filesystem::path sig = dir / signature_file_name;
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::symlink_status(sig, ec))) {
        return {};
    }
    std::vector<signed_file> files;
    try {
        files = package_files(dir);
    } catch (const signing_error& e) {
        return {signature_status::invalid, {}, {}, e.what(), {}};
    }
    return verify(sig, files, trust, trust_scope::plugins);
}

signature_info verify_package(std::span<const package_file> package, const TrustStore& trust)
{
    const auto sig = std::ranges::find(package, signature_file_name, &package_file::path);
    if (sig == package.end()) {
        return {};
    }
    if (sig->bytes.size() > max_signature_bytes) {
        return {signature_status::invalid, {}, {}, std::format("{} is too large", signature_file_name), {}};
    }
    std::vector<signed_file> files;
    files.reserve(package.size());
    for (const package_file& f : package) {
        if (f.path != signature_file_name) {
            files.push_back({f.path, f.bytes.size(), sha512_hex(f.bytes)});
        }
    }
    const std::string_view text(reinterpret_cast<const char*>(sig->bytes.data()), sig->bytes.size());
    return verify_text(text, files, trust, trust_scope::plugins);
}

signature_info verify_file(const std::filesystem::path& file, const TrustStore& trust, trust_scope scope)
{
    const std::filesystem::path sig = file.string() + ".sig";
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::symlink_status(sig, ec))) {
        return {};
    }
    std::vector<signed_file> files;
    try {
        files.push_back(hash_file(file, file.filename().generic_string()));
    } catch (const signing_error& e) {
        return {signature_status::invalid, {}, {}, e.what(), {}};
    }
    return verify(sig, files, trust, scope);
}

std::string sha512_hex(std::span<const uint8_t> bytes)
{
    std::array<uint8_t, 64> hash{};
    mc::crypto_sha512(hash.data(), bytes.data(), bytes.size());
    return to_hex(hash);
}

#else // FORGE_SIGNING

namespace {
[[noreturn]] void unsupported()
{
    fail("this build has no signing support (FORGE_SIGNING=OFF)");
}
} // namespace

bool signing_supported()
{
    return false;
}
secret_key::~secret_key()
{
    seed.fill(0);
}
public_key secret_key::public_part() const
{
    unsupported();
}
secret_key generate_key(std::string)
{
    unsupported();
}
std::string to_text(const public_key&)
{
    unsupported();
}
std::string to_text(const secret_key&)
{
    unsupported();
}
public_key read_public_key(std::string_view)
{
    unsupported();
}
secret_key read_secret_key(std::string_view)
{
    unsupported();
}
public_key load_public_key(const std::filesystem::path&)
{
    unsupported();
}
secret_key load_secret_key(const std::filesystem::path&)
{
    unsupported();
}
void sign_package(const std::filesystem::path&, const secret_key&)
{
    unsupported();
}
void sign_file(const std::filesystem::path&, const secret_key&)
{
    unsupported();
}
signature_info verify_package(const std::filesystem::path&, const TrustStore&)
{
    return {signature_status::none, {}, {}, "this build doesn't verify signatures (FORGE_SIGNING=OFF)", {}};
}
signature_info verify_package(std::span<const package_file>, const TrustStore&)
{
    return {signature_status::none, {}, {}, "this build doesn't verify signatures (FORGE_SIGNING=OFF)", {}};
}
signature_info verify_file(const std::filesystem::path&, const TrustStore&, trust_scope)
{
    return {signature_status::none, {}, {}, "this build doesn't verify signatures (FORGE_SIGNING=OFF)", {}};
}
std::string sha512_hex(std::span<const uint8_t>)
{
    unsupported();
}

#endif // FORGE_SIGNING

} // namespace forge
