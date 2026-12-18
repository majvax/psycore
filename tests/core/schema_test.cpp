// The schema: what a registry's services look like, as JSON, without loading
// anything.

#include <forge/schema.hpp>

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

int64_t add(int64_t a, int64_t b)
{
    return a + b;
}

std::string shout(std::string_view s)
{
    return std::string(s) + "!";
}

void log_all(const forge::args&)
{
}

inline constexpr forge::event<int64_t> tick{"app.tick", {"dt"}};
inline constexpr forge::event<std::string_view, std::vector<std::optional<int32_t>>> said{"app.chat.said"};

// Reads a schema for its exceptions only.
void parse(std::string_view json)
{
    static_cast<void>(forge::schema::from_json(json));
}

forge::schema::document sample()
{
    forge::Registry registry;
    registry.add_library("app", [](forge::registrar& r) {
        r.service("math").function<&add>("add", {"a", "b"});
        r.service("text").function<&shout>("shout", {"s"}, forge::any_thread).function<&log_all>("log");
        r.event(tick);
        r.event(said);
    });
    return forge::schema::of(registry);
}

} // namespace

TEST_CASE("schema: a registry's services")
{
    const auto doc = sample();
    CHECK(doc.version == forge::schema::current_version);
    CHECK_FALSE(doc.forge.empty());
    REQUIRE(doc.services.size() == 2);

    const auto& math = doc.services[0];
    CHECK(math.name == "math");
    CHECK(math.library == "app");
    REQUIRE(math.methods.size() == 1);
    CHECK(math.methods[0].name == "add");
    CHECK(math.methods[0].result == "i64");
    CHECK_FALSE(math.methods[0].any_thread);
    CHECK(math.methods[0].params == std::vector<forge::schema::param>{{"a", "i64"}, {"b", "i64"}});

    const auto& text = doc.services[1];
    CHECK(text.methods[0].any_thread);
    CHECK(text.methods[0].result == "str");
    CHECK(text.methods[1].params == std::vector<forge::schema::param>{{"arg0", "args"}});
    CHECK(text.methods[1].result == "void");
    CHECK(forge::schema::validate(doc).empty());
}

TEST_CASE("schema: JSON round trip")
{
    const auto doc = sample();
    const std::string json = forge::schema::to_json(doc);
    CHECK(json.contains("\"name\": \"math\""));
    CHECK(forge::schema::from_json(json) == doc);
    CHECK(forge::schema::from_json(forge::schema::to_json(doc, false)) == doc);
}

