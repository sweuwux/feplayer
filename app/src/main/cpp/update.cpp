#include "update.h"
#include "input.h"
#include "files.h"
#include "bridge.h"
#include "audio/decoder.h"
#include "audio/player.h"

#include <fileref.h>
#include <tag.h>

#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <thread>
#include <atomic>
#include <memory>
#include <mutex>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <cstring>
#include <strings.h>

namespace update {

    namespace {
        constexpr std::string_view ROOT_PATH = "/sdcard";

        enum class DirState : uint8_t {
            Scanning = 0,
            HasAudio = 1,
            Empty    = 2
        };

        struct NavLevel {
            std::string dirPath;
            std::string title;
            float savedScroll = 0.0f;
        };

        std::mutex libMutex;
        std::vector<Item> allTracks;
        std::unordered_map<std::string, DirState> dirStates;
        std::atomic<uint32_t> libGen{0};
        std::atomic<bool> scanning{false};

        bool foldersTab = true;
        std::vector<NavLevel> navStack;
        std::vector<Item> visibleItems;
        uint32_t lastGen = 0;
        bool initialized = false;

        int screenW = 1080;
        int screenH = 1920;

        float scrollY = 0.0f;
        float scrollVel = 0.0f;

        float playerExpand = 0.0f;
        float targetExpand = 0.0f;
        float dragStartExpand = 0.0f;

        bool pointerDown = false;
        bool dragging = false;
        bool draggingSheet = false;
        bool scrubbing = false;
        float scrubRatio = 0.0f;

        float downX = 0.0f;
        float downY = 0.0f;
        float lastY = 0.0f;
        float lastVy = 0.0f;

        int pressedRow = -1;
        int pressedControl = 0;

        std::mutex trackMutex;
        bridge::Image activeCover;
        std::vector<std::string> playQueue;
        int queueIndex = -1;
        bool wasPlaying = false;
        std::atomic<uint32_t> loadGen{0};
        std::shared_ptr<std::atomic<bool>> activeCancel;
        std::thread decodeThread;

        float unit() { return static_cast<float>(screenW) / 1080.0f; }
        float headerBottom(float topInset) { return topInset + (canGoBack() ? 196.0f : 112.0f) * unit(); }
        float listStartY(float topInset) { return headerBottom(topInset) + 12.0f * unit(); }
        float cardH() { return 160.0f * unit(); }
        float rowStep() { return 174.0f * unit(); }
        float miniH() { return 176.0f * unit(); }

        std::string_view getStem(std::string_view name) {
            size_t dot = name.find_last_of('.');
            return (dot == std::string_view::npos || dot == 0) ? name : name.substr(0, dot);
        }

