#pragma once
#include <GLES3/gl3.h>
#include <cstdint>
#include <array>
#include <span>

namespace quad_render {

    struct QuadVertex {
        float x, y, z;          // 3D позиция вершины в пикселях экрана
        float localX, localY;   // Локальные координаты угла для расчета SDF
        float halfW, halfH;     // Половина ширины и высоты квада в пикселях
        float radius;           // Радиус скругления углов в пикселях
        uint32_t color;         // Цвет вершины
    };

    struct RoundedQuad {
        std::array<QuadVertex, 4> vertices;
    };

    void init(size_t maxQuadsPerBatch);
    void release();

    void renderQuadBatch(
            std::span<const RoundedQuad> quads,
            const float* viewProjMatrix4x4
    );

}