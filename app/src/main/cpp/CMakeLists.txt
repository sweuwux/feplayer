cmake_minimum_required(VERSION 3.22.1)
project("feplayer")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Отключить лишнее в FreeType
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)

# Добавить FreeType
add_subdirectory(third_party/freetype-2.15.0)
target_compile_options(freetype PRIVATE -O3)

add_library(${CMAKE_PROJECT_NAME} SHARED
        quads/quad_gen.cpp
        quads/quad_render.cpp
        text/text_gen.cpp
        text/font_atlas.cpp
        text/text_render.cpp
        input.cpp
        files.cpp
        bridge.cpp
        update.cpp
        render.cpp)

target_link_libraries(${CMAKE_PROJECT_NAME}
        freetype
        android
        EGL
        GLESv3
        log)