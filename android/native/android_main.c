/*
 * android_main.c - SDL3 entry on Android for Resident Evil 2 / Biohazard RE:2 (RE Engine, DX11).
 * SDLActivity calls SDL_main on its SDLThread with <game dir> <user dir>.
 */
#define _GNU_SOURCE
#include "w64.h"
#include <SDL3/SDL.h>
#include <android/log.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <jni.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <ucontext.h>
#include <unistd.h>

void *hp_wsi_set_window(ANativeWindow *window);
int hp_wsi_has_window(void);
void hp_wsi_set_screen(uint32_t w, uint32_t h);
void hp_wsi_pause(int paused, int wait_ms);
void hp_dxvk_save_pipeline_cache(void) __attribute__((weak));
int hp_dxvk_load_backend(const char *ver, const char *userdir, void *vk_gipa);
const char *hp_dxvk_backend_name(void);
void re2LoadCustomVulkanDriver(const char *tempDir);
void *re2GetVulkanInstanceProcAddr(void);
const char *re2GetVulkanDriverSummary(void);
const char *re2GetDetectedGpu(void);
void w64_user32_set_screen(int w, int h);
void w64_user32_post_input(uint32_t msg, uint64_t wp, uint64_t lp);
void w64_user32_key_state(int vk, int down);
void w64_user32_mouse_pos(int x, int y);
void w64_user32_raw_mouse(int dx, int dy, uint16_t buttons, int16_t wheel);
void w64_user32_key(int vk, int down);
void w64_user32_click(int x, int y);
void w64_user32_hold_frames(int n);
unsigned long hp_present_count(void);
void w64_xinput_set(int idx, int connected, uint16_t buttons, uint8_t lt, uint8_t rt,
                    int16_t lx, int16_t ly, int16_t rx, int16_t ry);

extern __thread uint8_t *w64_teb;
CPU *w64_cpu(void);
const char *w64_current_hostfn(void);
int w64_user32_mode(int i, int *w, int *h);
void w64_jit_flush_cache(void) __attribute__((weak));

static void on_fault(int sig, siginfo_t *si, void *uc)
{
    void *hpc = NULL;
    unsigned long long lr = 0, sp = 0;
#if defined(__aarch64__)
    if (uc) {
        const mcontext_t *mc = &((ucontext_t *)uc)->uc_mcontext;
        hpc = (void *)(uintptr_t)mc->pc;
        lr = (unsigned long long)mc->regs[30];
        sp = (unsigned long long)mc->sp;
    }
#elif defined(__x86_64__)
    if (uc) hpc = (void *)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
#endif
    Dl_info dli;
    memset(&dli, 0, sizeof dli);
    const char *hsym = (hpc && dladdr(hpc, &dli) && dli.dli_sname) ? dli.dli_sname : "?";
    const char *hobj = (hpc && dli.dli_fname) ? dli.dli_fname : "?";
    uint64_t gva = 0;
    size_t goff = 0;
#ifdef W64_LAZY_JIT
    extern uint64_t w64_jit_lookup_host_pc(size_t host_pc, size_t *off_out);
    if (hpc) gva = w64_jit_lookup_host_pc((size_t)(uintptr_t)hpc, &goff);
#endif
    w64_log("[CRASH] signal %d addr=%p host_pc=%p (%s in %s) lr=%#llx sp=%#llx guest_fn=%#llx+%#zx last_hostfn=%s",
            sig, si ? si->si_addr : NULL, hpc, hsym, hobj, lr, sp,
            (unsigned long long)gva, goff, w64_current_hostfn());
#ifdef W64_LAZY_JIT
    { void w64_jit_sync_fault(CPU *c); if (w64_teb) w64_jit_sync_fault(w64_cpu()); }
#endif
    if (w64_teb) w64_backtrace(w64_cpu());
    fflush(stderr);
    _exit(128 + sig);
}

void w64_shutdown(int code)
{
    if (w64_jit_flush_cache) w64_jit_flush_cache();
    if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
    w64_log("[android] exit %d", code);
    _exit(code);
}

