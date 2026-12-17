# forge_target_defaults(<target>): warnings, clang-tidy and sanitizers for
# forge's own targets (never applied to the user's targets).

function(forge_target_defaults target)
    # Standard C++, and an explicit -std= in compile_commands.json: GCC 16 defaults
    # to C++20, so CMake would otherwise omit it and clangd/clang-tidy fall back to C++17.
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)

    get_target_property(type ${target} TYPE)
    if(MINGW AND type STREQUAL "EXECUTABLE")
        # std::print on Windows (libstdc++ keeps it in a separate library).
        target_link_libraries(${target} PRIVATE stdc++exp)
    endif()

    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
        if(FORGE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-align
            -Woverloaded-virtual -Wconversion -Wsign-conversion -Wnull-dereference -Wdouble-promotion
            -Wformat=2 -Wimplicit-fallthrough
        )
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(${target} PRIVATE -Wduplicated-cond -Wduplicated-branches -Wlogical-op)
        endif()
        if(FORGE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()

    if(FORGE_CLANG_TIDY)
        find_program(FORGE_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED
            PATHS "$ENV{LOCALAPPDATA}/Kiln/packages/clang-tidy/venv/Scripts") # also where kiln installs it
        set(tidy "${FORGE_CLANG_TIDY_EXE}")
        if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # Otherwise clang-tidy parses MinGW GCC's commands as MSVC ones.
            list(APPEND tidy --extra-arg=--target=x86_64-w64-mingw32)
        endif()
        set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${tidy}")
    endif()

    if(FORGE_SANITIZERS)
        if(MSVC OR MINGW)
            message(WARNING "FORGE_SANITIZERS: not supported with this toolchain, ignored")
        else()
            target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target} PUBLIC -fsanitize=address,undefined)
        endif()
    endif()
endfunction()
