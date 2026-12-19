# The schemas of the examples' services, made for whatever target this is
# configured for: compare.cmake builds it natively and cross-compiled, and
# checks the .forge.json and .lua are the same.
cmake_minimum_required(VERSION 3.25)
project(forge_schema_cross LANGUAGES CXX)

set(FORGE_BUILD_RUNTIME OFF CACHE BOOL "" FORCE)
set(FORGE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FORGE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FORGE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("${FORGE_SOURCE_DIR}" forge)

set(examples "${FORGE_SOURCE_DIR}/examples")
forge_add_services(app HEADERS "${examples}/embedded/services.hpp")
forge_add_services(game HEADERS "${examples}/lua/game.hpp")
forge_add_services(store HEADERS "${examples}/libraries/store/counter.hpp" "${examples}/libraries/store/kv.hpp"
                                 "${examples}/libraries/store/text.hpp")
