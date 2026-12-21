#include <forge/codec.hpp>
#include <forge/runtime.hpp>
#include <forge/types.hpp>
#include <forge/version.hpp>

#include "backends/lua/backend.hpp"
#include "backends/lua/vm/lua.hpp"
#include "kernel/log_util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <exception>
#include <format>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

// Lua's API macros (lua_pop, lua_pushcfunction...) expand to unqualified names.
using namespace forge::lua; // NOLINT(google-build-using-namespace)

namespace forge::detail {

namespace {

using steady = std::chrono::steady_clock;

// VM instructions between two budget checks (fuel, deadline).
constexpr int hook_step = 1000;
// Registry field: the table of hooks the chunk returned.
constexpr const char* hooks_key = "forge.hooks";

class lua_plugin;

// One Lua state: a plugin's main one, or one of its workers'. Found from any
// of its threads (coroutines) through LUA_EXTRASPACE.
struct state {
    lua_plugin* plugin = nullptr;
    bool worker = false;
    bool loading = true; // running the chunk's top level
    bool closing = false; // lua_close: finalizers may run, but reach nothing outside
    lua_State* L = nullptr;

    // Memory, counted by the allocator.
    size_t used = 0;
    size_t limit = 0;
    bool refused = false; // the allocator refused memory during the current call

    // The budget of the current call from the host.
    std::optional<uint64_t> fuel;
    std::optional<steady::time_point> deadline;
    enum class stop : uint8_t { none, fuel, time } stopped = stop::none;

    uint32_t match_steps = 0; // pattern matching steps since the budget was last charged

    std::string warning; // pieces of a warning being put together

    // While non-zero, raise() raises a forge.error of this code (a service
    // call's arguments being converted).
    int32_t raise_code = 0;

    state() = default;
    state(const state&) = delete;
    state& operator=(const state&) = delete;
    state(state&&) = delete;
    state& operator=(state&&) = delete;
    ~state() { close(); }

    void close() noexcept;
};

state& state_of(lua_State* L)
{
    return **static_cast<state**>(lua_getextraspace(L));
}

// ---------------------------------------------------------------- errors

// Registry field: the metatable of forge.error values.
constexpr const char* error_key = "forge.error";

// Raises a forge.error: a table { code, message, where } whose tostring is
// "plugin.lua:12: message". What a failed service call raises.
// Pushes a forge.error value; `where` is the position of the calling Lua code
// (level 1), or "" (level 0).
void push_error(lua_State* L, int32_t code, std::string_view message, int level = 1)
{
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, code);
    lua_setfield(L, -2, "code");
    lua_pushlstring(L, message.data(), message.size());
    lua_setfield(L, -2, "message");
    if (level > 0) {
        luaL_where(L, level);
    } else {
        lua_pushliteral(L, "");
    }
    lua_setfield(L, -2, "where");
    lua_getfield(L, LUA_REGISTRYINDEX, error_key);
    lua_setmetatable(L, -2);
}

int raise_error(lua_State* L, int32_t code, std::string_view message)
{
    push_error(L, code, message);
    return lua_error(L);
}

// Raises `message` as a Lua error, with the position of the calling Lua code
// in front ("plugin.lua:12: ..."), like luaL_error but for any std::string.
int raise(lua_State* L, std::string_view message)
{
    if (const int32_t code = state_of(L).raise_code; code != 0) {
        return raise_error(L, code, message);
    }
    luaL_where(L, 1);
    lua_pushlstring(L, message.data(), message.size());
    lua_concat(L, 2);
    return lua_error(L);
}

// "where" .. "message" of the forge.error at `idx`, read raw.
std::string forge_error_text(lua_State* L, int idx)
{
    std::string out;
    for (const char* key : {"where", "message"}) {
        lua_pushstring(L, key);
        lua_rawget(L, idx);
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            const char* s = lua_tolstring(L, -1, &len);
            out.append(s, len);
        }
        lua_pop(L, 1);
    }
    return out;
}

bool is_forge_error(lua_State* L, int idx)
{
    if (lua_type(L, idx) != LUA_TTABLE || lua_checkstack(L, 2) == 0 || lua_getmetatable(L, idx) == 0) {
        return false;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, error_key);
    const bool same = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    return same;
}

// The text of an error object, without running any of its metamethods.
std::string error_text(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    if (is_forge_error(L, idx)) {
        return forge_error_text(L, idx);
    }
    if (lua_type(L, idx) == LUA_TSTRING || lua_type(L, idx) == LUA_TNUMBER) {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        return {s, len};
    }
    return std::format("(error object is a {} value)", luaL_typename(L, idx));
}

// A C function as Lua calls it: C++ exceptions become Lua errors. (Lua is
// compiled as C++: its own errors are exceptions too, which pass through.)
template <lua_CFunction F>
int guarded(lua_State* L)
{
    try {
        return F(L);
    } catch (const std::exception& e) {
        return raise(L, e.what());
    }
}

// Runs body(L) in protected mode, on L's stack. Returns a Lua status; on
// failure the error object is on the top of the stack.
template <class F>
int trampoline(lua_State* L)
{
    F& body = *static_cast<F*>(lua_touserdata(L, 1));
    lua_settop(L, 0);
    try {
        body(L);
    } catch (const std::exception& e) {
        return raise(L, e.what());
    }
    return 0;
}

template <class F>
int protect(lua_State* L, F&& body)
{
    using body_t = std::remove_reference_t<F>;
    if (lua_checkstack(L, 2) == 0) {
        return LUA_ERRMEM; // no error object
    }
    lua_pushcfunction(L, &trampoline<body_t>); // a light C function: no allocation
    lua_pushlightuserdata(L, static_cast<void*>(&body));
    return lua_pcall(L, 1, 0, 0);
}

// Never reached when every API call is protected; a last resort that leaves
// the state through a C++ exception instead of abort().
int panic(lua_State* L)
{
    throw plugin_error(std::format("unprotected Lua error: {}", error_text(L, -1)));
}

// ---------------------------------------------------------------- limits

void* allocate(void* ud, void* ptr, size_t osize, size_t nsize) noexcept
{
    auto& s = *static_cast<state*>(ud);
    const size_t old = ptr != nullptr ? osize : 0; // without a block, osize is the object's kind
    if (nsize == 0) {
        std::free(ptr); // NOLINT(cppcoreguidelines-no-malloc)
        s.used -= std::min(s.used, old);
        return nullptr;
    }
    if (nsize > old && nsize - old > s.limit - std::min(s.limit, s.used)) {
        s.refused = true;
        return nullptr; // over the limit: a memory error in Lua
    }
    void* p = std::realloc(ptr, nsize); // NOLINT(cppcoreguidelines-no-malloc)
    if (p == nullptr) {
        return nsize <= old ? ptr : nullptr; // Lua requires shrinking to succeed
    }
    s.used = s.used - std::min(s.used, old) + nsize;
    return p;
}

void budget_hook(lua_State* L, lua_Debug* /*ar*/)
{
    state& s = state_of(L);
    if (s.stopped == state::stop::none) {
        if (s.fuel) {
            if (*s.fuel <= hook_step) {
                s.stopped = state::stop::fuel;
            } else {
                *s.fuel -= hook_step;
            }
        }
        if (s.stopped == state::stop::none && s.deadline && steady::now() >= *s.deadline) {
            s.stopped = state::stop::time;
        }
        if (s.stopped == state::stop::none) {
            if (lua_gethookcount(L) != hook_step) {
                lua_sethook(L, budget_hook, LUA_MASKCOUNT, hook_step); // back to normal (see below)
            }
            return;
        }
    }
    // Spent. From now on this thread raises on every instruction, so a pcall
    // can catch the error but run nothing after it: it reaches the host.
    lua_sethook(L, budget_hook, LUA_MASKCOUNT, 1);
    luaL_error(L, "%s", s.stopped == state::stop::fuel ? "out of fuel" : "time limit exceeded");
}

// Why a protected call failed; pops the error object (if any).
std::string failure(state& s, int status)
{
    std::string message = status == LUA_ERRMEM && lua_gettop(s.L) == 0 ? "" : error_text(s.L, -1);
    if (lua_gettop(s.L) > 0) {
        lua_pop(s.L, 1);
    }
    switch (s.stopped) {
    case state::stop::fuel: return "out of fuel (Limits::fuel_per_call)";
    case state::stop::time: return "time limit exceeded (Limits::call_timeout)";
    case state::stop::none: break;
    }
    // The auxiliary library's buffers (string.rep, table.concat...) raise a
    // plain "not enough memory" error when the allocator refuses them.
    if (status == LUA_ERRMEM || (s.refused && message.ends_with("not enough memory"))) {
        return "out of memory (Limits::max_memory_bytes)";
    }
    return message.empty() ? "unknown error" : message;
}

// ---------------------------------------------------------------- values

std::string_view lua_type_of(uint8_t type)
{
    switch (type) {
    case FORGE_TYPE_I32:
    case FORGE_TYPE_I64: return "integer";
    case FORGE_TYPE_F64: return "number";
    case FORGE_TYPE_BOOL: return "boolean";
    case FORGE_TYPE_STR: return "string";
    default: return "value";
    }
}

