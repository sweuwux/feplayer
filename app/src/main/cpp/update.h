#pragma once
#include <string_view>

namespace update {
    void update(float dt, bool bg);

    // Тест
    // Данные для отрисовки
    std::string_view getCurrentPath();
    float getScrollY();
    bool hasParentDir();
}