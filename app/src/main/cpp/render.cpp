#include "render.h"
#include "bridge.h"
#include "update.h"
#include "audio/player.h"
#include "text/font_atlas.h"
#include "text/text_render.h"
#include "text/text_gen.h"
#include "quads/quad_render.h"
#include "quads/quad_gen.h"

#include <GLES3/gl3.h>
#include <vector>
#include <string>
#include <string_view>
#include <array>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <atomic>

#include <fileref.h>
#include <tpropertymap.h>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <thread>
#include <condition_variable>

namespace render {

    namespace {
        font_atlas::FontAtlas mainFont;
        std::vector<quad_render::RoundedQuad> uiBatch;
        std::vector<text_render::GlyphQuad> textBatch;
        std::array<float, 16> orthoMatrix{};

        int screenWidth = 1080;
        int screenHeight = 1920;
        bool permissionAsked = false;

        GLuint coverTex = 0;
        const uint8_t* lastCoverPtr = nullptr;
        uint32_t coverBgColor = 0xFF1C1C22;

        GLuint texProg = 0;
        GLuint texVao = 0;
        GLuint texVbo = 0;
        GLint uTexProj = -1;
        GLint uTexSampler = -1;
        GLint uTexHalf = -1;
        GLint uTexRad = -1;

        const char* texVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec2 aLocal;
uniform mat4 uProj;
out vec2 vUv;
out vec2 vLocal;
void main() {
    gl_Position = uProj * vec4(aPos, 0.0, 1.0);
    vUv = aUv;
    vLocal = aLocal;
})";