void push_value(lua_State* L, const forge_value& v)
{
    switch (v.type) {
    case FORGE_TYPE_I32: lua_pushinteger(L, v.as.i32); break;
    case FORGE_TYPE_I64: lua_pushinteger(L, v.as.i64); break;
    case FORGE_TYPE_F64: lua_pushnumber(L, v.as.f64); break;
    case FORGE_TYPE_BOOL: lua_pushboolean(L, v.as.b ? 1 : 0); break;
    case FORGE_TYPE_STR: lua_pushlstring(L, v.as.str.data, v.as.str.len); break;
    default: lua_pushnil(L); break;
    }
}

class lua_plugin final : public plugin {
public:
    lua_plugin(plugin_host& h, plugin_spec spec, std::string_view source);
    ~lua_plugin() override;
    lua_plugin(const lua_plugin&) = delete;
    lua_plugin& operator=(const lua_plugin&) = delete;
    lua_plugin(lua_plugin&&) = delete;
    lua_plugin& operator=(lua_plugin&&) = delete;

    [[nodiscard]] std::string_view type() const override { return "lua"; }
    std::optional<int32_t> call(std::string_view hook) override;
    [[nodiscard]] const std::string& last_error() const override { return error_; }
    int32_t deliver(int32_t event, std::span<const forge_value> args) override;
    [[nodiscard]] bool busy() const override { return depth_ > 0; }
    [[nodiscard]] bool has_tasks() const override { return !tasks_.empty(); }
    std::unique_ptr<plugin_worker> make_worker() override;
    void complete(int64_t task, task_outcome outcome) override;
    void answer(int64_t request, bool granted) override;

    // For the Lua side.
    [[nodiscard]] plugin_host& owner() const { return host_; }
    [[nodiscard]] bool has_task(std::string_view name) const { return std::ranges::find(tasks_, name) != tasks_.end(); }
    // forge.events.on: a subscription's id (> 0), or -1 if there is no such
    // declared event. subscription:cancel.
    int32_t subscribe(std::string_view event);
    void unsubscribe(int32_t id);

    // A new state running the chunk. Throws plugin_error.
    std::unique_ptr<state> open(bool worker);

private:
    struct subscription {
        int32_t id;
        int32_t event;
    };

    plugin_host& host_;
    std::string source_;
    std::unique_ptr<state> main_;
    std::vector<subscription> subscriptions_; // in subscription order
    int32_t next_subscription_ = 1;
    std::vector<std::string> tasks_; // the functions of plugin.tasks
    std::string error_;
    int depth_ = 0;
};

// Gives a state its budget for one call from the host.
void arm(state& s) noexcept
{
    const Limits& l = s.plugin->limits();
    s.stopped = state::stop::none;
    s.refused = false;
    s.fuel = l.fuel_per_call;
    s.deadline.reset();
    if (l.call_timeout) {
        s.deadline = steady::now() + *l.call_timeout;
    }
    if (s.L != nullptr && (s.fuel || s.deadline)) {
        lua_sethook(s.L, budget_hook, LUA_MASKCOUNT, hook_step);
    }
}

// Before a call from the host, near its memory limit: a full collection, so
// that the garbage of earlier calls does not make this one fail (the core
// collects before giving up an allocation, the auxiliary library's buffers do
// not). No Lua code runs: plugins have no finalizers.
void relieve(state& s) noexcept
{
    if (s.L == nullptr || s.used < s.limit / 4 * 3) {
        return;
    }
    if (protect(s.L, [](lua_State* L) { lua_gc(L, LUA_GCCOLLECT); }) != LUA_OK && lua_gettop(s.L) > 0) {
        lua_pop(s.L, 1);
    }
}

// Before a call from the host.
void prepare(state& s) noexcept
{
    relieve(s);
    arm(s);
}

void state::close() noexcept
{
    if (L == nullptr) {
        return;
    }
    closing = true;
    arm(*this); // pending to-be-closed variables (__close) are bounded too
    try {
        lua_close(L);
    } catch (...) { // NOLINT(bugprone-empty-catch): the state is gone either way
    }
    L = nullptr;
}

// Strings handed to the host, checked against Limits::max_string_bytes.
std::string_view host_string(lua_State* L, int idx, const Limits& limits)
{
    size_t len = 0;
    const char* s = lua_tolstring(L, idx, &len);
    if (len > limits.max_string_bytes) {
        raise(L, std::format("string of {} bytes exceeds the limit ({})", len, limits.max_string_bytes));
    }
    return {s, len};
}

// ---------------------------------------------------------------- structured values

bool encoded_type(type_ref t)
{
    return t == bytes_type || t >= first_structured;
}

// A Lua value as an encoded value of a structured type (docs/encoding.md):
// records are tables with their fields' names as keys (and no others), lists
// are sequences, optionals nil or a value, bytes strings. Throws codec_error
// with the path of the offending value ("items[2].qty: ...").
class lua_encoder {
public:
    lua_encoder(lua_State* L, const type_table& types, const Limits& limits, std::string& out)
        : L_(L)
        , types_(types)
        , limits_(limits)
        , w_(out)
        , out_(out)
    {
    }

    void value(int idx, type_ref t, uint32_t depth)
    {
        idx = lua_absindex(L_, idx);
        const int lt = lua_type(L_, idx);
        switch (t) {
        case FORGE_TYPE_I32:
        case FORGE_TYPE_I64: {
            expect(lt == LUA_TNUMBER, "integer", idx);
            int ok = 0;
            const lua_Integer i = lua_tointegerx(L_, idx, &ok);
            if (ok == 0) {
                fail("number has no integer representation");
            }
            if (t == FORGE_TYPE_I64) {
                w_.le(static_cast<int64_t>(i));
            } else {
                if (i < std::numeric_limits<int32_t>::min() || i > std::numeric_limits<int32_t>::max()) {
                    fail("integer out of the i32 range");
                }
                w_.le(static_cast<int32_t>(i));
            }
            return;
        }
        case FORGE_TYPE_F64:
            expect(lt == LUA_TNUMBER, "number", idx);
            w_.le(static_cast<double>(lua_tonumber(L_, idx)));
            return;
        case FORGE_TYPE_BOOL:
            expect(lt == LUA_TBOOLEAN, "boolean", idx);
            w_.u8(lua_toboolean(L_, idx) != 0 ? 1 : 0);
            return;
        case FORGE_TYPE_STR:
        case bytes_type: {
            expect(lt == LUA_TSTRING, "string", idx);
            size_t len = 0;
            const char* s = lua_tolstring(L_, idx, &len);
            if (t == FORGE_TYPE_STR && !valid_utf8({s, len})) {
                fail("string is not valid UTF-8");
            }
            check_size(len);
            w_.length(len);
            w_.raw(s, len);
            return;
        }
        default: break;
        }
        if (depth >= limits_.max_value_depth) {
            fail(std::format("values nested deeper than {}", limits_.max_value_depth));
        }
        if (lua_checkstack(L_, 3) == 0) {
            fail("stack overflow");
        }
        const type_desc& d = types_.get(t);
        switch (d.kind) {
        case type_kind::option:
            if (lt == LUA_TNIL) {
                w_.u8(0);
            } else {
                w_.u8(1);
                value(idx, d.element, depth + 1);
            }
            return;
        case type_kind::list: {
            expect(lt == LUA_TTABLE, std::format("{} (a sequence)", types_.name_of(t)), idx);
            const lua_Unsigned n = lua_rawlen(L_, idx);
            if (n > UINT32_MAX) {
                fail("list too long");
            }
            w_.u32(static_cast<uint32_t>(n));
            const size_t mark = path_.size();
            for (lua_Unsigned i = 1; i <= n; ++i) {
                path_ += std::format("[{}]", i);
                lua_rawgeti(L_, idx, static_cast<lua_Integer>(i));
                value(-1, d.element, depth + 1);
                lua_pop(L_, 1);
                path_.resize(mark);
                check_size(0);
            }
            return;
        }
        case type_kind::record: {
            expect(lt == LUA_TTABLE, std::format("{} (a table)", d.name), idx);
            // No keys but the fields: a misspelled field is an error, not ignored.
            lua_pushnil(L_);
            while (lua_next(L_, idx) != 0) {
                lua_pop(L_, 1); // the value
                if (lua_type(L_, -1) != LUA_TSTRING) {
                    fail(std::format("{} has a key that is not a field name", d.name));
                }
                size_t len = 0;
                const char* key = lua_tolstring(L_, -1, &len);
                const std::string_view k(key, len);
                if (std::ranges::find(d.fields, k, &field::name) == d.fields.end()) {
                    fail(std::format("{} has no field '{}'", d.name, k.substr(0, 64)));
                }
            }
            const size_t mark = path_.size();
            for (const field& f : d.fields) {
                path_ += path_.empty() ? f.name : "." + f.name;
                lua_pushlstring(L_, f.name.data(), f.name.size());
                lua_rawget(L_, idx);
                value(-1, f.type, depth + 1);
                lua_pop(L_, 1);
                path_.resize(mark);
            }
            return;
        }
        default: fail("invalid type");
        }
    }

private:
    void expect(bool ok, std::string_view what, int idx)
    {
        if (!ok) {
            fail(std::format("{} expected, got {}", what, luaL_typename(L_, idx)));
        }
    }

    void check_size(size_t more)
    {
        if (out_.size() + more > limits_.max_string_bytes) {
            fail(std::format("value exceeds the limit ({} bytes)", limits_.max_string_bytes));
        }
    }

