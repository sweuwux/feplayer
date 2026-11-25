#pragma once
#include <android/asset_manager.h>

namespace bridge {

    struct ScreenInsets {
        int left = 0;
        int top = 0;
        int right = 0;
        int bottom = 0;
    };

    ScreenInsets getScreenInsets();
    AAssetManager* getAssetManager();

    bool hasStoragePermission();
    void requestStoragePermission();

}