TEST_CASE("schema: untrusted JSON is checked")
{
    using forge::schema::schema_error;
    CHECK_THROWS_AS(parse("not json"), schema_error);
    CHECK_THROWS_AS(parse(R"({"version":1,"services":[],"extra":true})"), schema_error); // unknown key
    CHECK_THROWS_AS(parse(R"({"services":[]})"), schema_error); // no version
    CHECK_THROWS_AS(parse(R"({"version":99,"services":[]})"), schema_error); // from the future

    const auto service = [](std::string_view methods) {
        return std::string(R"({"version":1,"forge":"0","services":[{"name":"s","library":"l","methods":[)")
               + std::string(methods) + "]}]}";
    };
    CHECK_NOTHROW(parse(service(R"({"name":"m","params":[{"name":"x","type":"i32"}],"result":"str"})")));
    CHECK_THROWS_AS(parse(service(R"({"name":"m","params":[{"name":"x","type":"int"}]})")), schema_error);
    CHECK_THROWS_AS(parse(service(R"({"name":"m","params":[],"result":"args"})")), schema_error);
    CHECK_THROWS_AS(parse(service(R"({"name":"m","params":[{"name":"x","type":"void"}]})")), schema_error);
    CHECK_THROWS_AS(parse(service(R"({"name":"m","params":[{"name":"a","type":"args"},{"name":"b","type":"i32"}]})")),
                    schema_error);
    CHECK_THROWS_AS(parse(service(R"({"name":"m","params":[{"name":"x","type":"i32"},{"name":"x","type":"i32"}]})")),
                    schema_error);
    CHECK_THROWS_AS(parse(service(R"({"name":"m"},{"name":"m"})")), schema_error); // twice
    CHECK_THROWS_AS(parse(service(R"({"name":"9lives"})")), schema_error);
    CHECK_THROWS_AS(parse(service(R"({"name":"m"}")")), schema_error); // truncated

    try {
        parse(service(R"({"name":"m","params":[{"name":"x","type":"int"}]})"));
        FAIL("an invalid schema was accepted");
    } catch (const schema_error& e) {
        CHECK(std::string_view(e.what()).contains("s.m: parameter x has an invalid type 'int'"));
    }
}

namespace {

struct point {
    double x = 0;
    double y = 0;
};

struct shape {
    std::string name;
    std::vector<point> points;
    std::optional<point> anchor;
};

struct shapes {
    std::optional<shape> find(std::string_view) const { return std::nullopt; }
    int32_t count(const std::vector<shape>&) const { return 0; }
};

} // namespace

TEST_CASE("schema: records and structured types")
{
    forge::Registry registry;
    registry.add_library("geo", [](forge::registrar& r) {
        r.service<shapes>("shapes").method<&shapes::find>("find", {"name"}).method<&shapes::count>("count", {"all"});
    });
    const auto doc = forge::schema::of(registry);
    REQUIRE(doc.records.size() == 2);
    CHECK(doc.records[0].name == "point");
    CHECK(doc.records[1].name == "shape");
    CHECK(doc.records[1].fields[1] == forge::schema::param{"points", "list<point>"});
    CHECK(doc.records[1].fields[2] == forge::schema::param{"anchor", "option<point>"});
    CHECK(doc.services[0].methods[0].result == "option<shape>");
    CHECK(doc.services[0].methods[1].params[0].type == "list<shape>");

    const auto back = forge::schema::from_json(forge::schema::to_json(doc));
    CHECK(back == doc);
    forge::type_table types = forge::schema::types_of(back);
    CHECK(types.name_of(forge::schema::parse_type(types, "list<option<shape>>")) == "list<option<shape>>");
    CHECK(forge::schema::parse_type(types, "list<circle>") == 0);
    CHECK(forge::schema::parse_type(types, "list<void>") == 0);
    CHECK(forge::schema::parse_type(types, "list<point") == 0);

    auto bad = doc;
    bad.records[0].fields[0].type = "shape"; // only records listed before
    CHECK(forge::schema::validate(bad).contains("invalid type 'shape'"));
    bad = doc;
    bad.records.push_back(bad.records[0]);
    CHECK(forge::schema::validate(bad).contains("described twice"));
    bad = doc;
    bad.version = 1;
    CHECK(forge::schema::validate(bad).contains("version 2"));
    bad = doc;
    std::string deep = "str";
    for (int i = 0; i < 100; ++i) {
        deep = "list<" + deep + ">";
    }
    bad.services[0].methods[1].params[0].type = deep;
    CHECK(forge::schema::validate(bad).contains("invalid type"));
}

TEST_CASE("schema: events, from version 3")
{
    const auto doc = sample();
    REQUIRE(doc.events.size() == 2);
    CHECK(doc.events[0] == forge::schema::event{"app.tick", "app", {{"dt", "i64"}}, {}});
    CHECK(doc.events[1].params == std::vector<forge::schema::param>{{"arg0", "str"}, {"arg1", "list<option<i32>>"}});
    CHECK(forge::schema::from_json(forge::schema::to_json(doc)) == doc);

    auto bad = doc;
    bad.version = 2;
    CHECK(forge::schema::validate(bad).contains("version 3"));
    bad = doc;
    bad.events[0].name = "app..tick";
    CHECK(forge::schema::validate(bad).contains("invalid event name"));
    bad = doc;
    bad.events.push_back(doc.events[0]);
    CHECK(forge::schema::validate(bad).contains("described twice"));
    bad = doc;
    bad.events[0].params[0].type = "args";
    CHECK(forge::schema::validate(bad).contains("invalid type 'args'"));
    bad = doc;
    bad.events[0].params.push_back({"dt", "i32"});
    CHECK(forge::schema::validate(bad).contains("repeated argument name 'dt'"));

    // Older documents, without events, are still read.
    CHECK(forge::schema::from_json(R"({"version":2,"forge":"0","records":[],"services":[]})").events.empty());
}

TEST_CASE("schema: permissions, from version 4")
{
    struct vault {
        int64_t open() { return 1; }
    };
    static constexpr forge::event<int64_t> opened{"vault.opened", {"count"}, "vault.watch"};
    forge::Registry registry;
    registry.declare_permission("networking", "Access the network");
    registry.add_library("app", [](forge::registrar& r) {
        r.service<vault>("vault").method<&vault::open>("open", {}, forge::requires_("vault.open", "networking"));
        r.event(opened);
    });
    const auto doc = forge::schema::of(registry);
    using names = std::vector<std::string>;
    CHECK(doc.permissions
          == std::vector<forge::schema::permission>{
              {"networking", "Access the network", ""}, {"vault.open", "", "app"}, {"vault.watch", "", "app"}});
    CHECK(doc.services[0].methods[0].permissions == names{"networking", "vault.open"});
    CHECK(doc.events[0].permissions == names{"vault.watch"});
    CHECK(forge::schema::from_json(forge::schema::to_json(doc)) == doc);

    auto bad = doc;
    bad.version = 3;
    CHECK(forge::schema::validate(bad).contains("version 4"));
    bad = doc;
    bad.permissions[0].name = "Net";
    CHECK(forge::schema::validate(bad).contains("invalid permission name"));
    bad = doc;
    bad.permissions.push_back(doc.permissions[0]);
    CHECK(forge::schema::validate(bad).contains("described twice"));
    bad = doc;
    bad.services[0].methods[0].permissions.emplace_back("unlisted");
    CHECK(forge::schema::validate(bad).contains("permission unlisted is not listed"));
    bad = doc;
    bad.events[0].permissions.emplace_back("unlisted");
    CHECK(forge::schema::validate(bad).contains("permission unlisted is not listed"));
}

namespace {
int64_t slow_fetch(int64_t x)
{
    return x;
}
} // namespace

TEST_CASE("schema: worker_only methods, from version 5")
{
    forge::Registry registry;
    registry.add_library("app", [](forge::registrar& r) {
        r.service("slow").function<&slow_fetch>("fetch", {"x"}, forge::worker_only);
    });
    const auto doc = forge::schema::of(registry);
    REQUIRE(doc.services.size() == 1);
    CHECK(doc.services[0].methods[0].worker_only);
    CHECK(doc.services[0].methods[0].any_thread);
    CHECK(forge::schema::from_json(forge::schema::to_json(doc)) == doc);
    auto bad = doc;
    bad.version = 4;
    CHECK(forge::schema::validate(bad).contains("version 5"));
    bad = doc;
    bad.services[0].methods[0].any_thread = false;
    CHECK(forge::schema::validate(bad).contains("any_thread too"));
}
