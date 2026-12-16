# Examples of hosts, services and plugins. Each has its own bindings directory,
# so their plugins only see their own services.

add_subdirectory(embedded)

if(FORGE_SHARED_LIBRARIES)
    add_subdirectory(libraries)
else()
    message(STATUS "forge: FORGE_SHARED_LIBRARIES is OFF, skipping examples/libraries")
endif()