static void env_from_property(void)
{
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("debug.re2recomp.env", v);
    if (!v[0]) return;
    char *save = NULL;
    for (char *t = strtok_r(v, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = 0;
        setenv(t, eq + 1, 1);
        __android_log_print(ANDROID_LOG_INFO, "RE2Recomp", "env %s=%s", t, eq + 1);
    }
}

static int g_rc = -1;
static void *pak_cache_worker(void *arg)
{
    (void)arg;
    w64_log("[pak-disk-cache] background preparation started");
    w64_pak_disk_cache_prepare();
    return NULL;
}

static void *game_thread(void *arg)
{
    (void)arg;
    /* Load the executable first. PAK copying is asynchronous by default; the
     * launcher can explicitly request a pre-gameplay wait for external sources. */
    if (w64_load(w64_gamedir)) { w64_log("[android] cannot load the game from %s", w64_gamedir); g_rc = 2; return NULL; }
    /* Imported app-storage always uses the PAK disk cache. Direct/SAF game
     * folders use it only when explicitly enabled in the launcher. The worker
     * copies archives in the background and publishes redirects after validation. */
    const char *game_storage = getenv("RE2_GAME_STORAGE");
    const char *pak_cache_opt_in = getenv("RE2_PAK_DISK_CACHE");
    int use_pak_cache = !game_storage || !strcmp(game_storage, "app-storage")
        || (pak_cache_opt_in && atoi(pak_cache_opt_in) != 0);
    const char *pak_cache_wait = getenv("RE2_PAK_DISK_CACHE_WAIT");
    int wait_for_external_cache = game_storage && strcmp(game_storage, "app-storage") != 0
        && pak_cache_wait && atoi(pak_cache_wait) != 0;
    if (use_pak_cache && wait_for_external_cache) {
        w64_log("[pak-disk-cache] prelaunch wait enabled; preparing external PAK copies before gameplay");
        w64_pak_disk_cache_prepare();
        w64_log("[pak-disk-cache] prelaunch preparation finished; entering game");
    } else if (use_pak_cache) {
        pthread_t cache_thread;
        if (!pthread_create(&cache_thread, NULL, pak_cache_worker, NULL)) {
            pthread_detach(cache_thread);
        } else {
            w64_log("[pak-disk-cache] background worker creation failed; using original PAKs");
        }
    } else {
        w64_log("[pak-disk-cache] skipped for direct game storage (%s); enable External PAK cache in launcher to copy archives into app storage",
            game_storage);
    }
    g_rc = w64_run_entry();
    w64_log("[android] game returned %d", g_rc);
    w64_shutdown(g_rc);
    return NULL;
}

static SDL_Window *g_win;
static SDL_AudioStream *g_astream;
static int g_ach = 2;
static pthread_mutex_t g_audio_mu = PTHREAD_MUTEX_INITIALIZER;

static void attach_surface(void)
{
    ANativeWindow *nw = SDL_GetPointerProperty(SDL_GetWindowProperties(g_win), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
    hp_wsi_set_window(nw);
    w64_log("[android] surface %p", (void *)nw);
}

#define WM_ACTIVATEAPP 0x001C

/* Android bionic can return completely free allocator pages to the system
 * when the app is backgrounded. This is deliberately limited to lifecycle
 * transitions; never run heap purging from the render/audio hot paths. */
static void re2_heap_trim(void)
{
#ifdef M_PURGE
    int rc = mallopt(M_PURGE, 0);
    w64_log("[memory] bionic heap purge requested on background rc=%d", rc);
#else
    w64_log("[memory] bionic M_PURGE unavailable in this NDK; heap purge skipped");
#endif
}

static bool SDLCALL app_lifecycle_watch(void *userdata, SDL_Event *e)
{
    (void)userdata;
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        if (g_astream) {
            SDL_PauseAudioStreamDevice(g_astream);
            SDL_ClearAudioStream(g_astream);
        }
        w64_user32_post_input(WM_ACTIVATEAPP, 0, 0);
        /* Activity visibility transitions are not equivalent to Vulkan
         * ANativeWindow destruction. Launcher -> game Activity can emit
         * WILL_ENTER_BACKGROUND while SDL's Surface is being handed off.
         * Keep the native-window reference and VkSurface alive: detaching here
         * invalidates DXVK's WSI surface and can strand menu presents on some
         * Turnip builds. */
        hp_wsi_pause(1, 2000);
        /* Persist DXVK 1.9.2/2.6.9 pipeline caches after Present has drained.
         * Keep the ANativeWindow/VkSurface attached: this app's Activity hand-off
         * must not invalidate the live Vulkan surface. */
        if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
        re2_heap_trim();
        w64_log("[android] paused (surface retained; WSI gated; caches saved; heap purge requested)");
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        attach_surface();
        hp_wsi_pause(0, 0);
        if (g_astream) SDL_ResumeAudioStreamDevice(g_astream);
        w64_user32_post_input(WM_ACTIVATEAPP, 1, 0);
        w64_log("[android] foreground resumed; WSI present gate opened");
    }
    return true;
}

/* ---- audio: WASAPI -> single smooth SDL3 stereo float stream ---- */
static int g_dev_frames = 1024;
int w64_audio_sink_open(int rate, int channels)
{
    pthread_mutex_lock(&g_audio_mu);
    if (g_astream) {
        pthread_mutex_unlock(&g_audio_mu);
        return 0;
    }
    const char *ll_env = getenv("W64_AUDIO_LL");
    int low_latency = (ll_env && *ll_env) ? atoi(ll_env) : 1;
    SDL_SetHint(SDL_HINT_ANDROID_LOW_LATENCY_AUDIO, low_latency ? "1" : "0");
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, low_latency ? "512" : "1024");
    SDL_AudioSpec spec = { SDL_AUDIO_F32, channels, rate };
    g_astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!g_astream && low_latency) {
        low_latency = 0;
        SDL_SetHint(SDL_HINT_ANDROID_LOW_LATENCY_AUDIO, "0");
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
        g_astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    }
    if (!g_astream) {
        w64_log("[android] audio: %s", SDL_GetError());
        pthread_mutex_unlock(&g_audio_mu);
        return -1;
    }
    g_ach = channels;
    SDL_AudioSpec dev_spec = { 0 };
    int dev_frames = 0;
    SDL_AudioDeviceID dev_id = SDL_GetAudioStreamDevice(g_astream);
    if (dev_id && SDL_GetAudioDeviceFormat(dev_id, &dev_spec, &dev_frames) && dev_frames > 0)
        g_dev_frames = dev_frames;
    w64_log("[android] audio opened: driver=%s dev=%dHz %dch frames=%d (req=%dHz %dch) ll=%d",
            SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
            dev_spec.freq, dev_spec.channels, g_dev_frames, rate, channels, low_latency);
    SDL_ResumeAudioStreamDevice(g_astream);
    pthread_mutex_unlock(&g_audio_mu);
    return 0;
}
void w64_audio_sink_write(const float *frames, int n) { if (g_astream) SDL_PutAudioStreamData(g_astream, frames, n * g_ach * (int)sizeof(float)); }
int w64_audio_sink_queued(void) { return g_astream ? SDL_GetAudioStreamQueued(g_astream) / (g_ach * (int)sizeof(float)) : 0; }
int w64_audio_sink_dev_frames(void) { return g_dev_frames; }

/* ---- gamepads -> XInput pad 0 (SDL hardware gamepad + on-screen PadView) ---- */
static SDL_Gamepad *g_pad;
static struct { uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } g_hw, g_vpad;
static pthread_mutex_t g_pad_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_sw, g_sh;

static void pad_publish(void)
{
    pthread_mutex_lock(&g_pad_mu);
    #define PICK(f) (g_vpad.f ? g_vpad.f : g_hw.f)
    w64_xinput_set(0, 1, g_hw.buttons | g_vpad.buttons,
                   g_hw.lt > g_vpad.lt ? g_hw.lt : g_vpad.lt,
                   g_hw.rt > g_vpad.rt ? g_hw.rt : g_vpad.rt,
                   PICK(lx), PICK(ly), PICK(rx), PICK(ry));
    #undef PICK
    pthread_mutex_unlock(&g_pad_mu);
}

