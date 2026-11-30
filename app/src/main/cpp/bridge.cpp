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

#include <condition_variable>
#include <string>
#include <algorithm>


namespace bridge {

    namespace {
        // Окно и поток рендера
        ANativeWindow *window = nullptr;
        std::thread renderThread;
        std::mutex windowMutex;
        std::condition_variable cv;
        bool threadStarted = false;
        bool hasSurface = false;
        bool glReady = false;

        // Состояние EGL
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        EGLConfig config = nullptr;
        EGLint format = 0;

        // Размеры экрана и отступы
        std::atomic<int> width{0};
        std::atomic<int> height{0};
        std::atomic<bool> resized{false};

        std::atomic<int> insetLeft{0};
        std::atomic<int> insetTop{0};
        std::atomic<int> insetRight{0};
        std::atomic<int> insetBottom{0};

        // Связь с Java
        AAssetManager *assetManager = nullptr;
        std::string cacheDir;
        JavaVM *jvm = nullptr;
        jobject activityRef = nullptr;
        jmethodID requestStorageMethodId = nullptr;
        std::atomic<bool> storagePermissionGranted{false};
        std::mutex jniMutex;

        bool initContext() {
            if (display != EGL_NO_DISPLAY && context != EGL_NO_CONTEXT) {
                return true;
            }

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

            EGLint numConfigs = 0;
            if (!eglChooseConfig(display, attribs, &config, 1, &numConfigs) || numConfigs == 0) {
                return false;
            }

            eglGetConfigAttrib(display, config, EGL_NATIVE_VISUAL_ID, &format);

            const EGLint contextAttribs[] = {
                    EGL_CONTEXT_CLIENT_VERSION, 3,
                    EGL_NONE
            };
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttribs);
            return context != EGL_NO_CONTEXT;
        }

        bool initSurface(ANativeWindow *nativeWindow) {
            if (!nativeWindow || !initContext()) return false;

            ANativeWindow_setBuffersGeometry(nativeWindow, 0, 0, format);

            surface = eglCreateWindowSurface(display, config, nativeWindow, nullptr);
            if (surface == EGL_NO_SURFACE) return false;

            if (!eglMakeCurrent(display, surface, surface, context)) {
                eglDestroySurface(display, surface);
                surface = EGL_NO_SURFACE;
                return false;
            }

            eglSwapInterval(display, 1);

            width.store(ANativeWindow_getWidth(nativeWindow), std::memory_order_release);
            height.store(ANativeWindow_getHeight(nativeWindow), std::memory_order_release);
            resized.store(true, std::memory_order_release);

            if (!glReady) {
                render::init();
                glReady = true;
            }

            return true;
        }

        void destroySurface() {
            if (display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE) {
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
                eglDestroySurface(display, surface);
                surface = EGL_NO_SURFACE;
            }
        }

        void loop() {
            auto lastTime = std::chrono::steady_clock::now();

            while (true) {
                bool canDraw = false;

                {
                    std::lock_guard<std::mutex> lock(windowMutex);
                    if (hasSurface) {
                        if (surface == EGL_NO_SURFACE && window != nullptr) {
                            if (initSurface(window)) {
                                lastTime = std::chrono::steady_clock::now();
                            }
                        }
                        canDraw = (surface != EGL_NO_SURFACE);
                    } else if (surface != EGL_NO_SURFACE) {
                        destroySurface();
                        cv.notify_all();
                    }
                }

                auto now = std::chrono::steady_clock::now();
                float dt = std::chrono::duration<float>(now - lastTime).count();
                lastTime = now;
                if (dt > 0.1f) dt = 0.1f;

                update::update(dt, !canDraw);

                if (canDraw) {
                    if (resized.exchange(false, std::memory_order_acq_rel)) {
                        render::resize(
                            width.load(std::memory_order_acquire),
                            height.load(std::memory_order_acquire)
                        );
                    }
                    render::draw();
                    eglSwapBuffers(display, surface);
                } else {
                    // Когда свернуто: 100 Гц
                    std::this_thread::sleep_until(now + std::chrono::milliseconds(10));
                }
            }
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

    std::string_view getCacheDir() {
        return cacheDir;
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
Java_sweuwux_feplayer_MainActivity_nativeInitActivity(JNIEnv* env, jobject thiz, jstring jCacheDir) {
    std::lock_guard<std::mutex> lock(bridge::jniMutex);
    if (bridge::activityRef) {
        env->DeleteGlobalRef(bridge::activityRef);
    }
    bridge::activityRef = env->NewGlobalRef(thiz); // GC такое не трогает
    jclass cls = env->GetObjectClass(thiz);
    bridge::requestStorageMethodId = env->GetMethodID(cls, "requestAllFilesAccess", "()V");
    env->DeleteLocalRef(cls);

    if (jCacheDir) {
        const char* str = env->GetStringUTFChars(jCacheDir, nullptr);
        if (str) {
            bridge::cacheDir = str;
            env->ReleaseStringUTFChars(jCacheDir, str);
        }
    }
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
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceCreated(JNIEnv* env, jobject, jobject surf) {
    std::lock_guard<std::mutex> lock(bridge::windowMutex);
    if (bridge::window) {
        ANativeWindow_release(bridge::window);
    }
    bridge::window = ANativeWindow_fromSurface(env, surf);
    bridge::hasSurface = true;

    if (!bridge::threadStarted) {
        bridge::threadStarted = true;
        bridge::renderThread = std::thread(bridge::loop);
    }
    bridge::cv.notify_all();
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceChanged(JNIEnv*, jobject, jint w, jint h) {
    bridge::width.store(w, std::memory_order_release);
    bridge::height.store(h, std::memory_order_release);
    bridge::resized.store(true, std::memory_order_release);
}

JNIEXPORT void JNICALL
Java_sweuwux_feplayer_MainActivity_nativeOnSurfaceDestroyed(JNIEnv*, jobject) {
    std::unique_lock<std::mutex> lock(bridge::windowMutex);
    bridge::hasSurface = false;
    bridge::cv.notify_all();

    bridge::cv.wait(lock, [] { return bridge::surface == EGL_NO_SURFACE; });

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