#include "bridge.h"
#include "update.h"
#include "render.h"
#include "input.h"

#include <jni.h>
#include <android/native_window_jni.h>
#include <android/asset_manager_jni.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <thread>
#include <atomic>
#include <chrono>
#include <mutex>



namespace bridge {

    namespace {
        // Окно и поток рендера
        ANativeWindow* window = nullptr;
        std::thread renderThread;
        std::atomic<bool> running{false};
        std::mutex windowMutex;

        // Состояние EGL
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;

        // Размеры экрана и отступы
        std::atomic<int> width{0};
        std::atomic<int> height{0};
        std::atomic<bool> resized{false};

        std::atomic<int> insetLeft{0};
        std::atomic<int> insetTop{0};
        std::atomic<int> insetRight{0};
        std::atomic<int> insetBottom{0};

        // Связь с Java
        AAssetManager* assetManager = nullptr;
        JavaVM* jvm = nullptr;
        jobject activityRef = nullptr;
        jmethodID requestStorageMethodId = nullptr;
        std::atomic<bool> storagePermissionGranted{false};
        std::mutex jniMutex;

        bool initEGL(ANativeWindow* nativeWindow) {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY) return false;
            if (!eglInitialize(display, nullptr, nullptr)) return false;

            const EGLint attribs[] = {
                    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                    EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                    EGL_RED_SIZE, 8,
                    EGL_GREEN_SIZE, 8,
                    EGL_BLUE_SIZE, 8,
                    EGL_ALPHA_SIZE, 8,
                    EGL_NONE
            };

            EGLConfig config;
            EGLint numConfigs;
            if (!eglChooseConfig(display, attribs, &config, 1, &numConfigs) || numConfigs == 0) return false;

            EGLint format;
            eglGetConfigAttrib(display, config, EGL_NATIVE_VISUAL_ID, &format);
            ANativeWindow_setBuffersGeometry(nativeWindow, 0, 0, format);

            surface = eglCreateWindowSurface(display, config, nativeWindow, nullptr);
            if (surface == EGL_NO_SURFACE) return false;

            const EGLint contextAttribs[] = {
                    EGL_CONTEXT_CLIENT_VERSION, 3,
                    EGL_NONE
            };
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttribs);
            if (context == EGL_NO_CONTEXT) return false;

            if (!eglMakeCurrent(display, surface, surface, context)) return false;

            eglSwapInterval(display, 1);

            width.store(ANativeWindow_getWidth(nativeWindow), std::memory_order_release);
            height.store(ANativeWindow_getHeight(nativeWindow), std::memory_order_release);
            resized.store(true, std::memory_order_release);

            return true;
        }

        void destroyEGL() {
            if (display != EGL_NO_DISPLAY) {
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
                if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
                if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
                eglTerminate(display);
            }
            display = EGL_NO_DISPLAY;
            surface = EGL_NO_SURFACE;
            context = EGL_NO_CONTEXT;
        }

        void loop() {
            ANativeWindow* currentWindow = nullptr;
            {
                std::lock_guard<std::mutex> lock(windowMutex);
                currentWindow = window;
            }

            if (!currentWindow || !initEGL(currentWindow)) return;

            render::init();

            auto lastTime = std::chrono::steady_clock::now();

            while (running.load(std::memory_order_acquire)) {
                if (resized.exchange(false, std::memory_order_acq_rel)) {
                    render::resize(
                            width.load(std::memory_order_acquire),
                            height.load(std::memory_order_acquire)
                    );
                }

                auto now = std::chrono::steady_clock::now();
                float dt = std::chrono::duration<float>(now - lastTime).count();
                lastTime = now;

                if (dt > 0.1f) dt = 0.016f;

                update::update(dt);
                render::draw();

                eglSwapBuffers(display, surface);
            }

            render::release();
            destroyEGL();
        }
    }

    ScreenInsets getScreenInsets() {
        return {
                insetLeft.load(std::memory_order_acquire),
                insetTop.load(std::memory_order_acquire),
                insetRight.load(std::memory_order_acquire),
                insetBottom.load(std::memory_order_acquire)
        };
    }

    AAssetManager* getAssetManager() {
        return assetManager;
    }

    bool hasStoragePermission() {
        return storagePermissionGranted.load(std::memory_order_acquire);
    }

    void requestStoragePermission() {
        std::lock_guard<std::mutex> lock(jniMutex);
        if (!jvm || !activityRef || !requestStorageMethodId) return;

        JNIEnv* env = nullptr;
        bool attached = false;

        if (jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
            if (jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
            attached = true;
        }

        if (env) {
            env->CallVoidMethod(activityRef, requestStorageMethodId);
        }

        if (attached) {
            jvm->DetachCurrentThread();
        }
    }

}



extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    bridge::jvm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeSetAssetManager(JNIEnv* env, jobject, jobject mgr) {
    bridge::assetManager = AAssetManager_fromJava(env, mgr);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeInitActivity(JNIEnv* env, jobject thiz) {
    std::lock_guard<std::mutex> lock(bridge::jniMutex);
    if (bridge::activityRef) {
        env->DeleteGlobalRef(bridge::activityRef);
    }
    bridge::activityRef = env->NewGlobalRef(thiz); // GC такое не трогает
    jclass cls = env->GetObjectClass(thiz);
    bridge::requestStorageMethodId = env->GetMethodID(cls, "requestAllFilesAccess", "()V");
    env->DeleteLocalRef(cls);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeReleaseActivity(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> lock(bridge::jniMutex);
    if (bridge::activityRef) {
        env->DeleteGlobalRef(bridge::activityRef);
        bridge::activityRef = nullptr;
    }
    bridge::requestStorageMethodId = nullptr;
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnStoragePermissionChanged(JNIEnv*, jobject, jboolean granted) {
    bridge::storagePermissionGranted.store(granted == JNI_TRUE, std::memory_order_release);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceCreated(JNIEnv* env, jobject, jobject surface) {
    std::lock_guard<std::mutex> lock(bridge::windowMutex);
    if (bridge::window) {
        ANativeWindow_release(bridge::window);
    }
    bridge::window = ANativeWindow_fromSurface(env, surface);
    bridge::running.store(true, std::memory_order_release);
    bridge::renderThread = std::thread(bridge::loop);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceChanged(JNIEnv*, jobject, jint w, jint h) {
    bridge::width.store(w, std::memory_order_release);
    bridge::height.store(h, std::memory_order_release);
    bridge::resized.store(true, std::memory_order_release);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceDestroyed(JNIEnv*, jobject) {
    bridge::running.store(false, std::memory_order_release);
    if (bridge::renderThread.joinable()) {
        bridge::renderThread.join();
    }
    std::lock_guard<std::mutex> lock(bridge::windowMutex);
    if (bridge::window) {
        ANativeWindow_release(bridge::window);
        bridge::window = nullptr;
    }
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnInsetsChanged(JNIEnv*, jobject, jint l, jint t, jint r, jint b) {
    bridge::insetLeft.store(l, std::memory_order_release);
    bridge::insetTop.store(t, std::memory_order_release);
    bridge::insetRight.store(r, std::memory_order_release);
    bridge::insetBottom.store(b, std::memory_order_release);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnTouch(JNIEnv*, jobject, jint action, jint pointerId, jfloat x, jfloat y, jfloat pressure) {
    const uint16_t normPressure = static_cast<uint16_t>(std::clamp(pressure, 0.0f, 1.0f) * 65535.0f);
    input::pushEvent({
        .type = static_cast<input::EventType>(action),
        .touch = {
            .id = static_cast<uint16_t>(pointerId),
            .pressure = normPressure,
            .x = x,
            .y = y
        }
    });
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnKey(JNIEnv*, jobject, jint action, jint keyCode, jint unicode) {
    input::pushEvent({
        .type = (action == 0) ? input::EventType::KeyDown : input::EventType::KeyUp,
        .key = {
            .code = keyCode,
            .unicode = static_cast<uint32_t>(unicode)
        }
    });
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnBackPressed(JNIEnv*, jobject) {
    input::pushEvent({ .type = input::EventType::BackPressed });
}


}