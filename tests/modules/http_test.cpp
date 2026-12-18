// The HTTP module: its rules (every build), and the module itself against a
// local server (FORGE_MODULE_HTTP, with the Lua backend), SSRF cases included.

#include <forge/modules/http.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <string>
#include <string_view>

namespace http = forge::modules::http;

namespace {

std::string url_text(std::string_view text)
{
    const auto p = http::parse_url(text);
    return p.value ? p.value->text() : "ERROR " + p.problem;
}

} // namespace

TEST_CASE("http rules: URLs")
{
    CHECK(url_text("https://API.Example.com") == "https://api.example.com/");
    CHECK(url_text("https://api.example.com.:443/a/./b/../c?x=1#frag") == "https://api.example.com/a/c?x=1");
    CHECK(url_text("http://api.example.com:8080?q") == "http://api.example.com:8080/?q");
    CHECK(url_text("http://[::1]:81/x") == "http://[::1]:81/x");
    CHECK(url_text("http://10.0.0.1/") == "http://10.0.0.1/");
    const auto u = http::parse_url("https://a.example.com:8443/p").value;
    REQUIRE(u);
    CHECK(u->host == "a.example.com");
    CHECK(u->port == 8443);
    CHECK(u->target == "/p");

    const auto refused = [](std::string_view text, std::string_view why) {
        CAPTURE(text);
        const auto p = http::parse_url(text);
        CHECK_FALSE(p.value);
        CHECK(p.problem.contains(why));
    };
    refused("ftp://example.com/", "not http or https");
    refused("example.com/x", "no scheme");
    refused("https://user:pw@example.com/", "user information");
    refused("https://example.com\\@evil.com/", "\\");
    refused("https://exa mple.com/", "space");
    refused("https://example.com/\r\nHost: evil", "control");
    refused("https://ex\xc3\xa4mple.com/", "non-ASCII");
    refused("https://example.com:0/", "not a port");
    refused("https://example.com:65536/", "not a port");
    refused("https://example.com:/", "empty port");
    refused("https://[::1/", "brackets");
    refused("https://[::g]/", "not an IPv6");
    // Numbers a resolver might read as an address are neither names nor addresses.
    refused("http://127.1/", "not a host name");
    refused("http://2130706433/", "not a host name");
    refused("http://0x7f.0.0.1/", "not a host name");
    refused("http://0177.0.0.1/", "not a host name");
    refused("https://-bad.example.com/", "not a host name");
    refused("https://a..b/", "not a host name");

    const auto base = *http::parse_url("https://api.example.com/v1/items?x=1").value;
    const auto resolved = [&](std::string_view location) {
        const auto p = http::resolve_url(base, location);
        return p.value ? p.value->text() : "ERROR " + p.problem;
    };
    CHECK(resolved("/v2") == "https://api.example.com/v2");
    CHECK(resolved("other") == "https://api.example.com/v1/other");
    CHECK(resolved("../up") == "https://api.example.com/up");
    CHECK(resolved("?y=2") == "https://api.example.com/v1/items?y=2");
    CHECK(resolved("//cdn.example.com/a") == "https://cdn.example.com/a");
    CHECK(resolved("http://169.254.169.254/latest") == "http://169.254.169.254/latest");
}

TEST_CASE("http rules: host patterns")
{
    CHECK(http::host_matches("api.example.com", "API.example.com."));
    CHECK_FALSE(http::host_matches("api.example.com", "example.com"));
    CHECK(http::host_matches("*.example.com", "a.example.com"));
    CHECK(http::host_matches("*.example.com", "a.b.example.com"));
    CHECK_FALSE(http::host_matches("*.example.com", "example.com"));
    CHECK_FALSE(http::host_matches("*.example.com", "badexample.com"));
    CHECK(http::host_matches("::1", "0:0:0:0:0:0:0:1"));
    CHECK(http::host_matches("[::1]", "::1"));
    CHECK_FALSE(http::host_matches("10.0.0.1", "10.0.0.2"));
    CHECK(http::valid_host_pattern("*.example.com"));
    CHECK(http::valid_host_pattern("10.0.0.1"));
    CHECK_FALSE(http::valid_host_pattern("*"));
    CHECK_FALSE(http::valid_host_pattern("*.com.*"));
    CHECK_FALSE(http::valid_host_pattern("exa mple.com"));
}

