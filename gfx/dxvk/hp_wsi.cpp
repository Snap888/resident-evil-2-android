// hp_wsi.cpp - DXVK window-system integration for the House Party port (from trackmania-port-android).
//
//   Android: presents to the activity's ANativeWindow.
//   Host:    presents to an X window (real, or virtual under Xvfb) so the full
//            pipeline including the swap chain can be tested headless.
//
// The game's Win32 HWND (from user32 CreateWindowExW) is only a token; the real
// presentation target is set by the platform layer (hp_wsi_set_window on
// Android, hp_wsi_host_open on the host).
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <condition_variable>
#include <chrono>

#ifdef __ANDROID__
#include <android/native_window.h>
#include <android/log.h>
#define VK_USE_PLATFORM_ANDROID_KHR
/* VNDK query id; NDK 27 omits this VNDK-only enum from public headers. */
#ifndef ANATIVEWINDOW_QUERY_TRANSFORM_HINT
#define ANATIVEWINDOW_QUERY_TRANSFORM_HINT 8
#endif
#else
#define VK_USE_PLATFORM_XLIB_KHR
#include <X11/Xlib.h>
#undef None
#undef Always
#undef Status
#undef Bool
#endif

#include "src/wsi/wsi_presenter.h"
#include "src/wsi/wsi_window.h"
#include "src/wsi/wsi_monitor.h"
#include "src/dxvk/dxvk_platform_exts.h"

#ifdef __ANDROID__
extern "C" void w64_user32_set_screen(int w, int h);
#endif

namespace {
std::mutex g_mu;
uint32_t g_screen_w = 1280, g_screen_h = 720, g_screen_hz = 60;
uint32_t g_buf_w = 0, g_buf_h = 0;
HWND g_handle = nullptr;
uintptr_t g_generation = 0x1000;
#ifdef __ANDROID__
ANativeWindow* g_window = nullptr;
/* Published by hp_wsi_set_window before the Present gate implementation. */
std::atomic<bool> g_target_fast{false};
#else
Display* g_display = nullptr;
Window g_xwindow = 0;
#endif
// the same HMONITOR as runtime/src/user32.c (HMONITOR_1): Unity pairs the DXGI output with
// MonitorFromWindow by this value, and lists Screen.resolutions from that output
HMONITOR monitor() { return reinterpret_cast<HMONITOR>(uintptr_t{0x10001}); }
bool have_target() {
#ifdef __ANDROID__
    return g_window != nullptr;
#else
    return g_display != nullptr && g_xwindow != 0;
#endif
}
}

