#include "quad_gen.h"
#include <algorithm>

namespace quad_gen {

    void generateRect(
            const Rect& rect,
            const QuadStyle& style,
            std::vector<quad_render::RoundedQuad>& outBatch
    ) {
        if (rect.width <= 0.0f || rect.height <= 0.0f) return;

        const float x0 = rect.x;
        const float y0 = rect.y;
        const float x1 = rect.x + rect.width;
        const float y1 = rect.y + rect.height;

        const float halfW = rect.width * 0.5f;
        const float halfH = rect.height * 0.5f;
        const float r = std::max(0.0f, style.radius);

        quad_render::RoundedQuad quad{};

        // [0] Top-Left
        quad.vertices[0] = { x0, y0, style.z, -1.0f, -1.0f, halfW, halfH, r, style.colors[0] };
        // [1] Bottom-Left
        quad.vertices[1] = { x0, y1, style.z, -1.0f,  1.0f, halfW, halfH, r, style.colors[1] };
        // [2] Bottom-Right
        quad.vertices[2] = { x1, y1, style.z,  1.0f,  1.0f, halfW, halfH, r, style.colors[2] };
        // [3] Top-Right
        quad.vertices[3] = { x1, y0, style.z,  1.0f, -1.0f, halfW, halfH, r, style.colors[3] };

        outBatch.push_back(quad);
    }

    void generateBorderedRect(
            const Rect& rect,
            const QuadStyle& fillStyle,
            uint32_t borderColor,
            float borderWidth,
            std::vector<quad_render::RoundedQuad>& outBatch
    ) {
        if (rect.width <= 0.0f || rect.height <= 0.0f) return;

        if (borderWidth <= 0.0f) {
            generateRect(rect, fillStyle, outBatch);
            return;
        }

        const float maxBorder = std::min(rect.width, rect.height) * 0.5f;
        const float bw = std::min(borderWidth, maxBorder);

        generateRect(rect, QuadStyle::solid(borderColor, fillStyle.radius, fillStyle.z), outBatch);

        Rect innerRect{
                rect.x + bw,
                rect.y + bw,
                rect.width - bw * 2.0f,
                rect.height - bw * 2.0f
        };

        if (innerRect.width > 0.0f && innerRect.height > 0.0f) {
            QuadStyle innerStyle = fillStyle;
            innerStyle.radius = std::max(0.0f, fillStyle.radius - bw);
            generateRect(innerRect, innerStyle, outBatch);
        }
    }

}