#include "update.h"
#include "input.h"
#include "files.h"
#include "bridge.h"

#include <string>
#include <algorithm>
#include <cmath>
#include <strings.h>

namespace update {

    namespace {
        constexpr std::string_view ROOT_PATH = "/sdcard";

        // Хардкод для теста (надо такие же в render.cpp)
        constexpr float HEADER_HEIGHT = 85.0f;
        constexpr float TOP_PADDING = 50.0f;
        constexpr float CARD_HEIGHT = 100.0f;
        constexpr float CARD_GAP = 16.0f;
        constexpr float ROW_STEP = CARD_HEIGHT + CARD_GAP;

        std::string currentPath{ROOT_PATH};
        bool initialized = false;

        float scrollY = 0.0f;
        bool pointerDown = false;
        bool dragging = false;
        float downX = 0.0f;
        float downY = 0.0f;
        float lastY = 0.0f;

        void sortEntries() {
            auto entries = files::getEntries();
            auto arena = files::getNameArena();
            const char *base = arena.data();

            std::sort(
                entries.begin(), entries.end(),
                [base](const files::DirEntry &a, const files::DirEntry &b) noexcept {
                    if (a.isDir != b.isDir) return a.isDir > b.isDir;
                    return strcasecmp(base + a.offset, base + b.offset) < 0;
            });
        }

        void openDirectory(std::string_view path, bool resetScroll = true) {
            if (files::scanDir(path, false)) {
                currentPath.assign(files::currentDir());
                sortEntries();
                if (resetScroll) {
                    scrollY = 0.0f;
                }
            }
        }

        void navigateUp() {
            if (currentPath == ROOT_PATH || currentPath == "/") return;

            const size_t slash = currentPath.find_last_of('/');
            if (slash == std::string::npos || slash == 0) {
                openDirectory(ROOT_PATH);
            } else {
                std::string parent = currentPath.substr(0, slash);
                if (parent.size() < ROOT_PATH.size()) {
                    parent = std::string(ROOT_PATH);
                }
                openDirectory(parent);
            }
        }

        void handleTap(float tapY) {
            const auto insets = bridge::getScreenInsets();
            const float listStartY = static_cast<float>(insets.top) + TOP_PADDING + HEADER_HEIGHT;
            const float relY = tapY - listStartY + scrollY;

            if (relY < 0.0f) return;

            const auto index = static_cast<size_t>(relY / ROW_STEP);
            const float offsetInRow = std::fmod(relY, ROW_STEP);
            if (offsetInRow > CARD_HEIGHT) return;

            const bool showParent = hasParentDir();
            if (showParent) {
                if (index == 0) {
                    navigateUp();
                    return;
                }
            }

            const size_t entryIndex = showParent ? (index - 1) : index;
            auto entries = files::getEntries();
            if (entryIndex >= entries.size()) return;

            const auto &entry = entries[entryIndex];
            if (entry.isDir) {
                openDirectory(files::getEntryFullPath(entryIndex));
            }
        }
    }

    void update(float dt, bool bg) {
        (void) dt;
        static bool wasInBackground = false;
        const bool justResumed = (wasInBackground && !bg);
        wasInBackground = bg;

        if (!bg) input::poll();

        if (!bridge::hasStoragePermission()) return; // TODO: fallback логика

        if (!initialized) {
            openDirectory(currentPath);
            initialized = true;
        } else if (justResumed) {
            openDirectory(currentPath, false);
        }

        if (bg) return;

        for (const auto &ev: input::getEvents()) {
            switch (ev.type) {
                case input::EventType::TouchDown:
                    if (ev.touch.id == 0) {
                        pointerDown = true;
                        dragging = false;
                        downX = ev.touch.x;
                        downY = lastY = ev.touch.y;
                    }
                    break;

                case input::EventType::TouchMove:
                    if (pointerDown && ev.touch.id == 0) {
                        const float dy = ev.touch.y - lastY;
                        lastY = ev.touch.y;

                        if (!dragging) {
                            const float totalMove = std::abs(ev.touch.x - downX) + std::abs(ev.touch.y - downY);
                            if (totalMove > 16.0f) dragging = true;
                        }

                        if (dragging) scrollY = std::max(0.0f, scrollY - dy);
                    }
                    break;

                case input::EventType::TouchUp:
                    if (pointerDown && ev.touch.id == 0) {
                        if (!dragging) handleTap(ev.touch.y);
                        pointerDown = false;
                        dragging = false;
                    }
                    break;

                case input::EventType::TouchCancel:
                    if (ev.touch.id == 0) {
                        pointerDown = false;
                        dragging = false;
                    }
                    break;

                case input::EventType::BackPressed:
                    navigateUp();
                    break;

                default:
                    break;
            }
        }
    }

    std::string_view getCurrentPath() {
        return currentPath;
    }

    float getScrollY() {
        return scrollY;
    }

    bool hasParentDir() {
        return currentPath != ROOT_PATH && currentPath != "/";
    }

}