extern "C" {
void hp_wsi_get_screen(uint32_t* w, uint32_t* h) { std::lock_guard<std::mutex> l(g_mu); if (w) *w = g_screen_w; if (h) *h = g_screen_h; }
void* hp_wsi_window_handle(void) { std::lock_guard<std::mutex> l(g_mu); return g_handle; }
void hp_wsi_set_hz(uint32_t hz) {
    if (hz < 24 || hz > 240) return;
    std::lock_guard<std::mutex> l(g_mu);
    g_screen_hz = hz;
}

#ifdef __ANDROID__
// The game's screen (render size): DXGI's output modes and the window size come from it, and
// the surface buffers are given that size. Without it the surface could still report the
// display size when the game starts, and the game then rendered into part of a bigger back buffer.
static bool g_screen_fixed = false;
static std::atomic<uint64_t> g_surface_gen{0};
static void hp_wsi_notify_gate(void);
uint64_t hp_wsi_surface_gen(void) { return g_surface_gen.load(std::memory_order_acquire); }
int hp_wsi_has_window(void) { std::lock_guard<std::mutex> l(g_mu); return g_window != nullptr; }
void hp_wsi_set_screen(uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> l(g_mu);
    const uint32_t oldW = g_screen_w, oldH = g_screen_h;
    g_screen_w = w; g_screen_h = h; g_screen_fixed = true;
    // Keep Win32's logical desktop in lockstep with the Android surface target.
    // Otherwise user32 can report 2448x1080 while DXVK is fixed at 1920x1080,
    // causing repeated WM_SIZE / ResizeBuffers oscillation.
    w64_user32_set_screen((int)w, (int)h);
    /* The SurfaceView owns BufferQueue geometry for Vulkan. Mutating it from
     * WSI while a swapchain is active races vkQueuePresentKHR and can trigger
     * repeated OUT_OF_DATE / swapchain rebuild cycles. */
    g_buf_w = g_buf_h = 0;
    if (g_window) {
        __android_log_print(ANDROID_LOG_INFO, "RE2Recomp",
            "[wsi] set_screen %ux%u -> %ux%u native=%dx%d (SurfaceView owns geometry)",
            oldW, oldH, w, h, ANativeWindow_getWidth(g_window), ANativeWindow_getHeight(g_window));
    }
}
void* hp_wsi_set_window(ANativeWindow* window) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (window == g_window) return g_handle;
        if (window) {
            ANativeWindow_acquire(window);
            if (!g_screen_fixed) {
                g_screen_w = (uint32_t)ANativeWindow_getWidth(window);
                g_screen_h = (uint32_t)ANativeWindow_getHeight(window);
                w64_user32_set_screen((int)g_screen_w, (int)g_screen_h);
            }
            g_buf_w = g_buf_h = 0;
            __android_log_print(ANDROID_LOG_INFO, "RE2Recomp",
                "[wsi] attach surface gen=%llu native=%dx%d logical=%ux%u",
                (unsigned long long)(g_surface_gen.load() + 1),
                ANativeWindow_getWidth(window), ANativeWindow_getHeight(window),
                g_screen_w, g_screen_h);
        }
        if (g_window) ANativeWindow_release(g_window);
        g_window = window;
        g_target_fast.store(window != nullptr, std::memory_order_release);
        g_buf_w = g_buf_h = 0;
        g_surface_gen.fetch_add(1, std::memory_order_release);
        int transformHint = 0;
        const int transformQuery = window
            ? ANativeWindow_query(window, ANATIVEWINDOW_QUERY_TRANSFORM_HINT, &transformHint)
            : -1;
        __android_log_print(ANDROID_LOG_INFO, "RE2Recomp",
            "[wsi-surface] transformHint=%#x transformQuery=%d", transformHint, transformQuery);
        /* NDK 27 public native_window.h does not expose
         * ANATIVEWINDOW_QUERY_TRANSFORM_HINT. Keep DXVK 1.9.2 compatible;
         * transform-hint diagnostics are currently available only in the
         * 2.6.9 backend's platform header integration. */
        // The HWND token stays the same for the life of the process: the swap chain keeps
        // it, and a new surface after a pause must still be "its" window.
        if (window && !g_handle) g_handle = reinterpret_cast<HWND>(++g_generation);
    }
    if (window) hp_wsi_notify_gate();
    return g_handle;
}
#else
// Open a real X window (virtual under Xvfb). Returns the HWND token.
void* hp_wsi_host_open(uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_display) {
        XInitThreads();
        g_display = XOpenDisplay(nullptr);
        if (!g_display) return nullptr;
    }
    if (!g_xwindow) {
        int s = DefaultScreen(g_display);
        g_xwindow = XCreateSimpleWindow(g_display, RootWindow(g_display, s), 0, 0, w, h, 0,
                                        BlackPixel(g_display, s), BlackPixel(g_display, s));
        XMapWindow(g_display, g_xwindow);
        XSync(g_display, 0);
    }
    g_screen_w = w; g_screen_h = h;
    g_handle = reinterpret_cast<HWND>(++g_generation);
    return g_handle;
}
void hp_wsi_host_display(void** dpy, unsigned long* win) {
    std::lock_guard<std::mutex> l(g_mu);
    if (dpy) *dpy = g_display;
    if (win) *win = (unsigned long)g_xwindow;
}
#endif
}  // extern "C"

