// The HTTP module: a sandboxed Lua plugin calls a web API. The host decides
// which hosts plugins may reach at most (allowed_hosts), each plugin lists
// its own in its manifest ([permissions.net.http]), and the module checks
// every request and redirect against both, and against the addresses the
// name resolves to.
//
//   forge-example-http [url] [plugin_dir]
//
// Without a URL, the host serves a tiny API on 127.0.0.1 itself (and allows
// that address, which the module refuses otherwise), so it runs offline.

#include <forge/forge.hpp>
#include <forge/modules/http.hpp>

#include <atomic>
#include <chrono>
#include <format>
#include <glaze/net/http_server.hpp>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace {

// The host's state: the URL to fetch, and whether the plugin reported.
struct app_t {
    std::string url;
    std::atomic<bool> done = false;
};

// Service `app`: what the plugin asks the host for, and tells it.
class app_service {
public:
    explicit app_service(app_t& app) : app_(app) { }
    std::string url() const { return app_.url; }
    void report(std::string_view text)
    {
        std::println("weather: {}", text);
        app_.done = true;
    }

private:
    app_t& app_;
};

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    try {
        // The API, unless a URL was given.
        glz::http_server<> api;
        app_t app;
        if (!args.empty()) {
            app.url = args[0];
        } else {
            api.get("/v1/forecast", [](const glz::request&, glz::response& res) {
                res.status(200).header("Content-Type", "text/plain").body("sunny, 21");
            });
            api.bind("127.0.0.1", 0);
            api.start(1);
            app.url = std::format("http://127.0.0.1:{}/v1/forecast", api.port());
        }

        forge::Config config;
        // Its plugin is signed by the examples' key, made by the build
        // (docs/signing.md); without signing support, development mode loads it.
        if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
            config.development_mode = true;
        } else {
            config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
        }
        config.log = forge::stderr_sink(forge::log_level::info);
        config.worker_threads = 1;
        forge::Runtime runtime(config);

        runtime.registry().add_library("forge", [&](forge::registrar& r) {
            forge::modules::http::options http;
            http.timeout = std::chrono::seconds(10);
            http.allowed_hosts = {"127.0.0.1", "api.open-meteo.com"}; // the most any plugin may reach
            if (args.empty()) {
                http.allow_plain_http = true; // the local API only
                http.allowed_addresses = {"127.0.0.1"};
            }
            forge::modules::http::bind(r, http);
        });
        runtime.registry().add_library("app", [&](forge::registrar& r) {
            r.service<app_service>("app", app)
                .method<&app_service::url>("url", {})
                .method<&app_service::report>("report", {"text"});
        });
        runtime.load_plugins(args.size() > 1 ? args[1] : FORGE_EXAMPLE_PLUGIN_DIR);
        runtime.start();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!app.done && std::chrono::steady_clock::now() < deadline) {
            runtime.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        runtime.stop();
        if (args.empty()) {
            api.stop();
        }
        return app.done ? 0 : 1;
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 1;
    }
}