    [[noreturn]] void fail(std::string_view why)
    {
        throw codec_error(path_.empty() ? std::string(why) : std::format("{}: {}", path_, why));
    }

    lua_State* L_;
    const type_table& types_;
    const Limits& limits_;
    wire::writer w_;
    std::string& out_;
    std::string path_;
};

// Pushes the encoded value of type `t` at the reader as a Lua value (the
// opposite of lua_encoder; a none in a list leaves a hole).
void push_decoded(lua_State* L, const type_table& types, wire::reader& r, type_ref t)
{
    switch (t) {
    case FORGE_TYPE_I32: lua_pushinteger(L, r.le<int32_t>()); return;
    case FORGE_TYPE_I64: lua_pushinteger(L, r.le<int64_t>()); return;
    case FORGE_TYPE_F64: lua_pushnumber(L, r.le<double>()); return;
    case FORGE_TYPE_BOOL: lua_pushboolean(L, r.flag() ? 1 : 0); return;
    case FORGE_TYPE_STR:
    case bytes_type: {
        const std::string_view s = r.take(r.u32());
        lua_pushlstring(L, s.data(), s.size());
        return;
    }
    default: break;
    }
    if (lua_checkstack(L, 3) == 0) {
        throw codec_error("stack overflow");
    }
    const type_desc& d = types.get(t);
    r.enter();
    switch (d.kind) {
    case type_kind::option:
        if (r.flag()) {
            push_decoded(L, types, r, d.element);
        } else {
            lua_pushnil(L);
        }
        break;
    case type_kind::list: {
        const size_t n = r.count();
        lua_createtable(L, static_cast<int>(std::min<size_t>(n, INT32_MAX)), 0);
        for (size_t i = 0; i < n; ++i) {
            push_decoded(L, types, r, d.element);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        break;
    }
    case type_kind::record:
        lua_createtable(L, 0, static_cast<int>(d.fields.size()));
        for (const field& f : d.fields) {
            push_decoded(L, types, r, f.type);
            lua_setfield(L, -2, f.name.c_str());
        }
        break;
    default: throw codec_error("invalid type");
    }
    r.leave();
}

// Argument `idx` (number `n` for messages) as a value of `type` (of
// `types`). Structured values are encoded into `storage`, which must outlive
// the call.
forge_value to_param(lua_State* L, int idx, int n, const type_table* types, type_ref type, const Limits& limits,
                     std::string_view where, std::string_view param, std::deque<std::string>& storage)
{
    auto bad = [&](std::string_view why) {
        raise(L, std::format("bad argument #{} ({}) to '{}' ({})", n, param, where, why));
    };
    const int t = lua_type(L, idx);
    if (encoded_type(type)) {
        if (types == nullptr) {
            bad("no type table");
        }
        std::string& bytes = storage.emplace_back();
        std::string why;
        try {
            lua_encoder(L, *types, limits, bytes).value(idx, type, 0);
        } catch (const codec_error& e) {
            why = e.what();
        }
        if (!why.empty()) {
            bad(why); // outside the catch: raising unwinds with a Lua exception
        }
        forge_value v{FORGE_TYPE_ENCODED, {}};
        v.as.str = {bytes.data(), bytes.size()};
        return v;
    }
    auto expected = [&] {
        bad(std::format("{} expected, got {}", lua_type_of(static_cast<uint8_t>(type)), lua_typename(L, t)));
    };
    forge_value v{static_cast<uint8_t>(type), {}};
    switch (type) {
    case FORGE_TYPE_I32:
    case FORGE_TYPE_I64: {
        if (t != LUA_TNUMBER) {
            expected();
        }
        int ok = 0;
        const lua_Integer i = lua_tointegerx(L, idx, &ok);
        if (ok == 0) {
            bad("number has no integer representation");
        }
        if (type == FORGE_TYPE_I64) {
            v.as.i64 = i;
        } else {
            if (i < std::numeric_limits<int32_t>::min() || i > std::numeric_limits<int32_t>::max()) {
                bad("integer out of the i32 range");
            }
            v.as.i32 = static_cast<int32_t>(i);
        }
        break;
    }
    case FORGE_TYPE_F64:
        if (t != LUA_TNUMBER) {
            expected();
        }
        v.as.f64 = lua_tonumber(L, idx);
        break;
    case FORGE_TYPE_BOOL:
        if (t != LUA_TBOOLEAN) {
            expected();
        }
        v.as.b = lua_toboolean(L, idx) != 0;
        break;
    case FORGE_TYPE_STR: {
        if (t != LUA_TSTRING) {
            expected();
        }
        const std::string_view s = host_string(L, idx, limits);
        v.as.str = {s.data(), s.size()};
        break;
    }
    default: bad("unsupported parameter type"); break;
    }
    return v;
}

// A variadic argument (or an event's): integer -> i64, float -> f64, boolean, string.
forge_value to_any(lua_State* L, int idx, int n, const Limits& limits, std::string_view where)
{
    forge_value v{};
    switch (lua_type(L, idx)) {
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx) != 0) {
            v.type = FORGE_TYPE_I64;
            v.as.i64 = lua_tointeger(L, idx);
        } else {
            v.type = FORGE_TYPE_F64;
            v.as.f64 = lua_tonumber(L, idx);
        }
        break;
    case LUA_TBOOLEAN:
        v.type = FORGE_TYPE_BOOL;
        v.as.b = lua_toboolean(L, idx) != 0;
        break;
    case LUA_TSTRING: {
        v.type = FORGE_TYPE_STR;
        const std::string_view s = host_string(L, idx, limits);
        v.as.str = {s.data(), s.size()};
        break;
    }
    default:
        raise(L, std::format("bad argument #{} to '{}' (number, boolean or string expected, got {})", n, where,
                             luaL_typename(L, idx)));
    }
    return v;
}

// Arguments first..top as variadic values.
std::vector<forge_value> to_values(lua_State* L, int first, const Limits& limits, std::string_view where)
{
    const int count = lua_gettop(L) - first + 1;
    if (count > 0 && static_cast<uint32_t>(count) > limits.max_variadic_args) {
        raise(L, std::format("{}: {} arguments exceed the limit ({})", where, count, limits.max_variadic_args));
    }
    std::vector<forge_value> values;
    values.reserve(static_cast<size_t>(std::max(count, 0)));
    for (int i = 0; i < count; ++i) {
        values.push_back(to_any(L, first + i, i + 1, limits, where));
    }
    return values;
}

// Refuses anything reaching outside the state while it is being closed.
state& usable(lua_State* L, std::string_view what)
{
    state& s = state_of(L);
    if (s.closing) {
        raise(L, std::format("{}: the plugin is being unloaded", what));
    }
    return s;
}

// While it lives, raise() raises forge.errors of `code` (values being converted).
struct code_scope {
    state& s;
    int32_t previous;
    code_scope(state& st, int32_t code) : s(st), previous(st.raise_code) { s.raise_code = code; }
    ~code_scope() { s.raise_code = previous; }
    code_scope(const code_scope&) = delete;
    code_scope& operator=(const code_scope&) = delete;
    code_scope(code_scope&&) = delete;
    code_scope& operator=(code_scope&&) = delete;
};

// ---------------------------------------------------------------- services

// upvalues: the Service, the Method, the service's table (for colon calls).
int call_method(lua_State* L)
{
    const auto& service = *static_cast<const Service*>(lua_touserdata(L, lua_upvalueindex(1)));
    const auto& method = *static_cast<const Method*>(lua_touserdata(L, lua_upvalueindex(2)));
    const std::string where = std::format("{}.{}", service.name, method.name);
    state& s = usable(L, where);
    const Limits& limits = s.plugin->limits();
    const Signature& sig = method.signature;

    // service:method(...) would pass the service table as the first argument.
    if (lua_rawequal(L, 1, lua_upvalueindex(3)) != 0) {
        return raise_error(
            L, FORGE_ERROR_INVALID_ARGUMENT,
            std::format("{}: call it with a dot, {}.{}(...), not with a colon", where, service.name, method.name));
    }
    const int first = 1;
    std::vector<forge_value> args;
    std::deque<std::string> storage; // encoded arguments
    // Errors converting the arguments are forge.errors (invalid_argument).
    std::optional<code_scope> converting(std::in_place, s, FORGE_ERROR_INVALID_ARGUMENT);
    if (sig.variadic()) {
        args = to_values(L, first, limits, where);
    } else {
        const int given = lua_gettop(L) - first + 1;
        if (given != static_cast<int>(sig.params.size())) {
            return raise(L, std::format("{} takes {} argument{}, got {}", where, sig.params.size(),
                                        sig.params.size() == 1 ? "" : "s", given));
        }
        args.reserve(sig.params.size());
        for (size_t i = 0; i < sig.params.size(); ++i) {
            const int n = static_cast<int>(i) + 1;
            args.push_back(
                to_param(L, first + n - 1, n, method.types, sig.params[i], limits, where, sig.names[i], storage));
        }
    }

    converting.reset();

    // The kernel checks and makes the call; this only moves values in and out.
    // A worker_only method blocks: its time isn't the plugin's (call_timeout).
    const auto started = steady::now();
    const call_result r =
        invoke(*s.plugin, limits, service, method, args, s.worker ? call_site::worker : call_site::main);
    if (method.worker_only() && s.worker && s.deadline) {
        *s.deadline += steady::now() - started;
    }
    if (!r.ok()) {
        return raise_error(L, r.error_code(), r.error());
    }
    if (sig.result == FORGE_TYPE_VOID) {
        return 0;
    }
    if (encoded_type(sig.result)) {
        const forge_value v = r.value();
        wire::reader reader(std::string_view(v.as.str.data, v.as.str.len), 1024);
        std::string why;
        try {
            push_decoded(L, *method.types, reader, sig.result);
            reader.finish();
        } catch (const codec_error& e) {
            why = std::format("{}: invalid result: {}", where, e.what());
        }
        if (!why.empty()) {
            return raise_error(L, FORGE_ERROR_FAILED, why); // outside the catch
        }
        return 1;
    }
    push_value(L, r.value());
    return 1;
}

