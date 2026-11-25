#pragma once
#include <GLES3/gl3.h>
#include <cstdint>
#include <span>

namespace text_render {

    struct GlyphVertex {
        float x, y, z;    // 3D позиция вершины
        float u, v;       // Нормализованные координаты в атласе
        uint32_t color;   // RGBA цвет
    };

    // Квад для полноценного глифа
    struct GlyphQuad {
        GlyphVertex vertices[4];
    };

    void init(size_t maxGlyphsPerBatch);
    void release();

    // Отрисовка глифов батчингом
    void renderGlyphBatch(
        std::span<const GlyphQuad> glyphs,
        GLuint msdfAtlasTexture,
        const float* viewProjMatrix4x4,
        float pxRange = 4.0f
    );

}