#include "decoder.h"

#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <fileref.h>
#include <tpropertymap.h>

#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

namespace decoder {

    namespace {
        AMediaExtractor* extractor = nullptr;
        AMediaCodec* codec = nullptr;

        std::string filePath;
        std::string title;
        std::string artist;
        std::vector<uint8_t> cover;

        uint32_t sampleRate = 0;
        uint8_t channels = 0;
        int32_t pcmEncoding = 2;
        float durationSec = 0.0f;
        uint64_t totalFrames = 0;

        bool inputEos = false;
        bool outputEos = false;
        uint64_t skipFrames = 0;

        std::vector<float> stash;
        size_t stashOffset = 0;

        void readMetadata() {
            TagLib::FileRef ref(filePath.c_str(), false);
            if (ref.isNull() || !ref.file()) return;

            if (ref.tag()) {
                TagLib::String t = ref.tag()->title();
                TagLib::String a = ref.tag()->artist();
                if (!t.isEmpty()) title = t.to8Bit(true);
                if (!a.isEmpty()) artist = a.to8Bit(true);
            }

            auto pics = ref.complexProperties("PICTURE");
            if (!pics.isEmpty()) {
                auto it = pics.front().find("data");
                if (it != pics.front().end()) {
                    TagLib::ByteVector pic = it->second.toByteVector();
                    const auto* p = reinterpret_cast<const uint8_t*>(pic.data());
                    cover.assign(p, p + pic.size());
                }
            }
        }

        void updateFormat(AMediaFormat* fmt) {
            int32_t sr = 0;
            int32_t ch = 0;
            AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, &sr);
            AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);
            AMediaFormat_getInt32(fmt, "pcm-encoding", &pcmEncoding);