        const char* texFs = R"(#version 300 es
precision mediump float;
in vec2 vUv;
in vec2 vLocal;
uniform sampler2D uTex;
uniform vec2 uHalf;
uniform float uRad;
out vec4 fragColor;
void main() {
    vec2 q = abs(vLocal) - (uHalf - vec2(uRad));
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - uRad;
    float a = 1.0 - smoothstep(-1.0, 1.0, d);
    if (a <= 0.001) discard;
    vec4 c = texture(uTex, vUv);
    fragColor = vec4(c.rgb, c.a * a);
})";
        struct PendingThumb {
            std::string path;
            bridge::Image img;
        };

        std::unordered_map<std::string, GLuint> thumbCache;
        std::unordered_set<std::string> thumbRequested;
        std::vector<std::string> thumbQueue;
        std::mutex thumbMutex;
        std::condition_variable thumbCv;
        std::thread thumbThread;
        std::atomic<bool> stopThumbThread{false};
        std::vector<PendingThumb> readyThumbs;
        std::vector<PendingThumb> pendingDestroyThumbs;

        void thumbWorkerLoop() {
            while (!stopThumbThread.load(std::memory_order_acquire)) {
                std::string path;
                {
                    std::unique_lock<std::mutex> lock(thumbMutex);
                    thumbCv.wait(lock, [] {
                        return stopThumbThread.load(std::memory_order_acquire) || !thumbQueue.empty();
                    });
                    if (stopThumbThread.load(std::memory_order_acquire)) break;
                    path = std::move(thumbQueue.back());
                    thumbQueue.pop_back();
                }

                TagLib::FileRef ref(path.c_str(), false);
                if (ref.isNull() || !ref.file()) continue;
                auto pics = ref.complexProperties("PICTURE");
                if (pics.isEmpty()) continue;
                auto it = pics.front().find("data");
                if (it == pics.front().end()) continue;

                TagLib::ByteVector pic = it->second.toByteVector();
                const auto* ptr = reinterpret_cast<const uint8_t*>(pic.data());
                auto decoded = bridge::decodeImage({ptr, static_cast<size_t>(pic.size())});
                if (!decoded.rgba.empty()) {
                    std::lock_guard<std::mutex> lock(thumbMutex);
                    readyThumbs.push_back({std::move(path), std::move(decoded)});
                }
            }
        }

        void uploadReadyThumbs() {
            std::vector<PendingThumb> batch;
            {
                std::lock_guard<std::mutex> lock(thumbMutex);
                if (readyThumbs.empty()) return;
                batch.swap(readyThumbs);
            }
            for (auto &item : batch) {
                if (item.img.rgba.empty() || item.img.width <= 0 || item.img.height <= 0) continue;
                GLuint tex = 0;
                glGenTextures(1, &tex);
                glBindTexture(GL_TEXTURE_2D, tex);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, item.img.width, item.img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, item.img.rgba.data());
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glBindTexture(GL_TEXTURE_2D, 0);
                thumbCache[item.path] = tex;
            }
        }

        GLuint getOrRequestThumb(const std::string& path) {
            if (auto it = thumbCache.find(path); it != thumbCache.end()) {
                return it->second;
            }
            if (thumbRequested.insert(path).second) {
                {
                    std::lock_guard<std::mutex> lock(thumbMutex);
                    thumbQueue.push_back(path);
                }
                thumbCv.notify_one();
            }
            return 0;
        }

        float unit() { return static_cast<float>(screenWidth) / 1080.0f; }

        uint32_t withAlpha(uint32_t color, float alpha) {
            uint32_t a = static_cast<uint32_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
            return (color & 0x00FFFFFFu) | (a << 24);
        }

        void flushPass() {
            if (!uiBatch.empty()) {
                quad_render::renderQuadBatch(uiBatch, orthoMatrix.data());
                uiBatch.clear();
            }
            if (!textBatch.empty()) {
                text_render::renderGlyphBatch(textBatch, mainFont.getTextureId(), orthoMatrix.data(), mainFont.getPxRange());
                textBatch.clear();
            }
        }

        void setScissor(float x, float y, float w, float h) {
            int sx = std::max(0, static_cast<int>(x));
            int sw = std::max(0, static_cast<int>(w));
            int sh = std::max(0, static_cast<int>(h));
            int sy = std::max(0, screenHeight - static_cast<int>(y + h));
            glScissor(sx, sy, sw, sh);
        }

        void syncCoverTexture() {
            const auto& img = update::getCoverImage();
            const uint8_t* ptr = img.rgba.empty() ? nullptr : img.rgba.data();
            if (ptr == lastCoverPtr) return;
            lastCoverPtr = ptr;

            if (!ptr || img.width <= 0 || img.height <= 0) {
                if (coverTex) { glDeleteTextures(1, &coverTex); coverTex = 0; }
                coverBgColor = 0xFF1C1C22;
                return;
            }

            coverBgColor = img.avgColor;
            if (!coverTex) glGenTextures(1, &coverTex);

            glBindTexture(GL_TEXTURE_2D, coverTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width, img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, ptr);

            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        void drawTextureRounded(GLuint texId, float x, float y, float size, float radius) {
            flushPass();
            const float hw = size * 0.5f;
            const float verts[36] = {
                    x,        y,        0.0f, 0.0f, -hw, -hw,
                    x,        y + size, 0.0f, 1.0f, -hw,  hw,
                    x + size, y + size, 1.0f, 1.0f,  hw,  hw,
                    x,        y,        0.0f, 0.0f, -hw, -hw,
                    x + size, y + size, 1.0f, 1.0f,  hw,  hw,
                    x + size, y,        1.0f, 0.0f,  hw, -hw
            };

            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glUseProgram(texProg);
            glUniformMatrix4fv(uTexProj, 1, GL_FALSE, orthoMatrix.data());
            glUniform2f(uTexHalf, hw, hw);
            glUniform1f(uTexRad, radius);

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texId);
            glUniform1i(uTexSampler, 0);

            glBindVertexArray(texVao);
            glBindBuffer(GL_ARRAY_BUFFER, texVbo);
            glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STREAM_DRAW);
            glDrawArrays(GL_TRIANGLES, 0, 6);
            glBindVertexArray(0);
        }

        void drawCoverArt(float x, float y, float size, float radius, bool active) {
            if (coverTex) {
                drawTextureRounded(coverTex, x, y, size, radius);
                return;
            }

            quad_gen::generateRect({x, y, size, size}, quad_gen::QuadStyle::verticalGradient(0xFF2B2B34, 0xFF1D1D24, radius), uiBatch);
            const float ring1 = size * 0.44f;
            const float ring2 = size * 0.16f;
            const float cx = x + size * 0.5f;
            const float cy = y + size * 0.5f;
            quad_gen::generateRect({cx - ring1, cy - ring1, ring1 * 2.0f, ring1 * 2.0f}, quad_gen::QuadStyle::solid(0xFF16161C, ring1), uiBatch);
            quad_gen::generateRect({cx - ring2, cy - ring2, ring2 * 2.0f, ring2 * 2.0f}, quad_gen::QuadStyle::solid(active ? 0xFFFFCC00 : 0xFF454552, ring2), uiBatch);
        }

        float measureTextWidth(std::string_view utf8, float pixelSize) {
            if (utf8.empty()) return 0.0f;
            const float scale = pixelSize / static_cast<float>(mainFont.getBaseSize());
            float w = 0.0f;
            size_t i = 0;
            while (i < utf8.size()) {
                uint8_t c = static_cast<uint8_t>(utf8[i]);
                uint32_t cp = 0;
                size_t len = 1;
                if ((c & 0x80) == 0) { cp = c; len = 1; }
                else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) { cp = ((c & 0x1F) << 6) | (utf8[i + 1] & 0x3F); len = 2; }
                else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) { cp = ((c & 0x0F) << 12) | ((utf8[i + 1] & 0x3F) << 6) | (utf8[i + 2] & 0x3F); len = 3; }
                else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) { cp = ((c & 0x07) << 18) | ((utf8[i + 1] & 0x3F) << 12) | ((utf8[i + 2] & 0x3F) << 6) | (utf8[i + 3] & 0x3F); len = 4; }
                else { i++; continue; }
                const auto* g = mainFont.getGlyph(cp);
                w += g ? (g->advance * scale) : (pixelSize * 0.5f);
                i += len;
            }
            return w;
        }

        std::string ellipsize(std::string_view utf8, float pixelSize, float maxWidth) {
            if (utf8.empty() || maxWidth <= 20.0f) return "";
            const float scale = pixelSize / static_cast<float>(mainFont.getBaseSize());
            float w = 0.0f;
            size_t i = 0, safeByte = 0;
            while (i < utf8.size()) {
                uint8_t c = static_cast<uint8_t>(utf8[i]);
                uint32_t cp = 0;
                size_t len = 1;
                if ((c & 0x80) == 0) { cp = c; len = 1; }
                else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) { cp = ((c & 0x1F) << 6) | (utf8[i + 1] & 0x3F); len = 2; }
                else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) { cp = ((c & 0x0F) << 12) | ((utf8[i + 1] & 0x3F) << 6) | (utf8[i + 2] & 0x3F); len = 3; }
                else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) { cp = ((c & 0x07) << 18) | ((utf8[i + 1] & 0x3F) << 12) | ((utf8[i + 2] & 0x3F) << 6) | (utf8[i + 3] & 0x3F); len = 4; }
                else { i++; continue; }
                const auto* g = mainFont.getGlyph(cp);
                float adv = g ? (g->advance * scale) : (pixelSize * 0.5f);
                if (w + adv > maxWidth - pixelSize * 1.1f) {
                    std::string out(utf8.substr(0, safeByte));
                    out.append("...");
                    return out;
                }
                w += adv;
                i += len;
                safeByte = i;
            }
            return std::string(utf8);
        }

        void drawPlayIcon(float cx, float cy, float size, uint32_t color) {
            const int steps = 8;
            const float totalW = size * 0.85f;
            const float sliceW = totalW / static_cast<float>(steps) + 1.0f;
            for (int i = 0; i < steps; i++) {
                float t = 1.0f - (static_cast<float>(i) / static_cast<float>(steps));
                float h = std::max(4.0f, size * t);
                float x = cx - totalW * 0.42f + static_cast<float>(i) * (totalW / static_cast<float>(steps));
                quad_gen::generateRect({x, cy - h * 0.5f, sliceW, h}, quad_gen::QuadStyle::solid(color, 2.0f), uiBatch);
            }
        }

        void drawSkipIcon(float cx, float cy, float size, int dir, uint32_t color) {
            const float barW = std::max(5.0f, size * 0.16f);
            const float triW = size * 0.65f;
            const int steps = 6;
            const float sliceW = triW / static_cast<float>(steps) + 1.0f;
            if (dir > 0) {
                for (int i = 0; i < steps; i++) {
                    float t = 1.0f - (static_cast<float>(i) / static_cast<float>(steps));
                    float h = std::max(4.0f, size * t);
                    quad_gen::generateRect({cx - size * 0.42f + i * (triW / steps), cy - h * 0.5f, sliceW, h}, quad_gen::QuadStyle::solid(color, 1.5f), uiBatch);
                }
                quad_gen::generateRect({cx + size * 0.28f, cy - size * 0.45f, barW, size * 0.9f}, quad_gen::QuadStyle::solid(color, 2.0f), uiBatch);
            } else {
                quad_gen::generateRect({cx - size * 0.28f - barW, cy - size * 0.45f, barW, size * 0.9f}, quad_gen::QuadStyle::solid(color, 2.0f), uiBatch);
                for (int i = 0; i < steps; i++) {
                    float t = (static_cast<float>(i) + 1.0f) / static_cast<float>(steps);
                    float h = std::max(4.0f, size * t);
                    quad_gen::generateRect({cx - size * 0.22f + i * (triW / steps), cy - h * 0.5f, sliceW, h}, quad_gen::QuadStyle::solid(color, 1.5f), uiBatch);
                }
            }
        }

        void formatTime(float seconds, char *buf, size_t bufSize) {
            int total = std::max(0, static_cast<int>(seconds));
            int h = total / 3600, m = (total % 3600) / 60, s = total % 60;
            if (h > 0) std::snprintf(buf, bufSize, "%d:%02d:%02d", h, m, s);
            else       std::snprintf(buf, bufSize, "%02d:%02d", m, s);
        }

        void drawItemCard(float x, float y, float w, float h, const update::Item &it, bool active, bool pressed) {
            const float u = unit();
            uint32_t fill = active ? 0xFF28251C : 0xFF1C1C22;
            if (pressed) fill = 0xFF32323C;
            quad_gen::generateRect({x, y, w, h}, quad_gen::QuadStyle::solid(withAlpha(fill, it.alpha), 28.0f * u), uiBatch);

            const float thumb = 110.0f * u;
            const float tx = x + 24.0f * u;
            const float ty = y + (h - thumb) * 0.5f;

            if (it.isDir) {
                quad_gen::generateRect({tx, ty, thumb, thumb}, quad_gen::QuadStyle::verticalGradient(withAlpha(0xFF32323C, it.alpha), withAlpha(0xFF24242C, it.alpha), 24.0f * u), uiBatch);
                uint32_t fCol = withAlpha(0xFFFFCC00, it.alpha);
                quad_gen::generateRect({tx + 25.0f * u, ty + 31.0f * u, 34.0f * u, 11.0f * u}, quad_gen::QuadStyle::solid(fCol, 5.0f * u), uiBatch);
                quad_gen::generateRect({tx + 25.0f * u, ty + 39.0f * u, 60.0f * u, 40.0f * u}, quad_gen::QuadStyle::solid(fCol, 8.0f * u), uiBatch);
            } else if (GLuint thumbTex = getOrRequestThumb(it.path); thumbTex != 0) {
                drawTextureRounded(thumbTex, tx, ty, thumb, 24.0f * u);
            } else {
                quad_gen::generateRect({tx, ty, thumb, thumb}, quad_gen::QuadStyle::verticalGradient(withAlpha(0xFF2B2B34, it.alpha), withAlpha(0xFF1D1D24, it.alpha), 24.0f * u), uiBatch);
                const float r1 = thumb * 0.42f, r2 = thumb * 0.15f;
                const float cx = tx + thumb * 0.5f, cy = ty + thumb * 0.5f;
                quad_gen::generateRect({cx - r1, cy - r1, r1 * 2.0f, r1 * 2.0f}, quad_gen::QuadStyle::solid(withAlpha(0xFF16161C, it.alpha), r1), uiBatch);
                quad_gen::generateRect({cx - r2, cy - r2, r2 * 2.0f, r2 * 2.0f}, quad_gen::QuadStyle::solid(withAlpha(active ? 0xFFFFCC00 : 0xFF4A4A56, it.alpha), r2), uiBatch);
            }

            const float textX = tx + thumb + 26.0f * u;
            const float textW = w - (thumb + 76.0f * u);

            text_gen::TextStyle titleStyle{};
            titleStyle.pixelSize = 46.0f * u;
            titleStyle.color = withAlpha(active ? 0xFFFFCC00 : 0xFFFFFFFF, it.alpha);
            text_gen::generate2D(mainFont, ellipsize(it.title, titleStyle.pixelSize, textW), textX, y + 28.0f * u, titleStyle, textBatch);

            text_gen::TextStyle subStyle{};
            subStyle.pixelSize = 35.0f * u;
            subStyle.color = withAlpha(0xFF9E9EA8, it.alpha);
            text_gen::generate2D(mainFont, ellipsize(it.subtitle, subStyle.pixelSize, textW), textX, y + 90.0f * u, subStyle, textBatch);
        }

        void drawMiniPlayer(float screenW, float screenH, float bottomInset, float expand, int pressedCtrl) {
            if (!player::hasTrack() || expand >= 0.99f) return;

            const float u = unit();
            const float dockX = 24.0f * u;
            const float dockW = screenW - 48.0f * u;
            const float dockH = 176.0f * u;
            const float dockY = screenH - bottomInset - dockH - 16.0f * u + expand * 280.0f * u;

            const uint32_t bg = (pressedCtrl == 9) ? 0xFF2E2E38 : 0xFF222229;
            quad_gen::generateBorderedRect({dockX, dockY, dockW, dockH}, quad_gen::QuadStyle::solid(bg, 32.0f * u), 0xFF383844, 2.0f, uiBatch);

            const float curPos = player::pos();
            const float totalDur = player::dur();
            const float progress = (totalDur > 0.0f) ? std::clamp(curPos / totalDur, 0.0f, 1.0f) : 0.0f;
            if (progress > 0.0f) {
                quad_gen::generateRect({dockX + 26.0f * u, dockY + dockH - 8.0f * u, (dockW - 52.0f * u) * progress, 5.0f * u}, quad_gen::QuadStyle::solid(0xFFFFCC00, 2.5f * u), uiBatch);
            }

            drawCoverArt(dockX + 24.0f * u, dockY + 28.0f * u, 114.0f * u, 24.0f * u, true);

            std::string_view rawTitle = player::getTitle();
            std::string_view rawArtist = player::getArtist();
            std::string_view title = rawTitle.empty() ? std::string_view("Без названия") : rawTitle;
            std::string_view artist = rawArtist.empty() ? std::string_view("Неизвестный исполнитель") : rawArtist;

            const float textW = dockW - 295.0f * u;

            text_gen::TextStyle titleStyle{};
            titleStyle.pixelSize = 44.0f * u;
            titleStyle.color = 0xFFFFFFFF;
            text_gen::generate2D(mainFont, ellipsize(title, titleStyle.pixelSize, textW), dockX + 158.0f * u, dockY + 34.0f * u, titleStyle, textBatch);

            text_gen::TextStyle subStyle{};
            subStyle.pixelSize = 34.0f * u;
            subStyle.color = 0xFFA2A2AC;
            text_gen::generate2D(mainFont, ellipsize(artist, subStyle.pixelSize, textW), dockX + 158.0f * u, dockY + 92.0f * u, subStyle, textBatch);

            const float btnR = 48.0f * u;
            const float btnCx = dockX + dockW - 88.0f * u;
            const float btnCy = dockY + dockH * 0.5f;
            const uint32_t btnCol = (pressedCtrl == 4) ? 0xFFFFDF5D : 0xFFFFCC00;
            quad_gen::generateRect({btnCx - btnR, btnCy - btnR, btnR * 2.0f, btnR * 2.0f}, quad_gen::QuadStyle::solid(btnCol, btnR), uiBatch);

            if (player::isPlaying()) {
                quad_gen::generateRect({btnCx - 14.0f * u, btnCy - 18.0f * u, 9.0f * u, 36.0f * u}, quad_gen::QuadStyle::solid(0xFF121214, 2.5f * u), uiBatch);
                quad_gen::generateRect({btnCx + 5.0f * u,  btnCy - 18.0f * u, 9.0f * u, 36.0f * u}, quad_gen::QuadStyle::solid(0xFF121214, 2.5f * u), uiBatch);
            } else {
                drawPlayIcon(btnCx + 3.0f * u, btnCy, 34.0f * u, 0xFF121214);
            }
        }

        void drawFullPlayer(float screenW, float screenH, float topInset, float bottomInset, float expand, int pressedCtrl) {
            if (!player::hasTrack() || expand <= 0.01f) return;

            const float u = unit();
            const float offsetY = (1.0f - expand) * screenH;

            quad_gen::generateRect({0.0f, offsetY, screenW, screenH}, quad_gen::QuadStyle::verticalGradient(coverBgColor, 0xFF121216, 0.0f), uiBatch);

            const float handleW = 96.0f * u;
            const float handleH = 10.0f * u;
            quad_gen::generateRect({(screenW - handleW) * 0.5f, offsetY + topInset + 22.0f * u, handleW, handleH}, quad_gen::QuadStyle::solid(0x55FFFFFF, 5.0f * u), uiBatch);

            const float artSize = std::min(screenW - 140.0f * u, screenH * 0.39f);
            const float artX = (screenW - artSize) * 0.5f;
            const float artY = offsetY + topInset + 76.0f * u;
            drawCoverArt(artX, artY, artSize, 42.0f * u, true);

            const float infoY = artY + artSize + 54.0f * u;
            std::string_view rawTitle = player::getTitle();
            std::string_view rawArtist = player::getArtist();
            std::string_view title = rawTitle.empty() ? std::string_view("Без названия") : rawTitle;
            std::string_view artist = rawArtist.empty() ? std::string_view("Неизвестный исполнитель") : rawArtist;

            const float titlePx = 62.0f * u;
            std::string fitTitle = ellipsize(title, titlePx, screenW - 88.0f * u);
            float titleW = measureTextWidth(fitTitle, titlePx);
            text_gen::TextStyle titleStyle{};
            titleStyle.pixelSize = titlePx;
            titleStyle.color = 0xFFFFFFFF;
            text_gen::generate2D(mainFont, fitTitle, std::max(44.0f * u, (screenW - titleW) * 0.5f), infoY, titleStyle, textBatch);

            const float artistPx = 44.0f * u;
            std::string fitArtist = ellipsize(artist, artistPx, screenW - 88.0f * u);
            float artistW = measureTextWidth(fitArtist, artistPx);
            text_gen::TextStyle artistStyle{};
            artistStyle.pixelSize = artistPx;
            artistStyle.color = 0xFFB8B8C4;
            text_gen::generate2D(mainFont, fitArtist, std::max(44.0f * u, (screenW - artistW) * 0.5f), infoY + 80.0f * u, artistStyle, textBatch);

            const float barX = 48.0f * u;
            const float barW = screenW - 96.0f * u;
            const float barY = offsetY + screenH - bottomInset - 450.0f * u;
            const float barH = 14.0f * u;

            const float totalDur = player::dur();
            const float progress = update::isScrubbing()
                                   ? update::getScrubRatio()
                                   : ((totalDur > 0.0f) ? std::clamp(player::pos() / totalDur, 0.0f, 1.0f) : 0.0f);
            const float curPos = progress * totalDur;

            quad_gen::generateRect({barX, barY, barW, barH}, quad_gen::QuadStyle::solid(0xFF34343E, 7.0f * u), uiBatch);
            if (progress > 0.0f) {
                quad_gen::generateRect({barX, barY, barW * progress, barH}, quad_gen::QuadStyle::solid(0xFFFFCC00, 7.0f * u), uiBatch);
            }
            const float knobR = update::isScrubbing() ? (26.0f * u) : (20.0f * u);
            quad_gen::generateRect({barX + barW * progress - knobR, barY + barH * 0.5f - knobR, knobR * 2.0f, knobR * 2.0f}, quad_gen::QuadStyle::solid(0xFFFFFFFF, knobR), uiBatch);

            char curStr[16]{}, durStr[16]{};
            formatTime(curPos, curStr, sizeof(curStr));
            formatTime(totalDur, durStr, sizeof(durStr));

            text_gen::TextStyle timeStyle{};
            timeStyle.pixelSize = 34.0f * u;
            timeStyle.color = 0xFFA8A8B2;
            text_gen::generate2D(mainFont, curStr, barX, barY + 32.0f * u, timeStyle, textBatch);
            text_gen::generate2D(mainFont, durStr, barX + barW - measureTextWidth(durStr, 34.0f * u), barY + 32.0f * u, timeStyle, textBatch);

            const float btnCy = offsetY + screenH - bottomInset - 270.0f * u;
            const float centerX = screenW * 0.5f;

            const float playR = 72.0f * u;
            const uint32_t playCol = (pressedCtrl == 7) ? 0xFFFFDF5D : 0xFFFFCC00;
            quad_gen::generateRect({centerX - playR, btnCy - playR, playR * 2.0f, playR * 2.0f}, quad_gen::QuadStyle::solid(playCol, playR), uiBatch);
            if (player::isPlaying()) {
                quad_gen::generateRect({centerX - 20.0f * u, btnCy - 25.0f * u, 13.0f * u, 50.0f * u}, quad_gen::QuadStyle::solid(0xFF121214, 3.0f * u), uiBatch);
                quad_gen::generateRect({centerX + 7.0f * u,  btnCy - 25.0f * u, 13.0f * u, 50.0f * u}, quad_gen::QuadStyle::solid(0xFF121214, 3.0f * u), uiBatch);
            } else {
                drawPlayIcon(centerX + 4.0f * u, btnCy, 50.0f * u, 0xFF121214);
            }

            const float sideR = 54.0f * u;
            uint32_t prevBg = (pressedCtrl == 6) ? 0xFF3E3E4A : 0xFF282832;
            quad_gen::generateRect({centerX - 210.0f * u - sideR, btnCy - sideR, sideR * 2.0f, sideR * 2.0f}, quad_gen::QuadStyle::solid(prevBg, sideR), uiBatch);
            drawSkipIcon(centerX - 210.0f * u, btnCy, 34.0f * u, -1, 0xFFFFFFFF);

            uint32_t nextBg = (pressedCtrl == 8) ? 0xFF3E3E4A : 0xFF282832;
            quad_gen::generateRect({centerX + 210.0f * u - sideR, btnCy - sideR, sideR * 2.0f, sideR * 2.0f}, quad_gen::QuadStyle::solid(nextBg, sideR), uiBatch);
            drawSkipIcon(centerX + 210.0f * u, btnCy, 34.0f * u, 1, 0xFFFFFFFF);

            const float histCy = offsetY + screenH - bottomInset - 125.0f * u;
            const float pillW = 140.0f * u;
            const float pillH = 54.0f * u;
            text_gen::TextStyle histStyle{};
            histStyle.pixelSize = 30.0f * u;

            const bool canUndo = player::canUndoSeek();
            uint32_t undoBg = canUndo ? ((pressedCtrl == 10) ? 0xFF3E3E4A : 0xFF24242E) : 0xFF18181F;
            quad_gen::generateRect({centerX - 110.0f * u - pillW * 0.5f, histCy - pillH * 0.5f, pillW, pillH}, quad_gen::QuadStyle::solid(undoBg, pillH * 0.5f), uiBatch);
            histStyle.color = canUndo ? 0xFFFFFFFF : 0xFF555560;
            text_gen::generate2D(mainFont, "< Seek", centerX - 110.0f * u - measureTextWidth("< Seek", histStyle.pixelSize) * 0.5f, histCy - 16.0f * u, histStyle, textBatch);

            const bool canRedo = player::canRedoSeek();
            uint32_t redoBg = canRedo ? ((pressedCtrl == 11) ? 0xFF3E3E4A : 0xFF24242E) : 0xFF18181F;
            quad_gen::generateRect({centerX + 110.0f * u - pillW * 0.5f, histCy - pillH * 0.5f, pillW, pillH}, quad_gen::QuadStyle::solid(redoBg, pillH * 0.5f), uiBatch);
            histStyle.color = canRedo ? 0xFFFFFFFF : 0xFF555560;
            text_gen::generate2D(mainFont, "Seek >", centerX + 110.0f * u - measureTextWidth("Seek >", histStyle.pixelSize) * 0.5f, histCy - 16.0f * u, histStyle, textBatch);
        }
    }

    void init() {
        stopThumbThread.store(false, std::memory_order_release);
        thumbThread = std::thread(thumbWorkerLoop);

        glClearColor(0.071f, 0.071f, 0.078f, 1.0f);

        quad_render::init(4096);
        text_render::init(16384);

        AAssetManager *mgr = bridge::getAssetManager();
        if (mgr) {
            if (AAsset *asset = AAssetManager_open(mgr, "fonts/DejaVuSans.ttf", AASSET_MODE_BUFFER)) {
                const void *data = AAsset_getBuffer(asset);
                off_t len = AAsset_getLength(asset);
                if (data && len > 0) mainFont.loadFromMemory(static_cast<const uint8_t *>(data), static_cast<size_t>(len), 64, 2048);
                AAsset_close(asset);
            }
        }

        auto compile = [](GLenum type, const char *src) -> GLuint {
            GLuint s = glCreateShader(type);
            glShaderSource(s, 1, &src, nullptr);
            glCompileShader(s);
            return s;
        };
        GLuint vs = compile(GL_VERTEX_SHADER, texVs);
        GLuint fs = compile(GL_FRAGMENT_SHADER, texFs);
        texProg = glCreateProgram();
        glAttachShader(texProg, vs);
        glAttachShader(texProg, fs);
        glLinkProgram(texProg);
        glDeleteShader(vs);
        glDeleteShader(fs);

        uTexProj = glGetUniformLocation(texProg, "uProj");
        uTexSampler = glGetUniformLocation(texProg, "uTex");
        uTexHalf = glGetUniformLocation(texProg, "uHalf");
        uTexRad = glGetUniformLocation(texProg, "uRad");

        glGenVertexArrays(1, &texVao);
        glGenBuffers(1, &texVbo);
        glBindVertexArray(texVao);
        glBindBuffer(GL_ARRAY_BUFFER, texVbo);
        glBufferData(GL_ARRAY_BUFFER, 24 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(4 * sizeof(float)));
        glBindVertexArray(0);
    }

    void resize(int width, int height) {
        screenWidth = width;
        screenHeight = height;
        update::onResize(width, height);
        glViewport(0, 0, width, height);

        float r = static_cast<float>(width), b = static_cast<float>(height);
        orthoMatrix.fill(0.0f);
        orthoMatrix[0] = 2.0f / r;
        orthoMatrix[5] = -2.0f / b;
        orthoMatrix[10] = -1.0f;
        orthoMatrix[12] = -1.0f;
        orthoMatrix[13] = 1.0f;
        orthoMatrix[15] = 1.0f;
    }

    void draw() {
        syncCoverTexture();
        uploadReadyThumbs();

        glClear(GL_COLOR_BUFFER_BIT);
        uiBatch.clear();
        textBatch.clear();

        auto insets = bridge::getScreenInsets();
        const float u = unit();
        const float screenW = static_cast<float>(screenWidth);
        const float screenH = static_cast<float>(screenHeight);
        const float marginX = static_cast<float>(insets.left) + 28.0f * u;
        const float headerTop = static_cast<float>(insets.top) + 20.0f * u;
        const float contentWidth = screenW - static_cast<float>(insets.left + insets.right) - 56.0f * u;

        const bool hasBack = update::canGoBack();
        const float headerBottom = static_cast<float>(insets.top) + (hasBack ? 196.0f : 112.0f) * u;
        const float listStartY = headerBottom + 12.0f * u;

        const float expand = update::getPlayerExpand();
        const int pressedRow = update::getPressedRow();
        const int pressedCtrl = update::getPressedControl();
        const bool hasTrack = player::hasTrack();
        const float listBottomLimit = screenH - (hasTrack ? (212.0f * u + static_cast<float>(insets.bottom)) : 0.0f);
        float cursorY = listStartY - update::getScrollY();

        if (expand < 0.99f) {
            glEnable(GL_SCISSOR_TEST);
            setScissor(0.0f, listStartY, screenW, std::max(0.0f, listBottomLimit - listStartY));

            if (!bridge::hasStoragePermission()) {
                if (!permissionAsked) {
                    bridge::requestStoragePermission();
                    permissionAsked = true;
                }
                quad_gen::generateRect({marginX, listStartY, contentWidth, 160.0f * u}, quad_gen::QuadStyle::solid(0xFF1C1C21, 24.0f * u), uiBatch);
                text_gen::TextStyle warnStyle{};
                warnStyle.pixelSize = 40.0f * u;
                warnStyle.color = 0xFFFFCC00;
                text_gen::generate2D(mainFont, ellipsize("Разрешите доступ к памяти", warnStyle.pixelSize, contentWidth - 48.0f * u), marginX + 24.0f * u, listStartY + 54.0f * u, warnStyle, textBatch);
            } else {
                const float cH = 160.0f * u;
                const float step = 174.0f * u;
                std::string_view activePath = player::hasTrack() ? player::getPath() : std::string_view{};

                const auto list = update::getItems();
                for (size_t i = 0; i < list.size(); i++) {
                    if (cursorY > listBottomLimit) break;
                    if (cursorY + cH >= listStartY) {
                        const auto &it = list[i];
                        bool isActive = !it.isDir && !activePath.empty() && it.path == activePath;
                        bool isPressed = (static_cast<int>(i) == pressedRow);
                        drawItemCard(marginX, cursorY, contentWidth, cH, it, isActive, isPressed);
                    }
                    cursorY += step;
                }
            }
            flushPass();
            glDisable(GL_SCISSOR_TEST);

            quad_gen::generateRect({0.0f, 0.0f, screenW, headerBottom}, quad_gen::QuadStyle::solid(0xFF121214, 0.0f), uiBatch);

            const bool isFolders = update::isFoldersTab();
            uint32_t tabFoldersBg = isFolders  ? 0xFFFFCC00 : ((pressedCtrl == 3) ? 0xFF32323C : 0xFF1E1E25);
            uint32_t tabTracksBg  = !isFolders ? 0xFFFFCC00 : ((pressedCtrl == 2) ? 0xFF32323C : 0xFF1E1E25);

            quad_gen::generateRect({marginX, headerTop, 225.0f * u, 74.0f * u}, quad_gen::QuadStyle::solid(tabFoldersBg, 37.0f * u), uiBatch);
            quad_gen::generateRect({marginX + 245.0f * u, headerTop, 265.0f * u, 74.0f * u}, quad_gen::QuadStyle::solid(tabTracksBg, 37.0f * u), uiBatch);

            text_gen::TextStyle tabStyle{};
            tabStyle.pixelSize = 38.0f * u;
            tabStyle.color = isFolders ? 0xFF121214 : 0xFFB0B0BA;
            text_gen::generate2D(mainFont, "Папки", marginX + 52.0f * u, headerTop + 16.0f * u, tabStyle, textBatch);

            tabStyle.color = !isFolders ? 0xFF121214 : 0xFFB0B0BA;
            text_gen::generate2D(mainFont, "Все треки", marginX + 282.0f * u, headerTop + 16.0f * u, tabStyle, textBatch);

            if (hasBack) {
                const float subY = headerTop + 92.0f * u;
                text_gen::TextStyle folderStyle{};
                folderStyle.pixelSize = 46.0f * u;
                folderStyle.color = 0xFFFFFFFF;
                text_gen::generate2D(mainFont, ellipsize(update::getFolderTitle(), folderStyle.pixelSize, screenW - marginX * 2.0f), marginX, subY + 12.0f * u, folderStyle, textBatch);
            }
            flushPass();

            drawMiniPlayer(screenW, screenH, static_cast<float>(insets.bottom), expand, pressedCtrl);
            flushPass();
        }

        drawFullPlayer(screenW, screenH, static_cast<float>(insets.top), static_cast<float>(insets.bottom), expand, pressedCtrl);
        flushPass();
    }

    void release() {
        stopThumbThread.store(true, std::memory_order_release);
        thumbCv.notify_all();
        if (thumbThread.joinable()) thumbThread.join();
        for (auto& [_, tex] : thumbCache) {
            if (tex) glDeleteTextures(1, &tex);
        }
        thumbCache.clear();
        thumbRequested.clear();
        if (coverTex) { glDeleteTextures(1, &coverTex); coverTex = 0; }
        if (texVbo) { glDeleteBuffers(1, &texVbo); texVbo = 0; }
        if (texVao) { glDeleteVertexArrays(1, &texVao); texVao = 0; }
        if (texProg) { glDeleteProgram(texProg); texProg = 0; }
        text_render::release();
        quad_render::release();
        mainFont.release();
    }
}