// ---------------------------------------------------------------- strict tables

// The text of key `idx` in an error message.
std::string key_text(lua_State* L, int idx)
{
    if (lua_type(L, idx) == LUA_TSTRING) {
        return lua_tostring(L, idx);
    }
    return std::format("({})", luaL_typename(L, idx));
}

// A locked table is an empty proxy whose metatable reads the real table
// (upvalue 1 of its metamethods): Lua only calls __newindex for keys a table
// doesn't have, so a table can't make its own keys read-only.

// __index of a locked table: upvalue 2 is what an unknown key is ("unknown
// method 'scores."), the key and a quote follow.
int locked_index(lua_State* L)
{
    lua_pushvalue(L, 2);
    if (lua_rawget(L, lua_upvalueindex(1)) != LUA_TNIL) {
        return 1;
    }
    return raise_error(L, FORGE_ERROR_NOT_FOUND,
                       std::format("{}{}'", lua_tostring(L, lua_upvalueindex(2)), key_text(L, 2)));
}

// __newindex of a locked table: upvalue 2 is its name.
int locked_newindex(lua_State* L)
{
    return raise_error(
        L, FORGE_ERROR_DENIED,
        std::format("{} is read-only (setting '{}')", lua_tostring(L, lua_upvalueindex(2)), key_text(L, 2)));
}

// __pairs of a locked table: the real table's (upvalue 2: next).
int locked_pairs(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(2));
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushnil(L);
    return 3;
}

// __index of forge.service: an unknown service, or one the plugin may not use.
int service_index(lua_State* L)
{
    lua_pushvalue(L, 2);
    if (lua_rawget(L, lua_upvalueindex(1)) != LUA_TNIL) {
        return 1;
    }
    const state& s = state_of(L);
    const std::string name = key_text(L, 2);
    if (lua_type(L, 2) == LUA_TSTRING && s.plugin->owner().registry().find(name) != nullptr) {
        return raise_error(L, FORGE_ERROR_DENIED,
                           std::format("service '{}' is not available to plugin {} (not in its manifest's "
                                       "integration.services)",
                                       name, s.plugin->name()));
    }
    return raise_error(L, FORGE_ERROR_NOT_FOUND, std::format("unknown service '{}'", name));
}

// __index of a service's table (upvalue 2: the Service): an unknown method,
// or one left out for its permissions.
int method_index(lua_State* L)
{
    lua_pushvalue(L, 2);
    if (lua_rawget(L, lua_upvalueindex(1)) != LUA_TNIL) {
        return 1;
    }
    const auto* service = static_cast<const Service*>(lua_touserdata(L, lua_upvalueindex(2)));
    const std::string name = key_text(L, 2);
    auto it = std::ranges::find(service->methods, name, &Method::name);
    if (lua_type(L, 2) == LUA_TSTRING && it != service->methods.end()) {
        const plugin& p = *state_of(L).plugin;
        return raise_error(L, FORGE_ERROR_DENIED,
                           std::format("{}.{} needs {}, which plugin {}'s manifest doesn't list", service->name, name,
                                       unlisted_permissions(p, *it), p.name()));
    }
    return raise_error(L, FORGE_ERROR_NOT_FOUND, std::format("unknown method '{}.{}'", service->name, name));
}

// Replaces the table on top of the stack with a locked proxy of it: reading a
// key it doesn't have raises a not_found forge.error ("<unknown><key>'"),
// writing raises "<name> is read-only", pairs lists it, and the metatable
// can't be read or changed. `index` replaces the __index (upvalue 1: the
// table; upvalue 2: `extra`, if given).
void lock_table(lua_State* L, std::string_view unknown, std::string_view name, lua_CFunction index = nullptr,
                const void* extra = nullptr)
{
    const int real = lua_gettop(L);
    lua_newtable(L); // the proxy
    lua_createtable(L, 0, 4);
    lua_pushvalue(L, real);
    if (index != nullptr && extra != nullptr) {
        lua_pushlightuserdata(L, const_cast<void*>(extra)); // NOLINT: only read back as const
        lua_pushcclosure(L, index, 2);
    } else if (index != nullptr) {
        lua_pushcclosure(L, index, 1);
    } else {
        lua_pushlstring(L, unknown.data(), unknown.size());
        lua_pushcclosure(L, &guarded<locked_index>, 2);
    }
    lua_setfield(L, -2, "__index");
    lua_pushvalue(L, real);
    lua_pushlstring(L, name.data(), name.size());
    lua_pushcclosure(L, &guarded<locked_newindex>, 2);
    lua_setfield(L, -2, "__newindex");
    lua_pushvalue(L, real);
    lua_getglobal(L, "next"); // the base library's, before any plugin code
    lua_pushcclosure(L, &guarded<locked_pairs>, 2);
    lua_setfield(L, -2, "__pairs");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_replace(L, real);
}

// forge.service: the services the plugin may use, with the methods whose
// permissions its manifest lists, and nothing else (no globals, no
// require); then forge is locked. Leaves nothing on the stack.
void open_services(lua_State* L, const plugin& p)
{
    const std::vector<const Service*>& services = p.services();
    lua_getglobal(L, "forge");
    lua_createtable(L, 0, static_cast<int>(services.size())); // forge.service
    for (const Service* service : services) {
        lua_createtable(L, 0, static_cast<int>(service->methods.size()));
        const int table = lua_gettop(L);
        for (const Method& method : service->methods) {
            if (!p.declares(method.permission_ids)) {
                continue;
            }
            lua_pushlightuserdata(L, const_cast<Service*>(service)); // NOLINT: only read back as const
            lua_pushlightuserdata(L, const_cast<Method*>(&method)); // NOLINT: only read back as const
            lua_pushnil(L); // the proxy, below
            lua_pushcclosure(L, &guarded<call_method>, 3);
            lua_setfield(L, table, method.name.c_str());
        }
        lock_table(L, std::format("unknown method '{}.", service->name), std::format("forge.service.{}", service->name),
                   &guarded<method_index>, service);
        // Each method knows the table plugins hold, to refuse colon calls.
        lua_getmetatable(L, table);
        lua_getfield(L, -1, "__index");
        lua_getupvalue(L, -1, 1); // the real table
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            lua_pushvalue(L, table);
            lua_setupvalue(L, -2, 3);
            lua_pop(L, 1);
        }
        lua_pop(L, 3);
        lua_setfield(L, -2, service->name.c_str());
    }
    lock_table(L, "", "forge.service", &guarded<service_index>);
    lua_setfield(L, -2, "service");
    lock_table(L, "unknown field 'forge.", "forge");
    lua_pushvalue(L, -1);
    lua_setglobal(L, "forge");
    lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, "forge");
    lua_pop(L, 2);
}

// ---------------------------------------------------------------- strict globals

// Registry field: the globals the chunk's top level declared, even as nil.
constexpr const char* declared_key = "forge.declared";

// __index of the globals: only declared ones read as nil.
int strict_index(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, declared_key);
    lua_pushvalue(L, 2);
    if (lua_rawget(L, -2) != LUA_TNIL) {
        return 0;
    }
    return raise(L, std::format("undefined global '{}' (Config::lua.strict_globals)", key_text(L, 2)));
}

// __newindex of the globals: new globals come from the chunk's top level only.
int strict_newindex(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, declared_key);
    lua_pushvalue(L, 2);
    if (lua_rawget(L, -2) == LUA_TNIL) {
        lua_Debug ar{};
        if (lua_getstack(L, 1, &ar) != 0 && lua_getinfo(L, "S", &ar) != 0 && std::string_view(ar.what) != "main"
            && std::string_view(ar.what) != "C") {
            return raise(L, std::format("assignment to undeclared global '{}': make it local, or declare it at "
                                        "the top level of the chunk (Config::lua.strict_globals)",
                                        key_text(L, 2)));
        }
        lua_pushvalue(L, 2);
        lua_pushboolean(L, 1);
        lua_rawset(L, -4);
    }
    lua_settop(L, 3);
    lua_rawset(L, 1);
    return 0;
}

// Strict globals: reading one that was never declared raises, and only the
// chunk's top level declares new ones. Everything already there is declared.
void strict_globals(lua_State* L)
{
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, declared_key);
    lua_pushglobaltable(L);
    lua_createtable(L, 0, 3);
    lua_pushcfunction(L, &guarded<strict_index>);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, &guarded<strict_newindex>);
    lua_setfield(L, -2, "__newindex");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_pop(L, 1);
}

