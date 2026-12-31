// hp_wsi_269.cpp - Android ANativeWindow WsiDriver for DXVK 2.6.9 (Digger1955/dxvk-gplall).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

extern "C" void w64_log(const char* fmt, ...);

#ifdef __ANDROID__
#include <android/native_window.h>
#define VK_USE_PLATFORM_ANDROID_KHR
#endif

#include "src/wsi/wsi_platform.h"
#include "src/wsi/wsi_window.h"
#include "src/wsi/wsi_monitor.h"

extern "C" int w64_user32_mode(int i, int* w, int* h);

namespace {
std::mutex g_mu;
uint32_t g_screen_w = 1280, g_screen_h = 720, g_screen_hz = 60;
uint32_t g_buf_w = 0, g_buf_h = 0;
HWND g_handle = nullptr;
uintptr_t g_generation = 0x2000;
#ifdef __ANDROID__
ANativeWindow* g_window = nullptr;
bool g_screen_fixed = false;
#endif
std::atomic<uint64_t> g_surface_gen{0};

std::mutex g_gate_mu;
std::condition_variable g_gate_cv;
bool g_paused = false;
/* Avoid taking two mutexes on every Android Present. Lifecycle transitions
 * retain the synchronized slow path and wait for all in-flight Presents. */
std::atomic<bool> g_paused_fast{false};
std::atomic<bool> g_target_fast{false};
std::atomic<uint32_t> g_presenting_count{0};
void notify_if_idle() {
    if (g_paused_fast.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> l(g_gate_mu);
        g_gate_cv.notify_all();
    }
}

HMONITOR monitor() { return reinterpret_cast<HMONITOR>(uintptr_t{0x10001}); }
bool have_target() {
#ifdef __ANDROID__
    return g_window != nullptr;
#else
    return false;
#endif
}
bool target_now() { std::lock_guard<std::mutex> l(g_mu); return have_target(); }
void notify_gate() { std::lock_guard<std::mutex> l(g_gate_mu); g_gate_cv.notify_all(); }
}  // namespace

extern "C" {
uint64_t hp_wsi_surface_gen(void) { return g_surface_gen.load(std::memory_order_acquire); }
void* hp_wsi_window_handle(void) { std::lock_guard<std::mutex> l(g_mu); return g_handle; }
void hp_wsi_get_screen(uint32_t* w, uint32_t* h) {
    std::lock_guard<std::mutex> l(g_mu);
    if (w) *w = g_screen_w;
    if (h) *h = g_screen_h;
}
#ifdef __ANDROID__
int hp_wsi_has_window(void) { std::lock_guard<std::mutex> l(g_mu); return g_window != nullptr; }
void hp_wsi_set_screen(uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> l(g_mu);
    g_screen_w = w; g_screen_h = h; g_screen_fixed = true;
    /* Vulkan owns the Android BufferQueue through VkSurfaceKHR. Do not mutate
     * ANativeWindow geometry here: repeated setBuffersGeometry calls while a
     * swapchain is active can renegotiate the BufferQueue underneath Present.
     * Activity.setFixedSize() establishes the render target before SDL starts. */
    g_buf_w = g_buf_h = 0;
    w64_log("[wsi-surface] screen request=%ux%u fixed=1 native=%dx%d (geometry owned by SurfaceView)",
        w, h, g_window ? ANativeWindow_getWidth(g_window) : 0,
        g_window ? ANativeWindow_getHeight(g_window) : 0);
}
void hp_wsi_set_hz(uint32_t hz) {
    std::lock_guard<std::mutex> l(g_mu);
    if (hz >= 24 && hz <= 240) g_screen_hz = hz;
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
            }
        }
        if (g_window) ANativeWindow_release(g_window);
        g_window = window;
        g_target_fast.store(window != nullptr, std::memory_order_release);
        g_buf_w = g_buf_h = 0;
        g_surface_gen.fetch_add(1, std::memory_order_release);
        if (window && !g_handle) g_handle = reinterpret_cast<HWND>(++g_generation);
        w64_log("[wsi-surface] attach gen=%llu native=%dx%d screen=%ux%u buffer=%ux%u",
            (unsigned long long)g_surface_gen.load(std::memory_order_relaxed),
            window ? ANativeWindow_getWidth(window) : 0,
            window ? ANativeWindow_getHeight(window) : 0,
            g_screen_w, g_screen_h, g_buf_w, g_buf_h);
    }
    if (window) notify_gate();
    return g_handle;
}
#else
void* hp_wsi_host_open(uint32_t, uint32_t) { return nullptr; }
int hp_wsi_has_window(void) { return 0; }
void hp_wsi_set_screen(uint32_t w, uint32_t h) { g_screen_w = w; g_screen_h = h; }
void hp_wsi_set_hz(uint32_t hz) { g_screen_hz = hz; }
void* hp_wsi_set_window(void*) { return nullptr; }
#endif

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
}  // extern "C"

