#pragma once

#include <android/asset_manager.h>
#include <string_view>
#include <span>
#include <cstdint>
#include <vector>

namespace bridge {

    struct ScreenInsets {
        int left = 0;
        int top = 0;
        int right = 0;
        int bottom = 0;
    };

    struct Image {
        int width = 0;
        int height = 0;
        uint32_t avgColor = 0xFF1C1C22;
        std::vector<uint8_t> rgba;
    };

    Image decodeImage(std::span<const uint8_t> encoded);


    ScreenInsets getScreenInsets();
    AAssetManager* getAssetManager();

    std::string_view getCacheDir();

    bool hasStoragePermission();
    void requestStoragePermission();

    void syncPlaybackNotification(
        bool playing,
        std::string_view title,
        std::string_view artist,
        float posSec,
        float durSec,
        std::span<const uint8_t> cover
    );
}