TEST_CASE("http rules: addresses")
{
    using k = http::address_kind;
    const auto kind = [](std::string_view a) { return http::classify_address(a); };
    CHECK(kind("93.184.216.34") == k::public_address);
    CHECK(kind("2606:2800:220:1:248:1893:25c8:1946") == k::public_address);
    CHECK(kind("127.0.0.1") == k::loopback);
    CHECK(kind("127.255.0.9") == k::loopback);
    CHECK(kind("::1") == k::loopback);
    CHECK(kind("10.1.2.3") == k::private_address);
    CHECK(kind("172.16.0.1") == k::private_address);
    CHECK(kind("172.31.255.255") == k::private_address);
    CHECK(kind("172.32.0.1") == k::public_address);
    CHECK(kind("192.168.1.1") == k::private_address);
    CHECK(kind("100.64.0.1") == k::private_address);
    CHECK(kind("fd00::1") == k::private_address);
    CHECK(kind("fd00:ec2::254") == k::private_address); // AWS's IPv6 metadata
    CHECK(kind("169.254.169.254") == k::link_local); // cloud metadata
    CHECK(kind("fe80::1") == k::link_local);
    CHECK(kind("0.0.0.0") == k::unspecified);
    CHECK(kind("::") == k::unspecified);
    CHECK(kind("224.0.0.1") == k::multicast);
    CHECK(kind("ff02::1") == k::multicast);
    CHECK(kind("255.255.255.255") == k::reserved);
    CHECK(kind("192.0.2.1") == k::reserved);
    CHECK(kind("2001:db8::1") == k::reserved);
    // IPv6 carrying an IPv4 address: as that address.
    CHECK(kind("::ffff:127.0.0.1") == k::loopback);
    CHECK(kind("::ffff:7f00:1") == k::loopback);
    CHECK(kind("64:ff9b::a9fe:a9fe") == k::link_local);
    CHECK(kind("2002:a00:1::1") == k::private_address);
    CHECK(kind("::ffff:93.184.216.34") == k::public_address);
    // Not addresses.
    CHECK(kind("127.1") == k::invalid);
    CHECK(kind("1.2.3.04") == k::invalid);
    CHECK(kind("1::2::3") == k::invalid);
    CHECK(kind("fe80::1%eth0") == k::invalid);
    CHECK(kind("localhost") == k::invalid);

    CHECK(http::address_in("10.1.2.3", "10.0.0.0/8"));
    CHECK_FALSE(http::address_in("11.1.2.3", "10.0.0.0/8"));
    CHECK(http::address_in("127.0.0.1", "127.0.0.1"));
    CHECK_FALSE(http::address_in("127.0.0.2", "127.0.0.1"));
    CHECK(http::address_in("::ffff:10.0.0.1", "10.0.0.0/8"));
    CHECK(http::address_in("fd00::5", "fd00::/8"));
    CHECK_FALSE(http::address_in("10.0.0.1", "fd00::/8"));
    CHECK(http::valid_address_range("0.0.0.0/0"));
    CHECK_FALSE(http::valid_address_range("10.0.0.0/33"));
    CHECK_FALSE(http::valid_address_range("10.0.0.0/"));
}

#if FORGE_MODULE_HTTP && FORGE_WITH_LUA

#include <forge/runtime.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <glaze/net/http_server.hpp>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct http_case {
    std::string method = "GET";
    std::string url;
    std::vector<http::http_header> headers;
    std::string body;
};

struct outcome {
    bool ok = false;
    int32_t status = 0;
    std::string text; // the body, or the error
};

struct cases_state {
    std::vector<http_case> list;
    std::mutex mutex;
    std::map<int64_t, outcome> results;
};

class cases_service {
public:
    explicit cases_service(cases_state& s) : s_(s) { }
    std::vector<http_case> list() { return s_.list; }
    void report(int64_t i, bool ok, int32_t status, std::string_view text)
    {
        const std::scoped_lock lock(s_.mutex);
        s_.results[i] = {ok, status, std::string(text)};
    }

private:
    cases_state& s_;
};

