// The registry: libraries of services, in-process or shared.

#include <forge/registry.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <string>

namespace {

struct counter {
    int64_t n = 0;
    int64_t bump(int64_t by) { return n += by; }
    std::string name() const { return "counter"; }
    void log(const forge::args& /*args*/) { }
    bool type(bool self) const { return self; } // Rust keywords as names
};

void register_counter(forge::registrar& r)
{
    r.service<counter>("counter")
        .method<&counter::bump>("bump", {"by"})
        .method<&counter::name>("name", {}, forge::any_thread)
        .method<&counter::log>("log", {"args"})
        .method<&counter::type>("type", {"self"});
}

} // namespace

TEST_CASE("services of an in-process library")
{
    forge::Registry registry;
    registry.add_library("app", register_counter);

    REQUIRE(registry.services().size() == 1);
    const forge::Service* svc = registry.find("counter");
    REQUIRE(svc != nullptr);
    CHECK(svc->library == "app");
    REQUIRE(svc->methods.size() == 4);
    CHECK(svc->methods[0].import_name() == "bump(i64)->i64");
    CHECK(svc->methods[1].import_name() == "name()->str");
    CHECK(svc->methods[1].any_thread());
    CHECK(svc->methods[2].import_name() == "log(args)");
    CHECK(registry.find("nope") == nullptr);
}

TEST_CASE("a failing library leaves nothing behind")
{
    forge::Registry registry;
    CHECK_THROWS_AS(registry.add_library("bad",
                                         [](forge::registrar& r) {
                                             r.service<counter>("half_done");
                                             throw std::runtime_error("init failed");
                                         }),
                    forge::registry_error);
    CHECK(registry.services().empty());

    // Names are identifiers, and unique.
    CHECK_THROWS_AS(registry.add_library("x", [](forge::registrar& r) { r.service<counter>("not valid"); }),
                    forge::registry_error);
    registry.add_library("app", register_counter);
    CHECK_THROWS_AS(registry.add_library("again", register_counter), forge::registry_error);
    CHECK(registry.services().size() == 1);
}

TEST_CASE("C init functions are accepted, and checked")
{
    forge::Registry registry;
    registry.add_library("c", [](const forge_registrar* r) -> int32_t {
        static const uint32_t params[] = {FORGE_TYPE_I32, FORGE_TYPE_ARGS}; // ARGS must be alone
        const forge_signature bad{params, nullptr, 2, FORGE_TYPE_VOID, 0, nullptr, 0};
        const int32_t id = r->add_service(r->host, "c_service", nullptr, nullptr);
        const forge_method_fn fn = [](void*, forge_call*) { };
        return r->add_method(r->host, id, "m", &bad, fn) == -1 ? 0 : 1;
    });
    CHECK(registry.find("c_service") != nullptr);
    CHECK(registry.find("c_service")->methods.empty());
}

TEST_CASE("a sealed registry refuses new libraries")
{
    forge::Registry registry;
    registry.seal();
    CHECK_THROWS_AS(registry.add_library("late", register_counter), forge::registry_error);
}

TEST_CASE("shared libraries follow the build option")
{
    forge::Registry registry;
    CHECK(forge::Registry::supports_shared_libraries() == (FORGE_WITH_SHARED_LIBRARIES != 0));
    CHECK_THROWS_AS(registry.load_library("does-not-exist" + std::string(forge::Registry::shared_library_extension())),
                    forge::registry_error);
}

TEST_CASE("permissions: declared, or a service's own; methods and events carry their ids")
{
    struct user {
        int64_t get() { return 1; }
        int64_t fetch() { return 2; }
    };
    static constexpr forge::event<int64_t> changed{"user.changed", {"id"}, "user.observe"};
    forge::Registry registry;
    registry.declare_permission("networking", "Access the network");
    registry.add_library("app", [](forge::registrar& r) {
        r.service<user>("user")
            .method<&user::get>("get", {}, forge::requires_("user.read"))
            .method<&user::fetch>("fetch", {}, forge::requires_("networking", "user.write", "user.read"));
        r.event(changed);
    });

    using names = std::vector<std::string>;
    REQUIRE(registry.permissions().size() == 4);
    CHECK(registry.find_permission("networking")->description == "Access the network");
    CHECK(registry.find_permission("networking")->library.empty());
    CHECK(registry.find_permission("user.write")->library == "app");
    CHECK(registry.permission_id("user.observe") == 3);
    CHECK(registry.permission_id("nope") == -1);
    const forge::Service* svc = registry.find("user");
    CHECK(svc->methods[0].permissions == names{"user.read"});
    // Sorted by id, without duplicates.
    CHECK(svc->methods[1].permissions == names{"networking", "user.read", "user.write"});
    CHECK(svc->methods[1].permission_ids == std::vector<uint32_t>{0, 1, 2});
    CHECK(registry.find_event("user.changed")->permissions == names{"user.observe"});

    // Undeclared, another service's, invalid: refused, and nothing stays behind.
    struct other {
        int64_t f() { return 0; }
    };
    for (const char* bad : {"storage", "user.delete", "Bad.Name", "other..x"}) {
        CAPTURE(bad);
        CHECK_THROWS_AS(registry.add_library("bad",
                                             [&](forge::registrar& r) {
                                                 r.service<other>("other").method<&other::f>("f", {},
                                                                                             forge::requires_(bad));
                                             }),
                        forge::registry_error);
    }
    CHECK(registry.permissions().size() == 4);
    CHECK(registry.find("other") == nullptr);
    CHECK_THROWS_AS(registry.declare_permission("No", ""), forge::registry_error);
    registry.add_library("more", [](forge::registrar& r) {
        r.service<other>("other").method<&other::f>("f", {}, forge::requires_("other.x"));
    });
    CHECK(registry.permissions().size() == 5);
    registry.seal();
    CHECK_THROWS_AS(registry.declare_permission("late", ""), forge::registry_error);
}
