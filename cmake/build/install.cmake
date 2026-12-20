# Install rules and the CMake package: find_package(forge) gives forge::abi,
# forge::sdk, forge::forge (runtime), forge::sign and the helpers of Forge.cmake.

include(CMakePackageConfigHelpers)

set(FORGE_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/forge" CACHE STRING "Where forge's CMake package goes")

install(DIRECTORY include/forge DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT forge_development)
install(FILES "${PROJECT_BINARY_DIR}/include/forge/version.hpp"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/forge" COMPONENT forge_development)

set(forge_targets forge_abi forge_sdk)
if(TARGET forge)
    list(APPEND forge_targets forge)
endif()
if(TARGET forge-sign)
    list(APPEND forge_targets forge-sign)
endif()
if(TARGET forge_module_imgui)
    if(FORGE_IMGUI_TARGET)
        message(STATUS "forge: the ImGui module is not installed: it links ${FORGE_IMGUI_TARGET}, which is not forge's")
    else()
        list(APPEND forge_targets forge_module_imgui forge_imgui)
        install(DIRECTORY "${FORGE_IMGUI_SOURCE_DIR}/" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/forge/imgui"
                COMPONENT forge_development FILES_MATCHING PATTERN "*.h" PATTERN "examples" EXCLUDE
                PATTERN "docs" EXCLUDE PATTERN ".github" EXCLUDE)
    endif()
endif()
install(TARGETS ${forge_targets}
    EXPORT forgeTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT forge_development
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT forge_runtime
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT forge_runtime
)
install(EXPORT forgeTargets NAMESPACE forge:: DESTINATION "${FORGE_INSTALL_CMAKEDIR}" COMPONENT forge_development)

# wasmtime's static library goes along with forge's (forge.a needs it), and
# forgeConfig.cmake recreates its link interface as forge::wasmtime.
set(FORGE_WASMTIME_INSTALLED_LIBRARY "")
set(FORGE_WASMTIME_SYSTEM_LIBRARIES "")
if(TARGET forge)
    foreach(lib IN LISTS FORGE_WASMTIME_LINK_LIBRARIES)
        if(lib MATCHES "(wasmtime\\.lib|libwasmtime\\.a)$")
            install(FILES "${lib}" DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT forge_development)
            cmake_path(GET lib FILENAME name)
            set(FORGE_WASMTIME_INSTALLED_LIBRARY "${name}")
        elseif(NOT lib MATCHES "^\\$<" AND NOT TARGET ${lib})
            list(APPEND FORGE_WASMTIME_SYSTEM_LIBRARIES "${lib}")
        endif()
    endforeach()
endif()

install(FILES cmake/Forge.cmake DESTINATION "${FORGE_INSTALL_CMAKEDIR}" COMPONENT forge_development)
install(DIRECTORY cmake/forge DESTINATION "${FORGE_INSTALL_CMAKEDIR}" COMPONENT forge_development)
install(FILES sdk/lua/forge.lua DESTINATION "${CMAKE_INSTALL_DATADIR}/forge/lua" COMPONENT forge_development)
install(DIRECTORY sdk/rust/forge-sdk DESTINATION "${CMAKE_INSTALL_DATADIR}/forge/rust" COMPONENT forge_development
        PATTERN "target" EXCLUDE PATTERN "Cargo.lock" EXCLUDE)

configure_package_config_file(cmake/build/forgeConfig.cmake.in "${PROJECT_BINARY_DIR}/forgeConfig.cmake"
    INSTALL_DESTINATION "${FORGE_INSTALL_CMAKEDIR}"
    PATH_VARS CMAKE_INSTALL_LIBDIR CMAKE_INSTALL_DATADIR
)
write_basic_package_version_file("${PROJECT_BINARY_DIR}/forgeConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion # 0.x: minor versions may break the API
)
install(FILES "${PROJECT_BINARY_DIR}/forgeConfig.cmake" "${PROJECT_BINARY_DIR}/forgeConfigVersion.cmake"
        DESTINATION "${FORGE_INSTALL_CMAKEDIR}" COMPONENT forge_development)
