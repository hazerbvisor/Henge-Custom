cmake_minimum_required(VERSION 3.16)
project(henge_aot LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
get_filename_component(HENGE "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
file(GLOB AOT_CORE CONFIGURE_DEPENDS "${HENGE}/core/*.c" "${HENGE}/core/*.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${AOT_CORE} "${CMAKE_CURRENT_SOURCE_DIR}/fingerprint.py"
    "${HENGE}/host/enter.S" "${HENGE}/host/jit_region.h" "${HENGE}/host/jit_region.c")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fingerprint.py"
    OUTPUT_VARIABLE AOT_BUILD_FINGERPRINT OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE AOT_BUILD_RESULT)
if (NOT AOT_BUILD_RESULT EQUAL 0 OR NOT AOT_BUILD_FINGERPRINT MATCHES "^0x[0-9a-f]+$")
    message(FATAL_ERROR "Could not compute the Henge translator build fingerprint")
endif()

add_library(henge-translation STATIC
    "${HENGE}/core/aot_cache.c"
    "${HENGE}/core/aot_profile.c"
    "${HENGE}/core/classify.c"
    "${HENGE}/core/mem_decode.c"
    "${HENGE}/core/operands.c"
    "${HENGE}/core/translate.c"
)
target_include_directories(henge-translation PUBLIC "${HENGE}/core" PRIVATE "${HENGE}/host")
target_compile_definitions(henge-translation PRIVATE HENGE_AOT_OFFLINE _POSIX_C_SOURCE=200809L
    "HV_TRANSLATOR_BUILD=${AOT_BUILD_FINGERPRINT}ULL")
target_link_libraries(henge-translation PUBLIC Threads::Threads ZLIB::ZLIB)
target_compile_options(henge-translation PRIVATE -Wall -Wextra)

add_executable(henge-aot main.c)
target_link_libraries(henge-aot PRIVATE henge-translation)
target_compile_definitions(henge-aot PRIVATE _POSIX_C_SOURCE=200809L)
if (APPLE)
    # Darwin keeps the sysconf CPU-count keys outside the POSIX namespace.
    target_compile_definitions(henge-aot PRIVATE _DARWIN_C_SOURCE)
endif()
target_compile_options(henge-aot PRIVATE -Wall -Wextra)
