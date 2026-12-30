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
void re2LoadCustomVulkanDriver(const char *tempDir);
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
    /* Flush the active DXVK pipeline cache on normal game exit as well as backgrounding. */
    if (hp_dxvk_save_pipeline_cache) {
        hp_dxvk_save_pipeline_cache();
        w64_log("[cache] DXVK pipeline cache flushed on exit");
    }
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
static void *game_thread(void *arg)
{
    (void)arg;
    if (w64_load(w64_gamedir)) { w64_log("[android] cannot load the game from %s", w64_gamedir); g_rc = 2; return NULL; }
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

static bool SDLCALL app_lifecycle_watch(void *userdata, SDL_Event *e)
{
    (void)userdata;
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        if (g_astream) {
            SDL_PauseAudioStreamDevice(g_astream);
            SDL_ClearAudioStream(g_astream);
        }
        w64_user32_post_input(WM_ACTIVATEAPP, 0, 0);
        hp_wsi_pause(1, 2000);
        hp_wsi_set_window(NULL);
        if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
        w64_log("[android] paused (surface detached)");
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        attach_surface();
        hp_wsi_pause(0, 0);
        if (g_astream) SDL_ResumeAudioStreamDevice(g_astream);
        w64_user32_post_input(WM_ACTIVATEAPP, 1, 0);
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
extern uint64_t hp_native_present_count(void) __attribute__((weak));

JNIEXPORT jlongArray JNICALL Java_ch_plum_re2recomp_Re2Activity_nativeBootStats(JNIEnv *env, jclass cls)
{
    (void)cls;
    uint64_t comp = 0, cached = 0;
    if (w64_jit_stats) w64_jit_stats(&comp, &cached);
    uint64_t presents = hp_native_present_count ? hp_native_present_count() : 0;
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
/* Keep graphics caches isolated by every setting that can change shader or pipeline
 * compatibility. JIT code cache is deliberately separate: it depends on the executable,
 * CPU capabilities and ABI, not on the graphics preset. */
static void cache_component(char *out, size_t cap, const char *src, const char *fallback)
{
    size_t n = 0;
    if (!src || !*src) src = fallback;
    for (; *src && n + 1 < cap; ++src) {
        unsigned char ch = (unsigned char)*src;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
            out[n++] = (char)ch;
        } else if (ch == ' ' || ch == '.' || ch == ':' || ch == '/') {
            if (n && out[n - 1] != '-') out[n++] = '-';
        }
    }
    while (n && out[n - 1] == '-') --n;
    if (!n) {
        size_t k = 0;
        while (fallback[k] && k + 1 < cap) { out[k] = fallback[k]; ++k; }
        n = k;
    }
    out[n] = '\0';
}

static void configure_graphics_caches(const char *userdir, const char *preset, int sw, int sh)
{
    char root[1600], dxvk[1700], mesa[1700], xdg[1700];
    char p[48], gpu[96], driver[128], resolution[40];
    const char *cache_base = getenv("RE2_GRAPHICS_CACHE_ROOT");
    const char *mesa_base = getenv("RE2_MESA_CACHE_DIR");
    const char *dxvk_base = getenv("RE2_DXVK_CACHE_DIR");
    cache_component(p, sizeof p, preset, "balanced");
    cache_component(gpu, sizeof gpu, re2GetDetectedGpu(), "unknown-gpu");
    cache_component(driver, sizeof driver, re2GetVulkanDriverSummary(), "unknown-driver");
    snprintf(resolution, sizeof resolution, "%dx%d", sw, sh);
    snprintf(root, sizeof root, "%s/%s/%s/%s",
             (cache_base && *cache_base) ? cache_base : userdir,
             (cache_base && *cache_base) ? "profiles/v1" : "cache/graphics/v1",
             p, resolution);
    {
        char profile[1900];
        snprintf(profile, sizeof profile, "%s/%s-%s", root, gpu, driver);
        snprintf(root, sizeof root, "%s", profile);
    }
    snprintf(dxvk, sizeof dxvk, "%s/dxvk", root);
    if (mesa_base && *mesa_base)
        snprintf(mesa, sizeof mesa, "%s/v1/%s/%s/%s-%s/mesa",
                 mesa_base, p, resolution, gpu, driver);
    else
        snprintf(mesa, sizeof mesa, "%s/mesa", root);
    if (dxvk_base && *dxvk_base)
        snprintf(dxvk, sizeof dxvk, "%s/v1/%s/%s/%s-%s",
                 dxvk_base, p, resolution, gpu, driver);
    snprintf(xdg, sizeof xdg, "%s/xdg", root);
    mkdirs(dxvk);
    mkdirs(mesa);
    mkdirs(xdg);
    setenv("DXVK_STATE_CACHE_PATH", dxvk, 1);
    setenv("MESA_SHADER_CACHE_DIR", mesa, 1);
    setenv("XDG_CACHE_HOME", xdg, 1);
    /* Keep cache growth bounded on mobile storage; Mesa treats this as a size string. */
    if (!getenv("MESA_SHADER_CACHE_MAX_SIZE"))
        setenv("MESA_SHADER_CACHE_MAX_SIZE", "512M", 0);
    w64_log("[cache] graphics profile=%s resolution=%s gpu=%s driver=%s",
            p, resolution, gpu, driver);
    w64_log("[cache] DXVK state=%s", dxvk);
    w64_log("[cache] Mesa shader=%s max=%s", mesa, getenv("MESA_SHADER_CACHE_MAX_SIZE"));
}

static void seed_re2_config(const char *userdir, int sw, int sh, int fps_cap, const char *preset)
{
    char dir[1400], p[1500], mp[1500];
    snprintf(dir, sizeof dir, "%s/game_overlay", userdir);
    mkdirs(dir);
    snprintf(p, sizeof p, "%s/re2_config.ini", dir);
    snprintf(mp, sizeof mp, "%s/.cfg_re2_v7", userdir);
    long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    uint64_t ram = (pages > 0 && ps > 0) ? (uint64_t)pages * (uint64_t)ps : (8ull << 30);
    int low_ram = (ram <= (9ull << 30));
    int is_low = (preset && strcmp(preset, "low") == 0);
    int is_high = (preset && strcmp(preset, "high") == 0);
    const char *il_env = getenv("HP_RE2_INTERLACED");
    /* Use RE Engine native temporal Interlaced rendering by default on Low, and on <=8 GB / 30 FPS
     * mobile thermal profiles at Balanced/900p+ (cuts G-buffer & deferred lighting ~42% while TAA
     * reconstructs a crisp frame; >=12 GB flagships like Odin 3 stay full Progressive). */
    int auto_il = is_low || (low_ram && (fps_cap == 30 || sw >= 1600));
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
        /* High PC fidelity: 4 GB textures (2 GB on <=8 GB RAM), 16x AF, HBAO+, SSR, Volumetrics. */
        tex = low_ram ? 4 : 6; samp = 5; mesh = low_ram ? 2 : 3; aa = 3;
        shd = low_ram ? 2 : 4; ao = 2; flare = 0; vol = low_ram ? 1 : 2;
        refl = 0; ssss = 0; dof = 0; lens = 2; cshd = 0; part = 0;
        fsr = (low_ram && sw >= 1920) ? 1 : 0;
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
    w64_log("[android] wrote re2_config.ini (DX11 Borderless %dx%d, preset=%s, %d fps, rmethod=%d, fsr=%d, tex=%d, low_ram=%d)",
            sw, sh, preset ? preset : "balanced", fps_cap, rmethod, fsr, tex, low_ram);
}

__attribute__((visibility("default"))) int SDL_main(int argc, char *argv[])
{
    env_from_property();
    snprintf(w64_gamedir, sizeof w64_gamedir, "%s", argc > 1 ? argv[1] : "/sdcard/Android/data/ch.plum.re2recomp/files/game");
    snprintf(w64_userdir, sizeof w64_userdir, "%s", argc > 2 ? argv[2] : "/sdcard/Android/data/ch.plum.re2recomp/files/user");
    mkdir(w64_userdir, 0777);
    /* DXVK log remains in the user root; its state cache is assigned after GPU/driver
     * detection and graphics settings are known. */
    setenv("DXVK_LOG_PATH", w64_userdir, 0);
    /* Avoid unnecessary mid-frame render-pass splits on tile-based mobile GPUs (Adreno/Mali). */
    setenv("HP_DXVK_IMPLICIT_FLUSH", "0", 0);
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
        char confp[1200];
        snprintf(confp, sizeof confp, "%s/dxvk.conf", w64_userdir);
        FILE *cf = fopen(confp, "w");
        if (cf) {
            fprintf(cf,
                "d3d11.disableMsaa = True\n"
                "d3d11.relaxedBarriers = True\n"
                "d3d11.floatControls = False\n"
                "dxvk.numCompilerThreads = %d\n"
                "dxgi.maxFrameLatency = %d\n",
                (fcap0 <= 30) ? 2 : 3,
                (fcap0 <= 30) ? 2 : 3);
            fclose(cf);
            setenv("DXVK_CONFIG_FILE", confp, 0);
        }
    }
    char logp[1200];
    snprintf(logp, sizeof logp, "%s/runtime.log", w64_userdir);
    unlink(logp);
    setenv("W64_LOGFILE", logp, 0);
    if (getenv("W64_TRACE")) w64_trace = atoi(getenv("W64_TRACE"));
    { extern int g_eh_trace; if (getenv("W64_EH_TRACE")) g_eh_trace = 1; }
    if (chdir(w64_gamedir)) {}

    /* Load selected Vulkan driver (Auto Adreno-6xx Turnip / System / Custom user .zip/.so) BEFORE DXVK init. */
    const char *vk_tmp = getenv("RE2_VK_TEMP_DIR");
    re2LoadCustomVulkanDriver(vk_tmp ? vk_tmp : w64_userdir);
    w64_log("[diag] GPU: %s", re2GetDetectedGpu());
    w64_log("[diag] %s", re2GetVulkanDriverSummary());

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
    configure_graphics_caches(w64_userdir, preset, g_sw, g_sh);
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
            w64_shutdown(0);
            break;
        default:
            break;
        }
    }
    return 0;
}
