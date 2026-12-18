// The HTTP module (forge/modules/http.hpp, docs/http.md): service `http`,
// over glaze's HTTP client. Each request is checked here (scheme, host,
// addresses) and goes to glaze as one exchange: glaze follows no redirect
// (the module does, checking each hop), and its streaming request is used
// for every method, with the module's own deadline and size limit.
#include <forge/modules/http.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <expected>
#include <format>
#include <glaze/glaze.hpp>
#include <glaze/net/http_client.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace forge::modules::http {

namespace {

using steady = std::chrono::steady_clock;

// [permissions.net.http] in a plugin's manifest.
struct permission_arguments_t {
    std::vector<std::string> hosts;
};

forge::error denied(std::string why)
{
    return {errc::denied, std::move(why)};
}

forge::error invalid(std::string why)
{
    return {errc::invalid_argument, std::move(why)};
}

forge::error failed(std::string why)
{
    return {errc::failed, std::move(why)};
}

constexpr std::array methods{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"};

// Headers the client writes itself, or that change how the connection is
// framed: a plugin's would smuggle a second request, or confuse the server.
bool reserved_header(std::string_view lower_name)
{
    static constexpr std::array names{
        "host",       "content-length", "transfer-encoding", "connection",      "upgrade", "te", "trailer",
        "keep-alive", "expect",         "http2-settings",    "proxy-connection"};
    return std::ranges::contains(names, lower_name) || lower_name.starts_with("proxy-");
}

bool token_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
           || std::string_view("!#$%&'*+-.^_`|~").contains(c);
}

std::string lowercase(std::string_view s)
{
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    return out;
}

// Why `headers` can't be sent ("" if they can).
std::string check_headers(const std::vector<http_header>& headers)
{
    if (headers.size() > 64) {
        return "more than 64 headers";
    }
    size_t total = 0;
    for (const http_header& h : headers) {
        if (h.name.empty() || h.name.size() > 256 || !std::ranges::all_of(h.name, token_char)) {
            return std::format("'{}' is not a header name", h.name);
        }
        if (h.value.size() > 8192
            || std::ranges::any_of(h.value, [](char c) { return c == '\r' || c == '\n' || c == '\0'; })) {
            return std::format("header {}: its value has a line break or a NUL, or is too long", h.name);
        }
        if (reserved_header(lowercase(h.name))) {
            return std::format("header {} is the client's to set", h.name);
        }
        total += h.name.size() + h.value.size();
    }
    return total > 32 * 1024 ? "headers larger than 32 KiB" : "";
}

// One exchange, as glaze's stream reports it (its callbacks run on glaze's threads).
struct exchange_state {
    std::mutex mutex;
    std::condition_variable done_cv;
    bool done = false;
    bool head = false;
    bool too_large = false;
    std::error_code error;
    int status = 0;
    std::vector<http_header> headers;
    std::string body;
};

class client_service {
public:
    explicit client_service(options o) : o_(std::move(o)), client_(std::make_unique<glz::http_client>())
    {
        client_->max_redirects(0); // followed here, each hop checked
        client_->max_response_body_size(o_.max_response_bytes);
        if (!o_.ca_file.empty()) {
            if (auto r = client_->add_ca_certificate_file(o_.ca_file); !r) {
                throw std::invalid_argument(
                    std::format("forge http: cannot read CA file {}: {}", o_.ca_file, r.error().message()));
            }
        }
    }
    ~client_service() = default;
    client_service(const client_service&) = delete;
    client_service& operator=(const client_service&) = delete;
    client_service(client_service&&) = delete;
    client_service& operator=(client_service&&) = delete;

    std::expected<http_response, forge::error> get(std::string_view address) { return request("GET", address, {}, {}); }

