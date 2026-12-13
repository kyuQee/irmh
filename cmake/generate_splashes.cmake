if(NOT DEFINED INPUT OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "generate_splashes.cmake requires -DINPUT=... and -DOUTPUT=...")
endif()

file(READ "${INPUT}" RAW_CONTENT)
string(REPLACE "\r\n" "\n" RAW_CONTENT "${RAW_CONTENT}")
string(REPLACE ";" "__IRMH_SEMI__" RAW_CONTENT "${RAW_CONTENT}")
string(REPLACE "\n" ";" LINES "${RAW_CONTENT}")

set(ENTRIES "")
set(ENTRY_COUNT 0)

foreach(LINE IN LISTS LINES)
    string(REPLACE "__IRMH_SEMI__" ";" LINE "${LINE}")
    string(STRIP "${LINE}" CLEAN_LINE)
    if(CLEAN_LINE STREQUAL "" OR CLEAN_LINE MATCHES "^#")
        continue()
    endif()
    string(REPLACE "\\" "\\\\" CLEAN_LINE "${CLEAN_LINE}")
    string(REPLACE "\"" "\\\"" CLEAN_LINE "${CLEAN_LINE}")
    string(APPEND ENTRIES "        \"${CLEAN_LINE}\",\n")
    math(EXPR ENTRY_COUNT "${ENTRY_COUNT} + 1")
endforeach()

if(ENTRY_COUNT EQUAL 0)
    set(ENTRIES "        \"I ALWAYS HAVE THESE THOUGHTS.\",\n")
    set(ENTRY_COUNT 1)
endif()

get_filename_component(OUTPUT_DIR "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${OUTPUT_DIR}")

set(HEADER_CONTENT
"#ifndef IRMH_GENERATED_SPLASHES_H
#define IRMH_GENERATED_SPLASHES_H

#include <array>

namespace irmh
{
    inline constexpr std::array<const char*, ${ENTRY_COUNT}> SPLASH_TEXTS = {
${ENTRIES}    };
}

#endif
")

file(WRITE "${OUTPUT}" "${HEADER_CONTENT}")
