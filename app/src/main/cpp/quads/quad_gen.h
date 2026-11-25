#pragma once
#include "quad_render.h"
#include <vector>
#include <array>
#include <cstdint>

namespace quad_gen {

    struct Rect {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
    };

    struct QuadStyle {
        // Цвета углов в порядке: [0] Top-Left, [1] Bottom-Left, [2] Bottom-Right, [3] Top-Right
        std::array<uint32_t, 4> colors{0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
        float radius = 0.0f;        // Радиус скругления в пикселях
        float z = 0.0f;             // Z-глубина слоя

        static QuadStyle solid(uint32_t color, float radius = 0.0f, float z = 0.0f) {
            return QuadStyle{{color, color, color, color}, radius, z};
        }

        static QuadStyle verticalGradient(uint32_t topColor, uint32_t bottomColor, float radius = 0.0f, float z = 0.0f) {
            return QuadStyle{{topColor, bottomColor, bottomColor, topColor}, radius, z};
        }

        static QuadStyle horizontalGradient(uint32_t leftColor, uint32_t rightColor, float radius = 0.0f, float z = 0.0f) {
            return QuadStyle{{leftColor, leftColor, rightColor, rightColor}, radius, z};
        }
    };

    // Добавить один скругленный прямоугольник в общий батч
    void generateRect(
            const Rect& rect,
            const QuadStyle& style,
            std::vector<quad_render::RoundedQuad>& outBatch
    );

    // Добавить прямоугольник с рамкой в общий батч
    void generateBorderedRect(
            const Rect& rect,
            const QuadStyle& fillStyle,
            uint32_t borderColor,
            float borderWidth,
            std::vector<quad_render::RoundedQuad>& outBatch
    );

}