    std::expected<http_response, forge::error> request(std::string_view method, std::string_view address,
                                                       const std::vector<http_header>& headers, std::string_view body)
    {
        const std::string caller(forge::caller());
        // The caller's hosts, from its manifest.
        std::vector<std::string> hosts;
        if (auto why = manifest_hosts(hosts); !why.empty()) {
            return std::unexpected(denied(std::move(why)));
        }
        std::string verb = std::string(method);
        std::ranges::transform(verb, verb.begin(), [](char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; });
        if (!std::ranges::contains(methods, verb)) {
            return std::unexpected(invalid(std::format("method '{}' is not one of GET HEAD POST PUT PATCH DELETE "
                                                       "OPTIONS",
                                                       method)));
        }
        if (std::string why = check_headers(headers); !why.empty()) {
            return std::unexpected(invalid(std::move(why)));
        }
        if (body.size() > o_.max_request_bytes) {
            return std::unexpected(invalid(std::format("a request body of {} bytes, more than the limit ({})",
                                                       body.size(), o_.max_request_bytes)));
        }
        parsed_url parsed = parse_url(address);
        if (!parsed.value) {
            return std::unexpected(invalid(std::format("{}: {}", address, parsed.problem)));
        }

        // At most max_concurrent at once per plugin.
        {
            const std::scoped_lock lock(mutex_);
            uint32_t& n = running_[caller];
            if (n >= o_.max_concurrent) {
                return std::unexpected(
                    denied(std::format("plugin {} has {} requests running already (the limit)", caller, n)));
            }
            ++n;
        }
        struct release {
            client_service& self;
            const std::string& caller;
            ~release()
            {
                const std::scoped_lock lock(self.mutex_);
                if (--self.running_[caller] == 0) {
                    self.running_.erase(caller);
                }
            }
        } released{*this, caller};

        const steady::time_point deadline = steady::now() + o_.timeout;
        url current = std::move(*parsed.value);
        std::vector<http_header> sent = headers;
        std::string sent_body(body);
        for (uint32_t hop = 0;; ++hop) {
            std::string pinned;
            if (std::string why = check_target(current, hosts, deadline, pinned); !why.empty()) {
                return std::unexpected(denied(hop == 0 ? why : std::format("redirected: {}", why)));
            }
            auto r = exchange(verb, current, pinned, sent, sent_body, deadline);
            if (!r) {
                return std::unexpected(r.error());
            }
            const int s = r->status;
            const bool redirect = s == 301 || s == 302 || s == 303 || s == 307 || s == 308;
            const auto location =
                std::ranges::find_if(r->headers, [](const http_header& h) { return lowercase(h.name) == "location"; });
            if (!redirect || location == r->headers.end()) {
                return std::move(*r);
            }
            if (hop + 1 > o_.max_redirects) {
                return std::unexpected(failed(std::format("more than {} redirects", o_.max_redirects)));
            }
            parsed_url next = resolve_url(current, location->value);
            if (!next.value) {
                return std::unexpected(failed(std::format("redirected to '{}': {}", location->value, next.problem)));
            }
            // 303, and 301/302 after a POST: a GET, without the body.
            if ((s == 303 && verb != "HEAD") || ((s == 301 || s == 302) && verb == "POST")) {
                verb = "GET";
                sent_body.clear();
                std::erase_if(sent, [](const http_header& h) { return lowercase(h.name).starts_with("content-"); });
            }
            // Credentials stay with the host they were meant for.
            if (next.value->host != current.host || next.value->scheme != current.scheme
                || next.value->port != current.port) {
                std::erase_if(sent, [](const http_header& h) {
                    const std::string n = lowercase(h.name);
                    return n == "authorization" || n == "cookie";
                });
            }
            current = std::move(*next.value);
        }
    }

private:
    // The hosts the calling plugin's manifest lists; why not, if it can't.
    static std::string manifest_hosts(std::vector<std::string>& out)
    {
        const std::string_view json = forge::permission_arguments(permission);
        if (json.empty()) {
            return std::format("plugin {} lists no hosts: its manifest's [permissions.net.http] has hosts = [...]",
                               forge::caller());
        }
        permission_arguments_t args;
        if (const auto ec = glz::read_json(args, json)) {
            return std::format("plugin {}'s [permissions.net.http] is not hosts = [\"name\", ...]: {}", forge::caller(),
                               glz::format_error(ec, json));
        }
        for (const std::string& h : args.hosts) {
            if (!valid_host_pattern(h)) {
                return std::format("plugin {}'s [permissions.net.http] hosts: '{}' is not a host pattern",
                                   forge::caller(), h);
            }
        }
        out = std::move(args.hosts);
        return {};
    }