static uint16_t xbutton(int b)
{
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return 0x1000; case SDL_GAMEPAD_BUTTON_EAST: return 0x2000;
    case SDL_GAMEPAD_BUTTON_WEST: return 0x4000; case SDL_GAMEPAD_BUTTON_NORTH: return 0x8000;
    case SDL_GAMEPAD_BUTTON_BACK: return 0x20; case SDL_GAMEPAD_BUTTON_START: return 0x10;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return 0x40; case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return 0x80;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return 0x100; case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return 0x200;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return 0x1; case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return 0x2;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return 0x4; case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return 0x8;
    }
    return 0;
}

static int16_t inv(int16_t v) { return v == -32768 ? 32767 : (int16_t)-v; }

static void gamepad_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (!g_pad) { g_pad = SDL_OpenGamepad(e->gdevice.which); w64_log("[android] gamepad %s", g_pad ? SDL_GetGamepadName(g_pad) : "?"); }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (g_pad && SDL_GetGamepadID(g_pad) == e->gdevice.which) { SDL_CloseGamepad(g_pad); g_pad = NULL; memset(&g_hw, 0, sizeof g_hw); }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        uint16_t m = xbutton(e->gbutton.button);
        if (e->gbutton.down) g_hw.buttons |= m; else g_hw.buttons &= (uint16_t)~m;
        break;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        int16_t v = e->gaxis.value;
        switch (e->gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX: g_hw.lx = v; break;
        case SDL_GAMEPAD_AXIS_LEFTY: g_hw.ly = inv(v); break;
        case SDL_GAMEPAD_AXIS_RIGHTX: g_hw.rx = v; break;
        case SDL_GAMEPAD_AXIS_RIGHTY: g_hw.ry = inv(v); break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: g_hw.lt = (uint8_t)(v > 0 ? v >> 7 : 0); break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: g_hw.rt = (uint8_t)(v > 0 ? v >> 7 : 0); break;
        }
        break;
    }
    default: return;
    }
    pad_publish();
}

JNIEXPORT void JNICALL Java_ch_plum_re2recomp_Re2Activity_nativeSetPad(JNIEnv *env, jclass cls, jint buttons, jint lt, jint rt,
                                                                       jint lx, jint ly, jint rx, jint ry)
{
    (void)env; (void)cls;
    pthread_mutex_lock(&g_pad_mu);
    g_vpad.buttons = (uint16_t)buttons; g_vpad.lt = (uint8_t)lt; g_vpad.rt = (uint8_t)rt;
    g_vpad.lx = (int16_t)lx; g_vpad.ly = (int16_t)ly; g_vpad.rx = (int16_t)rx; g_vpad.ry = (int16_t)ry;
    pthread_mutex_unlock(&g_pad_mu);
    pad_publish();
}

static void *tap_thread(void *arg)
{
    uint64_t packed = (uint64_t)(uintptr_t)arg;
    int px = (int)(uint32_t)(packed & 0xFFFFFFFFu);
    int py = (int)(uint32_t)(packed >> 32);
    w64_user32_click(px, py);
    return NULL;
}

JNIEXPORT void JNICALL Java_ch_plum_re2recomp_Re2Activity_nativeTap(JNIEnv *env, jclass cls, jfloat x, jfloat y)
{
    (void)env; (void)cls;
    int px = (int)(x * (float)(g_sw > 0 ? g_sw : 1280));
    int py = (int)(y * (float)(g_sh > 0 ? g_sh : 720));
    uint64_t packed = (uint64_t)(uint32_t)px | ((uint64_t)(uint32_t)py << 32);
    pthread_t th;
    if (pthread_create(&th, NULL, tap_thread, (void *)(uintptr_t)packed) == 0) pthread_detach(th);
}

JNIEXPORT void JNICALL Java_ch_plum_re2recomp_Re2Activity_nativeLook(JNIEnv *env, jclass cls, jfloat dx, jfloat dy)
{
    (void)env; (void)cls;
    int mx = (int)(dx * (float)(g_sw > 0 ? g_sw : 1280) * 1.2f);
    int my = (int)(dy * (float)(g_sh > 0 ? g_sh : 720) * 1.2f);
    if (mx || my) w64_user32_raw_mouse(mx, my, 0, 0);
}

extern void w64_jit_stats(uint64_t *compiled_out, uint64_t *cached_out) __attribute__((weak));
JNIEXPORT jlongArray JNICALL Java_ch_plum_re2recomp_Re2Activity_nativeBootStats(JNIEnv *env, jclass cls)
{
    (void)cls;
    uint64_t comp = 0, cached = 0;
    if (w64_jit_stats) w64_jit_stats(&comp, &cached);
    /* hp_present_count is the runtime bridge to the selected DXVK plugin.
     * hp_native_present_count belongs to the D3D callback and is not exported
     * by libmain; using that stale name kept both the boot overlay and FPS HUD
     * stuck at zero even while DXGI was presenting frames. */
    uint64_t presents = (uint64_t)hp_present_count();
    jlong vals[3] = { (jlong)comp, (jlong)cached, (jlong)presents };
    jlongArray out = (*env)->NewLongArray(env, 3);
    if (out) (*env)->SetLongArrayRegion(env, out, 0, 3, vals);
    return out;
}

JNIEXPORT void JNICALL Java_ch_plum_re2recomp_Re2Activity_nativeKey(JNIEnv *env, jclass cls, jint vk, jboolean down)
{
    (void)env; (void)cls;
    if (vk) w64_user32_key((int)vk, down ? 1 : 0);
}

