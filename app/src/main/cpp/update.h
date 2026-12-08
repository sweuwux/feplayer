#pragma once
#include "bridge.h"
#include <string>
#include <string_view>
#include <span>

namespace update {

    struct Item {
        std::string path;
        std::string title;
        std::string subtitle;
        bool isDir = false;
        float alpha = 1.0f;
    };

    void update(float dt, bool bg);
    void onResize(int width, int height);

    void playPrevTrack();
    void playNextTrack();

    std::string_view getFolderTitle();
    float getScrollY();
    bool canGoBack();
    bool isFoldersTab();
    float getPlayerExpand();

    int getPressedRow();
    int getPressedControl();
    bool isScrubbing();
    float getScrubRatio();

    std::span<const Item> getItems();
    const bridge::Image& getCoverImage();
}