#include "render.h"
#include "bridge.h"
#include "text/font_atlas.h"
#include "text/text_render.h"
#include "text/text_gen.h"
#include "quads/quad_render.h"
#include "quads/quad_gen.h"

#include <GLES3/gl3.h>
#include <android/log.h>
#include <filesystem>
#include <vector>
#include <string>
#include <array>
#include <algorithm>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FePlayerRender", __VA_ARGS__)

namespace fs = std::filesystem;

namespace render {

    namespace {
        struct FileItem {
            std::string name;
            bool isDirectory = false;
        };

        font_atlas::FontAtlas mainFont;
        std::vector<quad_render::RoundedQuad> uiBatch;
        std::vector<text_render::GlyphQuad> textBatch;
        std::array<float, 16> orthoMatrix{};

        int screenWidth = 1080;
        int screenHeight = 1920;

        std::vector<FileItem> sdcardItems;
        bool hasScanned = false;
        bool permissionAsked = false;

        void updateOrthoMatrix(int width, int height) {
            float l = 0.0f;
            float r = static_cast<float>(width);
            float b = static_cast<float>(height);
            float t = 0.0f;
            float n = -1.0f;
            float f = 1.0f;

            orthoMatrix.fill(0.0f);
            orthoMatrix.at(0)  = 2.0f / (r - l);
            orthoMatrix.at(5)  = 2.0f / (t - b);
            orthoMatrix.at(10) = -2.0f / (f - n);
            orthoMatrix.at(12) = -(r + l) / (r - l);
            orthoMatrix.at(13) = -(t + b) / (t - b);
            orthoMatrix.at(14) = -(f + n) / (f - n);
            orthoMatrix.at(15) = 1.0f;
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

        void scanDirectory(const char* path) {
            sdcardItems.clear();

            std::error_code ec;
            fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
            if (ec) {
                LOGE("Failed to scan %s: %s", path, ec.message().c_str());
                return;
            }

            for (const auto& entry : it) {
                std::error_code entryEc;
                bool isDir = entry.is_directory(entryEc);
                std::string filename = entry.path().filename().string();

                if (!filename.empty()) {
                    sdcardItems.push_back({ std::move(filename), isDir });
                }
            }

            std::sort(sdcardItems.begin(), sdcardItems.end(), [](const FileItem& a, const FileItem& b) {
                if (a.isDirectory != b.isDirectory) {
                    return a.isDirectory > b.isDirectory;
                }
                return a.name < b.name;
            });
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
        float marginX = static_cast<float>(insets.left + 32);
        float cursorY = static_cast<float>(insets.top + 32);
        float contentWidth = static_cast<float>(screenWidth - insets.left - insets.right - 64);

        text_gen::TextStyle headerStyle{};
        headerStyle.pixelSize = 56.0f;
        headerStyle.color = 0xFFFFDC64;
        text_gen::generate2D(mainFont, "/sdcard/", marginX, cursorY, headerStyle, textBatch);
        cursorY += 85.0f;

        if (!bridge::hasStoragePermission()) {
            if (!permissionAsked) {
                bridge::requestStoragePermission();
                permissionAsked = true;
            }

            quad_gen::Rect warnBox{ marginX, cursorY, contentWidth, 140.0f };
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
            text_gen::generate2D(mainFont, "Waiting for All Files Access permission...", marginX + 24.0f, cursorY + 36.0f, warnStyle, textBatch);
        } else {
            if (!hasScanned) {
                scanDirectory("/sdcard/");
                hasScanned = true;
            }

            const float cardHeight = 100.0f;
            const float cardGap = 16.0f;

            text_gen::TextStyle folderTextStyle{};
            folderTextStyle.pixelSize = 34.0f;
            folderTextStyle.color = 0xFF64DCFF;

            text_gen::TextStyle fileTextStyle{};
            fileTextStyle.pixelSize = 34.0f;
            fileTextStyle.color = 0xFFEBE1DC;

            for (const auto& item : sdcardItems) {
                if (cursorY > static_cast<float>(screenHeight)) break;

                quad_gen::Rect cardRect{ marginX, cursorY, contentWidth, cardHeight };

                auto cardBg = item.isDirectory
                              ? quad_gen::QuadStyle::verticalGradient(0xFF332922, 0xFF241D18, 20.0f)
                              : quad_gen::QuadStyle::verticalGradient(0xFF26211E, 0xFF1C1816, 20.0f);

                quad_gen::generateBorderedRect(cardRect, cardBg, 0xFF423832, 2.0f, uiBatch);

                std::string label = (item.isDirectory ? "[DIR]  " : "       ") + item.name;
                text_gen::generate2D(
                        mainFont,
                        label,
                        marginX + 28.0f,
                        cursorY + 30.0f,
                        item.isDirectory ? folderTextStyle : fileTextStyle,
                        textBatch
                );

                cursorY += cardHeight + cardGap;
            }
        }

        quad_render::renderQuadBatch(uiBatch, orthoMatrix.data());
        text_render::renderGlyphBatch(textBatch, mainFont.getTextureId(), orthoMatrix.data(), mainFont.getPxRange());
    }

    void release() {
        text_render::release();
        quad_render::release();
        mainFont.release();
    }

}