// Package archives: written, read, and every archive that is refused.

#include <forge/archive.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#if FORGE_ARCHIVES

namespace {

constexpr size_t plenty = size_t{1} << 20;

forge::package_file file(std::string path, std::string_view content)
{
    return {std::move(path), {content.begin(), content.end()}};
}

std::vector<forge::package_file> sample()
{
    return {file("assets/a b.txt", "spaces in names are fine\n"), file("empty", ""),
            file("forge.toml", "manifest_version = 1\n"), file("main.lua", std::string(5000, 'x'))};
}

// Every `from` in `archive` made `to`, of the same size: names are in it twice.
void rename(std::vector<uint8_t>& archive, std::string_view from, std::string_view to)
{
    REQUIRE(from.size() == to.size());
    int found = 0;
    for (auto at = archive.begin();; ++found) {
        at = std::search(at, archive.end(), from.begin(), from.end());
        if (at == archive.end()) {
            break;
        }
        at = std::ranges::copy(to, at).out;
    }
    REQUIRE(found == 2);
}

// The first entry of `archive`'s central directory: where its fields are.
uint8_t* entry(std::vector<uint8_t>& archive)
{
    constexpr std::string_view mark = "PK\x01\x02";
    const auto at = std::search(archive.begin(), archive.end(), mark.begin(), mark.end());
    REQUIRE(at != archive.end());
    return &*at;
}

void refused(const std::vector<uint8_t>& archive, const char* why, size_t max = plenty)
{
    CAPTURE(why);
    CHECK_THROWS_WITH_AS(static_cast<void>(forge::read_archive(archive, max)), doctest::Contains(why),
                         forge::archive_error);
}

} // namespace

TEST_CASE("archives: what is written is read, and always the same")
{
    std::vector<forge::package_file> files = sample();
    const std::vector<uint8_t> archive = forge::write_archive(files);
    CHECK(archive.size() < 1000); // compressed
    CHECK(forge::read_archive(archive, plenty) == files);
    std::ranges::reverse(files);
    CHECK(forge::write_archive(files) == archive);
}

TEST_CASE("archives: what is refused")
{
    SUBCASE("not an archive, or a part of one")
    {
        refused({}, "not a package archive");
        refused({'n', 'o', 'p', 'e'}, "not a package archive");
        std::vector<uint8_t> cut = forge::write_archive(sample());
        cut.resize(cut.size() / 2);
        refused(cut, "not a package archive");
    }
    SUBCASE("paths out of the package")
    {
        for (const std::string_view path :
             {"../evil", "/a/evil", "a//evil", "./aevil", "a\\bevil", "a/../ev", "a/evil/"}) {
            std::vector<uint8_t> archive = forge::write_archive(std::vector{file("ab/evil", "x")});
            CAPTURE(path);
            REQUIRE(path.size() == 7);
            rename(archive, "ab/evil", path);
            CHECK_THROWS_AS(static_cast<void>(forge::read_archive(archive, plenty)), forge::archive_error);
            CHECK_THROWS_AS(static_cast<void>(forge::write_archive(std::vector{file(std::string(path), "x")})),
                            forge::archive_error);
        }
    }
    SUBCASE("a name with a NUL: not the name before it")
    {
        std::vector<uint8_t> archive = forge::write_archive(std::vector{file("main.lua_x", "x")});
        rename(archive, "main.lua_x", std::string_view("main.lua\0x", 10));
        refused(archive, "not a path in a package");
    }
    SUBCASE("the same path twice")
    {
        std::vector<uint8_t> archive = forge::write_archive(std::vector{file("one", "1"), file("two", "2")});
        rename(archive, "two", "one");
        refused(archive, "one is in the archive twice");
        CHECK_THROWS_AS(static_cast<void>(forge::write_archive(std::vector{file("one", "1"), file("one", "2")})),
                        forge::archive_error);
    }
    SUBCASE("a symbolic link")
    {
        std::vector<uint8_t> archive = forge::write_archive(std::vector{file("link", "/etc/passwd")});
        entry(archive)[41] = 0xA1; // S_IFLNK, in the high half of the attributes
        refused(archive, "not a regular file");
    }
    SUBCASE("encryption, and other compressions")
    {
        std::vector<uint8_t> archive = forge::write_archive(std::vector{file("a", "x")});
        entry(archive)[8] |= 1U;
        refused(archive, "encrypted");
        archive = forge::write_archive(std::vector{file("a", "x")});
        entry(archive)[10] = 12; // bzip2
        refused(archive, "encrypted, or compressed");
    }
    SUBCASE("more than the limit, whatever it says")
    {
        std::vector<uint8_t> archive = forge::write_archive(sample());
        refused(archive, "more than 5000 bytes", 5000);
        archive = forge::write_archive(std::vector{file("bomb", std::string(100000, '0'))});
        CHECK(archive.size() < 1000);
        refused(archive, "more than 50000 bytes", 50000);
        // It claims to be smaller than it is.
        entry(archive)[24] = 10;
        entry(archive)[25] = 0;
        entry(archive)[26] = 0;
        refused(archive, "damaged", 50000);
    }
    SUBCASE("too many files")
    {
        std::vector<forge::package_file> files;
        for (size_t i = 0; i <= forge::max_archive_files; ++i) {
            files.push_back(file(std::to_string(i), ""));
        }
        CHECK_THROWS_AS(static_cast<void>(forge::write_archive(files)), forge::archive_error);
        files.pop_back();
        CHECK(forge::read_archive(forge::write_archive(files), plenty).size() == forge::max_archive_files);
    }
    SUBCASE("changed content")
    {
        std::vector<uint8_t> archive = forge::write_archive(std::vector{file("a", "stored as it is")});
        const std::string_view text = "stored";
        const auto at = std::search(archive.begin(), archive.end(), text.begin(), text.end());
        if (at != archive.end()) {
            *at = 'S';
            refused(archive, "damaged");
        }
    }
}

TEST_CASE("archives: a mangled one never crashes, nor gives a bad path or too much")
{
    const std::vector<forge::package_file> files = sample();
    const std::vector<uint8_t> original = forge::write_archive(files);
    const char* env = std::getenv("FORGE_FUZZ_ITERATIONS");
    const int iterations = env != nullptr ? std::atoi(env) : 2000;
    std::mt19937 rng(1234);
    for (int i = 0; i < iterations; ++i) {
        std::vector<uint8_t> archive = original;
        for (unsigned e = 0, edits = 1 + (rng() % 4); e < edits; ++e) {
            const auto at = static_cast<std::ptrdiff_t>(rng() % archive.size());
            switch (rng() % 3) {
            case 0: archive[static_cast<size_t>(at)] = static_cast<uint8_t>(rng()); break;
            case 1: archive.erase(archive.begin() + at); break;
            default: archive.insert(archive.begin() + at, static_cast<uint8_t>(rng())); break;
            }
        }
        try {
            size_t size = 0;
            for (const forge::package_file& f : forge::read_archive(archive, plenty)) {
                CHECK(forge::valid_package_path(f.path));
                size += f.bytes.size();
            }
            CHECK(size <= plenty);
        } catch (const forge::archive_error&) { // refused: fine
        }
    }
}

#else

TEST_CASE("archives: unavailable in this build")
{
    CHECK_FALSE(forge::archives_supported());
    CHECK_THROWS_AS(static_cast<void>(forge::read_archive({}, 1)), forge::archive_error);
}

#endif
