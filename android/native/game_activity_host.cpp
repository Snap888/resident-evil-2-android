#include <android/log.h>
#include <android/native_window.h>
#include <android/looper.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>

#include <atomic>
#include <cstdint>

#define TAG "RE3GameActivity"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)

namespace {
std::atomic<ANativeWindow*> g_window{nullptr};
std::atomic<uint32_t> g_window_generation{0};

void handle_app_cmd(android_app* app, int32_t cmd) {
    switch (cmd) {
    case APP_CMD_INIT_WINDOW: {
        ANativeWindow* window = app->window;
        if (window) {
            ANativeWindow_acquire(window);
            ANativeWindow* old = g_window.exchange(window, std::memory_order_acq_rel);
            if (old) ANativeWindow_release(old);
            const uint32_t generation = g_window_generation.fetch_add(1, std::memory_order_relaxed) + 1;
            LOGI("window attached generation=%u size=%dx%d format=%d",
                 generation, ANativeWindow_getWidth(window),
                 ANativeWindow_getHeight(window), ANativeWindow_getFormat(window));
        }
        break;
    }
    case APP_CMD_TERM_WINDOW: {
        ANativeWindow* old = g_window.exchange(nullptr, std::memory_order_acq_rel);
        if (old) ANativeWindow_release(old);
        LOGI("window detached");
        break;
    }
    case APP_CMD_START:
        LOGI("activity start");
        break;
    case APP_CMD_RESUME:
        LOGI("activity resume");
        break;
    case APP_CMD_PAUSE:
        LOGI("activity pause");
        break;
    case APP_CMD_STOP:
        LOGI("activity stop");
        break;
    case APP_CMD_GAINED_FOCUS:
        LOGI("focus gained");
        break;
    case APP_CMD_LOST_FOCUS:
        LOGI("focus lost");
        break;
    case APP_CMD_CONFIG_CHANGED:
        LOGI("configuration changed");
        break;
    case APP_CMD_WINDOW_RESIZED:
        LOGI("window resized");
        break;
    case APP_CMD_WINDOW_REDRAW_NEEDED:
        LOGI("window redraw requested");
        break;
    case APP_CMD_CONTENT_RECT_CHANGED:
        LOGI("content rect changed");
        break;
    case APP_CMD_LOW_MEMORY:
        LOGW("low memory warning");
        break;
    case APP_CMD_SAVE_STATE:
        LOGI("save state requested");
        break;
    case APP_CMD_DESTROY:
        LOGI("activity destroy requested");
        break;
    default:
        break;
    }
}
} // namespace

extern "C" __attribute__((visibility("default")))
void android_main(android_app* app) {
    if (!app) return;
    app->userData = nullptr;
    app->onAppCmd = handle_app_cmd;
    LOGI("GameActivity native glue started");

    while (!app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        // This host currently owns lifecycle only; block until Android delivers
        // an event instead of spinning at 100% CPU while a window is attached.
        const int ident = ALooper_pollOnce(-1, nullptr, &events,
                                           reinterpret_cast<void**>(&source));
        if (ident >= 0 && source) source->process(app, source);
        if (ident == ALOOPER_POLL_ERROR) {
            LOGW("ALooper_pollOnce returned error");
            break;
        }
    }

    ANativeWindow* old = g_window.exchange(nullptr, std::memory_order_acq_rel);
    if (old) ANativeWindow_release(old);
    LOGI("GameActivity native glue stopped");
}
