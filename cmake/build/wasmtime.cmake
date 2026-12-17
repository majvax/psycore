# Provides forge_wasmtime: the wasmtime C/C++ API, from (first match wins)
#   1. a `wasmtime` target your project already defines,
#   2. FORGE_WASMTIME_ROOT: a prebuilt C API (a wasmtime release's *-c-api
#      archive, extracted: include/ and lib/), no Rust toolchain needed,
#   3. the sources, built with cargo (default), with only the features Forge
#      needs: no WASI, no component model, no GC, no threads, no async.

set(FORGE_WASMTIME_VERSION "49.0.2" CACHE STRING "wasmtime version built from source")
set(FORGE_WASMTIME_ROOT "" CACHE PATH "Prebuilt wasmtime C API directory (contains include/ and lib/)")
option(FORGE_WASMTIME_RELEASE "Build wasmtime optimized even in Debug builds (debug wasmtime is very slow)" ON)
option(FORGE_WASMTIME_WAT "Let wasmtime compile the text format (.wat); the tests need it" ON)

if(TARGET forge_wasmtime)
    return()
endif()

add_library(forge_wasmtime INTERFACE)

if(TARGET wasmtime)
    message(STATUS "forge: using the existing wasmtime target")
    target_link_libraries(forge_wasmtime INTERFACE wasmtime)

elseif(FORGE_WASMTIME_ROOT)
    message(STATUS "forge: using prebuilt wasmtime from ${FORGE_WASMTIME_ROOT}")
    find_library(FORGE_WASMTIME_LIBRARY
        NAMES libwasmtime.a wasmtime.lib wasmtime
        PATHS "${FORGE_WASMTIME_ROOT}/lib"
        NO_DEFAULT_PATH REQUIRED
    )
    target_include_directories(forge_wasmtime SYSTEM INTERFACE "${FORGE_WASMTIME_ROOT}/include")
    target_link_libraries(forge_wasmtime INTERFACE "${FORGE_WASMTIME_LIBRARY}")
    if(WIN32)
        target_compile_definitions(forge_wasmtime INTERFACE WASM_API_EXTERN= WASI_API_EXTERN=)
        target_link_libraries(forge_wasmtime INTERFACE ws2_32 advapi32 userenv ntdll shell32 ole32 bcrypt)
    elseif(APPLE)
        target_link_libraries(forge_wasmtime INTERFACE "-framework CoreFoundation")
    else()
        target_link_libraries(forge_wasmtime INTERFACE pthread dl m)
    endif()

else()
    include(CPM)
    CPMAddPackage(
        NAME wasmtime
        GITHUB_REPOSITORY bytecodealliance/wasmtime
        GIT_TAG "v${FORGE_WASMTIME_VERSION}"
        GIT_SHALLOW TRUE
        DOWNLOAD_ONLY YES
    )

    # Features: what plugins need, nothing more (smaller binary, smaller attack
    # surface, faster build). Plain variables are honoured through CMP0077.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(WASMTIME_DISABLE_ALL_FEATURES ON)
    set(WASMTIME_FEATURE_CRANELIFT ON)
    set(WASMTIME_FEATURE_PARALLEL_COMPILATION ON)
    set(WASMTIME_FEATURE_WAT ${FORGE_WASMTIME_WAT})
    # The C++ headers do not compile without GC support (wasmtime 49); the GC
    # proposal itself is turned off at run time (see make_engine in runtime.cpp).
    set(WASMTIME_FEATURE_GC ON)
    set(WASMTIME_FEATURE_GC_DRC ON)
    set(WASMTIME_ALWAYS_BUILD OFF) # cargo runs when the crate is out of date, not on every build

    set(forge_saved_build_type "${CMAKE_BUILD_TYPE}")
    if(FORGE_WASMTIME_RELEASE)
        set(CMAKE_BUILD_TYPE Release)
    endif()
    add_subdirectory("${wasmtime_SOURCE_DIR}/crates/c-api" "${wasmtime_BINARY_DIR}/c-api" EXCLUDE_FROM_ALL SYSTEM)
    set(CMAKE_BUILD_TYPE "${forge_saved_build_type}")

    target_link_libraries(forge_wasmtime INTERFACE wasmtime)
endif()

# The static library file, for install (see cmake/build/install.cmake).
get_target_property(forge_wasmtime_links forge_wasmtime INTERFACE_LINK_LIBRARIES)
if(TARGET wasmtime)
    get_target_property(forge_wasmtime_links wasmtime INTERFACE_LINK_LIBRARIES)
endif()
set(FORGE_WASMTIME_LINK_LIBRARIES "${forge_wasmtime_links}" CACHE INTERNAL "")
