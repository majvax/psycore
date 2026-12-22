# miniz (https://github.com/richgel999/miniz): zip, for package archives
# (FORGE_ARCHIVES). Compiled into src/kernel/archive.cpp, its functions static:
# its symbols cannot clash with a miniz your application links itself.
#
# FORGE_MINIZ_VERSION  the release fetched
# FORGE_MINIZ_SOURCE_DIR  sources to use instead

include_guard(GLOBAL)

set(FORGE_MINIZ_VERSION "3.1.2" CACHE STRING "miniz version compiled into the runtime")
set(FORGE_MINIZ_SOURCE_DIR "" CACHE PATH "miniz sources to use instead of downloading them")

if(NOT FORGE_MINIZ_SOURCE_DIR)
    include(CPM)
    CPMAddPackage(
        NAME forge_miniz
        GITHUB_REPOSITORY richgel999/miniz
        GIT_TAG "${FORGE_MINIZ_VERSION}"
        GIT_SHALLOW TRUE
        DOWNLOAD_ONLY YES
    )
    set(forge_miniz_dir "${forge_miniz_SOURCE_DIR}")
else()
    set(forge_miniz_dir "${FORGE_MINIZ_SOURCE_DIR}")
endif()
if(NOT EXISTS "${forge_miniz_dir}/miniz_zip.c")
    message(FATAL_ERROR "forge: no miniz sources in ${forge_miniz_dir} (set FORGE_MINIZ_SOURCE_DIR, or FORGE_ARCHIVES=OFF)")
endif()

# A copy with the header miniz's own build generates, and without the "extern"
# of three declarations, which cannot be static too.
set(FORGE_MINIZ_INCLUDE_DIR "${PROJECT_BINARY_DIR}/miniz")
file(CONFIGURE OUTPUT "${FORGE_MINIZ_INCLUDE_DIR}/miniz_export.h" CONTENT "#pragma once\n#define MINIZ_EXPORT static\n")
foreach(file miniz.c miniz.h miniz_common.h miniz_tdef.c miniz_tdef.h miniz_tinfl.c miniz_tinfl.h miniz_zip.c miniz_zip.h)
    file(READ "${forge_miniz_dir}/${file}" text)
    string(REPLACE "extern MINIZ_EXPORT" "MINIZ_EXPORT" text "${text}")
    file(WRITE "${FORGE_MINIZ_INCLUDE_DIR}/${file}.new" "${text}")
    file(COPY_FILE "${FORGE_MINIZ_INCLUDE_DIR}/${file}.new" "${FORGE_MINIZ_INCLUDE_DIR}/${file}" ONLY_IF_DIFFERENT)
endforeach()
set(FORGE_MINIZ_DEFINITIONS MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