namespace dxvk::wsi {

class HpAndroidWsiDriver final : public WsiDriver {
public:
    std::vector<const char*> getInstanceExtensions() override {
        return {
            VK_KHR_SURFACE_EXTENSION_NAME,
#ifdef __ANDROID__
            VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
#endif
        };
    }

    HMONITOR getDefaultMonitor() override { return monitor(); }
    HMONITOR enumMonitors(uint32_t index) override { return index ? nullptr : monitor(); }
    HMONITOR enumMonitors(const LUID*[], uint32_t, uint32_t index) override { return index ? nullptr : monitor(); }

    bool getDisplayName(HMONITOR h, WCHAR (&name)[32]) override {
        if (h != monitor()) return false;
        const WCHAR d[] = { '\\','\\','.','\\','D','I','S','P','L','A','Y','1', 0 };
        std::memset(name, 0, sizeof(name));
        std::memcpy(name, d, sizeof(d));
        return true;
    }

    bool getDesktopCoordinates(HMONITOR h, RECT* r) override {
        if (h != monitor() || !r) return false;
        std::lock_guard<std::mutex> l(g_mu);
        *r = { 0, 0, (LONG)g_screen_w, (LONG)g_screen_h };
        return true;
    }

    bool getDisplayMode(HMONITOR h, uint32_t i, WsiMode* m) override {
        if (h != monitor() || !m) return false;
        int w = 0, hh = 0;
        if (!w64_user32_mode((int)i, &w, &hh)) return false;
        std::lock_guard<std::mutex> l(g_mu);
        *m = { (uint32_t)w, (uint32_t)hh, { g_screen_hz, 1 }, 32, false };
        return true;
    }

    bool getCurrentDisplayMode(HMONITOR h, WsiMode* m) override {
        if (h != monitor() || !m) return false;
        std::lock_guard<std::mutex> l(g_mu);
        *m = { g_screen_w, g_screen_h, { g_screen_hz, 1 }, 32, false };
        return true;
    }

    bool getDesktopDisplayMode(HMONITOR h, WsiMode* m) override { return getCurrentDisplayMode(h, m); }
    WsiEdidData getMonitorEdid(HMONITOR) override { return {}; }

    void getWindowSize(HWND window, uint32_t* w, uint32_t* h) override {
        std::lock_guard<std::mutex> l(g_mu);
        bool ok = have_target() && window != nullptr;
        if (w) *w = ok ? (g_buf_w ? g_buf_w : g_screen_w) : 0;
        if (h) *h = ok ? (g_buf_h ? g_buf_h : g_screen_h) : 0;
    }

    void resizeWindow(HWND window, DxvkWindowState*, uint32_t w, uint32_t h) override {
        std::lock_guard<std::mutex> l(g_mu);
#ifdef __ANDROID__
        const uint32_t requestedW = w, requestedH = h;
        if (g_screen_fixed) { w = g_screen_w; h = g_screen_h; }
        if (g_window && window && (requestedW != g_screen_w || requestedH != g_screen_h)) {
            /* Keep the Win32 window size logical only. Vulkan's surface
             * currentExtent is authoritative on Android; changing the native
             * BufferQueue geometry from ResizeBuffers races active Presents.
             *
             * ResizeBuffers can be called repeatedly with the same dimensions.
             * w64_log flushes synchronously, so logging every identical request
             * adds storage/logcat work to the render thread and worsens frame
             * pacing. Emit only when the rejected request tuple changes. */
            static uint32_t last_req_w = UINT32_MAX, last_req_h = UINT32_MAX;
            static uint32_t last_screen_w = UINT32_MAX, last_screen_h = UINT32_MAX;
            static int last_native_w = -1, last_native_h = -1;
            const int nativeW = ANativeWindow_getWidth(g_window);
            const int nativeH = ANativeWindow_getHeight(g_window);
            if (requestedW != last_req_w || requestedH != last_req_h
                || g_screen_w != last_screen_w || g_screen_h != last_screen_h
                || nativeW != last_native_w || nativeH != last_native_h) {
                w64_log("[wsi-surface] resize ignored requested=%ux%u; fixed surface=%ux%u native=%dx%d",
                    requestedW, requestedH, g_screen_w, g_screen_h, nativeW, nativeH);
                last_req_w = requestedW; last_req_h = requestedH;
                last_screen_w = g_screen_w; last_screen_h = g_screen_h;
                last_native_w = nativeW; last_native_h = nativeH;
            }
        }
        (void)w; (void)h;
#else
        (void)window; (void)w; (void)h;
#endif
    }

