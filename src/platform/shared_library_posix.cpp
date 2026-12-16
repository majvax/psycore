#include "shared_library.hpp"

#include <dlfcn.h>
#include <format>
#include <stdexcept>
#include <utility>

namespace forge::platform {

// RTLD_NOW: fail now on missing symbols, not mid-call. RTLD_LOCAL: libraries
// don't see each other's symbols. Dependencies next to the library are found
// through its $ORIGIN / @loader_path rpath (set by forge_add_library).
shared_library::shared_library(const std::filesystem::path& path)
    : handle_(dlopen(std::filesystem::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL))
{
    if (handle_ == nullptr) {
        const char* error = dlerror();
        throw std::runtime_error(
            std::format("cannot load {}: {}", path.string(), error != nullptr ? error : "unknown error"));
    }
}

shared_library::~shared_library()
{
    if (handle_ != nullptr) {
        dlclose(handle_);
    }
}

shared_library::shared_library(shared_library&& other) noexcept : handle_(std::exchange(other.handle_, nullptr))
{
}

shared_library& shared_library::operator=(shared_library&& other) noexcept
{
    std::swap(handle_, other.handle_);
    return *this;
}

void* shared_library::symbol(const char* name) const
{
    return dlsym(handle_, name);
}

std::string_view shared_library_extension()
{
#if defined(__APPLE__)
    return ".dylib";
#else
    return ".so";
#endif
}

} // namespace forge::platform