// ---------------------------------------------------------------- the forge module

// Registry fields: the plugin's event handlers by subscription id, its tasks'
// continuations by task id, and the metatables of subscriptions and tasks.
constexpr const char* handlers_key = "forge.handlers";
constexpr const char* continuations_key = "forge.continuations";
constexpr const char* subscription_key = "forge.subscription";
constexpr const char* task_key = "forge.task";

// Pushes the arguments of event `decl` as Lua values.
void push_args(lua_State* L, const Event& decl, std::span<const forge_value> args)
{
    luaL_checkstack(L, static_cast<int>(std::min<size_t>(args.size(), INT_MAX - 8)) + 2, "too many arguments");
    for (size_t i = 0; i < args.size(); ++i) {
        const forge_value& v = args[i];
        if (v.type == FORGE_TYPE_ENCODED) {
            wire::reader r(std::string_view(v.as.str.data, v.as.str.len), 1024);
            push_decoded(L, *decl.types, r, decl.signature.params[i]);
            r.finish();
        } else {
            push_value(L, v);
        }
    }
}

// The id of the subscription or task (its metatable: `metatable`) at `idx`.
lua_Integer id_field(lua_State* L, int idx, const char* metatable, std::string_view what)
{
    bool same = false;
    if (lua_type(L, idx) == LUA_TTABLE && lua_getmetatable(L, idx) != 0) {
        luaL_getmetatable(L, metatable);
        same = lua_rawequal(L, -1, -2) != 0;
        lua_pop(L, 2);
    }
    if (!same) {
        raise(L, std::format("{} expected, got {}", what, luaL_typename(L, idx)));
    }
    lua_pushliteral(L, "id");
    lua_rawget(L, idx);
    const lua_Integer id = lua_tointeger(L, -1);
    lua_pop(L, 1);
    return id;
}

// forge.events.on(name, handler) -> subscription
int events_on(lua_State* L)
{
    state& s = usable(L, "forge.events.on");
    const std::string_view name = host_string(L, (luaL_checktype(L, 1, LUA_TSTRING), 1), s.plugin->limits());
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (s.worker) {
        return raise(L, "forge.events.on: not from a task");
    }
    Events& events = s.plugin->owner().events();
    const Event* decl = events.declaration(events.find(name));
    if (decl == nullptr) {
        return raise_error(L, FORGE_ERROR_NOT_FOUND, std::format("forge.events.on: unknown event '{}'", name));
    }
    if (std::string why = check_subscribe(*s.plugin, *decl); !why.empty()) {
        return raise_error(L, FORGE_ERROR_DENIED, std::format("forge.events.on: {}", why));
    }
    const int32_t id = s.plugin->subscribe(name);
    if (id < 0) {
        return raise_error(L, FORGE_ERROR_NOT_FOUND, std::format("forge.events.on: unknown event '{}'", name));
    }
    lua_getfield(L, LUA_REGISTRYINDEX, handlers_key);
    lua_pushvalue(L, 2);
    lua_rawseti(L, -2, id);
    lua_pop(L, 1);
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, id);
    lua_setfield(L, -2, "id");
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "event");
    luaL_setmetatable(L, subscription_key);
    return 1;
}

// subscription:cancel()
int subscription_cancel(lua_State* L)
{
    state& s = usable(L, "subscription:cancel");
    const lua_Integer id = id_field(L, 1, subscription_key, "a subscription");
    if (id >= 0 && id <= INT32_MAX) {
        s.plugin->unsubscribe(static_cast<int32_t>(id));
        lua_getfield(L, LUA_REGISTRYINDEX, handlers_key);
        lua_pushnil(L);
        lua_rawseti(L, -2, id);
        lua_pop(L, 1);
    }
    return 0;
}

// forge.events.emit(name, ...): posted, checked against its declaration.
int events_emit(lua_State* L)
{
    state& s = usable(L, "forge.events.emit");
    const Limits& limits = s.plugin->limits();
    const std::string_view name = host_string(L, (luaL_checktype(L, 1, LUA_TSTRING), 1), limits);
    Events& events = s.plugin->owner().events();
    const int32_t id = events.find(name);
    const Event* decl = events.declaration(id);
    if (decl == nullptr) {
        return raise_error(L, FORGE_ERROR_NOT_FOUND, std::format("forge.events.emit: unknown event '{}'", name));
    }
    if (std::string why = check_emit(*s.plugin, *decl); !why.empty()) {
        return raise_error(L, FORGE_ERROR_DENIED, std::format("forge.events.emit: {}", why));
    }
    const std::string where = std::format("forge.events.emit '{}'", name);
    const Signature& sig = decl->signature;
    std::vector<forge_value> values;
    std::deque<std::string> storage;
    {
        const code_scope converting(s, FORGE_ERROR_INVALID_ARGUMENT);
        const int given = lua_gettop(L) - 1;
        if (given != static_cast<int>(sig.params.size())) {
            return raise(L, std::format("{} takes {} argument{}, got {}", where, sig.params.size(),
                                        sig.params.size() == 1 ? "" : "s", given));
        }
        values.reserve(sig.params.size());
        for (size_t i = 0; i < sig.params.size(); ++i) {
            const int n = static_cast<int>(i) + 1;
            values.push_back(to_param(L, n + 1, n, decl->types, sig.params[i], limits, where, sig.names[i], storage));
        }
    }
    if (std::string why = events.check(id, values); !why.empty()) {
        return raise_error(L, FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: {}", where, why));
    }
    events.post(id, values);
    return 0;
}

// ---------------------------------------------------------------- task values

// A task's arguments and results go from one Lua state to another (the
// plugin's and a worker's): any number of nil, booleans, numbers, strings,
// and tables of those, written as tagged values. Both ends are the same
// plugin; the reader still checks every bound.
enum class lua_tag : uint8_t { nil, no, yes, integer, number, string, table };

class lua_value_writer {
public:
    lua_value_writer(lua_State* L, const Limits& limits, std::string& out) : L_(L), limits_(limits), w_(out), out_(out)
    {
    }

    void values(int first, int count)
    {
        w_.u32(static_cast<uint32_t>(count));
        for (int i = 0; i < count; ++i) {
            value(first + i, 0);
        }
    }

private:
    void value(int idx, uint32_t depth)
    {
        idx = lua_absindex(L_, idx);
        switch (lua_type(L_, idx)) {
        case LUA_TNIL: tag(lua_tag::nil); break;
        case LUA_TBOOLEAN: tag(lua_toboolean(L_, idx) != 0 ? lua_tag::yes : lua_tag::no); break;
        case LUA_TNUMBER:
            if (lua_isinteger(L_, idx) != 0) {
                tag(lua_tag::integer);
                w_.le(static_cast<int64_t>(lua_tointeger(L_, idx)));
            } else {
                tag(lua_tag::number);
                w_.le(static_cast<double>(lua_tonumber(L_, idx)));
            }
            break;
        case LUA_TSTRING: {
            size_t len = 0;
            const char* str = lua_tolstring(L_, idx, &len);
            tag(lua_tag::string);
            w_.length(len);
            w_.raw(str, len);
            break;
        }
        case LUA_TTABLE: {
            if (depth >= limits_.max_value_depth) {
                throw codec_error(std::format("tables nested deeper than {} (or a cycle)", limits_.max_value_depth));
            }
            luaL_checkstack(L_, 3, "nested tables");
            tag(lua_tag::table);
            const size_t at = out_.size();
            w_.u32(0); // the number of pairs, once known
            uint32_t pairs = 0;
            lua_pushnil(L_);
            while (lua_next(L_, idx) != 0) {
                value(-2, depth + 1);
                value(-1, depth + 1);
                lua_pop(L_, 1);
                ++pairs;
            }
            for (size_t i = 0; i < 4; ++i) {
                out_[at + i] = static_cast<char>((pairs >> (8 * i)) & 0xFF);
            }
            break;
        }
        default:
            throw codec_error(std::format("a {} cannot be passed to or from a task (nil, booleans, numbers, strings "
                                          "and tables of those can)",
                                          luaL_typename(L_, idx)));
        }
        if (out_.size() > limits_.max_string_bytes) {
            throw codec_error(std::format("values of more than {} bytes", limits_.max_string_bytes));
        }
    }

    void tag(lua_tag t) { w_.u8(static_cast<uint8_t>(t)); }

    lua_State* L_;
    const Limits& limits_;
    wire::writer w_;
    std::string& out_;
};

// Pushes the values lua_value_writer wrote; returns how many.
int push_lua_values(lua_State* L, std::string_view bytes, const Limits& limits)
{
    wire::reader r(bytes, limits.max_value_depth + 1);
    const size_t count = r.count();
    luaL_checkstack(L, static_cast<int>(std::min<size_t>(count, INT_MAX - 8)) + 2, "too many values");
    struct reader {
        lua_State* L;
        wire::reader& r;
        void value()
        {
            switch (static_cast<lua_tag>(r.le<uint8_t>())) {
            case lua_tag::nil: lua_pushnil(L); return;
            case lua_tag::no: lua_pushboolean(L, 0); return;
            case lua_tag::yes: lua_pushboolean(L, 1); return;
            case lua_tag::integer: lua_pushinteger(L, r.le<int64_t>()); return;
            case lua_tag::number: lua_pushnumber(L, r.le<double>()); return;
            case lua_tag::string: {
                const std::string_view s = r.take(r.u32());
                lua_pushlstring(L, s.data(), s.size());
                return;
            }
            case lua_tag::table: {
                r.enter();
                const size_t pairs = r.count();
                luaL_checkstack(L, 3, "nested tables");
                lua_createtable(L, 0, static_cast<int>(std::min<size_t>(pairs, 1024)));
                for (size_t i = 0; i < pairs; ++i) {
                    value();
                    value();
                    if (lua_isnil(L, -2)) {
                        throw codec_error("a nil table key");
                    }
                    lua_rawset(L, -3);
                }
                r.leave();
                return;
            }
            default: throw codec_error("invalid task value");
            }
        }
    } read{L, r};
    for (size_t i = 0; i < count; ++i) {
        read.value();
    }
    r.finish();
    return static_cast<int>(count);
}

// forge.tasks.spawn(name, ...) -> task: runs plugin.tasks[name](...) on a worker.
int tasks_spawn(lua_State* L)
{
    state& s = usable(L, "forge.tasks.spawn");
    const Limits& limits = s.plugin->limits();
    const std::string_view name = host_string(L, (luaL_checktype(L, 1, LUA_TSTRING), 1), limits);
    if (s.worker) {
        return raise(L, "forge.tasks.spawn: not from a task");
    }
    if (s.loading) {
        return raise(L, "forge.tasks.spawn: not while the plugin loads (spawn from on_load or later)");
    }
    if (!s.plugin->has_task(name)) {
        return raise_error(L, FORGE_ERROR_NOT_FOUND,
                           std::format("forge.tasks.spawn: the plugin has no task '{}' (in plugin.tasks)", name));
    }
    std::string args;
    std::string why;
    try {
        lua_value_writer(L, limits, args).values(2, lua_gettop(L) - 1);
    } catch (const codec_error& e) {
        why = e.what();
    }
    if (!why.empty()) {
        return raise_error(L, FORGE_ERROR_INVALID_ARGUMENT, std::format("forge.tasks.spawn '{}': {}", name, why));
    }
    int64_t id = 0;
    try {
        id = s.plugin->owner().spawn(*s.plugin, std::string(name), std::move(args));
    } catch (const plugin_error& e) {
        why = e.what();
    }
    if (!why.empty()) {
        return raise_error(L, FORGE_ERROR_FAILED, why);
    }
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, id);
    lua_setfield(L, -2, "id");
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "name");
    luaL_setmetatable(L, task_key);
    return 1;
}

