# Examples of hosts, services and plugins. Each has its own bindings directory,
# so their plugins only see their own services.

# Their plugins are packages with a forge.toml.
if(NOT FORGE_MANIFEST_TOML)
    message(STATUS "forge: FORGE_MANIFEST_TOML is OFF, skipping the examples (their packages have a forge.toml)")
    return()
endif()

# Their packages and libraries are signed by a key the build makes, which
# their hosts trust (docs/signing.md). Without FORGE_SIGNING, they load in
# development mode.
set(FORGE_EXAMPLE_SIGN_KEY "")
set(FORGE_EXAMPLE_TRUST "")
if(FORGE_SIGNING)
    forge_add_signing_key(forge_examples_key "${CMAKE_BINARY_DIR}/forge/keys/examples" PUBLISHER forge-examples)
    get_target_property(FORGE_EXAMPLE_SIGN_KEY forge_examples_key FORGE_SECRET_KEY)
    get_target_property(FORGE_EXAMPLE_TRUST forge_examples_key FORGE_PUBLIC_KEY)
endif()

if(FORGE_BACKEND_WASM)
    add_subdirectory(embedded)
else()
    message(STATUS "forge: FORGE_BACKEND_WASM is OFF, skipping examples/embedded")
endif()

if(FORGE_BACKEND_LUA)
    add_subdirectory(lua)
    add_subdirectory(installer)
else()
    message(STATUS "forge: FORGE_BACKEND_LUA is OFF, skipping examples/lua and examples/installer")
endif()

if(FORGE_MODULE_HTTP AND FORGE_BACKEND_LUA)
    add_subdirectory(http)
else()
    message(STATUS "forge: FORGE_MODULE_HTTP or FORGE_BACKEND_LUA is OFF, skipping examples/http")
endif()

if(FORGE_MODULE_IMGUI AND FORGE_BACKEND_LUA)
    add_subdirectory(imgui)
else()
    message(STATUS "forge: FORGE_MODULE_IMGUI or FORGE_BACKEND_LUA is OFF, skipping examples/imgui")
endif()

if(FORGE_BACKEND_NATIVE)
    add_subdirectory(native)
else()
    message(STATUS "forge: FORGE_BACKEND_NATIVE is OFF, skipping examples/native")
endif()

if(FORGE_SHARED_LIBRARIES AND FORGE_BACKEND_WASM)
    add_subdirectory(libraries)
else()
    message(STATUS "forge: FORGE_SHARED_LIBRARIES or FORGE_BACKEND_WASM is OFF, skipping examples/libraries")
endif()
