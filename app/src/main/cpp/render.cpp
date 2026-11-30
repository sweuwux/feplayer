#include "render.h"
#include "bridge.h"
#include "update.h"
#include "files.h"
#include "text/font_atlas.h"
#include "text/text_render.h"
#include "text/text_gen.h"
#include "quads/quad_render.h"
#include "quads/quad_gen.h"

#include <GLES3/gl3.h>
#include <android/log.h>
#include <vector>
#include <string_view>
#include <array>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FePlayerRender", __VA_ARGS__)

namespace render {

    namespace {
        font_atlas::FontAtlas mainFont;
        std::vector<quad_render::RoundedQuad> uiBatch;
        std::vector<text_render::GlyphQuad> textBatch;
        std::array<float, 16> orthoMatrix{};

        int screenWidth = 1080;
        int screenHeight = 1920;
        bool permissionAsked = false;

        void updateOrthoMatrix(int width, int height) {
            float l = 0.0f;
            float r = static_cast<float>(width);
            float b = static_cast<float>(height);
            float t = 0.0f;
            float n = -1.0f;
            float f = 1.0f;

            orthoMatrix.fill(0.0f);
            orthoMatrix.at(0) = 2.0f / (r - l);
            orthoMatrix.at(5) = 2.0f / (t - b);
            orthoMatrix.at(10) = -2.0f / (f - n);
            orthoMatrix.at(12) = -(r + l) / (r - l);
            orthoMatrix.at(13) = -(t + b) / (t - b);
            orthoMatrix.at(14) = -(f + n) / (f - n);
            orthoMatrix.at(15) = 1.0f;
        }

        bool loadFontFromAssets(const char *assetPath, font_atlas::FontAtlas &outAtlas) {
            AAssetManager *mgr = bridge::getAssetManager();
            if (!mgr) {
                LOGE("AssetManager is null");
                return false;
            }

            AAsset *asset = AAssetManager_open(mgr, assetPath, AASSET_MODE_BUFFER);
            if (!asset) {
                LOGE("Failed to open asset: %s", assetPath);
                return false;
            }

            const void *data = AAsset_getBuffer(asset);
            off_t length = AAsset_getLength(asset);

            bool ok = false;
            if (data && length > 0) {
                ok = outAtlas.loadFromMemory(
                        static_cast<const uint8_t *>(data),
                        static_cast<size_t>(length), 48, 1024
                );
            }

            AAsset_close(asset);
            return ok;
        }

        void drawCard(
                float x,
                float y,
                float width,
                float height,
                bool isDir,
                std::string_view title,
                const text_gen::TextStyle &folderStyle,
                const text_gen::TextStyle &fileStyle
        ) {
            quad_gen::Rect cardRect{x, y, width, height};
            auto cardBg = isDir ?
            quad_gen::QuadStyle::verticalGradient(0xFF332922, 0xFF241D18, 20.0f)
            :
            quad_gen::QuadStyle::verticalGradient(
                0xFF26211E, 0xFF1C1816,
                20.0f
            );

            quad_gen::generateBorderedRect(cardRect, cardBg, 0xFF423832, 2.0f, uiBatch);

            if (isDir) {
                text_gen::generate2D(
                        mainFont, "[DIR]", x + 28.0f, y + 30.0f, folderStyle,
                        textBatch
                );
                text_gen::generate2D(
                        mainFont, title, x + 135.0f, y + 30.0f, folderStyle,
                        textBatch
                );
            } else {
                text_gen::generate2D(mainFont, title, x + 28.0f, y + 30.0f, fileStyle, textBatch);
            }
        }
    }

    void init() {
        glClearColor(0.08f, 0.09f, 0.11f, 1.0f);

        quad_render::init(2048);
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

        uiBatch.clear();
        textBatch.clear();

        auto insets = bridge::getScreenInsets();
        const float marginX = static_cast<float>(insets.left + 32);
        const float marginY = static_cast<float>(insets.top + 50);
        const float contentWidth = static_cast<float>(screenWidth - insets.left - insets.right -
                                                      64);

        const float listStartY = marginY + 85.0f;
        float cursorY = listStartY - update::getScrollY();

        if (!bridge::hasStoragePermission()) {
            if (!permissionAsked) {
                bridge::requestStoragePermission();
                permissionAsked = true;
            }

            quad_gen::Rect warnBox{marginX, listStartY, contentWidth, 140.0f};
            quad_gen::generateBorderedRect(
                    warnBox,
                    quad_gen::QuadStyle::solid(0xFF202038, 24.0f),
                    0xFF454580,
                    2.0f,
                    uiBatch
            );

            text_gen::TextStyle warnStyle{};
            warnStyle.pixelSize = 32.0f;
            warnStyle.color = 0xFF8080FF;
            warnStyle.maxWidth = contentWidth - 48.0f;
            text_gen::generate2D(
                    mainFont,
                    "Waiting for All Files Access permission...",
                    marginX + 24.0f, listStartY + 36.0f, warnStyle, textBatch
            );
        } else {
            const float cardH = 100.0f;
            const float cardGap = 16.0f;
            const float step = cardH + cardGap;

            text_gen::TextStyle folderTextStyle{};
            folderTextStyle.pixelSize = 34.0f;
            folderTextStyle.color = 0xFF64DCFF;

            text_gen::TextStyle fileTextStyle{};
            fileTextStyle.pixelSize = 34.0f;
            fileTextStyle.color = 0xFFEBE1DC;

            if (update::hasParentDir()) {
                if (cursorY + cardH >= listStartY &&
                    cursorY <= static_cast<float>(screenHeight)) {
                    drawCard(
                            marginX, cursorY, contentWidth, cardH, true, "..",
                            folderTextStyle, fileTextStyle
                    );
                }
                cursorY += step;
            }

            const auto entries = files::getEntries();

            for (size_t i = 0; i < entries.size(); i++) {
                if (cursorY > static_cast<float>(screenHeight)) break;

                const auto &entry = entries[i];

                if (cursorY + cardH >= listStartY) {
                    drawCard(
                            marginX,
                            cursorY,
                            contentWidth,
                            cardH,
                            entry.isDir,
                            files::getEntryName(i),
                            folderTextStyle,
                            fileTextStyle
                    );
                }

                cursorY += step;
            }
        }

        quad_gen::generateRect(
                {0.0f, 0.0f, static_cast<float>(screenWidth), listStartY - 8.0f},
                quad_gen::QuadStyle::solid(0xFF1C1714, 0.0f),
                uiBatch
        );

        text_gen::TextStyle headerStyle{};
        headerStyle.pixelSize = 44.0f;
        headerStyle.color = 0xFFFFFFFF;
        text_gen::generate2D(
                mainFont, update::getCurrentPath(), marginX, marginY, headerStyle,
                textBatch
        );

        quad_render::renderQuadBatch(uiBatch, orthoMatrix.data());
        text_render::renderGlyphBatch(
                textBatch, mainFont.getTextureId(), orthoMatrix.data(),
                mainFont.getPxRange()
        );
    }

    void release() {
        text_render::release();
        quad_render::release();
        mainFont.release();
    }

}
