cmake_minimum_required(VERSION 3.18)
project(guzic_android C)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
set(DEPS ${CMAKE_CURRENT_SOURCE_DIR}/../../deps)

# SDL as the shared library its Java half loads; SDL_ttf (with its own copy
# of FreeType) goes inside the app's library.
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory(${DEPS}/SDL2 SDL2)
# SDL_ttf, built as a static library, asks for a static SDL by name; the shared one serves.
add_library(SDL2::SDL2-static ALIAS SDL2)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(SDL2TTF_VENDORED ON CACHE BOOL "" FORCE)
set(SDL2TTF_HARFBUZZ OFF CACHE BOOL "" FORCE)
set(SDL2TTF_SAMPLES OFF CACHE BOOL "" FORCE)
set(SDL2TTF_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${DEPS}/SDL2_ttf SDL2_ttf)

# The same sources as every other build, drawn with OpenGL ES and without
# the internet parts (libcurl): no online lyrics, updates or Google Drive.
add_library(main SHARED
    ${ROOT}/src/main.c
    ${ROOT}/src/util.c
    ${ROOT}/src/http_none.c
    ${ROOT}/src/auth.c
    ${ROOT}/src/library.c
    ${ROOT}/src/sync.c
    ${ROOT}/src/player.c
    ${ROOT}/src/picker.c
    ${ROOT}/src/tags.c
    ${ROOT}/src/viz.c
    ${ROOT}/src/art.c
    ${ROOT}/src/update.c
    ${ROOT}/src/warp.c
    ${ROOT}/src/lyrics.c
    ${ROOT}/src/milk.c
    ${ROOT}/src/eel.c
    ${ROOT}/src/shader.c
    ${ROOT}/src/gx.c
    ${ROOT}/src/milkgl.c
    ${ROOT}/src/vizgl.c
    ${ROOT}/src/glbench.c
    ${ROOT}/src/dr_impl.c
    ${ROOT}/vendor/cJSON.c
    ${ROOT}/vendor/qrcodegen.c
)
set_target_properties(main PROPERTIES C_STANDARD 11)
target_include_directories(main PRIVATE ${ROOT}/src ${ROOT}/vendor)
target_compile_definitions(main PRIVATE DT_GLES DT_NO_NET _GNU_SOURCE)
target_compile_options(main PRIVATE -O2)
target_link_libraries(main PRIVATE SDL2::SDL2 SDL2_ttf::SDL2_ttf-static GLESv3 log m)
