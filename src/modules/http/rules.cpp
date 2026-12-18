// The HTTP module's rules (forge/modules/http.hpp): URLs, host patterns and
// addresses. Pure functions, in every build; the module itself is http.cpp.
#include <forge/modules/http.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge::modules::http {

namespace {

// An address: 4 bytes (IPv4) or 16 (IPv6).
struct ip {
    std::array<uint8_t, 16> bytes{};
    bool v6 = false;

    [[nodiscard]] size_t size() const { return v6 ? 16 : 4; }
};

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lowercase(std::string_view s)
{
    std::string out(s);
    std::ranges::transform(out, out.begin(), lower);
    return out;
}

// Dotted decimal only, four parts, no leading zeros: "127.1", "0x7f.0.0.1"
// and "0177.0.0.1" are not addresses here (and not host names either).
std::optional<ip> parse_v4(std::string_view s)
{
    ip out;
    for (int part = 0; part < 4; ++part) {
        const size_t end = part < 3 ? s.find('.') : s.size();
        if (end == std::string_view::npos || end == 0 || end > 3) {
            return std::nullopt;
        }
        const std::string_view digits = s.substr(0, end);
        if (!std::ranges::all_of(digits, is_digit) || (digits.size() > 1 && digits[0] == '0')) {
            return std::nullopt;
        }
        unsigned value = 0;
        std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (value > 255) {
            return std::nullopt;
        }
        out.bytes[static_cast<size_t>(part)] = static_cast<uint8_t>(value);
        s.remove_prefix(part < 3 ? end + 1 : end);
    }
    return s.empty() ? std::optional(out) : std::nullopt;
}

// RFC 4291 text: hex groups, one "::", an IPv4 tail. No zone ("%eth0").
std::optional<ip> parse_v6(std::string_view s)
{
    if (s.size() < 2 || s.size() > 45) {
        return std::nullopt;
    }
    std::array<uint16_t, 8> groups{};
    int count = 0;
    int gap = -1; // where "::" is, in groups
    size_t i = 0;
    if (s.starts_with("::")) {
        gap = 0;
        i = 2;
        if (i == s.size()) {
            ip out;
            out.v6 = true;
            return out;
        }
    } else if (s.front() == ':') {
        return std::nullopt;
    }
    while (i < s.size()) {
        if (count == 8) {
            return std::nullopt;
        }
        // An IPv4 tail, in the last two groups.
        const size_t next_colon = s.find(':', i);
        const std::string_view piece = s.substr(i, next_colon == std::string_view::npos ? s.npos : next_colon - i);
        if (piece.contains('.')) {
            const auto v4 = parse_v4(piece);
            if (!v4 || next_colon != std::string_view::npos || count > 6) {
                return std::nullopt;
            }
            groups[static_cast<size_t>(count++)] = static_cast<uint16_t>((v4->bytes[0] << 8U) | v4->bytes[1]);
            groups[static_cast<size_t>(count++)] = static_cast<uint16_t>((v4->bytes[2] << 8U) | v4->bytes[3]);
            i = s.size();
            break;
        }
        if (piece.empty() || piece.size() > 4) {
            return std::nullopt;
        }
        unsigned value = 0;
        for (const char c : piece) {
            const int h = hex_value(c);
            if (h < 0) {
                return std::nullopt;
            }
            value = (value << 4U) | static_cast<unsigned>(h);
        }
        groups[static_cast<size_t>(count++)] = static_cast<uint16_t>(value);
        i += piece.size();
        if (i == s.size()) {
            break;
        }
        // ':' then a group, or "::" (once).
        ++i;
        if (i < s.size() && s[i] == ':') {
            if (gap >= 0) {
                return std::nullopt;
            }
            gap = count;
            ++i;
            if (i == s.size()) {
                break;
            }
        } else if (i == s.size()) {
            return std::nullopt; // a trailing single ':'
        }
    }
    if ((gap < 0 && count != 8) || (gap >= 0 && count > 7)) {
        return std::nullopt;
    }
    ip out;
    out.v6 = true;
    std::array<uint16_t, 8> full{};
    if (gap < 0) {
        full = groups;
    } else {
        const int tail = count - gap;
        for (int g = 0; g < gap; ++g) {
            full[static_cast<size_t>(g)] = groups[static_cast<size_t>(g)];
        }
        for (int g = 0; g < tail; ++g) {
            full[static_cast<size_t>(8 - tail + g)] = groups[static_cast<size_t>(gap + g)];
        }
    }
    for (size_t g = 0; g < 8; ++g) {
        out.bytes[2 * g] = static_cast<uint8_t>(full[g] >> 8U);
        out.bytes[(2 * g) + 1] = static_cast<uint8_t>(full[g] & 0xFFU);
    }
    return out;
}

std::optional<ip> parse_ip(std::string_view s)
{
    if (s.size() > 2 && s.front() == '[' && s.back() == ']') {
        return parse_v6(s.substr(1, s.size() - 2));
    }
    if (s.contains(':')) {
        return parse_v6(s);
    }
    return parse_v4(s);
}

// An IPv6 address carrying an IPv4 one (mapped, NAT64, 6to4): that one.
std::optional<ip> embedded_v4(const ip& a)
{
    if (!a.v6) {
        return std::nullopt;
    }
    const auto& b = a.bytes;
    const auto zeros = [&](size_t from, size_t to) {
        return std::all_of(b.begin() + static_cast<std::ptrdiff_t>(from), b.begin() + static_cast<std::ptrdiff_t>(to),
                           [](uint8_t x) { return x == 0; });
    };
    ip v4;
    if (zeros(0, 10) && b[10] == 0xFF && b[11] == 0xFF) { // ::ffff:a.b.c.d
        std::copy(b.begin() + 12, b.end(), v4.bytes.begin());
        return v4;
    }
    if (b[0] == 0x00 && b[1] == 0x64 && b[2] == 0xFF && b[3] == 0x9B && zeros(4, 12)) { // 64:ff9b::/96
        std::copy(b.begin() + 12, b.end(), v4.bytes.begin());
        return v4;
    }
    if (b[0] == 0x20 && b[1] == 0x02) { // 2002:aabb:ccdd::/48 (6to4)
        std::copy(b.begin() + 2, b.begin() + 6, v4.bytes.begin());
        return v4;
    }
    return std::nullopt;
}

// Whether the first `bits` bits of `a` and `b` (same family) agree.
bool same_prefix(const ip& a, const ip& b, unsigned bits)
{
    for (size_t i = 0; bits > 0; ++i, bits = bits >= 8 ? bits - 8 : 0) {
        const unsigned n = std::min(bits, 8U);
        const auto mask = static_cast<uint8_t>(0xFFU << (8U - n));
        if ((a.bytes[i] & mask) != (b.bytes[i] & mask)) {
            return false;
        }
    }
    return true;
}

struct range {
    ip base;
    unsigned bits = 0;
};

std::optional<range> parse_range(std::string_view s)
{
    const size_t slash = s.find('/');
    const auto base = parse_ip(s.substr(0, slash));
    if (!base) {
        return std::nullopt;
    }
    unsigned bits = static_cast<unsigned>(base->size() * 8);
    if (slash != std::string_view::npos) {
        const std::string_view digits = s.substr(slash + 1);
        if (digits.empty() || digits.size() > 3 || !std::ranges::all_of(digits, is_digit)) {
            return std::nullopt;
        }
        std::from_chars(digits.data(), digits.data() + digits.size(), bits);
        if (bits > base->size() * 8) {
            return std::nullopt;
        }
    }
    return range{*base, bits};
}

address_kind classify_v4(const ip& a)
{
    const auto in = [&](uint8_t x, uint8_t y, uint8_t z, uint8_t w, unsigned bits) {
        ip b;
        b.bytes = {x, y, z, w};
        return same_prefix(a, b, bits);
    };
    if (in(0, 0, 0, 0, 8)) {
        return address_kind::unspecified;
    }
    if (in(127, 0, 0, 0, 8)) {
        return address_kind::loopback;
    }
    if (in(10, 0, 0, 0, 8) || in(172, 16, 0, 0, 12) || in(192, 168, 0, 0, 16) || in(100, 64, 0, 0, 10)) {
        return address_kind::private_address;
    }
    if (in(169, 254, 0, 0, 16)) {
        return address_kind::link_local;
    }
    if (in(224, 0, 0, 0, 4)) {
        return address_kind::multicast;
    }
    if (in(240, 0, 0, 0, 4) || in(192, 0, 0, 0, 24) || in(192, 0, 2, 0, 24) || in(198, 51, 100, 0, 24)
        || in(203, 0, 113, 0, 24) || in(198, 18, 0, 0, 15) || in(192, 88, 99, 0, 24)) {
        return address_kind::reserved;
    }
    return address_kind::public_address;
}

address_kind classify(const ip& a)
{
    if (!a.v6) {
        return classify_v4(a);
    }
    if (const auto v4 = embedded_v4(a)) {
        return classify_v4(*v4);
    }
    const auto in = [&](std::string_view prefix) {
        const auto r = parse_range(prefix);
        return r && same_prefix(a, r->base, r->bits);
    };
    if (in("::/128")) {
        return address_kind::unspecified;
    }
    if (in("::1/128")) {
        return address_kind::loopback;
    }
    if (in("fc00::/7") || in("64:ff9b:1::/48")) {
        return address_kind::private_address;
    }
    if (in("fe80::/10")) {
        return address_kind::link_local;
    }
    if (in("ff00::/8")) {
        return address_kind::multicast;
    }
    // Documentation, discard, Teredo (it can carry anything), ORCHID,
    // site-local, IPv4-compatible: and anything outside global unicast.
    if (in("2001:db8::/32") || in("100::/64") || in("2001::/32") || in("2001:10::/28") || in("2001:20::/28")
        || in("fec0::/10") || in("::/96") || !in("2000::/3")) {
        return address_kind::reserved;
    }
    return address_kind::public_address;
}

// A host name: labels of [a-z0-9-] (not at either end), 1 to 63 bytes, 253
// in all; the last one not all digits (so "127.1" or "2130706433" are never
// names that a resolver could read as addresses). Lowercase already.
bool valid_host_name(std::string_view s)
{
    if (s.empty() || s.size() > 253) {
        return false;
    }
    std::string_view last;
    while (!s.empty()) {
        const size_t end = s.find('.');
        const std::string_view label = s.substr(0, end);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-'
            || !std::ranges::all_of(label, [](char c) { return (c >= 'a' && c <= 'z') || is_digit(c) || c == '-'; })) {
            return false;
        }
        last = label;
        s.remove_prefix(end == std::string_view::npos ? s.size() : end + 1);
        if (end != std::string_view::npos && s.empty()) {
            return false;
        }
    }
    return !std::ranges::all_of(last, is_digit) && !(last.starts_with("0x") && last.size() > 2);
}

