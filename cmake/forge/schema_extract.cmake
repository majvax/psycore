# cmake -DOBJECTS=<obj>[;<obj>...] -DJSON=<out.forge.json> -DLUA=<out.lua>
#       [-DJSON_COPY=<another .forge.json>] -P schema_extract.cmake
#
# Reads what FORGE_SCHEMA_PAYLOAD put into an object file (forge/describe.hpp):
# nothing is run, so it works cross-compiling. Each output is written only if
# it changed, so that what builds from it (cargo) isn't rebuilt for nothing.

function(_forge_payload kind text out_var)
    string(REGEX MATCH "@forge-${kind}@([^@]*)@end@" match "${text}")
    if(NOT match)
        message(FATAL_ERROR "forge: no ${kind} in ${OBJECTS} (built without FORGE_SCHEMA_PAYLOAD, or with LTO?)")
    endif()
    set(value "${CMAKE_MATCH_1}")
    foreach(pair "0A;\n" "09;\t" "3B;\;" "40;@")
        list(GET pair 0 code)
        list(GET pair 1 char)
        string(REPLACE "%${code}" "${char}" value "${value}")
    endforeach()
    string(REPLACE "%25" "%" value "${value}")
    set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

function(_forge_write file content)
    if(EXISTS "${file}")
        file(READ "${file}" old)
        if(old STREQUAL content)
            return()
        endif()
    endif()
    file(WRITE "${file}" "${content}")
endfunction()

set(text "")
foreach(object IN LISTS OBJECTS)
    file(STRINGS "${object}" found REGEX "@forge-(schema|lua)@")
    string(APPEND text "${found}")
endforeach()
_forge_payload(schema "${text}" json)
_forge_payload(lua "${text}" lua)
_forge_write("${JSON}" "${json}\n")
if(JSON_COPY)
    _forge_write("${JSON_COPY}" "${json}\n")
endif()
_forge_write("${LUA}" "${lua}")
