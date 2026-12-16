// Internal: loading shared libraries. One implementation per platform
// (shared_library_windows.cpp, shared_library_posix.cpp), chosen by CMake;
// not compiled at all when FORGE_SHARED_LIBRARIES is off.
#pragma once

#include <filesystem>
#include <string_view>

namespace forge::platform {

// A shared library loaded into the process, unloaded when destroyed.
class shared_library {
public:
    // Its dependencies are searched next to it (then in the system's
    // directories), never in the current directory or PATH. Throws
    // std::runtime_error with the system's reason if it cannot be loaded.
    explicit shared_library(const std::filesystem::path& path);
    ~shared_library();
    shared_library(const shared_library&) = delete;
    shared_library& operator=(const shared_library&) = delete;
    shared_library(shared_library&& other) noexcept;
    shared_library& operator=(shared_library&& other) noexcept;

    // The exported symbol `name`, or null.
    [[nodiscard]] void* symbol(const char* name) const;

private:
    void* handle_ = nullptr;
};

// ".dll", ".so" or ".dylib".
std::string_view shared_library_extension();

} // namespace forge::platform