// A local server: what the plugins reach.
struct test_server {
    glz::http_server<> server;
    uint16_t port = 0;

    test_server()
    {
        server.get("/hello",
                   [](const glz::request&, glz::response& res) { res.status(200).header("X-Test", "yes").body("hi"); });
        const auto echo = [](const glz::request& req, glz::response& res) {
            const auto auth = req.headers.find("authorization");
            res.status(200).body(std::format("{} {} [{}]", glz::to_string(req.method), req.body,
                                             auth != req.headers.end() ? auth->value : "-"));
        };
        server.get("/echo", echo);
        server.post("/echo", echo);
        server.route(glz::http_method::PUT, "/echo", echo);
        const auto redirect = [](std::string to, int status = 302) {
            return [to = std::move(to), status](const glz::request&, glz::response& res) {
                res.status(status).header("Location", to).body("");
            };
        };
        server.get("/to-hello", redirect("/hello"));
        server.get("/to-meta", redirect("http://meta.test/latest/meta-data"));
        server.get("/to-private", redirect("http://10.0.0.1/"));
        server.get("/to-unlisted", redirect("http://elsewhere.example/"));
        server.get("/loop", redirect("/loop"));
        server.post("/see-other", redirect("/echo", 303));
        server.get("/slow", [](const glz::request&, glz::response& res) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            res.status(200).body("late");
        });
        server.get("/big",
                   [](const glz::request&, glz::response& res) { res.status(200).body(std::string(5000, 'x')); });
        server.get("/missing", [](const glz::request&, glz::response& res) { res.status(404).body("no"); });
        server.bind("127.0.0.1", 0);
        server.start(4);
        port = server.port();
    }
    ~test_server() { server.stop(); }
    test_server(const test_server&) = delete;
    test_server& operator=(const test_server&) = delete;

    std::string at(std::string_view host, std::string_view path) const
    {
        return std::format("http://{}:{}{}", host, port, path);
    }
};

// The module as tests configure it: *.test names resolve to the server
// (127.0.0.1, allowed), meta.test to the metadata address.
http::options test_options()
{
    http::options o;
    o.allow_plain_http = true;
    o.allowed_addresses = {"127.0.0.1"};
    o.timeout = std::chrono::milliseconds(3000);
    o.resolve = [](std::string_view host) -> std::vector<std::string> {
        if (host == "meta.test") {
            return {"169.254.169.254"};
        }
        if (host == "loop.test") {
            return {"127.0.0.2"};
        }
        if (host == "mixed.test") {
            return {"127.0.0.1", "10.0.0.7"};
        }
        if (host.ends_with(".test")) {
            return {"127.0.0.1"};
        }
        return {};
    };
    return o;
}

constexpr std::string_view plugin_source = R"lua(
    local http <const> = forge.service.http
    local cases <const> = forge.service.cases
    local plugin = { tasks = {} }
    function plugin.tasks.run(c)
        local r = http.request(c.method, c.url, c.headers, c.body)
        return r.status, r.body
    end
    function plugin.on_load()
        local ok, e = pcall(http.get, "http://api.test/")          -- blocks: not on the main thread
        assert(not ok and tostring(e):find("from a task"), tostring(e))
        for i, c in ipairs(cases.list()) do
            forge.tasks.spawn("run", c):then_(function(ok, status, body)
                if ok then cases.report(i, true, status, body) else cases.report(i, false, 0, tostring(status)) end
            end)
        end
    end
    return plugin
)lua";

struct run_options {
    std::string hosts = R"({"hosts":["api.test","*.test","10.0.0.1"]})";
    bool grant = true;
};