// RFC 3986 5.2.4.
std::string remove_dot_segments(std::string_view path)
{
    std::string out;
    while (!path.empty()) {
        if (path.starts_with("../")) {
            path.remove_prefix(3);
        } else if (path.starts_with("./")) {
            path.remove_prefix(2);
        } else if (path.starts_with("/./")) {
            path.remove_prefix(2);
        } else if (path == "/.") {
            path = "/";
        } else if (path.starts_with("/../") || path == "/..") {
            path = path.size() == 3 ? std::string_view("/") : path.substr(3);
            const size_t cut = out.rfind('/');
            out.resize(cut == std::string::npos ? 0 : cut);
        } else if (path == "." || path == "..") {
            path = {};
        } else {
            const size_t next = path.find('/', 1);
            out += path.substr(0, next);
            path.remove_prefix(next == std::string_view::npos ? path.size() : next);
        }
    }
    return out;
}

bool url_char(char c)
{
    const auto u = static_cast<unsigned char>(c);
    return u > 0x20 && u < 0x7F && c != '\\' && c != '"' && c != '<' && c != '>' && c != '`' && c != '{' && c != '}'
           && c != '|' && c != '^';
}

std::string host_text(const std::string& host)
{
    return host.contains(':') ? "[" + host + "]" : host;
}

