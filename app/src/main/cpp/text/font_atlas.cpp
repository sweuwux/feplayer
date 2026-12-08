#include "font_atlas.h"
#include FT_MODULE_H
#include <fstream>
#include <algorithm>
#include <android/log.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FePlayerFont", __VA_ARGS__)

namespace font_atlas {

    FontAtlas::~FontAtlas() {
        release();
    }

    bool FontAtlas::loadFromFile(const char* filePath, int basePixelSize, int atlasDim) {
        std::ifstream file(filePath, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            LOGE("Failed to open font file: %s", filePath);
            return false;
        }

        std::streamsize size = file.tellg();
        file.seekg(0, std::ios::beg);

        std::vector<uint8_t> buffer(size);
        if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
            LOGE("Failed to read font file: %s", filePath);
            return false;
        }

        return loadFromMemory(buffer.data(), buffer.size(), basePixelSize, atlasDim);
    }

    bool FontAtlas::loadFromMemory(const uint8_t* data, size_t size, int basePixelSize, int atlasDim) {
        release();

        if (!data || size == 0) {
            LOGE("Empty font data buffer");
            return false;
        }

        fontBuffer.assign(data, data + size);

        if (FT_Init_FreeType(&ftLibrary)) {
            LOGE("Failed to initialize FreeType library");
            return false;
        }

        FT_Property_Set(ftLibrary, "sdf", "spread", &sdfSpread);

        if (FT_New_Memory_Face(ftLibrary, fontBuffer.data(), static_cast<FT_Long>(fontBuffer.size()), 0, &ftFace)) {
            LOGE("Failed to load font face from memory");
            release();
            return false;
        }

        return initInternal(basePixelSize, atlasDim);
    }

    bool FontAtlas::initInternal(int basePixelSize, int atlasDim) {
        baseSize = basePixelSize;
        atlasSize = atlasDim;

        FT_Select_Charmap(ftFace, FT_ENCODING_UNICODE);
        FT_Set_Pixel_Sizes(ftFace, 0, baseSize);

        const char* fallbacks[] = {
                "/system/fonts/NotoSansCJK-Regular.ttc",
                "/system/fonts/NotoSansJP-Regular.otf",
                "/system/fonts/DroidSansFallback.ttf"
        };
        for (const char* path : fallbacks) {
            if (FT_New_Face(ftLibrary, path, 0, &ftFallbackFace) == 0) {
                FT_Select_Charmap(ftFallbackFace, FT_ENCODING_UNICODE);
                FT_Set_Pixel_Sizes(ftFallbackFace, 0, baseSize);
                break;
            }
        }

        // Метрики шрифта в пикселях (FreeType хранит их в формате 26.6 fixed-point, поэтому >> 6)
        ascender = static_cast<float>(ftFace->size->metrics.ascender >> 6);
        descender = static_cast<float>(ftFace->size->metrics.descender >> 6);
        lineHeight = static_cast<float>(ftFace->size->metrics.height >> 6);

        glGenTextures(1, &textureId);
        glBindTexture(GL_TEXTURE_2D, textureId);

        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, atlasSize, atlasSize, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);

        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glBindTexture(GL_TEXTURE_2D, 0);

        cursorX = 2;
        cursorY = 2;
        currentRowHeight = 0;

        return true;
    }

    const GlyphMetrics* FontAtlas::getGlyph(uint32_t codepoint) {
        auto it = glyphs.find(codepoint);
        if (it != glyphs.end()) {
            return &it->second;
        }
        return rasterizeGlyph(codepoint);
    }

    const GlyphMetrics* FontAtlas::rasterizeGlyph(uint32_t codepoint) {
        if (!ftFace || !textureId) return nullptr;

        FT_Face targetFace = ftFace;
        FT_UInt glyphIndex = FT_Get_Char_Index(ftFace, codepoint);

        if (glyphIndex == 0 && ftFallbackFace) {
            FT_UInt fbIndex = FT_Get_Char_Index(ftFallbackFace, codepoint);
            if (fbIndex != 0) {
                targetFace = ftFallbackFace;
                glyphIndex = fbIndex;
            }
        }

        if (glyphIndex == 0 && codepoint != '?') {
            glyphIndex = FT_Get_Char_Index(ftFace, '?');
        }
        if (FT_Load_Glyph(targetFace, glyphIndex, FT_LOAD_DEFAULT)) {
            LOGE("Failed to load glyph for codepoint: U+%04X", codepoint);
            return nullptr;
        }
        if (FT_Render_Glyph(targetFace->glyph, FT_RENDER_MODE_SDF)) {
            LOGE("Failed to render SDF glyph for codepoint: U+%04X", codepoint);
            return nullptr;
        }

        FT_GlyphSlot slot = targetFace->glyph;
        int bmpW = static_cast<int>(slot->bitmap.width);
        int bmpH = static_cast<int>(slot->bitmap.rows);

        const int padding = 2;

        if (cursorX + bmpW + padding >= atlasSize) {
            cursorX = 2;
            cursorY += currentRowHeight + padding;
            currentRowHeight = 0;
        }

        if (cursorY + bmpH + padding >= atlasSize) {
            LOGE("SDF atlas overflow (%dx%d)", atlasSize, atlasSize);
            return nullptr;
        }

        if (bmpW > 0 && bmpH > 0 && slot->bitmap.buffer != nullptr) {
            glBindTexture(GL_TEXTURE_2D, textureId);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexSubImage2D(
                    GL_TEXTURE_2D,
                    0,
                    cursorX,
                    cursorY,
                    bmpW,
                    bmpH,
                    GL_RED,
                    GL_UNSIGNED_BYTE,
                    slot->bitmap.buffer
            );
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        float invAtlas = 1.0f / static_cast<float>(atlasSize);

        GlyphMetrics metrics{};
        metrics.advance = static_cast<float>(slot->advance.x >> 6);
        metrics.bearingX = static_cast<float>(slot->bitmap_left);
        metrics.bearingY = static_cast<float>(slot->bitmap_top);
        metrics.width = static_cast<float>(bmpW);
        metrics.height = static_cast<float>(bmpH);

        metrics.u0 = static_cast<float>(cursorX) * invAtlas;
        metrics.v0 = static_cast<float>(cursorY) * invAtlas;
        metrics.u1 = static_cast<float>(cursorX + bmpW) * invAtlas;
        metrics.v1 = static_cast<float>(cursorY + bmpH) * invAtlas;

        cursorX += bmpW + padding;
        currentRowHeight = std::max(currentRowHeight, bmpH);

        auto [insertedIt, _] = glyphs.emplace(codepoint, metrics);
        return &insertedIt->second;
    }

    float FontAtlas::getKerning(uint32_t leftCodepoint, uint32_t rightCodepoint) const {
        if (!ftFace || !FT_HAS_KERNING(ftFace)) return 0.0f;

        FT_UInt leftIdx = FT_Get_Char_Index(ftFace, leftCodepoint);
        FT_UInt rightIdx = FT_Get_Char_Index(ftFace, rightCodepoint);
        if (leftIdx == 0 || rightIdx == 0) return 0.0f;

        FT_Vector delta;
        FT_Get_Kerning(ftFace, leftIdx, rightIdx, FT_KERNING_DEFAULT, &delta);
        return static_cast<float>(delta.x >> 6);
    }

    void FontAtlas::release() {
        glyphs.clear();
        if (textureId) {
            glDeleteTextures(1, &textureId);
            textureId = 0;
        }
        if (ftFallbackFace) {
            FT_Done_Face(ftFallbackFace);
            ftFallbackFace = nullptr;
        }
        if (ftFace) {
            FT_Done_Face(ftFace);
            ftFace = nullptr;
        }
        if (ftLibrary) {
            FT_Done_FreeType(ftLibrary);
            ftLibrary = nullptr;
        }
        fontBuffer.clear();
    }

}