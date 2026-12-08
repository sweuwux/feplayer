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

# Настройка сборки TagLib
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WITH_ZLIB ON CACHE BOOL "" FORCE)


# Добавить все библиотеки
add_subdirectory(third_party/freetype-2.15.0)
target_compile_options(freetype PRIVATE -O3)

add_subdirectory(third_party/oboe)
target_compile_options(oboe PRIVATE -O3)

add_subdirectory(third_party/taglib-2.3.2)
target_compile_options(tag PRIVATE -O3)

add_library(${CMAKE_PROJECT_NAME} SHARED
        quads/quad_gen.cpp
        quads/quad_render.cpp
        text/text_gen.cpp
        text/font_atlas.cpp
        text/text_render.cpp
        audio/decoder.cpp
        audio/player.cpp
        input.cpp
        files.cpp
        bridge.cpp
        update.cpp
        render.cpp)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/third_party/taglib-2.3.2
        third_party/taglib-2.3.2/taglib
        third_party/taglib-2.3.2/taglib/toolkit
        third_party/taglib-2.3.2/taglib/mpeg
        third_party/taglib-2.3.2/taglib/mpeg/id3v2
        third_party/taglib-2.3.2/taglib/mp4
        third_party/taglib-2.3.2/taglib/flac
        third_party/taglib-2.3.2/taglib/ogg
        third_party/taglib-2.3.2/taglib/ogg/vorbis
        third_party/taglib-2.3.2/taglib/ogg/opus
        third_party/taglib-2.3.2/taglib/riff
        third_party/taglib-2.3.2/taglib/riff/wav)

target_link_libraries(${CMAKE_PROJECT_NAME}
        tag
        oboe
        mediandk
        freetype
        android
        EGL
        GLESv3
        log)

target_compile_options(${CMAKE_PROJECT_NAME} PRIVATE -O3)