        bool isAudioHeaderAt(int dirFd, const char *name) noexcept {
            int fd = openat(dirFd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            if (fd < 0) return false;
            uint8_t hdr[12]{};
            ssize_t n = read(fd, hdr, sizeof(hdr));
            close(fd);
            return n > 0 && decoder::check({hdr, static_cast<size_t>(n)});
        }

        bool checkSubtreeHasAudio(int dirFd, const std::string &dirPath, std::string_view dirName, int depth,
                std::vector<Item> &batchTracks, std::unordered_map<std::string, DirState> &localStates) {
            if (depth > 10) { close(dirFd); return false; }
            DIR *dir = fdopendir(dirFd);
            if (!dir) { close(dirFd); return false; }

            bool hasAudio = false;
            struct dirent *ent = nullptr;

            while ((ent = readdir(dir)) != nullptr) {
                const char *name = ent->d_name;
                if (name[0] == '.') continue;
                if (depth == 1 && dirName == "Android" && (std::strcmp(name, "data") == 0 || std::strcmp(name, "obb") == 0)) {
                    continue;
                }

                bool isDir = (ent->d_type == DT_DIR);
                bool isReg = (ent->d_type == DT_REG);
                if (ent->d_type == DT_UNKNOWN) {
                    struct stat st{};
                    if (fstatat(dirFd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
                    isDir = S_ISDIR(st.st_mode);
                    isReg = S_ISREG(st.st_mode);
                }

                if (isDir) {
                    int subFd = openat(dirFd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
                    if (subFd >= 0) {
                        std::string subPath = dirPath + "/" + name;
                        if (checkSubtreeHasAudio(subFd, subPath, name, depth + 1, batchTracks, localStates)) {
                            hasAudio = true;
                        }
                    }
                } else if (isReg && isAudioHeaderAt(dirFd, name)) {
                    hasAudio = true;
                    batchTracks.push_back({
                        dirPath + "/" + name,
                        std::string(getStem(name)),
                        std::string(dirName),
                        false,
                        0.35f
                    });
                }
            }

            closedir(dir);
            localStates[dirPath] = hasAudio ? DirState::HasAudio : DirState::Empty;
            return hasAudio;
        }

        void startProgressiveScan() {
            if (scanning.exchange(true, std::memory_order_acq_rel)) return;

            std::thread([]() {
                if (!files::scanDir(ROOT_PATH, false)) {
                    scanning.store(false, std::memory_order_release);
                    return;
                }

                struct RootEntry { std::string path; std::string name; bool isDir; };
                std::vector<RootEntry> rootEntries;
                auto entries = files::getEntries();
                for (size_t i = 0; i < entries.size(); i++) {
                    std::string_view name = files::getEntryName(i);
                    if (name.empty() || name[0] == '.') continue;
                    rootEntries.push_back({files::getEntryFullPath(i), std::string(name), entries[i].isDir});
                }

                {
                    std::lock_guard<std::mutex> lock(libMutex);
                    allTracks.clear();
                    dirStates.clear();
                    for (const auto &e : rootEntries) {
                        if (e.isDir) {
                            dirStates[e.path] = DirState::Scanning;
                        } else {
                            int fd = open(e.path.c_str(), O_RDONLY | O_CLOEXEC);
                            uint8_t hdr[12]{};
                            ssize_t n = (fd >= 0) ? read(fd, hdr, sizeof(hdr)) : 0;
                            if (fd >= 0) close(fd);
                            if (n > 0 && decoder::check({hdr, static_cast<size_t>(n)})) {
                                allTracks.push_back({e.path, std::string(getStem(e.name)), "sdcard", false, 0.35f});
                            }
                        }
                    }
                }
                libGen.fetch_add(1, std::memory_order_release);

                for (const auto &e : rootEntries) {
                    if (!e.isDir) continue;
                    int fd = open(e.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
                    if (fd < 0) {
                        std::lock_guard<std::mutex> lock(libMutex);
                        dirStates[e.path] = DirState::Empty;
                        libGen.fetch_add(1, std::memory_order_release);
                        continue;
                    }

                    std::vector<Item> batchTracks;
                    std::unordered_map<std::string, DirState> localStates;
                    bool ok = checkSubtreeHasAudio(fd, e.path, e.name, 1, batchTracks, localStates);

                    {
                        std::lock_guard<std::mutex> lock(libMutex);
                        for (auto &kv : localStates) dirStates[kv.first] = kv.second;
                        dirStates[e.path] = ok ? DirState::HasAudio : DirState::Empty;
                        allTracks.insert(allTracks.end(), std::make_move_iterator(batchTracks.begin()), std::make_move_iterator(batchTracks.end()));
                        std::sort(allTracks.begin(), allTracks.end(), [](const Item &a, const Item &b) {
                            return strcasecmp(a.title.c_str(), b.title.c_str()) < 0;
                        });
                    }
                    libGen.fetch_add(1, std::memory_order_release);
                }

                scanning.store(false, std::memory_order_release);
            }).detach();
        }

        void rebuildItems() {
            std::unordered_map<std::string, float> prevAlpha;
            prevAlpha.reserve(visibleItems.size());
            for (const auto &it : visibleItems) prevAlpha[it.path] = it.alpha;

            visibleItems.clear();

            if (!foldersTab) {
                std::lock_guard<std::mutex> lock(libMutex);
                visibleItems = allTracks;
                for (auto &it : visibleItems) {
                    auto f = prevAlpha.find(it.path);
                    it.alpha = (f != prevAlpha.end()) ? f->second : 0.35f;
                }
                return;
            }

            const std::string curDir = navStack.empty() ? std::string(ROOT_PATH) : navStack.back().dirPath;
            if (!navStack.empty()) {
                visibleItems.push_back({"..", "..", "Назад", true, 1.0f});
            }

            if (!files::scanDir(curDir, false)) return;

            std::vector<Item> dirs;
            std::vector<Item> tracks;
            auto entries = files::getEntries();

            std::lock_guard<std::mutex> lock(libMutex);
            for (size_t i = 0; i < entries.size(); i++) {
                std::string_view name = files::getEntryName(i);
                if (name.empty() || name[0] == '.') continue;
                std::string full = files::getEntryFullPath(i);

                if (entries[i].isDir) {
                    auto it = dirStates.find(full);
                    if (it == dirStates.end() || it->second == DirState::Empty) continue;

                    float startA = prevAlpha.count(full) ? prevAlpha[full] : 0.35f;
                    std::string sub = (it->second == DirState::Scanning) ? "Сканирование..." : "Папка";
                    dirs.push_back({std::move(full), std::string(name), std::move(sub), true, startA});
                } else {
                    int fd = open(full.c_str(), O_RDONLY | O_CLOEXEC);
                    uint8_t hdr[12]{};
                    ssize_t n = (fd >= 0) ? read(fd, hdr, sizeof(hdr)) : 0;
                    if (fd >= 0) close(fd);
                    if (n > 0 && decoder::check({hdr, static_cast<size_t>(n)})) {
                        float startA = prevAlpha.count(full) ? prevAlpha[full] : 0.35f;
                        std::string title(getStem(name));
                        std::string artist = navStack.empty() ? "sdcard" : navStack.back().title;
                        tracks.push_back({std::move(full), std::move(title), std::move(artist), false, startA});
                    }
                }
            }

            std::sort(dirs.begin(), dirs.end(), [](const Item &a, const Item &b) {
                return strcasecmp(a.title.c_str(), b.title.c_str()) < 0;
            });
            std::sort(tracks.begin(), tracks.end(), [](const Item &a, const Item &b) {
                return strcasecmp(a.title.c_str(), b.title.c_str()) < 0;
            });

            visibleItems.insert(visibleItems.end(), dirs.begin(), dirs.end());
            visibleItems.insert(visibleItems.end(), tracks.begin(), tracks.end());
        }

        void playTrackAsync(std::string path) {
            const uint32_t gen = ++loadGen;

            std::thread([p = std::move(path), gen]() {
                if (loadGen.load(std::memory_order_acquire) != gen) return;
                if (!player::load(p)) return;

                bridge::Image img{};
                auto cov = player::getCover();
                if (!cov.empty()) {
                    img = bridge::decodeImage(cov);
                }

                std::lock_guard<std::mutex> lock(trackMutex);
                if (loadGen.load(std::memory_order_acquire) != gen) return;

                activeCover = std::move(img);
                wasPlaying = true;
                player::play();
            }).detach();
        }

        int hitControl(float x, float y) {
            const auto insets = bridge::getScreenInsets();
            const float u = unit();
            const float w = static_cast<float>(screenW);
            const float h = static_cast<float>(screenH);

            if (playerExpand > 0.5f) {
                const float topY = static_cast<float>(insets.top) + 32.0f * u;
                if (y >= topY - 20.0f && y <= topY + 110.0f * u && x <= 180.0f * u) return 5;

                const float btnCy = h - static_cast<float>(insets.bottom) - 270.0f * u;
                const float cx = w * 0.5f;
                if (std::abs(y - btnCy) <= 85.0f * u) {
                    if (std::abs(x - cx) <= 85.0f * u) return 7;
                    if (std::abs(x - (cx - 210.0f * u)) <= 70.0f * u) return 6;
                    if (std::abs(x - (cx + 210.0f * u)) <= 70.0f * u) return 8;
                }

                const float histCy = h - static_cast<float>(insets.bottom) - 125.0f * u;
                if (std::abs(y - histCy) <= 45.0f * u) {
                    if (std::abs(x - (cx - 110.0f * u)) <= 75.0f * u) return 10;
                    if (std::abs(x - (cx + 110.0f * u)) <= 75.0f * u) return 11;
                }
                return 0;
            }

            if (player::hasTrack()) {
                const float dockX = 24.0f * u;
                const float dockW = w - 48.0f * u;
                const float dockY = h - static_cast<float>(insets.bottom) - miniH() - 16.0f * u;
                if (x >= dockX && x <= dockX + dockW && y >= dockY && y <= dockY + miniH()) {
                    const float playX = dockX + dockW - 88.0f * u;
                    return (std::abs(x - playX) <= 76.0f * u) ? 4 : 9;
                }
            }

            const float marginX = static_cast<float>(insets.left) + 28.0f * u;
            const float topY = static_cast<float>(insets.top) + 20.0f * u;
            const float hBottom = headerBottom(static_cast<float>(insets.top));

            if (y <= hBottom) {
                if (y >= topY - 10.0f && y <= topY + 84.0f * u) {
                    return (x >= marginX + 245.0f * u) ? 2 : 3;
                }
                if (canGoBack() && y > topY + 84.0f * u && x <= marginX + 110.0f * u) return 1;
            }
            return 0;
        }

        int hitRow(float y) {
            const auto insets = bridge::getScreenInsets();
            if (y <= headerBottom(static_cast<float>(insets.top))) return -1;

            if (player::hasTrack()) {
                const float miniTop = static_cast<float>(screenH - insets.bottom) - miniH() - 16.0f * unit();
                if (y >= miniTop) return -1;
            }

            const float relY = y - listStartY(static_cast<float>(insets.top)) + scrollY;
            if (relY < 0.0f) return -1;

            const size_t idx = static_cast<size_t>(relY / rowStep());
            if (std::fmod(relY, rowStep()) > cardH() || idx >= visibleItems.size()) return -1;
            return static_cast<int>(idx);
        }

        void runControl(int ctrl) {
            if (ctrl == 1 && canGoBack()) {
                scrollY = navStack.back().savedScroll;
                scrollVel = 0.0f;
                navStack.pop_back();
                rebuildItems();
            } else if (ctrl == 3 && !foldersTab) {
                foldersTab = true;
                navStack.clear();
                scrollY = 0.0f;
                scrollVel = 0.0f;
                rebuildItems();
            } else if (ctrl == 2 && foldersTab) {
                foldersTab = false;
                navStack.clear();
                scrollY = 0.0f;
                scrollVel = 0.0f;
                rebuildItems();
            } else if (ctrl == 4 || ctrl == 7) {
                player::toggle();
                wasPlaying = player::isPlaying();
            } else if (ctrl == 5) {
                targetExpand = 0.0f;
            } else if (ctrl == 6) {
                playPrevTrack();
            } else if (ctrl == 8) {
                playNextTrack();
            } else if (ctrl == 9) {
                targetExpand = 1.0f;
            } else if (ctrl == 10) {
                player::undoSeek();
            } else if (ctrl == 11) {
                player::redoSeek();
            }
        }

        void runRow(int idx) {
            if (idx < 0 || static_cast<size_t>(idx) >= visibleItems.size()) return;
            const Item it = visibleItems[static_cast<size_t>(idx)];
            if (it.isDir) {
                if (it.path == "..") {
                    if (!navStack.empty()) {
                        scrollY = navStack.back().savedScroll;
                        scrollVel = 0.0f;
                        navStack.pop_back();
                        rebuildItems();
                    }
                } else {
                    navStack.push_back({it.path, it.title, scrollY});
                    scrollY = 0.0f;
                    scrollVel = 0.0f;
                    rebuildItems();
                }
            } else {
                if (player::hasTrack() && player::getPath() == it.path) {
                    player::toggle();
                    wasPlaying = player::isPlaying();
                    return;
                }

                std::vector<std::string> q;
                int foundIdx = 0;
                for (const auto &row : visibleItems) {
                    if (!row.isDir) {
                        if (row.path == it.path) foundIdx = static_cast<int>(q.size());
                        q.push_back(row.path);
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(trackMutex);
                    playQueue = std::move(q);
                    queueIndex = foundIdx;
                }
                playTrackAsync(it.path);
            }
        }
    }

    void playPrevTrack() {
        std::string path;
        {
            std::lock_guard<std::mutex> lock(trackMutex);
            if (playQueue.empty()) return;
            queueIndex = (queueIndex - 1 + static_cast<int>(playQueue.size())) % static_cast<int>(playQueue.size());
            path = playQueue[static_cast<size_t>(queueIndex)];
        }
        playTrackAsync(std::move(path));
    }

    void playNextTrack() {
        std::string path;
        {
            std::lock_guard<std::mutex> lock(trackMutex);
            if (playQueue.empty()) return;
            queueIndex = (queueIndex + 1) % static_cast<int>(playQueue.size());
            path = playQueue[static_cast<size_t>(queueIndex)];
        }
        playTrackAsync(std::move(path));
    }

    void onResize(int width, int height) {
        screenW = width;
        screenH = height;
    }

    void update(float dt, bool bg) {
        if (!bg) input::poll();
        if (!bridge::hasStoragePermission()) return;

        if (!initialized) {
            startProgressiveScan();
            initialized = true;
        }

        const uint32_t curGen = libGen.load(std::memory_order_acquire);
        if (curGen != lastGen) {
            lastGen = curGen;
            rebuildItems();
        }

        const bool nowPlaying = player::isPlaying();
        if (wasPlaying && !nowPlaying && player::hasTrack() && player::dur() > 0.0f && player::pos() >= player::dur() - 0.15f) {
            wasPlaying = false;
            playNextTrack();
        } else {
            wasPlaying = nowPlaying;
        }

        if (bg) return;

        const auto insets = bridge::getScreenInsets();
        const float u = unit();
        const float hasTrackSpace = player::hasTrack() ? (212.0f * u + static_cast<float>(insets.bottom)) : 0.0f;
        const float viewH = static_cast<float>(screenH) - listStartY(static_cast<float>(insets.top)) - hasTrackSpace;
        const float maxScroll = std::max(0.0f, static_cast<float>(visibleItems.size()) * rowStep() - viewH);

        if (!pointerDown && std::abs(scrollVel) > 1.0f) {
            scrollY = std::clamp(scrollY + scrollVel * dt, 0.0f, maxScroll);
            if (scrollY <= 0.0f || scrollY >= maxScroll) scrollVel = 0.0f;
            else scrollVel *= std::exp(-10.0f * dt);
        }

        {
            std::lock_guard<std::mutex> lock(libMutex);
            for (auto &it : visibleItems) {
                float targetA = 1.0f;
                if (it.isDir && it.path != "..") {
                    auto st = dirStates.find(it.path);
                    if (st != dirStates.end() && st->second == DirState::Scanning) targetA = 0.35f;
                }
                it.alpha += (targetA - it.alpha) * std::min(1.0f, dt * 7.0f);
            }
        }

        if (!player::hasTrack()) {
            playerExpand = 0.0f;
            targetExpand = 0.0f;
        } else if (!draggingSheet) {
            const float spring = 1.0f - std::exp(-18.0f * dt);
            playerExpand += (targetExpand - playerExpand) * spring;
            if (std::abs(targetExpand - playerExpand) < 0.001f) playerExpand = targetExpand;
        }

        const float tapSlop = 38.0f * u;
        const float barX = 48.0f * u;
        const float barW = static_cast<float>(screenW) - 96.0f * u;
        const float barY = static_cast<float>(screenH - insets.bottom) - 450.0f * u;

        for (const auto &ev : input::getEvents()) {
            switch (ev.type) {
                case input::EventType::TouchDown:
                    if (ev.touch.id == 0) {
                        pointerDown = true;
                        dragging = false;
                        draggingSheet = false;
                        scrubbing = false;
                        scrollVel = 0.0f;
                        downX = ev.touch.x;
                        downY = lastY = ev.touch.y;
                        lastVy = 0.0f;

                        if (playerExpand > 0.5f && std::abs(ev.touch.y - barY) <= 56.0f * u) {
                            scrubbing = true;
                            scrubRatio = std::clamp((ev.touch.x - barX) / barW, 0.0f, 1.0f);
                            pressedControl = 0;
                            pressedRow = -1;
                        } else {
                            pressedControl = hitControl(ev.touch.x, ev.touch.y);
                            pressedRow = (pressedControl == 0 && playerExpand < 0.5f) ? hitRow(ev.touch.y) : -1;
                        }
                    }
                    break;

                case input::EventType::TouchMove:
                    if (pointerDown && ev.touch.id == 0) {
                        if (scrubbing) {
                            scrubRatio = std::clamp((ev.touch.x - barX) / barW, 0.0f, 1.0f);
                            break;
                        }

                        const float dy = ev.touch.y - lastY;
                        if (dt > 0.0001f) {
                            lastVy = lastVy * 0.5f + (dy / dt) * 0.5f;
                        }

                        if (!dragging && (std::abs(ev.touch.x - downX) + std::abs(ev.touch.y - downY) > tapSlop)) {
                            dragging = true;
                            if (playerExpand > 0.5f || pressedControl == 9) {
                                draggingSheet = true;
                                dragStartExpand = playerExpand;
                                downY = ev.touch.y;
                            }
                            pressedRow = -1;
                            pressedControl = 0;
                        }

                        if (dragging) {
                            if (draggingSheet) {
                                const float travel = std::max(200.0f, static_cast<float>(screenH) - miniH() - static_cast<float>(insets.top + insets.bottom));
                                const float deltaExpand = (downY - ev.touch.y) / travel;
                                playerExpand = std::clamp(dragStartExpand + deltaExpand, 0.0f, 1.0f);
                            } else {
                                scrollY = std::clamp(scrollY - dy, 0.0f, maxScroll);
                                scrollVel = -lastVy;
                            }
                        }
                        lastY = ev.touch.y;
                    }
                    break;

                case input::EventType::TouchUp:
                    if (pointerDown && ev.touch.id == 0) {
                        if (scrubbing) {
                            const float dur = player::dur();
                            if (dur > 0.0f) player::seek(scrubRatio * dur, true);
                        } else if (draggingSheet) {
                            if (lastVy > 700.0f) targetExpand = 0.0f;
                            else if (lastVy < -700.0f) targetExpand = 1.0f;
                            else targetExpand = (playerExpand >= 0.5f) ? 1.0f : 0.0f;
                        } else if (!dragging) {
                            if (pressedControl != 0) runControl(pressedControl);
                            else if (pressedRow >= 0) runRow(pressedRow);
                        }
                        pointerDown = false;
                        dragging = false;
                        draggingSheet = false;
                        scrubbing = false;
                        pressedRow = -1;
                        pressedControl = 0;
                    }
                    break;

                case input::EventType::TouchCancel:
                    if (ev.touch.id == 0) {
                        if (draggingSheet) targetExpand = (playerExpand >= 0.5f) ? 1.0f : 0.0f;
                        pointerDown = false;
                        dragging = false;
                        draggingSheet = false;
                        scrubbing = false;
                        pressedRow = -1;
                        pressedControl = 0;
                    }
                    break;

                case input::EventType::BackPressed:
                    if (playerExpand > 0.5f) {
                        targetExpand = 0.0f;
                    } else if (canGoBack()) {
                        scrollY = navStack.back().savedScroll;
                        scrollVel = 0.0f;
                        navStack.pop_back();
                        rebuildItems();
                    }
                    break;

                default:
                    break;
            }
        }
    }

    std::string_view getFolderTitle() {
        return navStack.empty() ? std::string_view("") : std::string_view(navStack.back().title);
    }

    float getScrollY() { return scrollY; }
    bool canGoBack() { return foldersTab && !navStack.empty(); }
    bool isFoldersTab() { return foldersTab; }
    float getPlayerExpand() { return playerExpand; }
    int getPressedRow() { return pressedRow; }
    int getPressedControl() { return pressedControl; }
    bool isScrubbing() { return scrubbing; }
    float getScrubRatio() { return scrubRatio; }
    std::span<const Item> getItems() { return visibleItems; }

    const bridge::Image& getCoverImage() {
        return activeCover;
    }
}