            if (sr > 0) sampleRate = static_cast<uint32_t>(sr);
            if (ch > 0) channels = static_cast<uint8_t>(ch);
        }

        void decodeChunk(const uint8_t* src, size_t bytes) {
            if (stashOffset >= stash.size()) {
                stash.clear();
                stashOffset = 0;
            } else if (stashOffset > 0) {
                stash.erase(stash.begin(), stash.begin() + static_cast<ptrdiff_t>(stashOffset));
                stashOffset = 0;
            }

            const size_t base = stash.size();
            if (pcmEncoding == 4) {
                const size_t n = bytes / 4;
                stash.resize(base + n);
                std::memcpy(stash.data() + base, src, n * sizeof(float));
            } else if (pcmEncoding == 21) {
                const size_t n = bytes / 3;
                stash.resize(base + n);
                for (size_t i = 0; i < n; i++) {
                    int32_t v = (src[i * 3] << 8) | (src[i * 3 + 1] << 16) | (src[i * 3 + 2] << 24);
                    stash[base + i] = static_cast<float>(v >> 8) / 8388608.0f;
                }
            } else if (pcmEncoding == 22) {
                const size_t n = bytes / 4;
                const auto* s = reinterpret_cast<const int32_t*>(src);
                stash.resize(base + n);
                for (size_t i = 0; i < n; i++) {
                    stash[base + i] = static_cast<float>(s[i]) / 2147483648.0f;
                }
            } else {
                const size_t n = bytes / 2;
                const auto* s = reinterpret_cast<const int16_t*>(src);
                stash.resize(base + n);
                for (size_t i = 0; i < n; i++) {
                    stash[base + i] = static_cast<float>(s[i]) / 32768.0f;
                }
            }
        }
    }

    bool open(std::string_view path) {
        close();
        if (path.empty()) return false;

        filePath = path;
        readMetadata();

        int fd = ::open(filePath.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            close();
            return false;
        }

        uint8_t hdr[12]{};
        const ssize_t hdrLen = ::pread(fd, hdr, sizeof(hdr), 0);
        if (hdrLen <= 0 || !check({hdr, static_cast<size_t>(hdrLen)}, nullptr)) {
            ::close(fd);
            close();
            return false;
        }

        extractor = AMediaExtractor_new();
        media_status_t st = AMediaExtractor_setDataSourceFd(extractor, fd, 0, LONG_MAX);
        ::close(fd);

        if (st != AMEDIA_OK) { close(); return false; }

        int trackIndex = -1;
        AMediaFormat* fmt = nullptr;
        const char* mime = nullptr;

        const size_t trackCount = AMediaExtractor_getTrackCount(extractor);
        for (size_t i = 0; i < trackCount; i++) {
            AMediaFormat* f = AMediaExtractor_getTrackFormat(extractor, i);
            const char* m = nullptr;
            if (AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &m) && m && std::strncmp(m, "audio/", 6) == 0) {
                trackIndex = static_cast<int>(i);
                fmt = f;
                mime = m;
                break;
            }
            AMediaFormat_delete(f);
        }

        if (trackIndex < 0 || !fmt || !mime) {
            close();
            return false;
        }

        const char* str = nullptr;
        if (title.empty() && AMediaFormat_getString(fmt, "title", &str) && str) title = str;
        if (artist.empty() && AMediaFormat_getString(fmt, "artist", &str) && str) artist = str;

        updateFormat(fmt);

        int64_t durUs = 0;
        if (AMediaFormat_getInt64(fmt, AMEDIAFORMAT_KEY_DURATION, &durUs) && durUs > 0 && sampleRate > 0) {
            durationSec = static_cast<float>(durUs) / 1000000.0f;
            totalFrames = (static_cast<uint64_t>(durUs) * sampleRate) / 1000000ULL;
        }

        AMediaFormat_setInt32(fmt, "pcm-encoding", 4);
        AMediaExtractor_selectTrack(extractor, trackIndex);

        codec = AMediaCodec_createDecoderByType(mime);
        if (!codec || AMediaCodec_configure(codec, fmt, nullptr, nullptr, 0) != AMEDIA_OK) {
            AMediaFormat_delete(fmt);
            close();
            return false;
        }

        AMediaCodec_start(codec);
        if (AMediaFormat* outFmt = AMediaCodec_getOutputFormat(codec)) {
            updateFormat(outFmt);
            AMediaFormat_delete(outFmt);
        }

        AMediaFormat_delete(fmt);
        return sampleRate > 0 && channels > 0;
    }

    void close() {
        if (codec) {
            AMediaCodec_stop(codec);
            AMediaCodec_delete(codec);
            codec = nullptr;
        }
        if (extractor) {
            AMediaExtractor_delete(extractor);
            extractor = nullptr;
        }

        filePath.clear();
        title.clear();
        artist.clear();
        cover.clear();
        stash.clear();
        stashOffset = 0;

        sampleRate = 0;
        channels = 0;
        pcmEncoding = 2;
        durationSec = 0.0f;
        totalFrames = 0;
        inputEos = false;
        outputEos = false;
        skipFrames = 0;
    }

    bool isOpen() {
        return codec != nullptr;
    }

    bool check(std::span<const uint8_t> header, Format* dst) {
        Format fmt = Format::Unknown;
        if (header.size() >= 4) {
            const uint8_t* h = header.data();
            switch (h[0]) {
                case 'I': if (h[1] == 'D' && h[2] == '3') fmt = Format::Mp3; break;
                case 0xFF: if ((h[1] & 0xE0) == 0xE0) fmt = Format::Mp3; break;
                case 'R': if (header.size() >= 12 && h[1] == 'I' && h[2] == 'F' &&  h[3] == 'F'
                                 && h[8] == 'W' &&   h[9] == 'A'&& h[10] == 'V' && h[11] == 'E') { fmt = Format::Wav; } break;
                case 'f': if (h[1] == 'L' && h[2] == 'a' && h[3] == 'C') fmt = Format::Flac; break;
                case 'O': if (h[1] == 'g' && h[2] == 'g' && h[3] == 'S') fmt = Format::Ogg; break;
                default: if (header.size() >= 8 && h[4] == 'f' && h[5] == 't' && h[6] == 'y' && h[7] == 'p') { fmt = Format::M4a; } break;
            }
        }
        if (dst) *dst = fmt;
        return fmt != Format::Unknown;
    }

    std::string_view getStringFromFormat(Format fmt) {
        static constexpr std::string_view names[] = {
                "UNKNOWN", "MP3", "WAV", "FLAC", "OGG", "M4A"
        };
        const auto idx = static_cast<size_t>(fmt);
        return (idx < std::size(names)) ? names[idx] : names[0];
    }

    bool seek(uint64_t targetFrame) {
        if (!codec || !extractor || sampleRate == 0) return false;

        if (totalFrames > 0 && targetFrame >= totalFrames) {
            targetFrame = totalFrames - 1;
        }

        const int64_t targetUs = static_cast<int64_t>((targetFrame * 1000000ULL) / sampleRate);
        AMediaExtractor_seekTo(extractor, targetUs, AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
        AMediaCodec_flush(codec);

        stash.clear();
        stashOffset = 0;
        inputEos = false;
        outputEos = false;

        const int64_t actualUs = AMediaExtractor_getSampleTime(extractor);
        if (actualUs >= 0) {
            const uint64_t actualFrame = (static_cast<uint64_t>(actualUs) * sampleRate) / 1000000ULL;
            skipFrames = (targetFrame > actualFrame) ? (targetFrame - actualFrame) : 0;
        } else {
            skipFrames = 0;
        }

        return true;
    }

    size_t readFrames(float* dst, size_t maxFrames) {
        if (!codec || !extractor || channels == 0 || maxFrames == 0) return 0;

        size_t copiedFrames = 0;
        while (copiedFrames < maxFrames) {
            const size_t availFrames = (stash.size() - stashOffset) / channels;
            if (availFrames > 0) {
                if (skipFrames > 0) {
                    const size_t toSkip = static_cast<size_t>(std::min<uint64_t>(skipFrames, availFrames));
                    stashOffset += toSkip * channels;
                    skipFrames -= toSkip;
                    continue;
                }

                const size_t toCopy = std::min(maxFrames - copiedFrames, availFrames);
                const size_t samplesToCopy = toCopy * channels;
                std::memcpy(
                        dst + copiedFrames * channels,
                        stash.data() + stashOffset,
                        samplesToCopy * sizeof(float)
                );
                stashOffset += samplesToCopy;
                copiedFrames += toCopy;
                continue;
            }

            if (outputEos) break;

            if (!inputEos) {
                ssize_t inIdx = AMediaCodec_dequeueInputBuffer(codec, 2000);
                if (inIdx >= 0) {
                    size_t cap = 0;
                    uint8_t* buf = AMediaCodec_getInputBuffer(codec, inIdx, &cap);
                    ssize_t len = AMediaExtractor_readSampleData(extractor, buf, cap);
                    if (len < 0) {
                        AMediaCodec_queueInputBuffer(codec, inIdx, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        inputEos = true;
                    } else {
                        AMediaCodec_queueInputBuffer(codec, inIdx, 0, len, AMediaExtractor_getSampleTime(extractor), 0);
                        AMediaExtractor_advance(extractor);
                    }
                }
            }

            AMediaCodecBufferInfo info{};
            ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(codec, &info, 2000);
            if (outIdx >= 0) {
                if (info.size > 0) {
                    size_t cap = 0;
                    if (const uint8_t* buf = AMediaCodec_getOutputBuffer(codec, outIdx, &cap)) {
                        decodeChunk(buf + info.offset, info.size);
                    }
                }
                if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outputEos = true;
                AMediaCodec_releaseOutputBuffer(codec, outIdx, false);
            } else if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                if (AMediaFormat* newFmt = AMediaCodec_getOutputFormat(codec)) {
                    updateFormat(newFmt);
                    AMediaFormat_delete(newFmt);
                }
            }
        }

        return copiedFrames;
    }

    std::string_view getPath() { return filePath; }
    std::string_view getTitle() { return title; }
    std::string_view getArtist() { return artist; }
    std::span<const uint8_t> getCover() { return cover; }
    uint32_t getSampleRate() { return sampleRate; }
    uint8_t getChannels() { return channels; }
    float getDuration() { return durationSec; }
    uint64_t getTotalFrames() { return totalFrames; }

}