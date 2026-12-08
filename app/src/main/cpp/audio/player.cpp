#include "player.h"
#include "decoder.h"
#include "../bridge.h"

#include <oboe/Oboe.h>
#include <atomic>
#include <array>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <string>
#include <vector>

namespace player {

    namespace {
        constexpr size_t HIST_CAPACITY = 32;
        constexpr size_t RING_FRAMES   = 16384;

        std::shared_ptr<oboe::AudioStream> stream;
        uint32_t streamSampleRate = 0;

        std::mutex metaMutex;
        bool trackLoaded = false;
        std::string trackPath;
        std::string trackTitle;
        std::string trackArtist;
        std::vector<uint8_t> trackCover;
        uint32_t trackSampleRate = 0;
        uint8_t trackChannels = 0;
        float trackDuration = 0.0f;
        uint64_t trackTotalFrames = 0;

        std::array<float, RING_FRAMES * 2> ringBuffer{};
        std::atomic<uint64_t> ringRead{0};
        std::atomic<uint64_t> ringWrite{0};

        std::mutex decodeMutex;
        std::condition_variable decodeCv;
        std::thread decodeThread;
        bool decodeThreadStarted = false;
        std::atomic<bool> stopDecodeThread{false};
        std::atomic<bool> endOfFile{false};
        std::atomic<int64_t> pendingSeekFrame{-1};

        std::atomic<uint64_t> cursorFrame{0};
        std::atomic<float> volumeGain{1.0f};
        std::atomic<bool> playing{false};
        std::atomic<bool> inCallback{false};

        std::array<uint64_t, HIST_CAPACITY> seekHistory{};
        size_t historySize = 0;
        size_t historyIndex = 0;
        std::atomic<uint32_t> fadeSamples{0};

        bool openStream(uint32_t sampleRate);

        void notifySystem() {
            std::string t, a;
            std::vector<uint8_t> c;
            {
                std::lock_guard<std::mutex> lock(metaMutex);
                if (!trackLoaded) return;
                t = trackTitle;
                a = trackArtist;
                c = trackCover;
            }
            bridge::syncPlaybackNotification(
                    playing.load(std::memory_order_acquire),
                    t,
                    a,
                    pos(),
                    dur(),
                    c
            );
        }

        void decodeLoop() {
            std::array<float, 2048> temp{};

            while (!stopDecodeThread.load(std::memory_order_acquire)) {
                std::unique_lock<std::mutex> lock(decodeMutex);
                decodeCv.wait(lock, [] {
                    if (stopDecodeThread.load(std::memory_order_acquire)) return true;
                    if (!decoder::isOpen()) return false;
                    if (pendingSeekFrame.load(std::memory_order_acquire) >= 0) return true;
                    const uint64_t used = ringWrite.load(std::memory_order_acquire) - ringRead.load(std::memory_order_acquire);
                    return !endOfFile.load(std::memory_order_acquire) && used < RING_FRAMES / 2;
                });

                if (stopDecodeThread.load(std::memory_order_acquire)) break;
                if (!decoder::isOpen()) continue;

                const int64_t seekTarget = pendingSeekFrame.exchange(-1, std::memory_order_acq_rel);
                if (seekTarget >= 0) {
                    const uint64_t target = static_cast<uint64_t>(seekTarget);
                    decoder::seek(target);
                    ringRead.store(0, std::memory_order_release);
                    ringWrite.store(0, std::memory_order_release);
                    cursorFrame.store(target, std::memory_order_release);
                    endOfFile.store(false, std::memory_order_release);
                    fadeSamples.store(128, std::memory_order_release);
                }

                const uint64_t w = ringWrite.load(std::memory_order_relaxed);
                const uint64_t r = ringRead.load(std::memory_order_acquire);
                const size_t freeFrames = static_cast<size_t>(RING_FRAMES - (w - r));
                if (freeFrames == 0) continue;

                const uint8_t ch = std::max<uint8_t>(1, decoder::getChannels());
                const size_t maxBatch = std::min<size_t>(freeFrames, temp.size() / ch);
                const size_t readCount = decoder::readFrames(temp.data(), maxBatch);

                if (readCount == 0) {
                    endOfFile.store(true, std::memory_order_release);
                    continue;
                }

                for (size_t i = 0; i < readCount; i++) {
                    const size_t slot = ((w + i) & (RING_FRAMES - 1)) * 2;
                    const float left = temp[i * ch];
                    const float right = (ch >= 2) ? temp[i * ch + 1] : left;
                    ringBuffer[slot + 0] = left;
                    ringBuffer[slot + 1] = right;
                }

                ringWrite.store(w + readCount, std::memory_order_release);
            }
        }