std::vector<outcome> run(const http::options& o, std::vector<http_case> list, const run_options& r = {})
{
    cases_state state;
    state.list = std::move(list);
    forge::Config config;
    config.log = [](forge::log_level, std::string_view) { };
    config.worker_threads = 3;
    config.limits.call_timeout = std::chrono::seconds(1);
    if (!r.grant) {
        config.policy.on_install = [](const forge::manifest&, std::span<const std::string>,
                                      std::span<const std::string>) { return std::vector<std::string>{}; };
    }
    forge::Runtime runtime(config);
    runtime.registry().add_library("forge", [&](forge::registrar& reg) { http::bind(reg, o); });
    runtime.registry().add_library("cases", [&](forge::registrar& reg) {
        reg.service<cases_service>("cases", state)
            .method<&cases_service::list>("list", {})
            .method<&cases_service::report>("report", {"i", "ok", "status", "text"});
    });
    forge::manifest m;
    m.plugin = {"com.example.fetch", "1.0.0", {}, {}, {}};
    m.runtime.type = "lua";
    m.runtime.entrypoint = "main.lua";
    m.integration.services = {"http", "cases"};
    (r.grant ? m.permissions.required : m.permissions.optional) = {"net.http"};
    if (!r.hosts.empty()) {
        m.permissions.arguments["net.http"] = r.hosts;
    }
    runtime.load_plugin(m, plugin_source);
    runtime.start();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        runtime.pump();
        {
            const std::scoped_lock lock(state.mutex);
            if (state.results.size() == state.list.size()) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    runtime.stop();
    std::vector<outcome> out;
    for (size_t i = 0; i < state.list.size(); ++i) {
        auto it = state.results.find(static_cast<int64_t>(i + 1));
        out.push_back(it != state.results.end() ? it->second : outcome{false, 0, "NO RESULT"});
    }
    return out;
}

http_case get(std::string url)
{
    return {"GET", std::move(url), {}, {}};
}

void check_ok(const outcome& o, int32_t status, std::string_view body)
{
    CAPTURE(o.text);
    CHECK(o.ok);
    CHECK(o.status == status);
    CHECK(o.text == body);
}

void check_refused(const outcome& o, std::string_view why)
{
    CAPTURE(o.text);
    CHECK_FALSE(o.ok);
    CHECK(o.text.contains(why));
}

} // namespace

TEST_CASE("http: requests to an allowed host, redirects followed")
{
    test_server s;
    const auto r = run(test_options(), {
                                           get(s.at("api.test", "/hello")),
                                           get(s.at("api.test", "/to-hello")),
                                           get(s.at("api.test", "/missing")),
                                           {"POST", s.at("api.test", "/echo"), {}, "payload"},
                                           {"PUT", s.at("api.test", "/echo"), {{"Authorization", "t0k"}}, "x"},
                                           {"POST", s.at("api.test", "/see-other"), {}, "gone"},
                                       });
    REQUIRE(r.size() == 6);
    check_ok(r[0], 200, "hi");
    check_ok(r[1], 200, "hi");
    check_ok(r[2], 404, "no"); // a status is a response, not an error
    check_ok(r[3], 200, "POST payload [-]");
    check_ok(r[4], 200, "PUT x [t0k]");
    check_ok(r[5], 200, "GET  [-]"); // 303: a GET, without the body
}

TEST_CASE("http: SSRF, refused before any connection")
{
    test_server s;
    const auto r = run(test_options(), {
                                           get(s.at("loop.test", "/hello")), // 127.0.0.2: loopback, not allowed
                                           get(s.at("meta.test", "/")), // 169.254.169.254
                                           get(s.at("mixed.test", "/hello")), // one private address among them
                                           get("http://10.0.0.1/"), // listed, but private
                                           get(s.at("api.test", "/to-meta")), // a redirect to the metadata address
                                           get(s.at("api.test", "/to-private")), // ... to a private one
                                           get(s.at("api.test", "/to-unlisted")), // ... to a host not listed
                                           get(s.at("api.test", "/loop")), // redirects for ever
                                           get(std::format("http://127.0.0.1:{}/hello", s.port)), // not listed
                                           get("http://[::1]/"), // not listed either
                                       });
    REQUIRE(r.size() == 10);
    check_refused(r[0], "loop.test resolves to 127.0.0.2 is loopback");
    check_refused(r[1], "link-local");
    check_refused(r[2], "10.0.0.7 is private");
    check_refused(r[3], "10.0.0.1 is private");
    check_refused(r[4], "redirected: meta.test resolves to 169.254.169.254 is link-local");
    check_refused(r[5], "redirected: 10.0.0.1 is private");
    check_refused(r[6], "redirected: elsewhere.example is not one of the hosts plugin com.example.fetch lists");
    check_refused(r[7], "more than 5 redirects");
    check_refused(r[8], "127.0.0.1 is not one of the hosts");
    check_refused(r[9], "::1 is not one of the hosts");
}

