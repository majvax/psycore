// The schema: what a registry's services look like, as JSON, without loading
// anything.

#include <forge/schema.hpp>

#include <doctest/doctest.h>

#include <string>
#include <string_view>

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