// forge.permissions.has(name) -> whether the plugin holds it now (any thread).
int permissions_has(lua_State* L)
{
    state& s = state_of(L);
    const std::string_view name = host_string(L, (luaL_checktype(L, 1, LUA_TSTRING), 1), s.plugin->limits());
    const int32_t id = s.plugin->owner().registry().permission_id(name);
    const auto ids = std::array{static_cast<uint32_t>(id)};
    lua_pushboolean(L, id >= 0 && s.plugin->holds(ids) ? 1 : 0);
    return 1;
}

// forge.permissions.granted() -> { names }: those it holds now, in declaration order.
int permissions_granted(lua_State* L)
{
    state& s = state_of(L);
    const auto now = s.plugin->granted();
    const auto& all = s.plugin->owner().registry().permissions();
    lua_newtable(L);
    lua_Integer n = 0;
    for (size_t i = 0; i < now->size() && i < all.size(); ++i) {
        if ((*now)[i]) {
            lua_pushstring(L, all[i].name.c_str());
            lua_rawseti(L, -2, ++n);
        }
    }
    return 1;
}

// forge.permissions.request(name) -> request: asks the host for a permission
// its manifest lists; request:then_(function(granted) ... end).
int permissions_request(lua_State* L)
{
    state& s = usable(L, "forge.permissions.request");
    const std::string_view name = host_string(L, (luaL_checktype(L, 1, LUA_TSTRING), 1), s.plugin->limits());
    if (s.worker) {
        return raise(L, "forge.permissions.request: not from a task");
    }
    if (s.plugin->owner().registry().permission_id(name) < 0) {
        return raise_error(L, FORGE_ERROR_NOT_FOUND,
                           std::format("forge.permissions.request: unknown permission '{}'", name));
    }
    int64_t id = 0;
    std::string why;
    try {
        id = s.plugin->owner().request_permission(*s.plugin, name);
    } catch (const plugin_error& e) {
        why = e.what();
    }
    if (!why.empty()) {
        return raise_error(L, FORGE_ERROR_DENIED, std::format("forge.permissions.request: {}", why));
    }
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, id);
    lua_setfield(L, -2, "id");
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "name");
    luaL_setmetatable(L, task_key); // then_, like a task's
    return 1;
}

// task:then_(continuation) -> task: continuation(true, results...) or
// continuation(false, err) when it ends.
int task_then(lua_State* L)
{
    usable(L, "task:then_");
    const lua_Integer id = id_field(L, 1, task_key, "a task");
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_getfield(L, LUA_REGISTRYINDEX, continuations_key);
    if (lua_rawgeti(L, -1, id) != LUA_TNIL) {
        return raise(L, "task:then_: the task has a continuation already");
    }
    lua_pop(L, 1);
    lua_pushvalue(L, 2);
    lua_rawseti(L, -2, id);
    lua_settop(L, 1);
    return 1;
}

// print(...) and forge.log(level, ...): tab-separated, like print.
std::string log_line(lua_State* L, int first, const Limits& limits)
{
    std::string line;
    for (int i = first; i <= lua_gettop(L); ++i) {
        size_t len = 0;
        const char* s = luaL_tolstring(L, i, &len);
        if (i > first) {
            line += '\t';
        }
        line.append(s, len);
        lua_pop(L, 1);
        if (line.size() > limits.max_string_bytes) {
            raise(L, std::format("log line exceeds the limit ({} bytes)", limits.max_string_bytes));
        }
    }
    return line;
}

int forge_print(lua_State* L)
{
    state& s = state_of(L);
    log(s.plugin->owner().log(), log_level::info, "[{}] {}", s.plugin->name(), log_line(L, 1, s.plugin->limits()));
    return 0;
}

int forge_log(lua_State* L)
{
    state& s = state_of(L);
    static constexpr std::array<std::string_view, 5> levels{"trace", "debug", "info", "warn", "error"};
    size_t len = 0;
    const char* level = luaL_checklstring(L, 1, &len);
    const auto it = std::ranges::find(levels, std::string_view(level, len));
    if (it == levels.end()) {
        return raise(L, "forge.log: the level must be trace, debug, info, warn or error");
    }
    log(s.plugin->owner().log(), static_cast<log_level>(it - levels.begin()), "[{}] {}", s.plugin->name(),
        log_line(L, 2, s.plugin->limits()));
    return 0;
}

// require(name): a standard library, or "forge".
int forge_require(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    if (lua_getfield(L, -1, name) == LUA_TNIL) {
        return raise(L, std::format("module '{}' not found (plugins can require the standard libraries and "
                                    "'forge'; services are forge.service.<name>)",
                                    name));
    }
    return 1;
}

