#include "input.h"
#include <array>
#include <atomic>
#include <bit>
#include <algorithm>


#include <android/log.h>
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FePlayerInput", __VA_ARGS__)

namespace input {

    namespace {
        constexpr size_t QUEUE_CAPACITY = 256; // 2^N потому что & (cap - 1)
        constexpr size_t MAX_POINTERS = 10;

        /* alignas(64) */ std::atomic<size_t> head{0};
        /* alignas(64) */ std::atomic<size_t> tail{0};
        /* alignas(64) */ std::array<Event, QUEUE_CAPACITY> ringBuffer{};

        std::array<Event, QUEUE_CAPACITY> frameEvents{};
        size_t frameEventCount = 0;

        std::array<Pointer, MAX_POINTERS> pointers{};
        uint16_t activeMask = 0;
    }

    void pushEvent(const Event& ev) {
        const size_t currentHead = head.load(std::memory_order_relaxed);
        const size_t nextHead = (currentHead + 1) & (QUEUE_CAPACITY - 1);

        if (nextHead == tail.load(std::memory_order_acquire)) {
            LOGE("Cannot push event (need more capacity)");
            return;
        }

        ringBuffer[currentHead] = ev;
        head.store(nextHead, std::memory_order_release);
    }

    void poll() {
        frameEventCount = 0;

        for (auto& p : pointers) {
            p.deltaX = 0.0f;
            p.deltaY = 0.0f;
        }

        size_t currentTail = tail.load(std::memory_order_relaxed);
        const size_t currentHead = head.load(std::memory_order_acquire);

        while (currentTail != currentHead) {
            const Event& ev = ringBuffer[currentTail];
            frameEvents[frameEventCount++] = ev;

            switch (ev.type) {
                case EventType::TouchDown: {
                    if (ev.touch.id < MAX_POINTERS) {
                        activeMask |= (1u << ev.touch.id);
                        auto& p = pointers[ev.touch.id];
                        p.x = p.startX = ev.touch.x;
                        p.y = p.startY = ev.touch.y;
                        p.deltaX = p.deltaY = 0.0f;
                    }
                    break;
                }
                case EventType::TouchMove: {
                    if (ev.touch.id < MAX_POINTERS) {
                        auto& p = pointers[ev.touch.id];
                        p.deltaX += ev.touch.x - p.x;
                        p.deltaY += ev.touch.y - p.y;
                        p.x = ev.touch.x;
                        p.y = ev.touch.y;
                    }
                    break;
                }
                case EventType::TouchUp:
                case EventType::TouchCancel: {
                    if (ev.touch.id < MAX_POINTERS) {
                        activeMask &= ~(1u << ev.touch.id);
                        auto& p = pointers[ev.touch.id];
                        p.x = ev.touch.x;
                        p.y = ev.touch.y;
                    }
                    break;
                }
                default:
                    break;
            }

            currentTail = (currentTail + 1) & (QUEUE_CAPACITY - 1);
        }

        tail.store(currentTail, std::memory_order_release);
    }

    std::span<const Event> getEvents() {
        return { frameEvents.data(), frameEventCount };
    }

    bool isPointerActive(uint32_t id) {
        return id < MAX_POINTERS && (activeMask & (1u << id)) != 0;
    }

    uint32_t getActivePointerCount() {
        return static_cast<uint32_t>(std::popcount(activeMask));
    }

    const Pointer& getPointer(uint32_t id) {
        return pointers[id < MAX_POINTERS ? id : 0];
    }

}