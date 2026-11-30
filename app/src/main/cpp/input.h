#pragma once
#include <android/input.h>
#include <cstdint>
#include <span>

namespace input {

    enum class EventType : uint8_t {
        TouchDown   = AMOTION_EVENT_ACTION_DOWN,
        TouchUp     = AMOTION_EVENT_ACTION_UP,
        TouchMove   = AMOTION_EVENT_ACTION_MOVE,
        TouchCancel = AMOTION_EVENT_ACTION_CANCEL,
        PointerDown = AMOTION_EVENT_ACTION_POINTER_DOWN,
        PointerUp   = AMOTION_EVENT_ACTION_POINTER_UP,
        KeyDown     = 10,
        KeyUp       = 11,
        BackPressed = 12
    };

    struct TouchData {
        uint16_t id;        // ID пальца [0..9]
        uint16_t pressure;  // Сила нажатия [0..65535]
        float x;            // Координата X в пикселях
        float y;            // Координата Y в пикселях
    };

    struct KeyData {
        int32_t code;       // Системный keyCode
        uint32_t unicode;   // UTF-32 символ
    };

    struct alignas(16) Event {
        EventType type;
        union {
            TouchData touch;
            KeyData key;
        };
    };
    // static_assert(sizeof(Event) == 16);

    struct Pointer {
        float x = 0.0f;
        float y = 0.0f;
        float startX = 0.0f;
        float startY = 0.0f;
        float deltaX = 0.0f;
        float deltaY = 0.0f;
    };

    // Вызывается из JNI
    void pushEvent(const Event& ev);

    // Вызывается в начале update(float dt)
    void poll();

    // Все события за текущий кадр
    std::span<const Event> getEvents();

    bool isPointerActive(uint32_t id);
    uint32_t getActivePointerCount();
    const Pointer& getPointer(uint32_t id);

}