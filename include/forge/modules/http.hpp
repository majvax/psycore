// The HTTP module (docs/http.md): service `http` for plugins, behind
// permission `net.http`. Built with FORGE_MODULE_HTTP (off by default: it
// brings in asio and OpenSSL), registered only if the host asks:
//
//     runtime.registry().add_library("forge", [](forge::registrar& r) {
//         forge::modules::http::bind(r, {.allowed_hosts = {"api.example.com", "*.example.org"}});
//     });
//
// A plugin lists the hosts it reaches in its manifest, and is granted the
// permission like any other:
//
//     [permissions]
//     optional = ["net.http"]
//     [permissions.net.http]
//     hosts = ["api.example.com"]
//
// Its calls block, so they are worker_only: a plugin makes them from a task.
//
//     http.get(url) -> http_response
//     http.request(method, url, headers, body) -> http_response
//
// A request goes out only if its host is in the manifest's hosts and in
// `allowed_hosts` (when the host sets it), its scheme is https (or
// allow_plain_http), and every address the name resolves to is public:
// loopback, private, link-local (169.254.169.254 too), multicast and reserved
// addresses are refused unless allowed. Redirects are followed by the module,
// each hop checked the same way.
//
// SECURITY: the name is resolved once to check its addresses, and again by
// the HTTP client to connect. A DNS server that answers differently the second
// time (DNS rebinding) can get a connection to an address the first answer
// didn't show. The host allowlist limits this to names the plugin declared and
// the user granted. See docs/http.md.
#pragma once

#include <forge/service.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace forge::modules::http {

// The permission plugins need: `net.http`, its arguments `hosts = [...]`.
inline constexpr std::string_view permission = "net.http";

struct http_header {
    std::string name;
    std::string value;

    bool operator==(const http_header&) const = default;
};

// What a plugin gets back: the status, headers and body of the last hop's
// response (redirects followed). A 404 is a response, not an error; a refused
// or failed request is an error.
struct http_response {
    int32_t status = 0;
    std::vector<http_header> headers;
    std::string body;

    bool operator==(const http_response&) const = default;
};

struct options {
    // The whole request, redirects included. The task's call_timeout doesn't
    // count it (worker_only).
    std::chrono::milliseconds timeout{10'000};
    // Largest response body accepted (larger: the request fails), and largest
    // request body.
    size_t max_response_bytes = size_t{4} << 20;
    size_t max_request_bytes = size_t{1} << 20;
    // Redirects followed, each checked like the first request.
    uint32_t max_redirects = 5;
    // Requests a plugin may have at once (its tasks, on several workers).
    uint32_t max_concurrent = 4;

    // The host's ceiling: patterns ("api.example.com", "*.example.com", an IP
    // address) a plugin's hosts must match too. Empty: no ceiling, the
    // manifests' hosts only.
    std::vector<std::string> allowed_hosts;
    // http:// URLs too. Off: https only.
    bool allow_plain_http = false;
    // Addresses allowed though they are not public: "10.1.2.0/24",
    // "127.0.0.1", "fd00::/8". For an intranet API, or tests.
    std::vector<std::string> allowed_addresses;
    // Every non-public address (loopback, private, link-local...). Don't,
    // unless plugins are trusted.
    bool allow_private_addresses = false;

    // Resolves a host name to its addresses, to check them. Null: the
    // system's resolver.
    std::function<std::vector<std::string>(std::string_view host)> resolve;

    // Extra CA certificates (a PEM file) for HTTPS, besides the system's.
    std::string ca_file;
};

// Registers service `http` and permission `net.http` (unless already
// declared). Throws std::invalid_argument for invalid options (a bad host
// pattern or address range); std::runtime_error if this build has no HTTP
// module (FORGE_MODULE_HTTP).
void bind(registrar& r, options o = {});

// Whether this build has the HTTP module.
[[nodiscard]] bool supported();

// ------------------------------------------------------------------ rules
// What the module checks, for hosts that check URLs themselves, and tests.

// A URL the module accepts: http or https, a host (a name, an IPv4 address
// or a bracketed IPv6 one), an optional port, a path and query. No user
// info, no fragment (dropped), no spaces, controls or backslashes.
struct url {
    std::string scheme; // "http" or "https"
    std::string host; // lowercase, no trailing dot; IPv6 without brackets
    uint16_t port = 0; // the scheme's default if none was given
    std::string target; // path and query, starting with '/'

    [[nodiscard]] std::string text() const; // scheme://host[:port]target
    bool operator==(const url&) const = default;
};

// The URL, or why it isn't one the module accepts.
struct parsed_url {
    std::optional<url> value;
    std::string problem;
};
[[nodiscard]] parsed_url parse_url(std::string_view text);
// `location` (a redirect's Location) resolved against `base`.
[[nodiscard]] parsed_url resolve_url(const url& base, std::string_view location);

// Whether `pattern` is one: a host name, "*." and a host name, or an IP address.
[[nodiscard]] bool valid_host_pattern(std::string_view pattern);
// Whether `host` matches `pattern` ("*.example.com" matches a.example.com and
// a.b.example.com, not example.com). Case-insensitive.
[[nodiscard]] bool host_matches(std::string_view pattern, std::string_view host);

enum class address_kind : uint8_t {
    public_address,
    loopback, // 127.0.0.0/8, ::1
    private_address, // 10/8, 172.16/12, 192.168/16, 100.64/10, fc00::/7
    link_local, // 169.254/16 (cloud metadata), fe80::/10
    unspecified, // 0.0.0.0/8, ::
    multicast, // 224/4, ff00::/8
    reserved, // 240/4, 192.0.0/24, 198.18/15, documentation ranges...
    invalid, // not an IP address
};
[[nodiscard]] std::string_view to_string(address_kind kind);
// What `address` is (IPv4 or IPv6; IPv4-mapped, NAT64 and 6to4 IPv6
// addresses as the IPv4 address they carry).
[[nodiscard]] address_kind classify_address(std::string_view address);
// Whether `address` is in `range` ("10.0.0.0/8", "::1/128", or an address).
// False if either is invalid.
[[nodiscard]] bool address_in(std::string_view address, std::string_view range);
[[nodiscard]] bool valid_address_range(std::string_view range);

} // namespace forge::modules::http
