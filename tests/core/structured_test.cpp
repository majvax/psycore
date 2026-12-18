// Structured values through the whole C++ path: the SDK registers their types
// with the registry, the kernel validates encoded arguments before a service
// sees them, and results come back encoded.

#include <forge/backend.hpp>
#include <forge/codec.hpp>
#include <forge/registry.hpp>

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct item {
    std::string name;
    int64_t qty = 0;
};

struct order {
    int64_t id = 0;
    std::vector<item> items;
    std::optional<std::string> note;
};

struct shop {
    int64_t total(const order& o) const
    {
        int64_t n = 0;
        for (const item& i : o.items) {
            n += i.qty;
        }
        return n;
    }
    std::optional<order> find(int64_t id) const
    {
        if (id != 7) {
            return std::nullopt;
        }
        return order{7, {{"tea", 2}}, "fragile"};
    }
    int32_t size(const std::vector<std::byte>& blob) const { return static_cast<int32_t>(blob.size()); }
};

class caller final : public forge::plugin {
public:
    caller() : plugin(forge::plugin_spec{"caller", {}, {}, {}, {}, {}}) { }
    [[nodiscard]] std::string_view type() const override { return "test"; }
    std::optional<int32_t> call(std::string_view) override { return std::nullopt; }
    [[nodiscard]] const std::string& last_error() const override { return error_; }
    [[nodiscard]] bool has_tasks() const override { return false; }
    std::unique_ptr<forge::plugin_worker> make_worker() override { return nullptr; }
    void complete(int64_t, forge::task_outcome) override { }
    int32_t deliver(int32_t, std::span<const forge_value>) override { return 0; }

private:
    std::string error_;
};

forge_value encoded(const std::string& bytes)
{
    forge_value v{FORGE_TYPE_ENCODED, {}};
    v.as.str = {bytes.data(), bytes.size()};
    return v;
}

std::string_view text(const forge_value& v)
{
    return {v.as.str.data, v.as.str.len};
}

struct fixture {
    forge::Registry registry;
    const forge::Service* service = nullptr;
    caller who;
    forge::Limits limits;

    fixture()
    {
        registry.add_library("shop", [](forge::registrar& r) {
            r.service<shop>("shop")
                .method<&shop::total>("total", {"o"})
                .method<&shop::find>("find", {"id"})
                .method<&shop::size>("size", {"blob"});
        });
        service = registry.find("shop");
        REQUIRE(service != nullptr);
    }

    forge::call_result call(size_t method, std::vector<forge_value> args)
    {
        return forge::invoke(who, limits, *service, service->methods.at(method), args, forge::call_site::main);
    }
};

} // namespace

TEST_CASE("structured: the SDK registers types by reflection")
{
    fixture f;
    const forge::type_table& types = f.registry.types();
    REQUIRE(types.find_record("item") != nullptr);
    REQUIRE(types.find_record("order") != nullptr);
    CHECK(types.name_of(types.find_record("order")->fields[1].type) == "list<item>");
    CHECK(f.service->methods[0].import_name() == "total(order)->i64");
    CHECK(f.service->methods[1].import_name() == "find(i64)->option<order>");
    CHECK(f.service->methods[2].import_name() == "size(bytes)->i32");
}

TEST_CASE("structured: encoded arguments and results through the kernel")
{
    fixture f;
    const std::string o = forge::encode(order{1, {{"tea", 2}, {"cake", 3}}, std::nullopt});
    auto r = f.call(0, {encoded(o)});
    REQUIRE_MESSAGE(r.ok(), r.error());
    CHECK(r.value().as.i64 == 5);

    r = f.call(1, {forge::to_abi(int64_t{7})});
    REQUIRE(r.ok());
    REQUIRE(r.value().type == FORGE_TYPE_ENCODED);
    const auto found = forge::decode<std::optional<order>>(text(r.value()));
    REQUIRE(found.has_value());
    CHECK(found->items.at(0).name == "tea");
    CHECK(found->note == "fragile");

    r = f.call(1, {forge::to_abi(int64_t{8})});
    REQUIRE(r.ok());
    CHECK(text(r.value()) == std::string_view("\0", 1)); // none

    const std::string blob = forge::encode(std::vector<std::byte>(5));
    r = f.call(2, {encoded(blob)});
    REQUIRE(r.ok());
    CHECK(r.value().as.i32 == 5);
}

TEST_CASE("structured: the kernel refuses invalid encoded arguments")
{
    fixture f;
    // Not encoded at all.
    auto r = f.call(0, {forge::to_abi(std::string_view("order"))});
    CHECK(r.error() == "shop.total: argument 1 (o) is a str, expected a order");
    CHECK(r.error_code() == FORGE_ERROR_INVALID_ARGUMENT);

    // Truncated, trailing bytes, an invalid UTF-8 name.
    std::string o = forge::encode(order{1, {{"tea", 2}}, std::nullopt});
    r = f.call(0, {encoded(o.substr(0, o.size() - 1))});
    CHECK(r.error().starts_with("shop.total: argument 1 (o) is not a valid order: "));
    r = f.call(0, {encoded(o + "x")});
    CHECK(r.error().contains("1 bytes after the value"));
    std::string bad_utf8 = o;
    bad_utf8[bad_utf8.find("tea")] = '\xFF';
    r = f.call(0, {encoded(bad_utf8)});
    CHECK(r.error().contains("not valid UTF-8"));

    // Limits: the whole value, and its nesting.
    f.limits.max_string_bytes = 8;
    r = f.call(0, {encoded(o)});
    CHECK(r.error().contains("exceeds the limit"));
    f.limits = {};
    f.limits.max_value_depth = 2; // order > list > item
    r = f.call(0, {encoded(o)});
    CHECK(r.error().contains("nested deeper than 2"));
}

TEST_CASE("structured: a library that fails leaves no types behind")
{
    forge::Registry registry;
    CHECK_THROWS_AS(registry.add_library("broken",
                                         [](forge::registrar& r) {
                                             r.service<shop>("shop").method<&shop::total>("total", {"o"});
                                             throw std::runtime_error("no");
                                         }),
                    forge::registry_error);
    CHECK(registry.types().types().empty());

    // C libraries describe their types themselves; invalid ones are refused.
    registry.add_library("c", [](const forge_registrar* r) -> int32_t {
        const forge_field fields[] = {{"x", FORGE_TYPE_I32}, {"x", FORGE_TYPE_I32}};
        const forge_type_desc dup{FORGE_KIND_RECORD, "pair", 0, fields, 2};
        const forge_type_desc unknown{FORGE_KIND_LIST, nullptr, 9999, nullptr, 0};
        const forge_type_desc no_fields{FORGE_KIND_RECORD, "p", 0, nullptr, 3};
        const forge_type_desc odd{42, nullptr, 0, nullptr, 0};
        const forge_type_desc ok{FORGE_KIND_RECORD, "pair", 0, fields, 1};
        const bool refused = r->add_type(r->host, &dup) == 0 && r->add_type(r->host, &unknown) == 0
                             && r->add_type(r->host, &no_fields) == 0 && r->add_type(r->host, &odd) == 0
                             && r->add_type(r->host, nullptr) == 0;
        return refused && r->add_type(r->host, &ok) >= FORGE_TYPE_FIRST_STRUCTURED ? 0 : 1;
    });
    CHECK(registry.types().find_record("pair") != nullptr);
}