uint16_t default_port(std::string_view scheme)
{
    return scheme == "https" ? 443 : 80;
}

} // namespace

std::string url::text() const
{
    std::string out = std::format("{}://{}", scheme, host_text(host));
    if (port != default_port(scheme)) {
        out += std::format(":{}", port);
    }
    return out + target;
}

parsed_url parse_url(std::string_view text)
{
    const auto bad = [&](std::string why) { return parsed_url{std::nullopt, std::move(why)}; };
    if (text.size() > 8192) {
        return bad("the URL is longer than 8192 bytes");
    }
    if (!std::ranges::all_of(text, url_char)) {
        return bad("the URL has a space, a control or non-ASCII character, or one of \\\"<>`{}|^ "
                   "(encode them as %XX; international names as punycode)");
    }
    const size_t colon = text.find("://");
    if (colon == std::string_view::npos) {
        return bad("the URL has no scheme (https://...)");
    }
    url u;
    u.scheme = lowercase(text.substr(0, colon));
    if (u.scheme != "http" && u.scheme != "https") {
        return bad(std::format("scheme '{}' is not http or https", u.scheme));
    }
    std::string_view rest = text.substr(colon + 3);
    rest = rest.substr(0, rest.find('#')); // the fragment stays with the client
    const size_t end = rest.find_first_of("/?");
    std::string_view authority = rest.substr(0, end);
    std::string_view target = end == std::string_view::npos ? std::string_view() : rest.substr(end);
    if (authority.contains('@')) {
        return bad("the URL has user information (user@host): not allowed");
    }
    std::string_view host;
    std::string_view port;
    if (authority.starts_with('[')) {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            return bad("an IPv6 address in a URL is in brackets: [::1]");
        }
        host = authority.substr(1, close - 1);
        const std::string_view after = authority.substr(close + 1);
        if (!after.empty() && !after.starts_with(':')) {
            return bad("invalid characters after the IPv6 address");
        }
        port = after.empty() ? after : after.substr(1);
        if (after == ":") {
            return bad("an empty port");
        }
        const auto a = parse_v6(host);
        if (!a) {
            return bad(std::format("'{}' is not an IPv6 address", host));
        }
        u.host = lowercase(host);
    } else {
        const size_t c = authority.find(':');
        host = authority.substr(0, c);
        if (c != std::string_view::npos) {
            port = authority.substr(c + 1);
            if (port.empty()) {
                return bad("an empty port");
            }
        }
        std::string h = lowercase(host);
        if (h.ends_with('.')) {
            h.pop_back();
        }
        if (!parse_v4(h) && !valid_host_name(h)) {
            return bad(std::format("'{}' is not a host name or an IPv4 address (a.b.c.d)", host));
        }
        u.host = std::move(h);
    }
    u.port = default_port(u.scheme);
    if (!port.empty()) {
        unsigned value = 0;
        const auto [p, ec] = std::from_chars(port.data(), port.data() + port.size(), value);
        if (ec != std::errc() || p != port.data() + port.size() || value == 0 || value > 65535
            || !std::ranges::all_of(port, is_digit)) {
            return bad(std::format("'{}' is not a port (1 to 65535)", port));
        }
        u.port = static_cast<uint16_t>(value);
    }
    if (target.empty() || target.front() == '?') {
        u.target = "/" + std::string(target);
    } else {
        const size_t q = target.find('?');
        u.target = remove_dot_segments(target.substr(0, q));
        if (u.target.empty()) {
            u.target = "/";
        }
        if (q != std::string_view::npos) {
            u.target += target.substr(q);
        }
    }
    return {std::move(u), {}};
}

