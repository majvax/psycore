// The kernel's side of plugins: what every backend shares, above all the one
// path every service call takes (invoke).
#include <forge/backend.hpp>

#include "kernel/check.hpp"

#include <algorithm>
#include <exception>
#include <format>

namespace forge {

bool valid_hook(std::string_view hook)
{
    if (hook.empty() || hook.size() > 64) {
        return false;
    }
    return std::ranges::all_of(hook, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

std::string check_emit(const plugin& p, std::string_view event)
{
    const manifest* m = p.manifest();
    if (m == nullptr || std::ranges::contains(m->integration.emit, event, &manifest_event::name)) {
        return {};
    }
    return std::format("plugin {} does not declare event {} (integration.events.emit)", p.name(), event);
}

std::string check_emit(const plugin& p, const Event& event)
{
    if (p.manifest() == nullptr) {
        return {}; // trusted: no manifest to go by
    }
    if (std::string why = check_emit(p, event.name); !why.empty()) {
        return why;
    }
    if (!event.plugins_emit) {
        return std::format("event {} is the host's (library {}): plugins may not emit it", event.name, event.library);
    }
    if (const int32_t i = p.lacking(event.permission_ids); i >= 0) {
        return std::format("event {} needs permission {}, which plugin {} doesn't hold", event.name,
                           event.permissions[static_cast<size_t>(i)], p.name());
    }
    return {};
}

std::string check_subscribe(const plugin& p, const Event& event)
{
    const manifest* m = p.manifest();
    if (m != nullptr && !std::ranges::contains(m->integration.subscribe, event.name)
        && !std::ranges::contains(m->integration.emit, event.name, &manifest_event::name)) {
        return std::format("plugin {} does not list event {} (integration.events.subscribe)", p.name(), event.name);
    }
    for (size_t i = 0; i < event.permission_ids.size(); ++i) {
        if (!p.declares(std::span(&event.permission_ids[i], 1))) {
            return std::format("event {} needs permission {}, which plugin {}'s manifest doesn't list", event.name,
                               event.permissions[i], p.name());
        }
    }
    return {};
}

std::string unlisted_permissions(const plugin& p, const Method& method)
{
    std::string list;
    size_t count = 0;
    for (size_t i = 0; i < method.permission_ids.size(); ++i) {
        if (!p.declares(std::span(&method.permission_ids[i], 1))) {
            list += (list.empty() ? "" : ", ") + method.permissions[i];
            ++count;
        }
    }
    return std::format("permission{} {}", count == 1 ? "" : "s", list);
}

bool plugin::declares(std::span<const uint32_t> ids) const
{
    return std::ranges::all_of(ids, [&](uint32_t id) { return id < spec_.declared.size() && spec_.declared[id]; });
}

bool plugin::holds(std::span<const uint32_t> ids) const
{
    return lacking(ids) < 0;
}

int32_t plugin::lacking(std::span<const uint32_t> ids) const
{
    if (ids.empty()) {
        return -1;
    }
    const auto now = granted_.load();
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] >= now->size() || !(*now)[ids[i]]) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

void plugin::set_granted(uint32_t id, bool granted)
{
    auto next = std::make_shared<std::vector<bool>>(*granted_.load());
    if (id >= next->size()) {
        next->resize(id + 1);
    }
    (*next)[id] = granted;
    granted_.store(std::move(next));
}

forge_value call_result::value() const
{
    if (value_.type == FORGE_TYPE_STR || value_.type == FORGE_TYPE_ENCODED) {
        forge_value v{value_.type, {}};
        v.as.str = {str_.data(), str_.size()};
        return v;
    }
    return value_;
}

namespace detail {

std::string_view value_type_name(uint8_t type)
{
    switch (type) {
    case FORGE_TYPE_VOID: return "void";
    case FORGE_TYPE_I32: return "i32";
    case FORGE_TYPE_I64: return "i64";
    case FORGE_TYPE_F64: return "f64";
    case FORGE_TYPE_BOOL: return "bool";
    case FORGE_TYPE_STR: return "str";
    case FORGE_TYPE_ENCODED: return "encoded value";
    default: return "invalid";
    }
}

namespace {

std::string check_str(const Limits& limits, const forge_value& v)
{
    if (v.as.str.len > limits.max_string_bytes) {
        return std::format("string of {} bytes exceeds the limit ({})", v.as.str.len, limits.max_string_bytes);
    }
    if (v.as.str.data == nullptr && v.as.str.len != 0) {
        return "invalid string";
    }
    return {};
}

} // namespace

std::string check_values(const Limits& limits, const type_table* types, std::span<const type_ref> params,
                         std::span<const std::string> names, std::span<const forge_value> args)
{
    const auto expected = [&](type_ref t) {
        return types != nullptr ? types->name_of(t) : std::string(value_type_name(static_cast<uint8_t>(t)));
    };
    if (args.size() != params.size()) {
        return std::format("takes {} argument{}, got {}", params.size(), params.size() == 1 ? "" : "s", args.size());
    }
    for (size_t i = 0; i < args.size(); ++i) {
        const type_ref t = params[i];
        const std::string name = i < names.size() ? names[i] : std::string("?");
        if (args[i].type != (encoded(t) ? type_ref{FORGE_TYPE_ENCODED} : t)) {
            return std::format("argument {} ({}) is a {}, expected a {}", i + 1, name, value_type_name(args[i].type),
                               expected(t));
        }
        if (args[i].type == FORGE_TYPE_STR || args[i].type == FORGE_TYPE_ENCODED) {
            if (std::string why = check_str(limits, args[i]); !why.empty()) {
                return why;
            }
        }
        if (args[i].type == FORGE_TYPE_ENCODED) {
            // Untrusted bytes: checked against the type before anyone sees them.
            if (types == nullptr) {
                return "no type table for a structured value";
            }
            const std::span bytes(reinterpret_cast<const std::byte*>(args[i].as.str.data), args[i].as.str.len);
            if (std::string why = validate_value(*types, t, bytes, {limits.max_value_depth, limits.max_string_bytes});
                !why.empty()) {
                return std::format("argument {} ({}) is not a valid {}: {}", i + 1, name, expected(t), why);
            }
        }
    }
    return {};
}

} // namespace detail

namespace {

// Why `args` don't fit `method` under `limits`, or "" if they do.
std::string check_args(const Limits& limits, const Method& method, std::span<const forge_value> args)
{
    const Signature& sig = method.signature;
    if (sig.variadic()) {
        if (args.size() > limits.max_variadic_args) {
            return std::format("{} arguments exceed the limit ({})", args.size(), limits.max_variadic_args);
        }
        for (const forge_value& v : args) {
            if (v.type < FORGE_TYPE_I32 || v.type > FORGE_TYPE_STR) {
                return std::format("argument of invalid type {}", v.type);
            }
            if (v.type == FORGE_TYPE_STR) {
                if (std::string why = detail::check_str(limits, v); !why.empty()) {
                    return why;
                }
            }
        }
        return {};
    }
    return detail::check_values(limits, method.types, sig.params, sig.names, args);
}

} // namespace

call_result invoke(const plugin& caller, const Limits& limits, const Service& service, const Method& method,
                   std::span<const forge_value> args, call_site site)
{
    call_result out;
    const auto fail = [&](std::string why, int32_t code = FORGE_ERROR_FAILED) {
        out.ok_ = false;
        out.code_ = code;
        out.error_ = std::format("{}.{}: {}", service.name, method.name, why);
        return std::move(out);
    };
    try {
        if (site == call_site::worker && !method.any_thread()) {
            return fail("can only be called from the main thread, not from a worker", FORGE_ERROR_DENIED);
        }
        if (site == call_site::main && method.worker_only()) {
            return fail("blocks, so it can only be called from a worker: call it from a task (forge.tasks.spawn)",
                        FORGE_ERROR_DENIED);
        }
        if (const int32_t i = caller.lacking(method.permission_ids); i >= 0) {
            return fail(std::format("needs permission {}, which plugin {} was not granted",
                                    method.permissions[static_cast<size_t>(i)], caller.name()),
                        FORGE_ERROR_DENIED);
        }
        if (std::string why = check_args(limits, method, args); !why.empty()) {
            return fail(std::move(why), FORGE_ERROR_INVALID_ARGUMENT);
        }

        struct state {
            call_result* out;
            const plugin* caller;
            bool failed = false;
            int32_t code = FORGE_ERROR_FAILED;
            std::string error;
        } st{&out, &caller, false, FORGE_ERROR_FAILED, {}};
        forge_call call{
            caller.name().c_str(),
            args.data(),
            args.size(),
            {},
            &st,
            [](void* ctx, const char* data, size_t len) { static_cast<state*>(ctx)->out->str_.assign(data, len); },
            [](void* ctx, int32_t code, const char* msg, size_t len) {
                auto& s = *static_cast<state*>(ctx);
                s.failed = true;
                s.code = code != 0 ? code : FORGE_ERROR_FAILED;
                s.error.assign(msg, len);
            },
            [](void* ctx, const char* permission, size_t len, const char** json) -> size_t {
                const manifest* m = static_cast<state*>(ctx)->caller->manifest();
                if (m != nullptr && permission != nullptr) {
                    auto it = m->permissions.arguments.find(std::string(permission, len));
                    if (it != m->permissions.arguments.end()) {
                        *json = it->second.c_str();
                        return it->second.size();
                    }
                }
                *json = nullptr;
                return 0;
            },
        };
        method.fn(service.instance.get(), &call);

        if (st.failed) {
            // A service's own message, as it wrote it.
            out.ok_ = false;
            out.code_ = st.code;
            out.error_ = st.error.empty() ? "unknown error" : std::move(st.error);
            return out;
        }
        const type_ref result = method.signature.result;
        if (result == FORGE_TYPE_STR) {
            out.value_ = forge_value{FORGE_TYPE_STR, {}};
        } else if (detail::encoded(result)) {
            // From the service (trusted): encoded by forge::codec.
            out.value_ = forge_value{FORGE_TYPE_ENCODED, {}};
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