TEST_CASE("http: the host's ceiling, https only, and what a plugin may send")
{
    test_server s;
    http::options o = test_options();
    o.allowed_hosts = {"api.test"};
    auto r = run(o, {
                        get(s.at("api.test", "/hello")),
                        get(s.at("other.test", "/hello")), // in the manifest, not in the ceiling
                        {"GET", s.at("api.test", "/hello"), {{"Host", "evil"}}, ""},
                        {"GET", s.at("api.test", "/hello"), {{"X-A", "1\r\nX-B: 2"}}, ""},
                        {"GET", s.at("api.test", "/hello"), {{"Bad Name", "1"}}, ""},
                        {"BREW", s.at("api.test", "/hello"), {}, ""},
                        get("not-a-url"),
                    });
    REQUIRE(r.size() == 7);
    check_ok(r[0], 200, "hi");
    check_refused(r[1], "not one of the hosts this application allows");
    check_refused(r[2], "header Host is the client's to set");
    check_refused(r[3], "line break");
    check_refused(r[4], "not a header name");
    check_refused(r[5], "is not one of GET");
    check_refused(r[6], "no scheme");

    http::options strict = test_options();
    strict.allow_plain_http = false;
    r = run(strict, {get(s.at("api.test", "/hello"))});
    check_refused(r[0], "plain http is not allowed");
}

TEST_CASE("http: deadlines, sizes, and credentials across hosts")
{
    test_server s;
    http::options o = test_options();
    o.timeout = std::chrono::milliseconds(400);
    o.max_response_bytes = 1000;
    o.max_request_bytes = 10;
    const auto r = run(o, {
                              get(s.at("api.test", "/slow")), // longer than the timeout (and call_timeout)
                              get(s.at("api.test", "/big")),
                              {"POST", s.at("api.test", "/echo"), {}, std::string(11, 'b')},
                              get(s.at("api.test", "/hello")),
                          });
    REQUIRE(r.size() == 4);
    check_refused(r[0], "timed out");
    check_refused(r[1], "larger than 1000 bytes");
    check_refused(r[2], "more than the limit (10)");
    check_ok(r[3], 200, "hi");
}

TEST_CASE("http: a plugin needs the permission and its hosts")
{
    test_server s;
    auto r = run(test_options(), {get(s.at("api.test", "/hello"))}, {.hosts = "", .grant = true});
    check_refused(r[0], "lists no hosts");
    r = run(test_options(), {get(s.at("api.test", "/hello"))}, {.hosts = R"({"hosts":["no pattern"]})"});
    check_refused(r[0], "not a host pattern");
    r = run(test_options(), {get(s.at("api.test", "/hello"))}, {.hosts = R"({"hosts":["api.test"]})", .grant = false});
    check_refused(r[0], "needs permission net.http");

    http::options bad;
    bad.allowed_hosts = {"exa mple.com"};
    CHECK_THROWS_WITH_AS(run(bad, {}), doctest::Contains("allowed_hosts: 'exa mple.com' is not a host pattern"),
                         forge::registry_error);
}

TEST_CASE("http: plain http connects to the address it checked (no second resolution)")
{
    // rebind.test exists only for the module's resolver: the request can
    // only get through if the connection goes to the address that resolver
    // gave and the module checked. A DNS server answering differently the
    // second time can't change where it goes. (https resolves again: the
    // DNS-rebinding gap documented in docs/http.md.)
    test_server s;
    const auto r = run(test_options(), {get(s.at("rebind.test", "/echo"))});
    check_ok(r[0], 200, "GET  [-]");
}

#endif
