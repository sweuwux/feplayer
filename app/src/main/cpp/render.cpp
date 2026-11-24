#include "render.h"
#include "bridge.h"
#include "font_atlas.h"
#include "text_render.h"
#include "text_gen.h"

#include <GLES3/gl3.h>
#include <android/log.h>
#include <vector>
#include <string>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FePlayerRender", __VA_ARGS__)

namespace render {

    namespace {
        font_atlas::FontAtlas mainFont;
        std::vector<text_render::GlyphQuad> textBatch;
        float orthoMatrix[16] = {};
        int screenWidth = 1080;
        int screenHeight = 1920;

        void updateOrthoMatrix(int width, int height) {
            float l = 0.0f;
            float r = static_cast<float>(width);
            float b = static_cast<float>(height);
            float t = 0.0f;
            float n = -1.0f;
            float f = 1.0f;

            for (int i = 0; i < 16; ++i) orthoMatrix[i] = 0.0f;

            orthoMatrix[0]  = 2.0f / (r - l);
            orthoMatrix[5]  = 2.0f / (t - b);
            orthoMatrix[10] = -2.0f / (f - n);
            orthoMatrix[12] = -(r + l) / (r - l);
            orthoMatrix[13] = -(t + b) / (t - b);
            orthoMatrix[14] = -(f + n) / (f - n);
            orthoMatrix[15] = 1.0f;
        }

        bool loadFontFromAssets(const char* assetPath, font_atlas::FontAtlas& outAtlas) {
            AAssetManager* mgr = bridge::getAssetManager();
            if (!mgr) {
                LOGE("AssetManager is null");
                return false;
            }

            AAsset* asset = AAssetManager_open(mgr, assetPath, AASSET_MODE_BUFFER);
            if (!asset) {
                LOGE("Failed to open asset: %s", assetPath);
                return false;
            }

            const void* data = AAsset_getBuffer(asset);
            off_t length = AAsset_getLength(asset);

            bool ok = false;
            if (data && length > 0) {
                ok = outAtlas.loadFromMemory(static_cast<const uint8_t*>(data), static_cast<size_t>(length), 48, 1024);
            }

            AAsset_close(asset);
            return ok;
        }
    }

    void init() {
        glClearColor(0.08f, 0.06f, 0.06f, 1.0f);

        text_render::init(8192);
        loadFontFromAssets("fonts/DejaVuSans.ttf", mainFont);
    }

    void resize(int width, int height) {
        screenWidth = width;
        screenHeight = height;
        glViewport(0, 0, width, height);
        updateOrthoMatrix(width, height);
    }

    void draw() {
        glClear(GL_COLOR_BUFFER_BIT);

        textBatch.clear();

        auto insets = bridge::getScreenInsets();
        float marginX = static_cast<float>(insets.left + 32);
        float startY = static_cast<float>(insets.top + 32);
        float contentWidth = static_cast<float>(screenWidth - insets.left - insets.right - 64);

        text_gen::TextStyle titleStyle{};
        titleStyle.pixelSize = 72.0f;
        titleStyle.color = 0xEF0000FF;
        titleStyle.maxWidth = contentWidth;
        text_gen::generate2D(mainFont, "FePlayer", marginX, startY, titleStyle, textBatch);

        text_render::renderGlyphBatch(
                textBatch,
                mainFont.getTextureId(),
                orthoMatrix,
                mainFont.getPxRange()
        );
    }

    void release() {
        text_render::release();
        mainFont.release();
    }

}