    // Why `u` may not be reached ("" if it may): its scheme, its host
    // (manifest and ceiling), and every address its name resolves to. The
    // first of them in `address`.
    std::string check_target(const url& u, const std::vector<std::string>& hosts, steady::time_point deadline,
                             std::string& address) const
    {
        if (u.scheme == "http" && !o_.allow_plain_http) {
            return std::format("{}: plain http is not allowed (https only)", u.text());
        }
        const auto matches = [&](const std::vector<std::string>& patterns) {
            return std::ranges::any_of(patterns, [&](const std::string& p) { return host_matches(p, u.host); });
        };
        if (!matches(hosts)) {
            return std::format("{} is not one of the hosts plugin {} lists ([permissions.net.http])", u.host,
                               forge::caller());
        }
        if (!o_.allowed_hosts.empty() && !matches(o_.allowed_hosts)) {
            return std::format("{} is not one of the hosts this application allows", u.host);
        }
        std::vector<std::string> addresses;
        if (classify_address(u.host) != address_kind::invalid) {
            addresses.push_back(u.host);
        } else {
            auto r = resolve(u, deadline);
            if (!r) {
                return r.error();
            }
            addresses = std::move(*r);
        }
        if (addresses.empty()) {
            return std::format("{} has no address", u.host);
        }
        for (const std::string& a : addresses) {
            const address_kind kind = classify_address(a);
            const bool allowed = kind == address_kind::public_address
                                 || (o_.allow_private_addresses && kind != address_kind::invalid)
                                 || std::ranges::any_of(o_.allowed_addresses,
                                                        [&](const std::string& range) { return address_in(a, range); });
            if (!allowed) {
                return std::format("{} is {} ({}): not allowed", u.host == a ? a : u.host + " resolves to " + a,
                                   kind == address_kind::invalid ? "not an address" : to_string(kind), a);
            }
        }
        address = addresses.front();
        return {};
    }

    std::expected<std::vector<std::string>, std::string> resolve(const url& u, steady::time_point deadline) const
    {
        if (o_.resolve) {
            try {
                return o_.resolve(u.host);
            } catch (const std::exception& e) {
                return std::unexpected(std::format("cannot resolve {}: {}", u.host, e.what()));
            }
        }
        asio::io_context io;
        asio::ip::tcp::resolver resolver(io);
        std::vector<std::string> out;
        asio::error_code error;
        bool done = false;
        resolver.async_resolve(u.host, std::to_string(u.port),
                               [&](const asio::error_code& ec, const asio::ip::tcp::resolver::results_type& results) {
                                   done = true;
                                   error = ec;
                                   for (const auto& entry : results) {
                                       out.push_back(entry.endpoint().address().to_string());
                                   }
                               });
        io.run_until(deadline);
        if (!done) {
            resolver.cancel();
            return std::unexpected(std::format("resolving {} timed out", u.host));
        }
        if (error) {
            return std::unexpected(std::format("cannot resolve {}: {}", u.host, error.message()));
        }
        // An IPv6 address with a zone ("fe80::1%eth0") is link-local anyway.
        for (std::string& a : out) {
            a = a.substr(0, a.find('%'));
        }
        return out;
    }