        oboe::DataCallbackResult processAudio(void* outData, int32_t numFrames) {
            inCallback.store(true, std::memory_order_release);

            auto* out = static_cast<float*>(outData);
            const size_t totalSamples = static_cast<size_t>(numFrames) * 2;

            if (!trackLoaded || !playing.load(std::memory_order_acquire) || pendingSeekFrame.load(std::memory_order_acquire) >= 0) {
                std::fill_n(out, totalSamples, 0.0f);
                inCallback.store(false, std::memory_order_release);
                return oboe::DataCallbackResult::Continue;
            }

            const uint64_t r = ringRead.load(std::memory_order_relaxed);
            const uint64_t w = ringWrite.load(std::memory_order_acquire);
            const uint64_t avail = (w >= r) ? (w - r) : 0;
            const int32_t frames = static_cast<int32_t>(std::min<uint64_t>(numFrames, avail));

            const float gain = volumeGain.load(std::memory_order_relaxed);
            uint32_t fade = fadeSamples.load(std::memory_order_relaxed);

            for (int32_t i = 0; i < frames; i++) {
                float env = 1.0f;
                if (fade > 0) {
                    env = 1.0f - (static_cast<float>(fade) / 128.0f);
                    fade--;
                }
                const size_t slot = ((r + i) & (RING_FRAMES - 1)) * 2;
                out[i * 2 + 0] = ringBuffer[slot + 0] * gain * env;
                out[i * 2 + 1] = ringBuffer[slot + 1] * gain * env;
            }

            fadeSamples.store(fade, std::memory_order_relaxed);
            ringRead.store(r + static_cast<uint64_t>(frames), std::memory_order_release);
            cursorFrame.fetch_add(static_cast<uint64_t>(frames), std::memory_order_release);

            if ((w - (r + frames)) < RING_FRAMES / 2 && !endOfFile.load(std::memory_order_acquire)) {
                decodeCv.notify_one();
            }

            if (frames < numFrames) {
                std::fill(out + frames * 2, out + totalSamples, 0.0f);
                if (endOfFile.load(std::memory_order_acquire) && avail == 0) {
                    playing.store(false, std::memory_order_release);
                }
            }

            inCallback.store(false, std::memory_order_release);
            return oboe::DataCallbackResult::Continue;
        }

        void handleStreamError(oboe::Result error) {
            if (error != oboe::Result::ErrorDisconnected || streamSampleRate == 0) return;
            if (!openStream(streamSampleRate)) {
                playing.store(false, std::memory_order_release);
                notifySystem();
                return;
            }
            if (playing.exchange(false, std::memory_order_acq_rel)) {
                notifySystem();
            }
        }

        struct StreamCallback : oboe::AudioStreamDataCallback, oboe::AudioStreamErrorCallback {
            oboe::DataCallbackResult onAudioReady(oboe::AudioStream*, void* outData, int32_t numFrames) override {
                return processAudio(outData, numFrames);
            }
            void onErrorAfterClose(oboe::AudioStream*, oboe::Result error) override {
                handleStreamError(error);
            }
        } streamCallback;

        bool openStream(uint32_t sampleRate) {
            if (stream && streamSampleRate == sampleRate && stream->getState() != oboe::StreamState::Closed) {
                return true;
            }
            if (stream) {
                stream->stop();
                stream->close();
                stream.reset();
            }

            oboe::AudioStreamBuilder builder;
            builder.setDirection(oboe::Direction::Output)
                    ->setPerformanceMode(oboe::PerformanceMode::PowerSaving)
                    ->setSharingMode(oboe::SharingMode::Shared)
                    ->setFormat(oboe::AudioFormat::Float)
                    ->setChannelCount(oboe::ChannelCount::Stereo)
                    ->setSampleRate(static_cast<int32_t>(sampleRate))
                    ->setDataCallback(&streamCallback)
                    ->setErrorCallback(&streamCallback);

            if (builder.openStream(stream) != oboe::Result::OK || !stream) return false;
            streamSampleRate = sampleRate;
            return true;
        }
    }

    void shutdown() {
        playing.store(false, std::memory_order_release);
        if (decodeThreadStarted) {
            stopDecodeThread.store(true, std::memory_order_release);
            decodeCv.notify_all();
            if (decodeThread.joinable()) decodeThread.join();
            decodeThreadStarted = false;
        }
        {
            std::lock_guard<std::mutex> lock(decodeMutex);
            decoder::close();
        }
        {
            std::lock_guard<std::mutex> lock(metaMutex);
            trackLoaded = false;
        }
        while (inCallback.load(std::memory_order_acquire)) {}
        if (stream) {
            stream->stop();
            stream->close();
            stream.reset();
        }
        streamSampleRate = 0;
    }

