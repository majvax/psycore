# Examples of hosts, services and plugins. Each has its own bindings directory,
# so their plugins only see their own services.

if(FORGE_BACKEND_WASM)
    add_subdirectory(embedded)
else()
    message(STATUS "forge: FORGE_BACKEND_WASM is OFF, skipping examples/embedded")
endif()

if(FORGE_BACKEND_LUA)
    add_subdirectory(lua)
else()
    message(STATUS "forge: FORGE_BACKEND_LUA is OFF, skipping examples/lua")
endif()

if(FORGE_SHARED_LIBRARIES AND FORGE_BACKEND_WASM)
    add_subdirectory(libraries)
else()
    message(STATUS "forge: FORGE_SHARED_LIBRARIES or FORGE_BACKEND_WASM is OFF, skipping examples/libraries")
endif()
