# The HTTP module (FORGE_MODULE_HTTP, src/modules/http): glaze's HTTP client,
# which needs asio (header-only: Boost.Asio, a standalone Asio, or one glaze
# fetches) and OpenSSL for HTTPS. Provides glaze::asio and OpenSSL's targets;
# CMakeLists.txt links them into the runtime, privately.

include_guard(GLOBAL)

find_package(OpenSSL REQUIRED)

if(NOT TARGET glaze::asio)
    if(NOT glaze_SOURCE_DIR OR NOT EXISTS "${glaze_SOURCE_DIR}/cmake/glaze-asio.cmake")
        message(FATAL_ERROR "forge: FORGE_MODULE_HTTP needs glaze's sources (its cmake/glaze-asio.cmake), "
                            "or a glaze::asio target of yours")
    endif()
    include("${glaze_SOURCE_DIR}/cmake/glaze-asio.cmake")
    glaze_setup_asio()
endif()