    bool load(std::string_view path) {
        playing.store(false, std::memory_order_release);
        while (inCallback.load(std::memory_order_acquire)) {}

        if (!decodeThreadStarted) {
            stopDecodeThread.store(false, std::memory_order_release);
            decodeThread = std::thread(decodeLoop);
            decodeThreadStarted = true;
        }

        std::lock_guard<std::mutex> decLock(decodeMutex);
        if (!decoder::open(path)) {
            std::lock_guard<std::mutex> metaLock(metaMutex);
            trackLoaded = false;
            return false;
        }

        const uint32_t sr = decoder::getSampleRate();
        if (!openStream(sr)) {
            decoder::close();
            std::lock_guard<std::mutex> metaLock(metaMutex);
            trackLoaded = false;
            return false;
        }

        {
            std::lock_guard<std::mutex> metaLock(metaMutex);
            trackPath = std::string(decoder::getPath());
            trackTitle = std::string(decoder::getTitle());
            trackArtist = std::string(decoder::getArtist());
            auto cov = decoder::getCover();
            trackCover.assign(cov.begin(), cov.end());
            trackSampleRate = sr;
            trackChannels = decoder::getChannels();
            trackDuration = decoder::getDuration();
            trackTotalFrames = decoder::getTotalFrames();
            trackLoaded = true;
        }

        ringRead.store(0, std::memory_order_release);
        ringWrite.store(0, std::memory_order_release);
        pendingSeekFrame.store(-1, std::memory_order_release);
        endOfFile.store(false, std::memory_order_release);
        cursorFrame.store(0, std::memory_order_release);
        fadeSamples.store(128, std::memory_order_release);

        seekHistory[0] = 0;
        historySize = 1;
        historyIndex = 0;

        decodeCv.notify_one();
        return true;
    }

    bool hasTrack() {
        std::lock_guard<std::mutex> lock(metaMutex);
        return trackLoaded;
    }

    std::string_view getPath() { return trackPath; }
    std::string_view getTitle() { return trackTitle; }
    std::string_view getArtist() { return trackArtist; }
    std::span<const uint8_t> getCover() { return trackCover; }

    void play() {
        if (!hasTrack() || !stream) return;
        if (trackTotalFrames > 0 && cursorFrame.load(std::memory_order_acquire) + 512 >= trackTotalFrames) {
            seek(0.0f, false);
        }
        playing.store(true, std::memory_order_release);
        if (stream->getState() != oboe::StreamState::Started) {
            stream->requestStart();
        }
        notifySystem();
    }

    void pause() {
        playing.store(false, std::memory_order_release);
        if (stream && stream->getState() == oboe::StreamState::Started) {
            stream->requestPause();
        }
        notifySystem();
    }

    void toggle() {
        isPlaying() ? pause() : play();
    }

    bool isPlaying() {
        return playing.load(std::memory_order_acquire);
    }

    void seek(float seconds, bool saveHistory) {
        if (!hasTrack() || trackSampleRate == 0) return;

        const float maxDur = dur();
        const float clampedSec = std::clamp(seconds, 0.0f, maxDur);
        const uint64_t targetFrame = static_cast<uint64_t>(clampedSec * static_cast<float>(trackSampleRate));
        const uint64_t prevFrame = cursorFrame.load(std::memory_order_acquire);

        if (saveHistory) {
            if (historySize == 0) {
                seekHistory[0] = prevFrame;
                historySize = 1;
                historyIndex = 0;
            } else if (seekHistory[historyIndex] != prevFrame && historyIndex + 1 < HIST_CAPACITY) {
                seekHistory[++historyIndex] = prevFrame;
                historySize = historyIndex + 1;
            }
            if (historyIndex + 1 < HIST_CAPACITY) {
                seekHistory[++historyIndex] = targetFrame;
                historySize = historyIndex + 1;
            }
        }

        cursorFrame.store(targetFrame, std::memory_order_release);
        pendingSeekFrame.store(static_cast<int64_t>(targetFrame), std::memory_order_release);
        decodeCv.notify_one();
        notifySystem();
    }

    void undoSeek() {
        if (!canUndoSeek() || trackSampleRate == 0) return;
        const float sec = static_cast<float>(seekHistory[--historyIndex]) / static_cast<float>(trackSampleRate);
        seek(sec, false);
    }

    void redoSeek() {
        if (!canRedoSeek() || trackSampleRate == 0) return;
        const float sec = static_cast<float>(seekHistory[++historyIndex]) / static_cast<float>(trackSampleRate);
        seek(sec, false);
    }

    bool canUndoSeek() { return historyIndex > 0 && historySize > 1; }
    bool canRedoSeek() { return historyIndex + 1 < historySize; }

    float pos() {
        if (!hasTrack() || trackSampleRate == 0) return 0.0f;
        return static_cast<float>(cursorFrame.load(std::memory_order_acquire)) / static_cast<float>(trackSampleRate);
    }

    float dur() {
        return hasTrack() ? trackDuration : 0.0f;
    }

    void setVolume(float vol) {
        volumeGain.store(std::clamp(vol, 0.0f, 2.0f), std::memory_order_release);
    }

    float getVolume() {
        return volumeGain.load(std::memory_order_acquire);
    }

}