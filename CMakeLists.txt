cmake_minimum_required(VERSION 3.16)

project(guzic C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# -DGUZIC_GLES=ON draws with OpenGL ES 3.0, as the Android version does, so
# that way of drawing can be tried on a PC.
option(GUZIC_GLES "Use OpenGL ES 3.0 instead of OpenGL 3.3" OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET sdl2 SDL2_ttf libcurl)

add_executable(guzic
    src/main.c
    src/util.c
    src/http.c
    src/auth.c
    src/library.c
    src/sync.c
    src/player.c
    src/picker.c
    src/tags.c
    src/viz.c
    src/art.c
    src/update.c
    src/warp.c
    src/lyrics.c
    src/milk.c
    src/eel.c
    src/shader.c
    src/gx.c
    src/milkgl.c
    src/vizgl.c
    src/glbench.c
    src/dr_impl.c
    vendor/cJSON.c
    vendor/qrcodegen.c
)

target_include_directories(guzic PRIVATE src vendor)
target_compile_definitions(guzic PRIVATE _GNU_SOURCE)
set_source_files_properties(src/main.c src/util.c src/http.c src/auth.c
                            src/library.c src/sync.c src/player.c src/picker.c
                            src/tags.c src/viz.c src/update.c src/warp.c src/lyrics.c src/milk.c src/eel.c src/shader.c src/gx.c
                            PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra")
if(GUZIC_GLES)
  target_compile_definitions(guzic PRIVATE DT_GLES)
  target_link_libraries(guzic PRIVATE PkgConfig::DEPS GLESv2 m)
else()
  target_link_libraries(guzic PRIVATE PkgConfig::DEPS GL m)
endif()