// ---- present gate ------------------------------------------------------------
// While the app is paused or has no surface, the game's Present call waits here
// (with the machine lock released by the caller) instead of presenting to a window
// that is going away. hp_wsi_pause(1, ms) returns once no Present is in flight, or
// after ms milliseconds.
namespace {
std::mutex g_gate_mu;
std::condition_variable g_gate_cv;
bool g_paused = false;
/* Present is normally called once per frame. Keep its hot path lock-free on
 * Android; pause/surface transitions still use the condition-variable slow path. */
std::atomic<bool> g_paused_fast{false};
std::atomic<uint32_t> g_presenting_count{0};
void notify_if_idle() {
    if (g_paused_fast.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> l(g_gate_mu);
        g_gate_cv.notify_all();
    }
}
bool target_now() { std::lock_guard<std::mutex> l(g_mu); return have_target(); }
}
extern "C" {
void hp_wsi_present_begin(void) {
#ifdef __ANDROID__
    if (!g_paused_fast.load(std::memory_order_acquire)
        && g_target_fast.load(std::memory_order_acquire)) {
        g_presenting_count.fetch_add(1, std::memory_order_relaxed);
        if (!g_paused_fast.load(std::memory_order_acquire)
            && g_target_fast.load(std::memory_order_acquire))
            return;
        if (g_presenting_count.fetch_sub(1, std::memory_order_release) == 1)
            notify_if_idle();
    }
#endif
    std::unique_lock<std::mutex> l(g_gate_mu);
    while (g_paused || !target_now()) g_gate_cv.wait_for(l, std::chrono::milliseconds(100));
    g_presenting_count.fetch_add(1, std::memory_order_relaxed);
}
void hp_wsi_present_end(void) {
    if (g_presenting_count.fetch_sub(1, std::memory_order_release) == 1)
        notify_if_idle();
}
void hp_wsi_pause(int paused, int wait_ms) {
    std::unique_lock<std::mutex> l(g_gate_mu);
    g_paused = paused != 0;
    g_paused_fast.store(g_paused, std::memory_order_release);
    g_gate_cv.notify_all();
    if (paused && wait_ms > 0)
        g_gate_cv.wait_for(l, std::chrono::milliseconds(wait_ms), [] {
            return g_presenting_count.load(std::memory_order_acquire) == 0;
        });
}
}
#ifdef __ANDROID__
static void hp_wsi_notify_gate(void) {
    std::lock_guard<std::mutex> l(g_gate_mu);
    g_gate_cv.notify_all();
}
#endif

