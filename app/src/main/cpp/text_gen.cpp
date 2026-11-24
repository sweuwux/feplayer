#include "text_gen.h"
#include <cmath>

namespace text_gen {

    namespace {
        uint32_t nextCodepoint(std::string_view str, size_t& index) {
            if (index >= str.size()) return 0;

            uint8_t c0 = static_cast<uint8_t>(str[index++]);
            if (c0 < 0x80) {
                return c0;
            }

            if ((c0 & 0xE0) == 0xC0 && index < str.size()) {
                uint8_t c1 = static_cast<uint8_t>(str[index++]);
                return ((c0 & 0x1F) << 6) | (c1 & 0x3F);
            }

            if ((c0 & 0xF0) == 0xE0 && index + 1 < str.size()) {
                uint8_t c1 = static_cast<uint8_t>(str[index++]);
                uint8_t c2 = static_cast<uint8_t>(str[index++]);
                return ((c0 & 0x0F) << 12) | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
            }

            if ((c0 & 0xF8) == 0xF0 && index + 2 < str.size()) {
                uint8_t c1 = static_cast<uint8_t>(str[index++]);
                uint8_t c2 = static_cast<uint8_t>(str[index++]);
                uint8_t c3 = static_cast<uint8_t>(str[index++]);
                return ((c0 & 0x07) << 18) | ((c1 & 0x3F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
            }

            return 0xFFFD; // fallback
        }

        float measureWordWidth(
                font_atlas::FontAtlas& atlas,
                std::string_view str,
                size_t startIndex,
                float scale,
                float letterSpacing
        ) {
            float width = 0.0f;
            uint32_t prevCp = 0;
            size_t idx = startIndex;

            while (idx < str.size()) {
                uint32_t cp = nextCodepoint(str, idx);
                if (cp == ' ' || cp == '\n' || cp == '\r' || cp == '\t') break;

                const auto* g = atlas.getGlyph(cp);
                if (g) {
                    if (prevCp != 0) {
                        width += atlas.getKerning(prevCp, cp) * scale;
                    }
                    width += g->advance * scale + letterSpacing;
                    prevCp = cp;
                }
            }
            return width;
        }
    }

    void generate2D(
            font_atlas::FontAtlas& atlas,
            std::string_view utf8Text,
            float startX,
            float startY,
            const TextStyle& style,
            std::vector<text_render::GlyphQuad>& outBatch
    ) {
        if (utf8Text.empty() || atlas.getBaseSize() <= 0) return;

        outBatch.reserve(outBatch.size() + utf8Text.size());

        const float scale = style.pixelSize / static_cast<float>(atlas.getBaseSize());
        const float lineAdvance = atlas.getLineHeight() * scale * style.lineSpacing;

        float penX = startX;
        float baselineY = startY + atlas.getAscender() * scale;

        uint32_t prevCodepoint = 0;
        size_t i = 0;

        while (i < utf8Text.size()) {
            size_t currentTokenStart = i;
            uint32_t cp = nextCodepoint(utf8Text, i);

            if (cp == '\r') continue;

            if (cp == '\n') {
                penX = startX;
                baselineY += lineAdvance;
                prevCodepoint = 0;
                continue;
            }

            if (cp == '\t') {
                const auto* spaceGlyph = atlas.getGlyph(' ');
                float spaceAdv = spaceGlyph ? spaceGlyph->advance * scale : style.pixelSize * 0.5f;
                penX += spaceAdv * 4.0f;
                prevCodepoint = 0;
                continue;
            }

            if (style.maxWidth > 0.0f && cp != ' ' && (prevCodepoint == ' ' || prevCodepoint == 0)) {
                float wordWidth = measureWordWidth(atlas, utf8Text, currentTokenStart, scale, style.letterSpacing);
                if (penX > startX && (penX - startX + wordWidth) > style.maxWidth) {
                    penX = startX;
                    baselineY += lineAdvance;
                    prevCodepoint = 0;
                }
            }

            const auto* glyph = atlas.getGlyph(cp);
            if (!glyph) continue;

            if (prevCodepoint != 0) {
                penX += atlas.getKerning(prevCodepoint, cp) * scale;
            }

            if (glyph->width > 0.0f && glyph->height > 0.0f) {
                float x0 = penX + glyph->bearingX * scale;
                float y0 = baselineY - glyph->bearingY * scale;
                float x1 = x0 + glyph->width * scale;
                float y1 = y0 + glyph->height * scale;

                text_render::GlyphQuad quad{};
                quad.vertices[0] = { x0, y0, style.z, glyph->u0, glyph->v0, style.color };
                quad.vertices[1] = { x0, y1, style.z, glyph->u0, glyph->v1, style.color };
                quad.vertices[2] = { x1, y1, style.z, glyph->u1, glyph->v1, style.color };
                quad.vertices[3] = { x1, y0, style.z, glyph->u1, glyph->v0, style.color };
                outBatch.push_back(quad);
            }

            penX += glyph->advance * scale + style.letterSpacing;
            prevCodepoint = cp;
        }
    }

}