// load(chunk [, chunkname [, mode [, env]]]), always in text mode: bytecode
// can break the VM's invariants, so it is never loaded.
int text_only_load(lua_State* L)
{
    lua_settop(L, std::max(lua_gettop(L), 3));
    lua_pushliteral(L, "t");
    lua_replace(L, 3);
    lua_pushvalue(L, lua_upvalueindex(1)); // the original load
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

// setmetatable(t, mt), refusing finalizers: Lua runs __gc with debug hooks
// off, so neither the time limit nor fuel could stop one (and it may run
// during any allocation). An object is only marked for finalization if its
// metatable has __gc when it is set, and plugins can set metatables nowhere
// else (no debug library, no userdata), so this closes it for good.
int no_finalizer_setmetatable(lua_State* L)
{
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushliteral(L, "__gc");
        if (lua_rawget(L, 2) != LUA_TNIL) {
            return raise(L, "setmetatable: __gc metamethods are not available to plugins");
        }
        lua_pop(L, 1);
    }
    lua_pushvalue(L, lua_upvalueindex(1)); // the original setmetatable
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

void warn(void* ud, const char* message, int tocont) noexcept
{
    auto& s = *static_cast<state*>(ud);
    try {
        s.warning += message;
        if (tocont != 0) {
            return;
        }
        std::string text = std::exchange(s.warning, {});
        if (!text.starts_with('@')) { // control messages ("@on", "@off")
            log(s.plugin->owner().log(), log_level::warn, "[{}] {}", s.plugin->name(), text);
        }
    } catch (...) { // NOLINT(bugprone-empty-catch): a warning is not worth failing for
    }
}

int forge_error_tostring(lua_State* L)
{
    const std::string text = is_forge_error(L, 1) ? forge_error_text(L, 1) : std::string("forge.error");
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

void open_libraries(lua_State* L, state& s)
{
    static const std::array<luaL_Reg, 6> libraries{{
        {LUA_GNAME, luaopen_base},
        {LUA_COLIBNAME, luaopen_coroutine},
        {LUA_MATHLIBNAME, luaopen_math},
        {LUA_STRLIBNAME, luaopen_string},
        {LUA_TABLIBNAME, luaopen_table},
        {LUA_UTF8LIBNAME, luaopen_utf8},
    }};
    for (const luaL_Reg& lib : libraries) {
        luaL_requiref(L, lib.name, lib.func, 1);
        lua_pop(L, 1);
    }

    // Nothing that reads files; no bytecode in or out.
    lua_pushnil(L);
    lua_setglobal(L, "dofile");
    lua_pushnil(L);
    lua_setglobal(L, "loadfile");
    lua_getglobal(L, "load");
    lua_pushcclosure(L, text_only_load, 1);
    lua_setglobal(L, "load");
    lua_getglobal(L, "setmetatable");
    lua_pushcclosure(L, no_finalizer_setmetatable, 1);
    lua_setglobal(L, "setmetatable");
    lua_getglobal(L, LUA_STRLIBNAME);
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_pop(L, 1);
    // Deterministic, like the rest of the sandbox: entropy comes from a service.
    lua_getglobal(L, LUA_MATHLIBNAME);
    lua_getfield(L, -1, "randomseed");
    lua_pushinteger(L, 0);
    lua_call(L, 1, 0);
    lua_pop(L, 1);

    lua_pushcfunction(L, &guarded<forge_print>);
    lua_setglobal(L, "print");
    lua_pushcfunction(L, &guarded<forge_require>);
    lua_setglobal(L, "require");

    // Registry tables: event handlers, task continuations, and the
    // (locked) metatables of subscriptions and tasks.
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, handlers_key);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, continuations_key);
    for (const auto& [key, method, function] : {
             std::tuple{subscription_key, "cancel", &guarded<subscription_cancel>},
             std::tuple{task_key, "then_", &guarded<task_then>},
         }) {
        luaL_newmetatable(L, key);
        lua_createtable(L, 0, 1);
        lua_pushcfunction(L, function);
        lua_setfield(L, -2, method);
        lua_setfield(L, -2, "__index");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
    }

    // The forge module.
    static const std::array<luaL_Reg, 2> functions{{
        {"log", &guarded<forge_log>},
        {nullptr, nullptr},
    }};
    // forge.error values: tostring gives "where" .. "message"; the metatable
    // is locked.
    luaL_newmetatable(L, error_key);
    lua_pushcfunction(L, &guarded<forge_error_tostring>);
    lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);

    lua_createtable(L, 0, static_cast<int>(functions.size()) + 6);
    luaL_setfuncs(L, functions.data(), 0);
    // forge.errors: the codes of forge.error values.
    static constexpr std::array<std::pair<const char*, int32_t>, 5> codes{{
        {"failed", FORGE_ERROR_FAILED},
        {"denied", FORGE_ERROR_DENIED},
        {"invalid_argument", FORGE_ERROR_INVALID_ARGUMENT},
        {"not_found", FORGE_ERROR_NOT_FOUND},
        {"user", FORGE_ERROR_USER},
    }};
    lua_createtable(L, 0, static_cast<int>(codes.size()));
    for (const auto& [name, code] : codes) {
        lua_pushinteger(L, code);
        lua_setfield(L, -2, name);
    }
    lock_table(L, "unknown field 'forge.errors.", "forge.errors");
    lua_setfield(L, -2, "errors");
    // forge.events and forge.tasks.
    static const std::array<luaL_Reg, 3> event_functions{{
        {"on", &guarded<events_on>},
        {"emit", &guarded<events_emit>},
        {nullptr, nullptr},
    }};
    static const std::array<luaL_Reg, 2> task_functions{{
        {"spawn", &guarded<tasks_spawn>},
        {nullptr, nullptr},
    }};
    lua_createtable(L, 0, static_cast<int>(event_functions.size()));
    luaL_setfuncs(L, event_functions.data(), 0);
    lock_table(L, "unknown field 'forge.events.", "forge.events");
    lua_setfield(L, -2, "events");
    lua_createtable(L, 0, static_cast<int>(task_functions.size()));
    luaL_setfuncs(L, task_functions.data(), 0);
    lock_table(L, "unknown field 'forge.tasks.", "forge.tasks");
    lua_setfield(L, -2, "tasks");
    static const std::array<luaL_Reg, 4> permission_functions{{
        {"has", &guarded<permissions_has>},
        {"granted", &guarded<permissions_granted>},
        {"request", &guarded<permissions_request>},
        {nullptr, nullptr},
    }};
    lua_createtable(L, 0, static_cast<int>(permission_functions.size()));
    luaL_setfuncs(L, permission_functions.data(), 0);
    lock_table(L, "unknown field 'forge.permissions.", "forge.permissions");
    lua_setfield(L, -2, "permissions");
    lua_pushstring(L, s.plugin->name().c_str());
    lua_setfield(L, -2, "name");
    lua_pushboolean(L, s.worker ? 1 : 0);
    lua_setfield(L, -2, "worker");
    lua_pushliteral(L, FORGE_VERSION_STRING);
    lua_setfield(L, -2, "version");
    // forge.service, then the lock: open_services.
    lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, "forge");
    lua_pop(L, 1);
    lua_setglobal(L, "forge");
}

// The chunk, without a UTF-8 BOM, its first line commented out if it is a
// "#!" line (as the stand-alone interpreter does).
std::string chunk_source(std::string_view source)
{
    if (source.starts_with("\xEF\xBB\xBF")) {
        source.remove_prefix(3);
    }
    std::string out;
    if (source.starts_with('#')) {
        out = "--";
    }
    out += source;
    return out;
}

// ---------------------------------------------------------------- plugin

lua_plugin::lua_plugin(plugin_host& h, plugin_spec spec, std::string_view source)
    : plugin(std::move(spec))
    , host_(h)
    , source_(chunk_source(source))
{
    try {
        const running run(depth_);
        main_ = open(false);
    } catch (...) {
        host_.events().forget(this); // it may have subscribed before failing
        throw;
    }
}

lua_plugin::~lua_plugin() = default;

std::unique_ptr<state> lua_plugin::open(bool worker)
{
    auto s = std::make_unique<state>();
    s->plugin = this;
    s->worker = worker;
    s->limit = static_cast<size_t>(std::min<uint64_t>(limits().max_memory_bytes, std::numeric_limits<size_t>::max()));
    s->L = lua_newstate(allocate, s.get());
    if (s->L == nullptr) {
        throw plugin_error("out of memory (Limits::max_memory_bytes) creating its Lua state");
    }
    *static_cast<state**>(lua_getextraspace(s->L)) = s.get();
    lua_atpanic(s->L, panic);
    lua_setwarnf(s->L, warn, s.get());
    arm(*s);

    const std::string chunkname = std::format("={}.lua", name());
    std::vector<std::string> tasks;
    const int status = protect(s->L, [&](lua_State* L) {
        open_libraries(L, *s);
        open_services(L, *this);
        if (host_.config().lua.strict_globals) {
            strict_globals(L);
        }
        if (luaL_loadbufferx(L, source_.data(), source_.size(), chunkname.c_str(), "t") != LUA_OK) {
            lua_error(L); // the syntax error
        }
        lua_call(L, 0, 1);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L); // no hooks
        } else if (!lua_istable(L, -1)) {
            raise(L,
                  std::format("the plugin must return a table of hooks (or nothing), not a {}", luaL_typename(L, -1)));
        }
        // Hooks of the plugins before typed events: they would never be called.
        for (const auto& [old, now] : {std::pair{"on_event", "subscribe with forge.events.on(name, handler)"},
                                       std::pair{"worker", "put tasks in plugin.tasks, run them with "
                                                           "forge.tasks.spawn(name, ...)"}}) {
            if (lua_getfield(L, -1, old) != LUA_TNIL) {
                raise(L, std::format("plugin.{} is no longer called: {} (see docs/lua.md)", old, now));
            }
            lua_pop(L, 1);
        }
        // plugin.tasks: functions by name.
        const int t = lua_getfield(L, -1, "tasks");
        if (t == LUA_TTABLE) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) != LUA_TSTRING || !lua_isfunction(L, -1) || !valid_hook(lua_tostring(L, -2))) {
                    raise(L, "plugin.tasks must map task names ([A-Za-z0-9_], at most 64 bytes) to functions");
                }
                tasks.emplace_back(lua_tostring(L, -2));
                lua_pop(L, 1);
            }
        } else if (t != LUA_TNIL) {
            raise(L, std::format("plugin.tasks is a {}, not a table", luaL_typename(L, -1)));
        }
        lua_pop(L, 1);
        lua_setfield(L, LUA_REGISTRYINDEX, hooks_key);
    });
    if (status != LUA_OK) {
        throw plugin_error(failure(*s, status));
    }
    s->loading = false;
    if (!worker) {
        tasks_ = std::move(tasks);
    }
    return s;
}

// What a hook returned: nothing, nil or true (0), false [, message] (1), or an integer.
int32_t hook_result(lua_State* L, int first, int count, std::string& error, std::string_view hook)
{
    if (count == 0) {
        return 0;
    }
    switch (lua_type(L, first)) {
    case LUA_TNIL: return 0;
    case LUA_TBOOLEAN:
        if (lua_toboolean(L, first) != 0) {
            return 0;
        }
        if (count > 1 && !lua_isnil(L, first + 1)) {
            error = error_text(L, first + 1);
        }
        return 1;
    case LUA_TNUMBER: {
        int ok = 0;
        const lua_Integer r = lua_tointegerx(L, first, &ok);
        if (ok != 0 && r >= std::numeric_limits<int32_t>::min() && r <= std::numeric_limits<int32_t>::max()) {
            return static_cast<int32_t>(r);
        }
        break;
    }
    default: break;
    }
    raise(L, std::format("hook {} returned a {} (expected nothing, true, false [, message] or an i32)", hook,
                         luaL_typename(L, first)));
    return 1;
}

