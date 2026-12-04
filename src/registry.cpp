#include "registry.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <format>
#include <print>
#include <ranges>
#include <stdexcept>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// Dependencies of the library are searched in its own directory, then the
// application directory and System32 -- never PATH or the current directory
// (no DLL search-order hijacking). Requires an absolute path.
static void* lib_open(const std::filesystem::path& p)
{
    // Report failures as errors instead of "missing DLL" / "bad image" message boxes.
    DWORD old_mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old_mode);
    HMODULE h = LoadLibraryExW(std::filesystem::absolute(p).c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    DWORD error = GetLastError();
    SetThreadErrorMode(old_mode, nullptr);
    SetLastError(error);
    return h;
}
static void* lib_sym(void* h, const char* s) { return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(h), s)); }
static void lib_close(void* h) { FreeLibrary(static_cast<HMODULE>(h)); }
static std::string lib_error()
{
    DWORD code = GetLastError();
    char* msg = nullptr;
    DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, code, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string text = n ? std::string(msg, n) : "unknown error";
    LocalFree(msg);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) text.pop_back();
    return std::format("{} (error {})", text, code);
}
static constexpr std::string_view lib_ext = ".dll";
#else
#include <dlfcn.h>
// RTLD_NOW: fail now on missing symbols, not mid-call. RTLD_LOCAL: libraries
// don't see each other's symbols. Dependencies next to the library are found
// through its $ORIGIN rpath (set by forge_add_library).
static void* lib_open(const std::filesystem::path& p) { return dlopen(std::filesystem::absolute(p).c_str(), RTLD_NOW | RTLD_LOCAL); }
static void* lib_sym(void* h, const char* s) { return dlsym(h, s); }
static void lib_close(void* h) { dlclose(h); }
static std::string lib_error() { const char* e = dlerror(); return e ? e : "unknown error"; }
static constexpr std::string_view lib_ext = ".so";
#endif

namespace forge {

namespace {

bool valid_type(uint8_t t) { return t >= FORGE_TYPE_I32 && t <= FORGE_TYPE_STR; }

bool valid_signature(const Signature& s)
{
    return (s.result == FORGE_TYPE_VOID || valid_type(s.result))
        && (s.variadic() || std::ranges::all_of(s.params, valid_type));
}

std::string_view type_name(uint8_t t)
{
    static constexpr std::array<std::string_view, 7> names{"void", "i32", "i64", "f64", "bool", "str", "args"};
    return t < names.size() ? names[t] : "?";
}

} // namespace

std::string Method::import_name() const
{
    std::string out = std::format("{}(", name);
    for (auto [i, t] : std::views::enumerate(signature.params)) {
        std::format_to(std::back_inserter(out), "{}{}", i ? "," : "", type_name(t));
    }
    out += ')';
    if (signature.result != FORGE_TYPE_VOID) std::format_to(std::back_inserter(out), "->{}", type_name(signature.result));
    return out;
}

void Registry::load_directory(const std::filesystem::path& dir)
{
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().extension() == lib_ext) {
            load_library(entry.path());
        }
    }
}

void Registry::load_library(const std::filesystem::path& path)
{
    std::unique_ptr<void, void (*)(void*)> handle(lib_open(path), lib_close);
    if (!handle) {
        throw std::runtime_error(std::format("cannot load library {}: {}", path.string(), lib_error()));
    }
    auto init = reinterpret_cast<forge_library_init_fn>(lib_sym(handle.get(), FORGE_LIBRARY_INIT_SYMBOL));
    if (!init) {
        throw std::runtime_error(std::format("{} does not export " FORGE_LIBRARY_INIT_SYMBOL, path.string()));
    }
    libraries_.push_back(std::move(handle));

    if (log_) std::println(log_, "[Forge] Loading library {}", path.filename().string());
    forge_registrar registrar{FORGE_ABI_VERSION, this, &add_service, &add_method};
    if (init(&registrar) != 0) {
        throw std::runtime_error(std::format("library {} failed to initialize", path.string()));
    }
}

int32_t Registry::add_service(void* host, const char* name, void* instance, void (*destroy)(void*))
{
    auto& self = *static_cast<Registry*>(host);
    if (std::ranges::contains(self.services_, std::string_view(name), &Service::name)) return -1;
    self.services_.push_back({name, {instance, destroy}, {}});
    if (self.log_) std::println(self.log_, "[Forge]   service {}", name);
    return static_cast<int32_t>(self.services_.size() - 1);
}

int32_t Registry::add_method(void* host, int32_t service, const char* name,
                             const forge_signature* sig, forge_method_fn fn)
{
    auto& self = *static_cast<Registry*>(host);
    if (service < 0 || static_cast<size_t>(service) >= self.services_.size() || !sig || !fn) return -1;
    auto& methods = self.services_[service].methods;
    if (std::ranges::contains(methods, std::string_view(name), &Method::name)) return -1;

    Signature signature{
        {sig->params, sig->params + sig->param_count},
        {sig->param_names, sig->param_names + sig->param_count},
        sig->result,
    };
    if (!valid_signature(signature)) return -1;

    methods.push_back({name, std::move(signature), fn});
    if (self.log_) std::println(self.log_, "[Forge]     method {}.{}", self.services_[service].name, name);
    return 0;
}

} // namespace forge
