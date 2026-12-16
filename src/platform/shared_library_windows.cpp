#include "shared_library.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <windows.h>

namespace forge::platform {

namespace {

std::string last_error()
{
    const DWORD code = GetLastError();
    char* msg = nullptr;
    const DWORD n =
        FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string text = n != 0 ? std::string(msg, n) : "unknown error";
    LocalFree(msg);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) {
        text.pop_back();
    }
    return std::format("{} (error {})", text, code);
}

// Absolute path, so that dependencies are searched next to the DLL. Not
// std::filesystem::absolute(): MinGW's libstdc++ mangles UNC paths with it.
std::wstring full_path(const std::filesystem::path& p)
{
    std::wstring path(MAX_PATH, L'\0');
    DWORD n = 0;
    while ((n = GetFullPathNameW(p.c_str(), static_cast<DWORD>(path.size()), path.data(), nullptr)) > path.size()) {
        path.resize(n);
    }
    path.resize(n);
    return path;
}

} // namespace

shared_library::shared_library(const std::filesystem::path& path)
{
    // Report failures as errors instead of "missing DLL" / "bad image" message boxes.
    DWORD old_mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old_mode);
    // Dependencies are searched in the library's own directory, then the
    // application directory and System32 -- never PATH or the current directory
    // (no DLL search-order hijacking).
    const std::wstring full = full_path(path);
    handle_ = full.empty() ? nullptr
                           : LoadLibraryExW(full.c_str(), nullptr,
                                            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const DWORD error = GetLastError();
    SetThreadErrorMode(old_mode, nullptr);
    SetLastError(error);
    if (handle_ == nullptr) {
        throw std::runtime_error(std::format("cannot load {}: {}", path.string(), last_error()));
    }
}

shared_library::~shared_library()
{
    if (handle_ != nullptr) {
        FreeLibrary(static_cast<HMODULE>(handle_));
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
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
}

std::string_view shared_library_extension()
{
    return ".dll";
}

} // namespace forge::platform