parsed_url resolve_url(const url& base, std::string_view location)
{
    if (location.contains("://")) {
        return parse_url(location);
    }
    if (location.starts_with("//")) {
        return parse_url(std::format("{}:{}", base.scheme, location));
    }
    const std::string origin = url{base.scheme, base.host, base.port, ""}.text();
    if (location.starts_with('/')) {
        return parse_url(origin + std::string(location));
    }
    if (location.starts_with('?')) {
        return parse_url(origin + base.target.substr(0, base.target.find('?')) + std::string(location));
    }
    // Relative to the base's directory.
    const std::string path = base.target.substr(0, base.target.find('?'));
    return parse_url(origin + path.substr(0, path.rfind('/') + 1) + std::string(location));
}

bool valid_host_pattern(std::string_view pattern)
{
    const std::string p = lowercase(pattern);
    if (p.starts_with("*.")) {
        return valid_host_name(std::string_view(p).substr(2));
    }
    return valid_host_name(p) || parse_ip(p).has_value();
}

bool host_matches(std::string_view pattern, std::string_view host)
{
    const std::string p = lowercase(pattern);
    std::string h = lowercase(host);
    if (h.ends_with('.')) {
        h.pop_back();
    }
    if (const auto pa = parse_ip(p)) {
        const auto ha = parse_ip(h);
        return ha && ha->v6 == pa->v6 && ha->bytes == pa->bytes;
    }
    if (p.starts_with("*.")) {
        const std::string_view suffix = std::string_view(p).substr(1); // ".example.com"
        return h.size() > suffix.size() && h.ends_with(suffix);
    }
    return h == p;
}

