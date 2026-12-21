// Signatures: keys, packages and files, signed, verified and tampered with.

#include <forge/signing.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <random>
#include <string>

#if FORGE_SIGNING

namespace {

struct sig_dir {
    std::filesystem::path path;
    sig_dir()
        : path(std::filesystem::temp_directory_path()
               / std::format("forge-signing-test-{}-{}", std::chrono::steady_clock::now().time_since_epoch().count(),
                             std::random_device{}()))
    {
        std::filesystem::create_directories(path);
    }
    ~sig_dir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    sig_dir(const sig_dir&) = delete;
    sig_dir& operator=(const sig_dir&) = delete;

    std::filesystem::path write(const std::string& name, std::string_view content) const
    {
        const auto p = path / name;
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << content;
        return p;
    }
    std::string read(const std::string& name) const
    {
        std::ifstream in(path / name, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

// A package with a few files, signed by `key`.
std::filesystem::path package(const sig_dir& d, const forge::secret_key& key)
{
    d.write("pkg/forge.toml", "manifest_version = 1\n");
    d.write("pkg/main.lua", "return {}\n");
    d.write("pkg/assets/a b.txt", "spaces in names are fine\n");
    forge::sign_package(d.path / "pkg", key);
    return d.path / "pkg";
}

} // namespace

TEST_CASE("signing: Ed25519 and SHA-512 are the standard ones (RFC 8032, FIPS 180)")
{
    forge::secret_key key;
    const std::string seed = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
    for (size_t i = 0; i < 32; ++i) {
        key.seed[i] = static_cast<uint8_t>(std::stoi(seed.substr(2 * i, 2), nullptr, 16));
    }
    key.publisher = "rfc8032";
    const forge::public_key pub = key.public_part();
    std::string hex;
    for (uint8_t b : pub.key) {
        hex += std::format("{:02x}", b);
    }
    CHECK(hex == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    const std::string abc = "abc";
    CHECK(forge::sha512_hex({reinterpret_cast<const uint8_t*>(abc.data()), abc.size()})
          == "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
             "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

TEST_CASE("signing: keys as text, checked when read")
{
    const forge::secret_key key = forge::generate_key("example-studio");
    CHECK(key.id.size() == 16);
    const forge::public_key pub = key.public_part();
    CHECK(pub.id == key.id);
    CHECK(pub.publisher == "example-studio");
    CHECK(forge::read_public_key(forge::to_text(pub)) == pub);
    CHECK(forge::read_secret_key(forge::to_text(key)).seed == key.seed);
    CHECK(forge::generate_key("example-studio").id != key.id);

    std::string text = forge::to_text(pub);
    text[text.find("id ") + 3] = text[text.find("id ") + 3] == '0' ? '1' : '0';
    CHECK_THROWS_WITH_AS(static_cast<void>(forge::read_public_key(text)), doctest::Contains("doesn't match"),
                         forge::signing_error);
    CHECK_THROWS_AS(static_cast<void>(forge::read_public_key("garbage\n")), forge::signing_error);
    CHECK_THROWS_AS(static_cast<void>(forge::read_public_key(forge::to_text(key))), forge::signing_error);
    CHECK_THROWS_AS(static_cast<void>(forge::read_secret_key(forge::to_text(pub))), forge::signing_error);
    CHECK_THROWS_AS(static_cast<void>(forge::generate_key("")), forge::signing_error);
    CHECK_THROWS_AS(static_cast<void>(forge::generate_key("bad\nname")), forge::signing_error);
    CHECK_THROWS_AS(static_cast<void>(forge::generate_key("Example Studio")), forge::signing_error);
}

TEST_CASE("signing: a package signed by a trusted key, and every way it stops being trusted")
{
    sig_dir d;
    const forge::secret_key key = forge::generate_key("example-studio");
    const auto pkg = package(d, key);
    forge::TrustStore trust;
    trust.add(key.public_part());

    auto s = forge::verify_package(pkg, trust);
    CHECK(s.status == forge::signature_status::trusted);
    CHECK(s.key_id == key.id);
    CHECK(s.publisher == "example-studio");
    REQUIRE(s.files.size() == 3);
    CHECK(s.files[0].path == "assets/a b.txt");
    CHECK(s.files[1].path == "forge.toml");
    CHECK(s.files[2].path == "main.lua");

    // Unknown key, or a key for libraries only, or revoked: untrusted.
    CHECK(forge::verify_package(pkg, forge::TrustStore{}).status == forge::signature_status::untrusted);
    forge::TrustStore libraries;
    libraries.add(key.public_part(), forge::trust_scope::libraries);
    CHECK(forge::verify_package(pkg, libraries).status == forge::signature_status::untrusted);
    forge::TrustStore revoked = trust;
    revoked.is_revoked = [&](const forge::public_key& k) { return k.id == key.id; };
    CHECK(forge::verify_package(pkg, revoked).status == forge::signature_status::untrusted);

    const std::string original = d.read("pkg/main.lua");
    const auto invalid = [&](std::string_view why) {
        const auto r = forge::verify_package(pkg, trust);
        CHECK(r.status == forge::signature_status::invalid);
        CHECK(r.problem.contains(why));
        CHECK(r.files.empty());
    };
    SUBCASE("a changed file")
    {
        d.write("pkg/main.lua", "return { evil = true }\n");
        invalid("main.lua was changed");
    }
    SUBCASE("the same size, another byte")
    {
        std::string evil = original;
        evil[0] = 'R';
        d.write("pkg/main.lua", evil);
        invalid("main.lua was changed");
    }
    SUBCASE("an extra file")
    {
        d.write("pkg/assets/payload.lua", "os.exit()\n");
        invalid("assets/payload.lua is not signed");
    }
    SUBCASE("a missing file")
    {
        std::filesystem::remove(pkg / "assets" / "a b.txt");
        invalid("assets/a b.txt is signed but missing");
    }
    SUBCASE("files listed again with their new hashes, but the signature is the old one")
    {
        d.write("pkg/main.lua", "return { evil = true }\n");
        const forge::secret_key other = forge::generate_key("example-studio");
        forge::sign_package(pkg, other); // a valid signature by another key...
        std::string sig = d.read("pkg/forge.sig");
        const std::string other_line = "key " + other.id;
        sig.replace(sig.find(other_line), other_line.size(), "key " + key.id); // ...claiming the trusted one
        d.write("pkg/forge.sig", sig);
        invalid("doesn't match");
    }
    SUBCASE("a link")
    {
        // Windows makes links only with Developer Mode or as administrator.
        std::error_code ec;
        std::filesystem::create_symlink("/etc/hostname", pkg / "link", ec);
        if (ec) {
            MESSAGE("skipped: cannot make a link here (", ec.message(), ")");
        } else {
            invalid("not a regular file");
            CHECK_THROWS_AS(forge::sign_package(pkg, key), forge::signing_error);
        }
    }
    SUBCASE("a mangled signature file")
    {
        std::string sig = d.read("pkg/forge.sig");
        sig.back() = ' ';
        d.write("pkg/forge.sig", sig);
        invalid("forge.sig");
    }
}

TEST_CASE("signing: unsigned packages, and signed files (libraries)")
{
    sig_dir d;
    d.write("pkg/forge.toml", "x");
    const forge::TrustStore none;
    CHECK(forge::verify_package(d.path / "pkg", none).status == forge::signature_status::none);

    const forge::secret_key key = forge::generate_key("vendor");
    const auto lib = d.write("libstore.so", "\x7f"
                                            "ELF pretend");
    CHECK(forge::verify_file(lib, none).status == forge::signature_status::none);
    forge::sign_file(lib, key);
    CHECK(std::filesystem::exists(d.path / "libstore.so.sig"));
    forge::TrustStore trust;
    trust.add(key.public_part(), forge::trust_scope::libraries);
    CHECK(forge::verify_file(lib, trust).status == forge::signature_status::trusted);
    CHECK(forge::verify_file(lib, trust, forge::trust_scope::plugins).status == forge::signature_status::untrusted);
    d.write("libstore.so", "\x7f"
                           "ELF evil");
    CHECK(forge::verify_file(lib, trust).status == forge::signature_status::invalid);
}

TEST_CASE("signing: a mangled forge.sig is never trusted, and never crashes")
{
    sig_dir d;
    const forge::secret_key key = forge::generate_key("example-studio");
    const auto pkg = package(d, key);
    forge::TrustStore trust;
    trust.add(key.public_part());
    const std::string original = d.read("pkg/forge.sig");
    const char* env = std::getenv("FORGE_FUZZ_ITERATIONS");
    const int iterations = env != nullptr ? std::atoi(env) : 300;
    std::mt19937 rng(1234);
    for (int i = 0; i < iterations; ++i) {
        std::string sig = original;
        const int edits = 1 + static_cast<int>(rng() % 4);
        for (int e = 0; e < edits; ++e) {
            const size_t at = rng() % sig.size();
            switch (rng() % 3) {
            case 0: sig[at] = static_cast<char>(rng() % 256); break;
            case 1: sig.erase(at, 1 + (rng() % 8)); break;
            default: sig.insert(at, 1, "0af \n"[rng() % 5]); break;
            }
        }
        if (sig == original) {
            continue;
        }
        d.write("pkg/forge.sig", sig);
        const auto s = forge::verify_package(pkg, trust);
        CAPTURE(sig);
        CHECK(s.status != forge::signature_status::trusted);
    }
}

#else

TEST_CASE("signing: unavailable in this build")
{
    CHECK_FALSE(forge::signing_supported());
    CHECK(forge::verify_package(".", forge::TrustStore{}).status == forge::signature_status::none);
    CHECK_THROWS_AS(static_cast<void>(forge::generate_key("x")), forge::signing_error);
}

#endif