static int vk_from_scancode(int sc)
{
    if (sc >= 4 && sc <= 29) return 'A' + (sc - 4);
    if (sc >= 30 && sc <= 38) return '1' + (sc - 30);
    if (sc == 39) return '0';
    if (sc >= 58 && sc <= 69) return 0x70 + (sc - 58);
    switch (sc) {
    case 40: return 0x0D; case 41: return 0x1B; case 42: return 0x08; case 43: return 0x09; case 44: return 0x20;
    case 45: return 0xBD; case 46: return 0xBB; case 47: return 0xDB; case 48: return 0xDD; case 49: return 0xDC;
    case 51: return 0xBA; case 52: return 0xDE; case 53: return 0xC0; case 54: return 0xBC; case 55: return 0xBE;
    case 56: return 0xBF; case 57: return 0x14;
    case 73: return 0x2D; case 74: return 0x24; case 75: return 0x21; case 76: return 0x2E; case 77: return 0x23;
    case 78: return 0x22; case 79: return 0x27; case 80: return 0x25; case 81: return 0x28; case 82: return 0x26;
    case 224: case 228: return 0x11;
    case 225: case 229: return 0x10;
    case 226: case 230: return 0x12;
    }
    return 0;
}

static void key(const SDL_KeyboardEvent *k)
{
    int vk = vk_from_scancode(k->scancode);
    if (vk) w64_user32_key(vk, k->type == SDL_EVENT_KEY_DOWN);
}

static void mkdirs(const char *path)
{
    char buf[1400];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0777); *p = '/'; }
    }
    mkdir(buf, 0777);
}

/* Seed re2_config.ini into <userdir>/game_overlay/ on first run or whenever the user
 * switches Resolution, Graphics Preset, or FPS cap in the launcher (original PC folder stays RO).
 * Uses exact RE Engine DX11 INI keys & inverted boolean indices (0 = On, 1 = Off) verified on device. */
