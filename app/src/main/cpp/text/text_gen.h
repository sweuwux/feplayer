#pragma once
#include "font_atlas.h"
#include "text_render.h"
#include <string_view>
#include <vector>
#include <cstdint>

namespace text_gen {

struct TextStyle {
    float pixelSize = 32.0f;
    uint32_t color = 0xFFFFFFFF;
    float z = 0.0f;
    float maxWidth = 0.0f;         // Максимальная ширина блока для переноса слов (0=без)
    float lineSpacing = 1.15f;
    float letterSpacing = 0.0f;
};

// Резервирует место и добавляет квады текста в общий батч
void generate2D(
        font_atlas::FontAtlas& atlas,
        std::string_view utf8Text,
        float startX,
        float startY,
        const TextStyle& style,
        std::vector<text_render::GlyphQuad>& outBatch
);

}