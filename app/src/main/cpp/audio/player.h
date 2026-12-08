#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace player {

    // Жизненный цикл и загрузка
    void shutdown();
    bool load(std::string_view path);
    bool hasTrack();

    // Информация о текущем треке
    std::string_view getPath();
    std::string_view getTitle();
    std::string_view getArtist();
    std::span<const uint8_t> getCover();

    // Управление воспроизведением
    void play();
    void pause();
    void toggle();
    bool isPlaying();

    // Перемотка и история
    void seek(float seconds, bool saveHistory = true);
    void undoSeek();
    void redoSeek();
    bool canUndoSeek();
    bool canRedoSeek();

    float pos();
    float dur();

    // Звук
    void setVolume(float vol);
    float getVolume();
}