static void seed_re2_config(const char *userdir, int sw, int sh, int fps_cap, const char *preset)
{
    char dir[1400], p[1500], mp[1500];
    snprintf(dir, sizeof dir, "%s/game_overlay", userdir);
    mkdirs(dir);
    snprintf(p, sizeof p, "%s/re2_config.ini", dir);
    snprintf(mp, sizeof mp, "%s/.cfg_re2_v9", userdir);
    long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    uint64_t ram = (pages > 0 && ps > 0) ? (uint64_t)pages * (uint64_t)ps : (8ull << 30);
    int low_ram = (ram <= (9ull << 30));
    int is_low = (preset && strcmp(preset, "low") == 0);
    int is_high = (preset && strcmp(preset, "high") == 0);
    const char *il_env = getenv("HP_RE2_INTERLACED");
    const char *gpu_name = re2GetDetectedGpu();
    int adreno7 = gpu_name && (strstr(gpu_name, "Adreno7") || strstr(gpu_name, "Adreno 7"));
    const char *mobile_perf_env = getenv("HP_RE2_MOBILE_PERF");
    int mobile_perf = !mobile_perf_env || atoi(mobile_perf_env) != 0;
    /* RE Engine temporal Interlaced rendering cuts G-buffer/deferred-lighting work by ~42%.
     * Keep the original Low/low-RAM policy, and enable it on high-resolution Adreno 7xx
     * sessions by default: the 8 Gen 2/Adreno 740 native-1080p High profile is GPU-bound.
     * HP_RE2_MOBILE_PERF=0 restores the full Progressive path; HP_RE2_INTERLACED remains
     * the explicit final override for controlled A/B testing. */
    const int adreno7_mobile_high = mobile_perf && adreno7 && sw >= 1920;
    int auto_il = is_low || (low_ram && (fps_cap == 30 || sw >= 1600))
                  || adreno7_mobile_high;
    int rmethod = (il_env && *il_env) ? (atoi(il_env) != 0 ? 1 : 0) : (auto_il ? 1 : 0);
    const char *fsr_env = getenv("HP_RE2_FSR");
    int fsr_ovr = (fsr_env && *fsr_env) ? atoi(fsr_env) : -1;
    char want_sig[128], have_sig[128] = "";
    snprintf(want_sig, sizeof want_sig, "%s:%d:%dx%d:r%d:m%d:f%d\n",
             preset ? preset : "balanced", fps_cap, sw, sh, low_ram, rmethod, fsr_ovr);
    FILE *mf = fopen(mp, "rb");
    if (mf) {
        size_t n = fread(have_sig, 1, sizeof have_sig - 1, mf);
        have_sig[n] = 0;
        fclose(mf);
    }
    if (access(p, F_OK) == 0 && strcmp(have_sig, want_sig) == 0) return;

    int res_idx = 0;
    for (int i = 0, mw = 0, mh = 0; w64_user32_mode(i, &mw, &mh); i++) {
        if (mw == sw && mh == sh) res_idx = i;
    }

    /* Default: Balanced.
     * - >=12 GB flagships (e.g. Odin 3 / Adreno 830): full Progressive, 3 GB tex, 8x AF, High mesh/shadows,
     *   HBAO+, Mid Volumetrics, SSR, SSSS, Contact Shadows, FXAA+TAA, FSR Ultra Quality.
     * - <=8 GB devices (e.g. Tab S8 Ultra / Adreno 730): mobile thermal Balanced — High 1 GB tex, 8x AF,
     *   Mid mesh, 512px Shadows + Shadow Cache, SSAO, Low Volumetrics, Bloom, TAA, Lens Distortion off
     *   (sharper + faster), Interlaced + resolution-scaled FSR (UQ @ <=720p, Quality @ 900p, Balanced @ 1080p+)
     *   for sustained locked 30 fps even at 900p/1080p under Snapdragon 8 Gen 1 thermal equilibrium. */
    int tex = 5, samp = 4, mesh = 2, aa = 3, shd = 3, ao = 2, flare = 0;
    int vol = 1, refl = 0, ssss = 0, dof = 1, lens = 2, cshd = 0, part = 0, fsr = 1;
    if (is_low) {
        /* Crisp 0.5-1 GB textures + 2x AF + Shadow Cache + FSR for maximum headroom. */
        tex = low_ram ? 2 : 3; samp = 2; mesh = 1; aa = 1; shd = 1; ao = 0; flare = 1;
        vol = 0; refl = 1; ssss = 1; dof = 1; lens = 0; cshd = 1; part = 1;
        fsr = (low_ram && sw >= 1920) ? 3 : 2;
    } else if (is_high) {
        /* Preserve the full High preset. Use the game's native FSR 1 Quality
         * mode to reduce the internal pixel workload while keeping the output
         * at the display resolution. HP_RE2_FSR=0 disables it; values 1..4
         * select the engine's FSR quality levels. */
        tex = 6; samp = 5; mesh = 3; aa = 3;
        shd = 4; ao = 2; flare = 0; vol = 2;
        refl = 0; ssss = 0; dof = 0; lens = 2; cshd = 0; part = 0;
        fsr = 2;
    } else if (low_ram) {
        tex = 3; samp = 4; mesh = 1; aa = 2; shd = 1; ao = 1; flare = 1;
        vol = 0; refl = 1; ssss = 1; dof = 1; lens = 0; cshd = 1; part = 1;
        fsr = (sw >= 1920) ? 3 : (sw >= 1500) ? 2 : 1;
    }
    if (fsr_ovr >= 0 && fsr_ovr <= 4) fsr = fsr_ovr;
    /* Always use PCFrame_Rate=2 (Variable) in RE2 so the precision monotonic pacer in
     * hp_native_present() is the single source of truth for 30/60 FPS pacing (avoids double-limiting
     * with RE2's FIXING30 sleeper and prevents 150-300 fps menu thermal spikes on 120 Hz MAILBOX). */
    int fr = 2;
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f,
        "[Render]\r\n"
        "Capability=DirectX11\r\n"
        "TargetPlatform=DirectX11\r\n"
        "MainMenu=True\r\n"
        "LastCrashReport=\r\n"
        "[RenderConfig]\r\n"
        "RenderConfigEnable=True\r\n"
        "NormalWindowResolution=%d,%d\r\n"
        "FullScreenMode=False\r\n"
        "WindowMode=Borderless\r\n"
        "VSync=False\r\n"
        "FramerateSetting=%s\r\n"
        "PCDXver=DirectX11\r\n"
        "PCColorSpace=0\r\n"
        "PCWindowMode=2\r\n"
        "PCResolution=%d\r\n"
        "PCRefreshRate=0\r\n"
        "PCFrame_Rate=%d\r\n"
        "PCVSync=1\r\n"
        "PCRenderingMethod=%d\r\n"
        "PCImage_Quality=5\r\n"
        "PCTextureQuality=%d\r\n"
        "PCSamplerQuality=%d\r\n"
        "PCMeshQuality=%d\r\n"
        "PCAntiAliasing=%d\r\n"
        "PCMotionBlurEnable=1\r\n"
        "PCShadowQuality=%d\r\n"
        "PCShadowCacheEnable=0\r\n"
        "PCAOSetting=%d\r\n"
        "PCBloomEnable=0\r\n"
        "PCLensFlareEnable=%d\r\n"
        "PCVolumeLight=%d\r\n"
        "PCReflection=%d\r\n"
        "PCSSSS=%d\r\n"
        "PCDOF=%d\r\n"
        "PCLensDistortion=%d\r\n"
        "PCFilmGrainNoise=1\r\n"
        "PCContactShadow=%d\r\n"
        "PCParticleLight=%d\r\n"
        "PCGIReflection=0\r\n"
        "PCRaytracingReflection=0\r\n"
        "PCFidelityFXResolution=%d\r\n"
        "PCRaytracingAO=0\r\n"
        "[Display]\r\n"
        "HDRmode=0\r\n",
        sw, sh, "VARIABLE",
        res_idx, fr, rmethod, tex, samp, mesh, aa, shd, ao, flare, vol, refl, ssss, dof, lens, cshd, part, fsr);
    fclose(f);
    mf = fopen(mp, "wb");
    if (mf) { fputs(want_sig, mf); fclose(mf); }
    w64_log("[android] wrote re2_config.ini (DX11 Borderless %dx%d, preset=%s, %d fps, gpu=%s, mobile_perf=%d, adreno7_mobile_high=%d, rmethod=%d, fsr=%d, tex=%d, mesh=%d, shadow=%d, ao=%d, volume=%d, low_ram=%d)",
            sw, sh, preset ? preset : "balanced", fps_cap, gpu_name ? gpu_name : "unknown",
            mobile_perf, adreno7_mobile_high, rmethod, fsr, tex, mesh, shd, ao, vol, low_ram);
}

