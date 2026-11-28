cmake_minimum_required(VERSION 3.16)
project(henge_aot LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
get_filename_component(HENGE "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

add_library(henge-translation STATIC
    "${HENGE}/core/aot_cache.c"
    "${HENGE}/core/classify.c"
    "${HENGE}/core/mem_decode.c"
    "${HENGE}/core/operands.c"
    "${HENGE}/core/translate.c"
)
target_include_directories(henge-translation PUBLIC "${HENGE}/core" PRIVATE "${HENGE}/host")
target_compile_definitions(henge-translation PRIVATE HENGE_AOT_OFFLINE)
target_compile_options(henge-translation PRIVATE -Wall -Wextra)

add_executable(henge-aot main.c)
target_link_libraries(henge-aot PRIVATE henge-translation)
target_compile_options(henge-aot PRIVATE -Wall -Wextra)
