#include <jni.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <thread>
#include <atomic>
#include <chrono>
#include <mutex>

#include "update.h"
#include "render.h"
#include "bridge.h"
#include <android/asset_manager_jni.h>

namespace bridge {

    ANativeWindow* window = nullptr;
    std::thread renderThread;
    std::atomic<bool> running{false};
    std::mutex windowMutex;

    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;

    std::atomic<int> width{0};
    std::atomic<int> height{0};
    std::atomic<bool> resized{false};

    AAssetManager* assetManager = nullptr;
    AAssetManager* getAssetManager() { return assetManager; }

    std::atomic<int> insetLeft{0};
    std::atomic<int> insetTop{0};
    std::atomic<int> insetRight{0};
    std::atomic<int> insetBottom{0};

    void onInsetsChanged(int left, int top, int right, int bottom) {
        insetLeft.store(left, std::memory_order_release);
        insetTop.store(top, std::memory_order_release);
        insetRight.store(right, std::memory_order_release);
        insetBottom.store(bottom, std::memory_order_release);
    }

    ScreenInsets getScreenInsets() {
        return {
                insetLeft.load(std::memory_order_acquire),
                insetTop.load(std::memory_order_acquire),
                insetRight.load(std::memory_order_acquire),
                insetBottom.load(std::memory_order_acquire)
        };
    }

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
        if (!eglChooseConfig(display, attribs, &config, 1, &numConfigs) || numConfigs == 0) {
            return false;
        }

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

            if (dt > 0.1f) dt = 0.1f;

            update::update(dt);
            render::draw();

            eglSwapBuffers(display, surface);
        }

        render::release();
        destroyEGL();
    }

    void onSurfaceCreated(JNIEnv* env, jobject javaSurface) {
        std::lock_guard<std::mutex> lock(windowMutex);
        if (window) {
            ANativeWindow_release(window);
        }
        window = ANativeWindow_fromSurface(env, javaSurface);
        running.store(true, std::memory_order_release);
        renderThread = std::thread(loop);
    }

    void onSurfaceChanged(int newWidth, int newHeight) {
        width.store(newWidth, std::memory_order_release);
        height.store(newHeight, std::memory_order_release);
        resized.store(true, std::memory_order_release);
    }

    void onSurfaceDestroyed() {
        running.store(false, std::memory_order_release);
        if (renderThread.joinable()) {
            renderThread.join();
        }
        std::lock_guard<std::mutex> lock(windowMutex);
        if (window) {
            ANativeWindow_release(window);
            window = nullptr;
        }
    }

}

extern "C" {

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceCreated(JNIEnv* env, jobject, jobject surface) {
    bridge::onSurfaceCreated(env, surface);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceChanged(JNIEnv*, jobject, jint width, jint height) {
    bridge::onSurfaceChanged(width, height);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceDestroyed(JNIEnv*, jobject) {
    bridge::onSurfaceDestroyed();
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnInsetsChanged(
        JNIEnv*, jobject, jint left, jint top, jint right, jint bottom) {
    bridge::onInsetsChanged(left, top, right, bottom);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeSetAssetManager(JNIEnv* env, jobject, jobject mgr) {
    bridge::assetManager = AAssetManager_fromJava(env, mgr);
}

}