    // One exchange with glaze, until `deadline`. Plain http connects to
    // `address`, the one checked, with the name in Host: no second
    // resolution. https can't (the certificate is checked against the URL's
    // name): glaze resolves the name again (docs/http.md, DNS rebinding).
    std::expected<http_response, forge::error> exchange(const std::string& method, const url& u,
                                                        const std::string& address,
                                                        const std::vector<http_header>& headers,
                                                        const std::string& body, steady::time_point deadline)
    {
        const auto left = deadline - steady::now();
        if (left <= steady::duration::zero()) {
            return std::unexpected(failed(std::format("timed out ({} ms)", o_.timeout.count())));
        }
        auto st = std::make_shared<exchange_state>();
        const size_t max = o_.max_response_bytes;
        glz::stream_request_params_v2 p;
        p.method = method;
        p.url = u.text();
        if (u.scheme == "http" && address != u.host) {
            const std::string name = url{u.scheme, u.host, u.port, ""}.text().substr(7); // host[:port]
            p.url = url{u.scheme, address, u.port, u.target}.text();
            p.headers.add("Host", name);
        }
        p.timeout = std::chrono::ceil<std::chrono::seconds>(left);
        p.body = body;
        for (const http_header& h : headers) {
            p.headers.add(h.name, h.value);
        }
        p.on_data = [st, max](std::string_view data) {
            const std::scoped_lock lock(st->mutex);
            if (st->body.size() + data.size() > max) {
                st->too_large = true;
                return;
            }
            st->body.append(data);
        };
        p.on_error = [st](std::error_code ec) {
            const std::scoped_lock lock(st->mutex);
            if (!st->error) {
                st->error = ec;
            }
        };
        p.on_progress = [st, max](size_t transferred, size_t total) {
            const std::scoped_lock lock(st->mutex);
            if (transferred > max || total > max) {
                st->too_large = true;
            }
            return !st->too_large;
        };
        p.on_connect = [st](const glz::response& r) {
            const std::scoped_lock lock(st->mutex);
            st->head = true;
            st->status = r.status_code;
            for (const auto& h : r.response_headers) {
                st->headers.push_back({h.name, h.value});
            }
        };
        p.on_disconnect = [st] {
            {
                const std::scoped_lock lock(st->mutex);
                st->done = true;
            }
            st->done_cv.notify_all();
        };
        p.status_is_error = [](int) { return false; };

        const auto connection = client_->stream_request_v2(p);
        if (!connection) {
            return std::unexpected(failed(std::format("{}: the request could not start", u.text())));
        }
        std::unique_lock lock(st->mutex);
        if (!st->done_cv.wait_until(lock, deadline, [&] { return st->done; })) {
            lock.unlock();
            connection->disconnect(); // abandoned: its callbacks only touch `st`
            return std::unexpected(failed(std::format("{}: timed out ({} ms)", u.text(), o_.timeout.count())));
        }
        if (st->too_large) {
            return std::unexpected(failed(std::format("{}: the response is larger than {} bytes", u.text(), max)));
        }
        if (st->error && st->error != std::make_error_code(std::errc::operation_canceled)) {
            if (st->error == std::make_error_code(std::errc::timed_out)) {
                return std::unexpected(failed(std::format("{}: timed out ({} ms)", u.text(), o_.timeout.count())));
            }
            return std::unexpected(failed(std::format("{}: {}", u.text(), st->error.message())));
        }
        if (!st->head) {
            return std::unexpected(failed(std::format("{}: no response", u.text())));
        }
        return http_response{st->status, std::move(st->headers), std::move(st->body)};
    }

    options o_;
    std::unique_ptr<glz::http_client> client_;
    std::mutex mutex_;
    std::map<std::string, uint32_t, std::less<>> running_;
};

void check(const options& o)
{
    const auto fail = [](std::string why) { throw std::invalid_argument("forge http: " + why); };
    for (const std::string& p : o.allowed_hosts) {
        if (!valid_host_pattern(p)) {
            fail(std::format("allowed_hosts: '{}' is not a host pattern", p));
        }
    }
    for (const std::string& r : o.allowed_addresses) {
        if (!valid_address_range(r)) {
            fail(std::format("allowed_addresses: '{}' is not an address or a range (10.0.0.0/8)", r));
        }
    }
    if (o.timeout <= std::chrono::milliseconds::zero()) {
        fail("timeout must be positive");
    }
    if (o.max_concurrent == 0) {
        fail("max_concurrent must be at least 1");
    }
}

} // namespace

bool supported()
{
    return true;
}

void bind(registrar& r, options o)
{
    check(o);
    r.permission(permission, "Reach the hosts its manifest lists ([permissions.net.http] hosts) over HTTPS");
    r.service<client_service>("http", std::move(o))
        .method<&client_service::get>("get", {"url"}, forge::requires_(permission), forge::worker_only)
        .method<&client_service::request>("request", {"method", "url", "headers", "body"}, forge::requires_(permission),
                                          forge::worker_only);
}

} // namespace forge::modules::http
