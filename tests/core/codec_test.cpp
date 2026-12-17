// The Forge encoding: C++ values by reflection (forge/codec.hpp), the type
// table, and the kernel's validation of untrusted encoded values.

#include <forge/codec.hpp>
#include <forge/types.hpp>

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {

struct tag {
    std::string label;
    bool pinned = false;
};

struct user {
    int64_t id = 0;
    std::string name;
    std::vector<tag> tags;
    std::optional<double> score;
    std::vector<std::byte> avatar;
    int32_t level = 0;

    bool operator==(const user&) const = default;
};

bool operator==(const tag& a, const tag& b)
{
    return a.label == b.label && a.pinned == b.pinned;
}

std::vector<user> sample()
{
    return {
        {1, "ada", {{"admin", true}, {"ops", false}}, 9.5, {std::byte{0}, std::byte{255}}, 3},
        {2, "\xC3\xA9mile", {}, std::nullopt, {}, -1},
    };
}

std::span<const std::byte> as_bytes(const std::string& s)
{
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

template <class T>
bool decodes(const std::string& bytes)
{
    try {
        static_cast<void>(forge::decode<T>(bytes));
        return true;
    } catch (const forge::codec_error&) {
        return false;
    }
}

} // namespace

TEST_CASE("codec: records, lists, options and bytes round trip")
{
    const auto users = sample();
    const std::string bytes = forge::encode(users);
    CHECK(forge::decode<std::vector<user>>(bytes) == users);

    CHECK(forge::decode<int64_t>(forge::encode(int64_t{-42})) == -42);
    CHECK(forge::decode<std::optional<std::string>>(forge::encode(std::optional<std::string>{"x"})) == "x");
    CHECK(forge::decode<std::optional<std::string>>(forge::encode(std::optional<std::string>{})) == std::nullopt);
    // The layout of docs/encoding.md: u32 count, then the fields in order.
    CHECK(forge::encode(std::vector<int32_t>{1, 2})
          == std::string("\x02\x00\x00\x00\x01\x00\x00\x00\x02\x00\x00\x00", 12));
    CHECK(forge::encode(tag{"a", true})
          == std::string("\x01\x00\x00\x00"
                         "a\x01",
                         6));
}

TEST_CASE("codec: types by reflection")
{
    forge::type_table types;
    const forge::type_ref t = forge::register_type<std::vector<user>>(types);
    CHECK(types.name_of(t) == "list<user>");
    const forge::type_desc* u = types.find_record("user");
    REQUIRE(u != nullptr);
    REQUIRE(u->fields.size() == 6);
    CHECK(u->fields[0] == forge::field{"id", FORGE_TYPE_I64});
    CHECK(types.name_of(u->fields[2].type) == "list<tag>");
    CHECK(types.name_of(u->fields[3].type) == "option<f64>");
    CHECK(types.name_of(u->fields[4].type) == "bytes");
    // Registering again changes nothing.
    const size_t count = types.types().size();
    CHECK(forge::register_type<std::vector<user>>(types) == t);
    CHECK(types.types().size() == count);

    // What the C++ side writes, the kernel accepts.
    CHECK(forge::validate_value(types, t, as_bytes(forge::encode(sample()))).empty());
}

TEST_CASE("codec: the type table refuses invalid types")
{
    forge::type_table types;
    CHECK_THROWS_AS(types.add_record("empty", {}), forge::type_error);
    CHECK_THROWS_AS(types.add_record("bad name", {{"x", FORGE_TYPE_I32}}), forge::type_error);
    CHECK_THROWS_AS(types.add_record("r", {{"x", FORGE_TYPE_I32}, {"x", FORGE_TYPE_I32}}), forge::type_error);
    CHECK_THROWS_AS(types.add_record("r", {{"x", 999}}), forge::type_error);
    CHECK_THROWS_AS(types.add_list(FORGE_TYPE_VOID), forge::type_error);
    CHECK_THROWS_AS(types.add_list(FORGE_TYPE_ARGS), forge::type_error);
    const auto r = types.add_record("r", {{"x", FORGE_TYPE_I32}});
    CHECK(types.add_record("r", {{"x", FORGE_TYPE_I32}}) == r); // the same again
    CHECK_THROWS_AS(types.add_record("r", {{"y", FORGE_TYPE_I32}}), forge::type_error); // another "r"
    CHECK(types.add_list(r) == types.add_list(r));
}

TEST_CASE("codec: hostile values are refused by both the kernel and the decoder")
{
    forge::type_table types;
    const auto list_str = forge::register_type<std::vector<std::string>>(types);
    const auto opt_bool = forge::register_type<std::optional<bool>>(types);
    const auto nested = forge::register_type<std::vector<std::vector<std::vector<int32_t>>>>(types);

    const auto refused = [&](forge::type_ref t, const std::string& bytes, std::string_view why) {
        const std::string got = forge::validate_value(types, t, as_bytes(bytes));
        CHECK_MESSAGE(got.contains(why), got);
    };
    refused(list_str, std::string("\x01\x00\x00", 3), "truncated list length");
    refused(list_str, std::string("\xFF\xFF\xFF\xFF", 4), "list of 4294967295 elements in 0 bytes");
    refused(list_str,
            std::string("\x01\x00\x00\x00\x05\x00\x00\x00"
                        "ab",
                        10),
            "string of 5 bytes in 2");
    refused(list_str,
            std::string("\x01\x00\x00\x00\x02\x00\x00\x00"
                        "\xC0\xAF",
                        10),
            "not valid UTF-8"); // overlong
    refused(list_str,
            std::string("\x00\x00\x00\x00"
                        "x",
                        5),
            "1 bytes after the value");
    refused(opt_bool, std::string("\x02", 1), "invalid option byte 2");
    refused(opt_bool, std::string("\x01\x07", 2), "invalid bool byte 7");
    refused(nested,
            std::string("\x01\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00"
                        "\x01\x00\x00",
                        15),
            "truncated i32");

    CHECK_FALSE(decodes<std::vector<std::string>>(std::string("\xFF\xFF\xFF\xFF", 4)));
    CHECK_FALSE(decodes<std::vector<std::string>>(std::string("\x01\x00\x00\x00\x02\x00\x00\x00"
                                                              "\xED\xA0",
                                                              10)));
    CHECK_FALSE(decodes<std::optional<bool>>(std::string("\x01\x07", 2)));

    // Nesting beyond the limit.
    std::string deep;
    for (int i = 0; i < 40; ++i) {
        deep += std::string("\x01", 1); // option: present
    }
    deep += std::string("\x01", 1);
    forge::type_ref t = FORGE_TYPE_BOOL;
    for (int i = 0; i < 40; ++i) {
        t = types.add_option(t);
    }
    CHECK(forge::validate_value(types, t, as_bytes(deep)).contains("nested deeper than 32"));
    forge::value_limits loose;
    loose.max_depth = 64;
    CHECK(forge::validate_value(types, t, as_bytes(deep), loose).empty());

    forge::value_limits small;
    small.max_bytes = 4;
    CHECK(forge::validate_value(types, list_str, as_bytes(forge::encode(std::vector<std::string>{"long"})), small)
              .contains("exceeds the limit"));
}

TEST_CASE("codec: the kernel and the decoder agree on mutated input")
{
    forge::type_table types;
    const forge::type_ref t = forge::register_type<std::vector<user>>(types);
    const std::string valid = forge::encode(sample());

    std::mt19937 rng(1234); // deterministic
    for (int i = 0; i < 20000; ++i) {
        std::string bytes = valid;
        const int edits = 1 + static_cast<int>(rng() % 4);
        for (int e = 0; e < edits; ++e) {
            switch (rng() % 3) {
            case 0: // flip a byte
                bytes[rng() % bytes.size()] = static_cast<char>(rng());
                break;
            case 1: // truncate
                bytes.resize(rng() % (bytes.size() + 1));
                break;
            default: // insert a byte
                bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(rng() % (bytes.size() + 1)),
                             static_cast<char>(rng()));
                break;
            }
            if (bytes.empty()) {
                break;
            }
        }
        const bool kernel = forge::validate_value(types, t, as_bytes(bytes)).empty();
        const bool decoder = decodes<std::vector<user>>(bytes);
        REQUIRE_MESSAGE(kernel == decoder, "mutation ", i);
    }
}

TEST_CASE("codec: UTF-8")
{
    CHECK(forge::valid_utf8(""));
    CHECK(forge::valid_utf8("plain"));
    CHECK(forge::valid_utf8("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80")); // é € 😀
    CHECK_FALSE(forge::valid_utf8("\xC0\x80")); // overlong NUL
    CHECK_FALSE(forge::valid_utf8("\xED\xA0\x80")); // surrogate
    CHECK_FALSE(forge::valid_utf8("\xF4\x90\x80\x80")); // above U+10FFFF
    CHECK_FALSE(forge::valid_utf8("\xE2\x82")); // truncated
    CHECK_FALSE(forge::valid_utf8("\x80")); // continuation alone
}