namespace dxvk {
DxvkPlatformExts DxvkPlatformExts::s_instance;
std::string_view DxvkPlatformExts::getName() { return "HP WSI"; }
DxvkNameSet DxvkPlatformExts::getInstanceExtensions() {
    DxvkNameSet names;
    names.add(VK_KHR_SURFACE_EXTENSION_NAME);
#ifdef __ANDROID__
    names.add(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
#else
    names.add(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
#endif
    return names;
}
DxvkNameSet DxvkPlatformExts::getDeviceExtensions(uint32_t) { return {}; }
void DxvkPlatformExts::initInstanceExtensions() {}
void DxvkPlatformExts::initDeviceExtensions(const DxvkInstance*) {}
}

namespace dxvk::wsi {

VkResult createSurface(HWND window, const Rc<vk::InstanceFn>& vki, VkSurfaceKHR* surface) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!have_target()) return VK_ERROR_SURFACE_LOST_KHR;
#ifdef __ANDROID__
    (void)window;
    auto create = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(vkGetInstanceProcAddr(vki->instance(), "vkCreateAndroidSurfaceKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkAndroidSurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    info.window = g_window;
    return create(vki->instance(), &info, nullptr, surface);
#else
    (void)window;
    auto create = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(vkGetInstanceProcAddr(vki->instance(), "vkCreateXlibSurfaceKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkXlibSurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR};
    info.dpy = g_display; info.window = g_xwindow;
    return create(vki->instance(), &info, nullptr, surface);
#endif
}

HMONITOR getDefaultMonitor() { return monitor(); }
HMONITOR enumMonitors(uint32_t index) { return index ? nullptr : monitor(); }
bool getDisplayName(HMONITOR h, WCHAR (&name)[32]) {
    if (h != monitor()) return false;
    const wchar_t d[] = L"\\\\.\\DISPLAY1"; std::fill(std::begin(name), std::end(name), 0); std::copy(std::begin(d), std::end(d), name);
    return true;
}
bool getDesktopCoordinates(HMONITOR h, RECT* r) {
    if (h != monitor() || !r) return false;
    std::lock_guard<std::mutex> l(g_mu); *r = {0, 0, (LONG)g_screen_w, (LONG)g_screen_h}; return true;
}
bool getCurrentDisplayMode(HMONITOR h, WsiMode* m) {
    if (h != monitor() || !m) return false;
    std::lock_guard<std::mutex> l(g_mu); *m = {g_screen_w, g_screen_h, {g_screen_hz, 1}, 32, false}; return true;
}
bool getDesktopDisplayMode(HMONITOR h, WsiMode* m) { return getCurrentDisplayMode(h, m); }
extern "C" int w64_user32_mode(int i, int* w, int* h);   // runtime/src/user32.c: the same list as EnumDisplaySettings
bool getDisplayMode(HMONITOR h, uint32_t i, WsiMode* m) {
    if (h != monitor() || !m) return false;
    int w = 0, hh = 0;
    if (!w64_user32_mode((int)i, &w, &hh)) return false;
    *m = {(uint32_t)w, (uint32_t)hh, {g_screen_hz, 1}, 32, false};
    return true;
}
void getWindowSize(HWND window, uint32_t* w, uint32_t* h) {
    std::lock_guard<std::mutex> l(g_mu);
    bool ok = have_target() && window != nullptr;   // any game HWND: the runtime has one surface
    if (w) *w = ok ? (g_buf_w ? g_buf_w : g_screen_w) : 0;
    if (h) *h = ok ? (g_buf_h ? g_buf_h : g_screen_h) : 0;
}
void resizeWindow(HWND window, DxvkWindowState*, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> l(g_mu);
#ifdef __ANDROID__
    if (g_window && window) {
        const uint32_t requestedW = w, requestedH = h;
        if (requestedW != g_screen_w || requestedH != g_screen_h) {
            /* ResizeBuffers may repeat an unchanged request. Avoid synchronous
             * logcat writes on every render-thread resize callback. */
            static uint32_t last_req_w = UINT32_MAX, last_req_h = UINT32_MAX;
            static uint32_t last_screen_w = UINT32_MAX, last_screen_h = UINT32_MAX;
            static int last_native_w = -1, last_native_h = -1;
            const int nativeW = ANativeWindow_getWidth(g_window);
            const int nativeH = ANativeWindow_getHeight(g_window);
            if (requestedW != last_req_w || requestedH != last_req_h
                || g_screen_w != last_screen_w || g_screen_h != last_screen_h
                || nativeW != last_native_w || nativeH != last_native_h) {
                __android_log_print(ANDROID_LOG_INFO, "RE2Recomp",
                    "[wsi] resize ignored requested=%ux%u; fixed surface=%ux%u native=%dx%d",
                    requestedW, requestedH, g_screen_w, g_screen_h, nativeW, nativeH);
                last_req_w = requestedW; last_req_h = requestedH;
                last_screen_w = g_screen_w; last_screen_h = g_screen_h;
                last_native_w = nativeW; last_native_h = nativeH;
            }
        }
        /* Android VkSurfaceKHR currentExtent is the source of truth. Never
         * reconfigure the SurfaceView BufferQueue from DXGI ResizeBuffers. */
    }
    (void)w; (void)h;
#else
    (void)window; (void)w; (void)h;
#endif
}
bool isWindow(HWND window) { std::lock_guard<std::mutex> l(g_mu); return have_target() && window != nullptr; }
HMONITOR getWindowMonitor(HWND window) { return isWindow(window) ? monitor() : nullptr; }
bool setWindowMode(HMONITOR h, HWND window, const WsiMode*, bool) { return h == monitor() && isWindow(window); }
bool enterFullscreenMode(HMONITOR h, HWND window, DxvkWindowState*, bool) { return h == monitor() && isWindow(window); }
bool leaveFullscreenMode(HWND window, DxvkWindowState*) { return isWindow(window); }
bool restoreDisplayMode(HMONITOR h) { return h == monitor(); }

}  // namespace dxvk::wsi
