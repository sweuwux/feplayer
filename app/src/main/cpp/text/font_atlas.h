#pragma once
#include <GLES3/gl3.h>
#include "ft2build.h"
#include FT_FREETYPE_H

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace font_atlas {

    struct GlyphMetrics {
        float advance;          // Горизонтальный сдвиг до следующего символа в базовых пикселях
        float bearingX;         // Смещение от курсора до левого края глифа
        float bearingY;         // Смещение от базовой линии до верхнего края глифа
        float width;            // Ширина глифа
        float height;           // Высота глифа
        float u0, v0, u1, v1;   // Координаты в текстуре атласа
    };

    class FontAtlas {
    public:
        FontAtlas() = default;
        ~FontAtlas();

        // Загрузка шрифта из памяти
        bool loadFromMemory(const uint8_t* data, size_t size, int basePixelSize = 48, int atlasDim = 1024);

        // Загрузка шрифта из файла
        bool loadFromFile(const char* filePath, int basePixelSize = 48, int atlasDim = 1024);

        void release();

        // Возвращает метрики символа, если его еще нет в атласе, добавляет
        const GlyphMetrics* getGlyph(uint32_t codepoint);

        // Возвращает расстояние между символами
        float getKerning(uint32_t leftCodepoint, uint32_t rightCodepoint) const;

        GLuint getTextureId() const { return textureId; }
        int getBaseSize() const { return baseSize; }
        float getLineHeight() const { return lineHeight; }
        float getAscender() const { return ascender; }
        float getDescender() const { return descender; }
        float getPxRange() const { return static_cast<float>(sdfSpread * 2); }

    private:
        bool initInternal(int basePixelSize, int atlasDim);
        const GlyphMetrics* rasterizeGlyph(uint32_t codepoint);

        FT_Library ftLibrary = nullptr;
        FT_Face ftFace = nullptr;
        FT_Face ftFallbackFace = nullptr;
        std::vector<uint8_t> fontBuffer;

        GLuint textureId = 0;
        int atlasSize = 1024;
        int baseSize = 48;
        int sdfSpread = 8;

        int cursorX = 2;
        int cursorY = 2;
        int currentRowHeight = 0;

        float lineHeight = 0.0f;
        float ascender = 0.0f;
        float descender = 0.0f;

        std::unordered_map<uint32_t, GlyphMetrics> glyphs;
    };

}