std::string_view to_string(address_kind kind)
{
    switch (kind) {
    case address_kind::public_address: return "public";
    case address_kind::loopback: return "loopback";
    case address_kind::private_address: return "private";
    case address_kind::link_local: return "link-local";
    case address_kind::unspecified: return "unspecified";
    case address_kind::multicast: return "multicast";
    case address_kind::reserved: return "reserved";
    case address_kind::invalid: return "invalid";
    }
    return "?";
}

address_kind classify_address(std::string_view address)
{
    const auto a = parse_ip(address);
    return a ? classify(*a) : address_kind::invalid;
}

bool address_in(std::string_view address, std::string_view range_text)
{
    auto a = parse_ip(address);
    const auto r = parse_range(range_text);
    if (!a || !r) {
        return false;
    }
    if (a->v6 && !r->base.v6) {
        // An IPv4-mapped address is its IPv4 address (NAT64, 6to4 are not:
        // they reach the network another way).
        const auto& b = a->bytes;
        const bool mapped =
            std::all_of(b.begin(), b.begin() + 10, [](uint8_t x) { return x == 0; }) && b[10] == 0xFF && b[11] == 0xFF;
        if (!mapped) {
            return false;
        }
        ip v4;
        std::copy(b.begin() + 12, b.end(), v4.bytes.begin());
        a = v4;
    }
    return a->v6 == r->base.v6 && same_prefix(*a, r->base, r->bits);
}

bool valid_address_range(std::string_view range_text)
{
    return parse_range(range_text).has_value();
}

#if !FORGE_MODULE_HTTP
bool supported()
{
    return false;
}

void bind(registrar&, options)
{
    throw std::runtime_error("this build has no HTTP module (FORGE_MODULE_HTTP=OFF)");
}
#endif

} // namespace forge::modules::http
