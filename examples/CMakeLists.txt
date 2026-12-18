# Examples of hosts, services and plugins. Each has its own bindings directory,
# so their plugins only see their own services.

# Their plugins are packages with a forge.toml.
if(NOT FORGE_MANIFEST_TOML)
    message(STATUS "forge: FORGE_MANIFEST_TOML is OFF, skipping the examples (their packages have a forge.toml)")
    return()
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

if(FORGE_SHARED_LIBRARIES AND FORGE_BACKEND_WASM)
    add_subdirectory(libraries)
else()
    message(STATUS "forge: FORGE_SHARED_LIBRARIES or FORGE_BACKEND_WASM is OFF, skipping examples/libraries")
endif()