std::optional<int32_t> lua_plugin::call(std::string_view hook)
{
    if (!valid_hook(hook)) {
        throw plugin_error(std::format("invalid hook name '{}'", hook));
    }
    if (busy()) {
        throw plugin_error(std::format("{}: re-entrant call to {}", name(), hook));
    }
    error_.clear();
    const running run(depth_);
    prepare(*main_);
    bool found = false;
    int32_t result = 0;
    const int status = protect(main_->L, [&](lua_State* L) {
        lua_getfield(L, LUA_REGISTRYINDEX, hooks_key);
        lua_pushlstring(L, hook.data(), hook.size());
        if (lua_gettable(L, -2) == LUA_TNIL) {
            return;
        }
        found = true;
        if (!lua_isfunction(L, -1)) {
            raise(L, std::format("hook {} is a {}, not a function", hook, luaL_typename(L, -1)));
        }
        const int base = lua_gettop(L) - 1;
        lua_call(L, 0, LUA_MULTRET);
        result = hook_result(L, base + 1, lua_gettop(L) - base, error_, hook);
    });
    if (status != LUA_OK) {
        throw plugin_error(failure(*main_, status));
    }
    if (!found) {
        return std::nullopt;
    }
    return result;
}

int32_t lua_plugin::subscribe(std::string_view event)
{
    Events& events = host_.events();
    const int32_t id = events.find(event);
    if (id < 0) {
        return -1;
    }
    if (next_subscription_ == INT32_MAX) {
        throw plugin_error("too many subscriptions");
    }
    events.subscribe(id, this);
    subscriptions_.push_back({next_subscription_, id});
    return next_subscription_++;
}

void lua_plugin::unsubscribe(int32_t id)
{
    auto it = std::ranges::find(subscriptions_, id, &subscription::id);
    if (it == subscriptions_.end()) {
        return;
    }
    const int32_t event = it->event;
    subscriptions_.erase(it);
    if (std::ranges::find(subscriptions_, event, &subscription::event) == subscriptions_.end()) {
        host_.events().unsubscribe(event, this);
    }
}

int32_t lua_plugin::deliver(int32_t event, std::span<const forge_value> args)
{
    const Event* decl = host_.events().declaration(event);
    if (busy() || decl == nullptr) {
        return 0;
    }
    // A copy: a handler may subscribe or cancel.
    const std::vector<subscription> subs = subscriptions_;
    for (const subscription& sub : subs) {
        if (sub.event != event
            || std::ranges::find(subscriptions_, sub.id, &subscription::id) == subscriptions_.end()) {
            continue;
        }
        const running run(depth_);
        prepare(*main_);
        int32_t handled = 0;
        const int status = protect(main_->L, [&](lua_State* L) {
            lua_getfield(L, LUA_REGISTRYINDEX, handlers_key);
            if (lua_rawgeti(L, -1, sub.id) != LUA_TFUNCTION) {
                return;
            }
            push_args(L, *decl, args);
            lua_call(L, static_cast<int>(args.size()), 1);
            if (lua_type(L, -1) == LUA_TBOOLEAN) {
                handled = lua_toboolean(L, -1) != 0 ? 1 : 0;
            } else if (!lua_isnil(L, -1)) {
                int ok = 0;
                const lua_Integer r = lua_tointegerx(L, -1, &ok);
                if (ok == 0 || r < std::numeric_limits<int32_t>::min() || r > std::numeric_limits<int32_t>::max()) {
                    raise(L, std::format("the handler of {} returned a {} (expected a boolean, nothing or an i32)",
                                         decl->name, luaL_typename(L, -1)));
                }
                handled = static_cast<int32_t>(r);
            }
        });
        if (status != LUA_OK) {
            log(host_.log(), log_level::error, "Plugin {}: event {}: {}", name(), decl->name, failure(*main_, status));
            continue;
        }
        if (handled != 0) {
            return handled;
        }
    }
    return 0;
}

void lua_plugin::complete(int64_t task, task_outcome outcome)
{
    const running run(depth_);
    prepare(*main_);
    bool continued = false;
    const int status = protect(main_->L, [&](lua_State* L) {
        lua_getfield(L, LUA_REGISTRYINDEX, continuations_key);
        if (lua_rawgeti(L, -1, task) == LUA_TNIL) {
            return;
        }
        lua_pushnil(L);
        lua_rawseti(L, -3, task); // done with it
        continued = true;
        if (outcome.ok) {
            lua_pushboolean(L, 1);
            const int count = push_lua_values(L, outcome.data, limits());
            lua_call(L, count + 1, 0);
        } else {
            lua_pushboolean(L, 0);
            push_error(L, outcome.code, outcome.data, 0);
            lua_call(L, 2, 0);
        }
    });
    if (status != LUA_OK) {
        log(host_.log(), log_level::error, "Plugin {}: continuation of task {}: {}", name(), task,
            failure(*main_, status));
    } else if (!continued && !outcome.ok) {
        log(host_.log(), log_level::warn, "Plugin {}: task {} failed, and has no continuation: {}", name(), task,
            outcome.data);
    }
}

void lua_plugin::answer(int64_t request, bool granted)
{
    const running run(depth_);
    prepare(*main_);
    const int status = protect(main_->L, [&](lua_State* L) {
        lua_getfield(L, LUA_REGISTRYINDEX, continuations_key);
        if (lua_rawgeti(L, -1, request) == LUA_TNIL) {
            return;
        }
        lua_pushnil(L);
        lua_rawseti(L, -3, request); // done with it
        lua_pushboolean(L, granted ? 1 : 0);
        lua_call(L, 1, 0);
    });
    if (status != LUA_OK) {
        log(host_.log(), log_level::error, "Plugin {}: continuation of permission request {}: {}", name(), request,
            failure(*main_, status));
    }
}

// ---------------------------------------------------------------- workers

class lua_worker final : public plugin_worker {
public:
    explicit lua_worker(std::unique_ptr<state> s) : s_(std::move(s)) { }

    task_outcome run(std::string_view task, std::string_view args) override
    {
        prepare(*s_);
        std::string output;
        const Limits& limits = s_->plugin->limits();
        const int status = protect(s_->L, [&](lua_State* L) {
            lua_getfield(L, LUA_REGISTRYINDEX, hooks_key);
            if (lua_getfield(L, -1, "tasks") != LUA_TTABLE) {
                raise(L, "the plugin has no tasks");
            }
            lua_pushlstring(L, task.data(), task.size());
            if (lua_rawget(L, -2) != LUA_TFUNCTION) {
                raise(L, std::format("the plugin has no task '{}'", task));
            }
            const int base = lua_gettop(L) - 1;
            const int count = push_lua_values(L, args, limits);
            lua_call(L, count, LUA_MULTRET);
            lua_value_writer(L, limits, output).values(base + 1, lua_gettop(L) - base);
        });
        if (status != LUA_OK) {
            int32_t code = FORGE_ERROR_FAILED;
            if (lua_gettop(s_->L) > 0 && is_forge_error(s_->L, -1)) {
                lua_pushliteral(s_->L, "code");
                lua_rawget(s_->L, -2);
                if (lua_isinteger(s_->L, -1) != 0) {
                    const lua_Integer c = lua_tointeger(s_->L, -1);
                    code = c > 0 && c <= std::numeric_limits<int32_t>::max() ? static_cast<int32_t>(c) : code;
                }
                lua_pop(s_->L, 1);
            }
            // After running out of time, fuel or memory, start afresh.
            const bool spent = s_->stopped != state::stop::none || status == LUA_ERRMEM;
            return {false, code, failure(*s_, status), !spent};
        }
        return {true, 0, std::move(output), true};
    }

private:
    std::unique_ptr<state> s_;
};

std::unique_ptr<plugin_worker> lua_plugin::make_worker()
{
    return std::make_unique<lua_worker>(open(true));
}

class lua_backend final : public backend {
public:
    [[nodiscard]] std::string_view type() const override { return "lua"; }
    [[nodiscard]] std::string_view extension() const override { return ".lua"; }

    std::unique_ptr<plugin> load(plugin_host& h, plugin_spec spec, std::span<const uint8_t> bytes) override
    {
        const std::string_view source(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return std::make_unique<lua_plugin>(h, std::move(spec), source);
    }
};

} // namespace

std::unique_ptr<backend> make_lua_backend()
{
    return std::make_unique<lua_backend>();
}

} // namespace forge::detail

// Called by Lua's pattern matcher at each step (see vm/vm.cpp): charges
// the budget of the current call as the count hook does, every hook_step steps.
void forge::lua::match_step(lua_State* L)
{
    detail::state& s = detail::state_of(L);
    if (++s.match_steps >= detail::hook_step) {
        s.match_steps = 0;
        detail::budget_hook(L, nullptr);
    }
}