__attribute__((visibility("default"))) int SDL_main(int argc, char *argv[])
{
    env_from_property();
    /* Temporary opt-in-by-default telemetry: records actual bound D3D11 color/depth
     * target dimensions so FSR scaling can be verified against the Android output. */
    if (!getenv("HP_RE2_RT_TRACE")) setenv("HP_RE2_RT_TRACE", "0", 0);
    snprintf(w64_gamedir, sizeof w64_gamedir, "%s", argc > 1 ? argv[1] : "/sdcard/Android/data/ch.plum.re2recomp/files/game");
    snprintf(w64_userdir, sizeof w64_userdir, "%s", argc > 2 ? argv[2] : "/sdcard/Android/data/ch.plum.re2recomp/files/user");
    mkdir(w64_userdir, 0777);
    setenv("DXVK_STATE_CACHE_PATH", w64_userdir, 0);
    setenv("DXVK_LOG_PATH", w64_userdir, 0);
    {
        const char *mcache_env = getenv("RE2_MESA_CACHE_DIR");
        char mcache[1200];
        if (mcache_env && *mcache_env)
            snprintf(mcache, sizeof mcache, "%s", mcache_env);
        else
            snprintf(mcache, sizeof mcache, "%s/mesa_cache", w64_userdir);
        mkdirs(mcache);
        setenv("MESA_SHADER_CACHE_DIR", mcache, 0);
        setenv("XDG_CACHE_HOME", mcache, 0);
        /* Large RE Engine pipelines benefit from a persistent Mesa/Turnip disk cache. */
        if (!getenv("MESA_SHADER_CACHE_MAX_SIZE")) setenv("MESA_SHADER_CACHE_MAX_SIZE", "1G", 0);
        if (!getenv("MESA_SHADER_CACHE_DISABLE")) setenv("MESA_SHADER_CACHE_DISABLE", "0", 0);
        w64_log("[shader-cache] Mesa disk cache: %s (max=%s, enabled=%s)",
                mcache, getenv("MESA_SHADER_CACHE_MAX_SIZE"),
                getenv("MESA_SHADER_CACHE_DISABLE") && atoi(getenv("MESA_SHADER_CACHE_DISABLE")) ? "no" : "yes");
    }
    /* Avoid unnecessary mid-frame render-pass splits on tile-based mobile GPUs (Adreno/Mali). */
    setenv("HP_DXVK_IMPLICIT_FLUSH", "0", 0);
    /* Frame pacing telemetry writes synchronous aggregate log records. Keep it
     * opt-in so normal gameplay does not pay diagnostic I/O on the render path. */
    if (!getenv("HP_PACER_TRACE")) setenv("HP_PACER_TRACE", "0", 0);
    w64_log("[perf] frame-pacer trace=%s (opt-in)", 
            getenv("HP_PACER_TRACE") && atoi(getenv("HP_PACER_TRACE")) ? "ON" : "OFF");
    /* Sampled guest JIT profiling is opt-in: its per-call sampling path is not part of normal gameplay. */
    if (!getenv("W64_JIT_PROFILE")) setenv("W64_JIT_PROFILE", "0", 0);
    w64_log("[perf] sampled guest JIT profiler=%s", getenv("W64_JIT_PROFILE") && atoi(getenv("W64_JIT_PROFILE")) ? "ON" : "OFF");
    /* Bounded sequential look-ahead for shared/FUSE PAK storage: 128 KiB,
     * one low-priority request, queued only after consecutive large reads. */
    if (!getenv("W64_PAK_PREFETCH_SHARED")) setenv("W64_PAK_PREFETCH_SHARED", "1", 0);
    {
        char errp[1200];
        snprintf(errp, sizeof errp, "%s/stderr.log", w64_userdir);
        if (freopen(errp, "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 0);
    }
    {
        static uint8_t altstack[1 << 16];
        stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack };
        sigaltstack(&ss, NULL);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_fault;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGABRT, &sa, NULL);
    }
    if (!getenv("DXVK_CONFIG_FILE")) {
        const char *fe0 = getenv("W64_FPS_CAP");
        int fcap0 = (fe0 && atoi(fe0) == 30) ? 30 : 60;
        /* Keep a small amount of CPU/GPU overlap on Android. A one-frame
         * DXGI latency semaphore can starve GPU-bound menus/scenes when the
         * Android surface is FIFO and the device enforces >=4 swapchain images.
         * Two frames retain bounded latency while allowing the GPU to stay fed. */
        int frame_latency = 2;
        const char *fl_env = getenv("RE2_DXVK_FRAME_LATENCY");
        if (fl_env && *fl_env) {
            int requested = atoi(fl_env);
            if (requested >= 1 && requested <= 4) frame_latency = requested;
        }
        /* Two DXVK compiler workers leave more CPU time for RE Engine and
         * Android audio/driver threads on Snapdragon big.LITTLE devices.
         * Allow 1..4 workers for controlled A/B tests. */
        int compiler_threads = 2;
        const char *ct_env = getenv("RE2_DXVK_COMPILER_THREADS");
        if (ct_env && *ct_env) {
            int requested = atoi(ct_env);
            if (requested >= 1 && requested <= 4) compiler_threads = requested;
        }
        const char *mobile_tuning_env = getenv("RE2_DXVK_MOBILE_TUNING");
        int mobile_tuning = mobile_tuning_env && *mobile_tuning_env && atoi(mobile_tuning_env) != 0;
        const char *dxvk_backend = getenv("RE2_DXVK_BACKEND");
        int dxvk_269 = dxvk_backend && !strcmp(dxvk_backend, "2.6.9");
        const char *gpu_prof = getenv("RE2_GPU_PROFILE");
        int gpu_profile = gpu_prof && *gpu_prof && atoi(gpu_prof) != 0;
        /* The pinned 1.9.2 port has the detailed per-frame workload profiler
         * (HP_GPU_PROF); 2.6.9 has a separate non-blocking timestamp query ring
         * (HP_GPU_TIMESTAMPS). Never enable both implementations together. */
        if (gpu_profile) {
            if (dxvk_269) {
                setenv("HP_GPU_PROF", "0", 1);
                setenv("HP_GPU_TIMESTAMPS", "1", 1);
            } else {
                setenv("HP_GPU_PROF", "1", 1);
                setenv("HP_GPU_TIMESTAMPS", "0", 1);
            }
        } else {
            setenv("HP_GPU_PROF", "0", 1);
            setenv("HP_GPU_TIMESTAMPS", "0", 1);
        }
        w64_log("[perf] DXVK GPU workload profiler=%s backend=%s implementation=%s",
                gpu_profile ? "ON" : "OFF", dxvk_269 ? "2.6.9" : "1.9.2",
                gpu_profile ? (dxvk_269 ? "async-command-list-timestamps" : "detailed-renderpass-profiler") : "disabled");
        char confp[1200];
        snprintf(confp, sizeof confp, "%s/dxvk.conf", w64_userdir);
        FILE *cf = fopen(confp, "w");
        if (cf) {
            fprintf(cf,
                "d3d11.disableMsaa = True\n"
                "d3d11.relaxedBarriers = True\n"
                "d3d11.floatControls = False\n"
                "dxvk.numCompilerThreads = %d\n"
                /* GPLALL documents unstable frame pacing with minimum
                 * swapchain latency under VSync/FIFO on GPU-bound workloads. */
                "dxvk.minSwapchainLatency = False\n"
                "dxgi.maxFrameLatency = %d\n",
                compiler_threads,
                frame_latency);
            if (mobile_tuning) {
                /* Common options supported by both pinned backends. Keep the
                 * tessellation clamp at the documented minimum (8); 4 is invalid. */
                fprintf(cf,
                    "d3d11.cachedDynamicResources = vi\n"
                    "d3d11.invariantPosition = False\n"
                    "d3d11.maxTessFactor = 8\n"
                    "d3d11.samplerAnisotropy = 2\n");
                if (dxvk_269) {
                    /* These options were added in the DXVK 2.x line. */
                    fprintf(cf,
                        "d3d11.relaxedGraphicsBarriers = True\n"
                        "dxvk.tilerMode = True\n"
                        "dxvk.enableGraphicsPipelineLibrary = Auto\n");
                }
            }
            w64_log("[perf] DXVK compiler threads=%d (RE2_DXVK_COMPILER_THREADS=1..4)", compiler_threads);
            w64_log("[perf] DXVK mobile tuning=%s backend=%s", mobile_tuning ? "ON" : "OFF", dxvk_269 ? "2.6.9" : "1.9.2");
            w64_log("[perf] DXVK minSwapchainLatency=False; queue target=%d frame(s) (override RE2_DXVK_FRAME_LATENCY=1..4)", frame_latency);
            fclose(cf);
            setenv("DXVK_CONFIG_FILE", confp, 0);
            w64_log("[perf] authoritative DXVK config=%s maxFrameLatency=%d compilerThreads=%d",
                    confp, frame_latency, compiler_threads);
        }
    }
    char logp[1200];
    snprintf(logp, sizeof logp, "%s/runtime.log", w64_userdir);
    unlink(logp);
    setenv("W64_LOGFILE", logp, 0);
    if (getenv("W64_TRACE")) w64_trace = atoi(getenv("W64_TRACE"));
    { extern int g_eh_trace; if (getenv("W64_EH_TRACE")) g_eh_trace = 1; }
    if (chdir(w64_gamedir)) {}


    /* FIFO is the Android default. hp_native_present() owns the single
     * monotonic frame pacer; DXGI sync interval must stay zero even with FIFO,
     * otherwise Present blocks for VSync and the host pacer waits a second time
     * (observed ~30 FPS with a 60 FPS cap). FIFO still provides compositor
     * ordering without enabling a second DXGI VSync wait. */
    const char *requested_present_mode = getenv("RE2_DXVK_PRESENT_MODE");
    const char *present_mode = requested_present_mode && *requested_present_mode
        ? requested_present_mode : "auto";
    if (!strcmp(present_mode, "auto"))
        present_mode = "fifo";
    if (!getenv("HP_DXVK_PRESENT_MODE"))
        setenv("HP_DXVK_PRESENT_MODE", present_mode, 0);
    /* One pacing clock only: the Android monotonic pacer in hp_native_present. */
    if (!getenv("HP_SYNC_INTERVAL"))
        setenv("HP_SYNC_INTERVAL", "0", 0);
    w64_log("[perf] present-mode=%s requested=%s (Android low-latency profile)",
        getenv("HP_DXVK_PRESENT_MODE"), requested_present_mode && *requested_present_mode
            ? requested_present_mode : "auto");
    const char *wsi_trace = getenv("RE2_WSI_TRACE");
    if (wsi_trace && *wsi_trace && atoi(wsi_trace) != 0) {
        setenv("HP_WSI_TRACE", "1", 0);
        w64_log("[perf] DXVK WSI timing trace enabled (Acquire / fence / QueuePresent)");
    } else {
        w64_log("[perf] DXVK WSI timing trace disabled by launcher preference");
    }

    /* Load selected Vulkan driver (Auto Adreno-6xx Turnip / System / Custom user .zip/.so) BEFORE DXVK init. */
    const char *vk_tmp = getenv("RE2_VK_TEMP_DIR");
    re2LoadCustomVulkanDriver(vk_tmp ? vk_tmp : w64_userdir);

    /* Run a one-shot Vulkan capability + queue-submit/readback smoke test. This is
     * diagnostic only: optional capabilities never reject an otherwise usable driver. */
    extern void re2RunVulkanPreflight(void *vk_gipa);
    const char *vk_preflight_env = getenv("RE2_VK_PREFLIGHT");
    if (!vk_preflight_env || !*vk_preflight_env || atoi(vk_preflight_env) != 0)
        re2RunVulkanPreflight(re2GetVulkanInstanceProcAddr());
    else
        w64_log("[vk-preflight] disabled by RE2_VK_PREFLIGHT=0");

    /* Load the selected DXVK plugin; 1.9.2 remains the automatic fallback. */
    const char *dxvk_req = getenv("RE2_DXVK_BACKEND");
    if (hp_dxvk_load_backend(dxvk_req, w64_userdir, re2GetVulkanInstanceProcAddr()) != 0) {
        w64_log("[android] FATAL: failed to load any DXVK backend");
        return 1;
    }
    /* Optional process memory watcher, sampled off the render thread. */
    extern void re2StartMemoryWatch(void);
    re2StartMemoryWatch();
    int is_dxvk_269 = strstr(hp_dxvk_backend_name(), "2.6") != NULL;
    /* Re-select the profiler after backend loading: a failed requested 2.6.9 load
     * may fall back to 1.9.2, and profiling hooks must match the backend actually active. */
    const char *gpu_prof_active_env = getenv("RE2_GPU_PROFILE");
    int gpu_profile_active = gpu_prof_active_env && *gpu_prof_active_env && atoi(gpu_prof_active_env) != 0;
    if (gpu_profile_active && is_dxvk_269) {
        setenv("HP_GPU_PROF", "0", 1);
        setenv("HP_GPU_TIMESTAMPS", "1", 1);
    } else if (gpu_profile_active) {
        setenv("HP_GPU_PROF", "1", 1);
        setenv("HP_GPU_TIMESTAMPS", "0", 1);
    } else {
        setenv("HP_GPU_PROF", "0", 1);
        setenv("HP_GPU_TIMESTAMPS", "0", 1);
    }
    w64_log("[perf] active DXVK GPU workload profiler=%s backend=%s implementation=%s",
            gpu_profile_active ? "ON" : "OFF", hp_dxvk_backend_name(),
            gpu_profile_active ? (is_dxvk_269 ? "async-command-list-timestamps" : "detailed-renderpass-profiler") : "disabled");
    if (!is_dxvk_269) {
        const char *cache192 = getenv("DXVK_STATE_CACHE_PATH");
        w64_log("[shader-cache] DXVK 1.9.2 pipeline cache: %s",
                cache192 && *cache192 ? cache192 : w64_userdir);
    }
    if (is_dxvk_269) {
        char cache269[1200];
        const char *scoped_cache269 = getenv("DXVK_STATE_CACHE_PATH_269");
        if (scoped_cache269 && *scoped_cache269)
            snprintf(cache269, sizeof cache269, "%s", scoped_cache269);
        else
            snprintf(cache269, sizeof cache269, "%s/dxvk269_cache", w64_userdir);
        mkdirs(cache269);
        setenv("DXVK_STATE_CACHE_PATH", cache269, 1);
        w64_log("[shader-cache] DXVK 2.6.9 pipeline cache: %s", cache269);
        const char *async = getenv("DXVK_ASYNC");
        int async_on = (!async || !*async || atoi(async) != 0);
        setenv("DXVK_GPLASYNCCACHE", async_on ? "1" : "0", 1);

        /* This port already has one monotonic Present pacer in hp_native_present().
         * GPLALL defaults to its own low-latency pacing algorithm, which would
         * run a second limiter on the same Present path. Use DXVK's
         * max-frame-latency mode by default and keep our Android pacer as the
         * single FPS clock. Respect an explicit user override for A/B testing. */
        if (!getenv("DXVK_FRAME_PACE") || !*getenv("DXVK_FRAME_PACE"))
            setenv("DXVK_FRAME_PACE", "max-frame-latency", 0);
        w64_log("[perf] DXVK 2.6.9 frame pace=%s (Android Present pacer remains authoritative)",
                getenv("DXVK_FRAME_PACE"));
    }
    w64_log("[dxvk-loader] selected backend=%s requested=%s", hp_dxvk_backend_name(),
            dxvk_req && *dxvk_req ? dxvk_req : "1.9.2");

    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) { w64_log("[android] SDL_Init: %s", SDL_GetError()); return 1; }
    g_win = SDL_CreateWindow("Resident Evil 2", 0, 0, SDL_WINDOW_FULLSCREEN);
    if (!g_win) { w64_log("[android] SDL_CreateWindow: %s", SDL_GetError()); return 1; }
    SDL_GetWindowSizeInPixels(g_win, &g_sw, &g_sh);
    const char *rs = getenv("W64_RENDER_SIZE");
    if (rs) sscanf(rs, "%dx%d", &g_sw, &g_sh);
    if (g_sw < g_sh) { int t = g_sw; g_sw = g_sh; g_sh = t; }
    const char *fps_env = getenv("W64_FPS_CAP");
    int fps_cap = (fps_env && atoi(fps_env) == 30) ? 30 : 60;
    const char *preset = getenv("W64_GFX_PRESET");
    if (!preset || !*preset) preset = "balanced";
    w64_user32_set_screen(g_sw, g_sh);
    hp_wsi_set_screen((uint32_t)g_sw, (uint32_t)g_sh);
    char scr[32];
    snprintf(scr, sizeof scr, "%dx%d", g_sw, g_sh);
    setenv("W64_SCREEN", scr, 1);
    seed_re2_config(w64_userdir, g_sw, g_sh, fps_cap, preset);

    /* Self-describing startup diagnostic header (also persisted for 1-Tap Copy Log). */
    w64_log("[diag] GPU: %s", re2GetDetectedGpu());
    w64_log("[diag] %s", re2GetVulkanDriverSummary());
    w64_log("[diag] Render: %dx%d | Preset: %s | FPS cap: %d | JIT: re2jit-v4", g_sw, g_sh, preset, fps_cap);
    w64_log("[diag] Game storage: %s", getenv("RE2_GAME_STORAGE") ? getenv("RE2_GAME_STORAGE") : "app-storage");
    w64_log("[diag] Game: %s | User: %s | Saves: %s", w64_gamedir, w64_userdir,
            getenv("W64_SAVEDIR") ? getenv("W64_SAVEDIR") : "(default)");
    {
        char diagp[1200];
        snprintf(diagp, sizeof diagp, "%s/last_diag.txt", w64_userdir);
        FILE *df = fopen(diagp, "w");
        if (df) {
            fprintf(df, "GPU: %s\n%s\nRender: %dx%d | Preset: %s | FPS: %d | JIT: re2jit-v4\n",
                    re2GetDetectedGpu(), re2GetVulkanDriverSummary(), g_sw, g_sh, preset, fps_cap);
            fclose(df);
        }
    }
    attach_surface();
    SDL_AddEventWatch(app_lifecycle_watch, NULL);
    pad_publish();

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 64u << 20);
    pthread_t th;
    if (pthread_create(&th, &at, game_thread, NULL)) { w64_log("[android] pthread_create failed"); return 1; }

    for (;;) {
        SDL_Event e;
        if (!SDL_WaitEvent(&e)) break;
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
            key(&e.key);
            break;
        case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_REMOVED: case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            gamepad_event(&e);
            break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED:
            if (!hp_wsi_has_window()) {
                attach_surface();
                if (hp_wsi_has_window()) {
                    hp_wsi_pause(0, 0);
                    w64_user32_post_input(WM_ACTIVATEAPP, 1, 0);
                }
            }
            break;
        case SDL_EVENT_TERMINATING:
        case SDL_EVENT_QUIT:
            /* Persist caches on real shutdown, not transient Activity
             * visibility changes which may occur during normal hand-off. */
            if (w64_jit_flush_cache) w64_jit_flush_cache();
            if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
            w64_shutdown(0);
            break;
        default:
            break;
        }
    }
    return 0;
}
