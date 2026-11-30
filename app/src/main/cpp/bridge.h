#pragma once

#include <android/asset_manager.h>
#include <string_view>

namespace bridge {

    struct ScreenInsets {
        int left = 0;
        int top = 0;
        int right = 0;
        int bottom = 0;
    };

    ScreenInsets getScreenInsets();
    AAssetManager* getAssetManager();

    std::string_view getCacheDir();

    bool hasStoragePermission();
    void requestStoragePermission();

}