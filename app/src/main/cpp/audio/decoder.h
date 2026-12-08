#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace decoder {

    enum class Format : uint8_t {
        Unknown = 0,
        Mp3,
        Wav,
        Flac,
        Ogg,
        M4a
    };

    bool check(std::span<const uint8_t> header, Format* dst = nullptr);
    std::string_view getStringFromFormat(Format fmt);

    bool open(std::string_view path);
    void close();
    bool isOpen();

    bool seek(uint64_t targetFrame);
    size_t readFrames(float* dst, size_t maxFrames);

    std::string_view getPath();
    std::string_view getTitle();
    std::string_view getArtist();
    std::span<const uint8_t> getCover();

    uint32_t getSampleRate();
    uint8_t  getChannels();
    float    getDuration();
    uint64_t getTotalFrames();

}