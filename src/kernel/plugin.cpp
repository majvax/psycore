// The kernel's side of plugins: what every backend shares, above all the one
// path every service call takes (invoke).
#include <forge/backend.hpp>

#include <algorithm>
#include <exception>
#include <format>

namespace forge {

std::vector<const Service*> plugin_host::allowed_services(std::string_view name) const
{
    const Config& cfg = config();
    std::vector<const Service*> out;
    for (const Service& service : registry().services()) {
        if (!cfg.allow_service || cfg.allow_service(name, service.name)) {
            out.push_back(&service);
        }
    }
    return out;
}

bool valid_hook(std::string_view hook)
{
    if (hook.empty() || hook.size() > 64) {
        return false;
    }
    return std::ranges::all_of(hook, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

forge_value call_result::value() const
{
    if (value_.type == FORGE_TYPE_STR) {
        return to_abi(std::string_view(str_));
    }
    return value_;
}

namespace {

constexpr std::string_view type_name(uint8_t type)
{
    switch (type) {
    case FORGE_TYPE_VOID: return "void";
    case FORGE_TYPE_I32: return "i32";
    case FORGE_TYPE_I64: return "i64";
    case FORGE_TYPE_F64: return "f64";
    case FORGE_TYPE_BOOL: return "bool";
    case FORGE_TYPE_STR: return "str";
    case FORGE_TYPE_ARGS: return "args";
    default: return "invalid";
    }
}

// Why `args` don't fit `method` under `limits`, or "" if they do.
std::string check_args(const Limits& limits, const Method& method, std::span<const forge_value> args)
{
    const Signature& sig = method.signature;
    const auto check_str = [&](const forge_value& v) -> std::string {
        if (v.as.str.len > limits.max_string_bytes) {
            return std::format("string of {} bytes exceeds the limit ({})", v.as.str.len, limits.max_string_bytes);
        }
        if (v.as.str.data == nullptr && v.as.str.len != 0) {
            return "invalid string";
        }
        return {};
    };
    if (sig.variadic()) {
        if (args.size() > limits.max_variadic_args) {
            return std::format("{} arguments exceed the limit ({})", args.size(), limits.max_variadic_args);
        }
        for (const forge_value& v : args) {
            if (v.type < FORGE_TYPE_I32 || v.type > FORGE_TYPE_STR) {
                return std::format("argument of invalid type {}", v.type);
            }
            if (v.type == FORGE_TYPE_STR) {
                if (std::string why = check_str(v); !why.empty()) {
                    return why;
                }
            }
        }
        return {};
    }
    if (args.size() != sig.params.size()) {
        return std::format("takes {} argument{}, got {}", sig.params.size(), sig.params.size() == 1 ? "" : "s",
                           args.size());
    }
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i].type != sig.params[i]) {
            return std::format("argument {} ({}) is a {}, expected a {}", i + 1,
                               i < sig.names.size() ? sig.names[i] : std::string("?"), type_name(args[i].type),
                               type_name(sig.params[i]));
        }
        if (args[i].type == FORGE_TYPE_STR) {
            if (std::string why = check_str(args[i]); !why.empty()) {
                return why;
            }
        }
    }
    return {};
}

} // namespace

call_result invoke(const plugin& caller, const Limits& limits, const Service& service, const Method& method,
                   std::span<const forge_value> args, call_site site)
{
    call_result out;
    const auto fail = [&](std::string why) {
        out.ok_ = false;
        out.error_ = std::format("{}.{}: {}", service.name, method.name, why);
        return std::move(out);
    };
    try {
        if (site == call_site::worker && !method.any_thread()) {
            return fail("can only be called from the main thread, not from a worker");
        }
        if (std::string why = check_args(limits, method, args); !why.empty()) {
            return fail(std::move(why));
        }

        struct state {
            call_result* out;
            bool failed = false;
            std::string error;
        } st{&out, false, {}};
        forge_call call{
            caller.name().c_str(),
            args.data(),
            args.size(),
            {},
            &st,
            [](void* ctx, const char* data, size_t len) { static_cast<state*>(ctx)->out->str_.assign(data, len); },
            [](void* ctx, const char* msg, size_t len) {
                auto& s = *static_cast<state*>(ctx);
                s.failed = true;
                s.error.assign(msg, len);
            },
        };
        method.fn(service.instance.get(), &call);

        if (st.failed) {
            // A service's own message, as it wrote it.
            out.ok_ = false;
            out.error_ = st.error.empty() ? "unknown error" : std::move(st.error);
            return out;
        }
        const uint8_t result = method.signature.result;
        if (result == FORGE_TYPE_STR) {
            out.value_ = forge_value{FORGE_TYPE_STR, {}};
        } else if (result == FORGE_TYPE_VOID) {
            out.value_ = forge_value{FORGE_TYPE_VOID, {}};
        } else if (call.result.type != result) {
            return fail("returned a value of the wrong type");
        } else {
            out.value_ = call.result;
        }
        out.ok_ = true;
        return out;
    } catch (const std::exception& e) {
        return fail(e.what());
    } catch (...) {
        return fail("unknown error");
    }
}

} // namespace forge