    void saveWindowState(HWND, DxvkWindowState*, bool) override {}
    void restoreWindowState(HWND, DxvkWindowState*, bool) override {}
    bool setWindowMode(HMONITOR h, HWND w, DxvkWindowState*, const WsiMode&) override { return h == monitor() && isWindow(w); }
    bool enterFullscreenMode(HMONITOR h, HWND w, DxvkWindowState*, bool) override { return h == monitor() && isWindow(w); }
    bool leaveFullscreenMode(HWND w, DxvkWindowState*) override { return isWindow(w); }
    bool restoreDisplayMode() override { return true; }
    HMONITOR getWindowMonitor(HWND w) override { return isWindow(w) ? monitor() : nullptr; }
    bool isWindow(HWND w) override { std::lock_guard<std::mutex> l(g_mu); return have_target() && w != nullptr; }
    bool isMinimized(HWND) override { return false; }
    bool isOccluded(HWND) override { return false; }
    void updateFullscreenWindow(HMONITOR, HWND, bool) override {}

    VkResult createSurface(HWND, PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkSurfaceKHR* surface) override {
        std::lock_guard<std::mutex> l(g_mu);
        if (!have_target()) return VK_ERROR_SURFACE_LOST_KHR;
#ifdef __ANDROID__
        auto fn = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(gipa(inst, "vkCreateAndroidSurfaceKHR"));
        if (!fn) return VK_ERROR_EXTENSION_NOT_PRESENT;
        VkAndroidSurfaceCreateInfoKHR info{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
        info.window = g_window;
        VkResult result = fn(inst, &info, nullptr, surface);
        if (result == VK_SUCCESS && surface && *surface) {
            auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
                gipa(inst, "vkEnumeratePhysicalDevices"));
            auto getCaps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
                gipa(inst, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
            auto getPresentModes = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
                gipa(inst, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
            auto getSurfaceFormats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(
                gipa(inst, "vkGetPhysicalDeviceSurfaceFormatsKHR"));
            auto enumerateDeviceExtensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
                gipa(inst, "vkEnumerateDeviceExtensionProperties"));
            uint32_t count = 0;
            if (enumerate && getCaps && enumerate(inst, &count, nullptr) == VK_SUCCESS && count) {
                std::vector<VkPhysicalDevice> devices(count);
                if (enumerate(inst, &count, devices.data()) == VK_SUCCESS) {
                    for (uint32_t i = 0; i < count; i++) {
                        if (enumerateDeviceExtensions) {
                            uint32_t extCount = 0;
                            if (enumerateDeviceExtensions(devices[i], nullptr, &extCount, nullptr) == VK_SUCCESS) {
                                std::vector<VkExtensionProperties> extensions(extCount);
                                if (extCount && enumerateDeviceExtensions(devices[i], nullptr, &extCount, extensions.data()) == VK_SUCCESS) {
                                    bool googleTiming = false, presentId = false, presentWait = false;
                                    bool qcomRenderPassTransform = false;
                                    for (const auto& ext : extensions) {
                                        googleTiming |= std::strcmp(ext.extensionName, "VK_GOOGLE_display_timing") == 0;
                                        presentId |= std::strcmp(ext.extensionName, "VK_KHR_present_id") == 0;
                                        presentWait |= std::strcmp(ext.extensionName, "VK_KHR_present_wait") == 0;
                                        qcomRenderPassTransform |= std::strcmp(ext.extensionName, "VK_QCOM_render_pass_transform") == 0;
                                    }
                                    w64_log("[wsi-extensions] device=%u GOOGLE_display_timing=%d KHR_present_id=%d KHR_present_wait=%d QCOM_render_pass_transform=%d",
                                        i, googleTiming ? 1 : 0, presentId ? 1 : 0, presentWait ? 1 : 0,
                                        qcomRenderPassTransform ? 1 : 0);
                                }
                            }
                        }
                        VkSurfaceCapabilitiesKHR caps{};
                        VkResult cr = getCaps(devices[i], *surface, &caps);
                        if (cr != VK_SUCCESS) {
                            w64_log("[wsi-capabilities] device=%u result=%d", i, int(cr));
                            continue;
                        }
                        w64_log("[wsi-capabilities] device=%u minImages=%u maxImages=%u currentExtent=%ux%u minExtent=%ux%u maxExtent=%ux%u currentTransform=%#x supportedTransforms=%#x compositeAlpha=%#x usage=%#x nativeWindow=%dx%d screen=%ux%u trackedBuffer=%ux%u",
                            i, caps.minImageCount, caps.maxImageCount,
                            caps.currentExtent.width, caps.currentExtent.height,
                            caps.minImageExtent.width, caps.minImageExtent.height,
                            caps.maxImageExtent.width, caps.maxImageExtent.height,
                            caps.currentTransform, caps.supportedTransforms, caps.supportedCompositeAlpha, caps.supportedUsageFlags,
                            ANativeWindow_getWidth(g_window), ANativeWindow_getHeight(g_window),
                            g_screen_w, g_screen_h, g_buf_w, g_buf_h);
                        /* Capture the driver's real Android WSI capabilities once at
                         * surface creation. This is intentionally outside Present:
                         * it lets us distinguish a mode/format/transform mismatch
                         * from time spent in the presentation engine. */
                        if (getPresentModes) {
                            uint32_t modeCount = 0;
                            VkResult mr = getPresentModes(devices[i], *surface, &modeCount, nullptr);
                            if (mr == VK_SUCCESS && modeCount) {
                                std::vector<VkPresentModeKHR> modes(modeCount);
                                mr = getPresentModes(devices[i], *surface, &modeCount, modes.data());
                                if (mr == VK_SUCCESS) {
                                    for (uint32_t m = 0; m < modeCount; ++m)
                                        w64_log("[wsi-mode] device=%u mode=%d%s", i, int(modes[m]),
                                            modes[m] == VK_PRESENT_MODE_FIFO_KHR ? " FIFO" :
                                            modes[m] == VK_PRESENT_MODE_MAILBOX_KHR ? " MAILBOX" : "");
                                }
                            } else {
                                w64_log("[wsi-mode] device=%u query result=%d count=%u", i, int(mr), modeCount);
                            }
                        }
                        if (getSurfaceFormats) {
                            uint32_t formatCount = 0;
                            VkResult fr = getSurfaceFormats(devices[i], *surface, &formatCount, nullptr);
                            if (fr == VK_SUCCESS && formatCount) {
                                std::vector<VkSurfaceFormatKHR> formats(formatCount);
                                fr = getSurfaceFormats(devices[i], *surface, &formatCount, formats.data());
                                if (fr == VK_SUCCESS) {
                                    for (uint32_t f = 0; f < formatCount; ++f)
                                        w64_log("[wsi-format] device=%u format=%d colorSpace=%d",
                                            i, int(formats[f].format), int(formats[f].colorSpace));
                                }
                            } else {
                                w64_log("[wsi-format] device=%u query result=%d count=%u", i, int(fr), formatCount);
                            }
                        }
                    }
                }
            } else {
                w64_log("[wsi-capabilities] surface created but capabilities query unavailable");
            }
        }
        return result;
#else
        (void)gipa; (void)inst; (void)surface;
        return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
    }
};

static bool createHpDriver(WsiDriver** driver) {
    *driver = new HpAndroidWsiDriver();
    return true;
}

WsiBootstrap HpAndroidWSI = { "HP", createHpDriver };

}  // namespace dxvk::wsi
