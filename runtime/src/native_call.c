/*
 * native_call.c - guest calls into native objects, and the d3d11/dxgi entry points.
 *
 * The guest is identity-mapped, so the COM objects DXVK creates are directly usable by the
 * recompiled game: same memory, and the COM layout (vtable pointer first, methods in declaration
 * order, `this` first) is the same in the Win64 and the native ABI. Only the call itself differs:
 * the guest's `call [rax+N]` lands in dispatch() with a host code address, which forwards it here.
 *
 * Arguments are moved from the Win64 registers/stack to native ones. Integer and pointer
 * arguments map positionally (the native callee ignores surplus ones), so every method is called
 * through one 14-argument prototype - except the few with float arguments or a float result, and
 * the DXGI descriptions whose WCHAR strings are 4 bytes wide in DXVK native. Those are found once
 * per method address (hp_native_classify in gfx/hp_d3d11.cpp) and remembered.
 */
#define _GNU_SOURCE
#include "w64.h"
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#ifdef __ANDROID__
#include <sys/syscall.h>
#include <unistd.h>
#include "../../gfx/hp_dxvk_api.h"
#endif

#ifdef __ANDROID__
static const hp_dxvk_backend_t *g_dxvk = NULL;
static void *g_dxvk_dl = NULL;
static uint64_t g_dxvk_code_lo, g_dxvk_code_hi, g_dxvk_img_lo, g_dxvk_img_hi;

int w64_user32_mode(int i, int *w, int *h);
uint64_t w64_qpc(void);
void *hp_dxvk_sem_create(uint32_t initial, uint32_t max);
void hp_dxvk_sem_release(void *h);
void hp_dxvk_handle_close(void *h);
void hp_dxvk_log(int level, const char *line);

static void host_log_line(const char *line)
{
    if (line) w64_log("%s", line);
}

/* ---- Android ADPF (APerformanceHintManager, API 31+) via libandroid.so ---- */
typedef void APerformanceHintManager;
typedef void APerformanceHintSession;
typedef APerformanceHintManager *(*pfn_adpf_get_mgr)(void);
typedef APerformanceHintSession *(*pfn_adpf_create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
typedef int (*pfn_adpf_update)(APerformanceHintSession *, int64_t);
typedef int (*pfn_adpf_report)(APerformanceHintSession *, int64_t);

static int g_adpf_init = 0;
static APerformanceHintSession *g_adpf_sess = NULL;
static pfn_adpf_update g_adpf_update = NULL;
static pfn_adpf_report g_adpf_report = NULL;
static int64_t g_adpf_target_ns = 0;

static void host_adpf_report_frame(int64_t actual_ns, int64_t target_ns)
{
    if (actual_ns <= 0 || target_ns <= 0) return;
    if (__builtin_expect(!g_adpf_init, 0)) {
        g_adpf_init = 1;
        const char *en = getenv("RE2_ADPF");
        if (en && *en && atoi(en) == 0) {
            w64_log("[adpf] disabled via RE2_ADPF=0");
            return;
        }
        void *lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        pfn_adpf_get_mgr get_mgr = lib ? (pfn_adpf_get_mgr)dlsym(lib, "APerformanceHint_getManager") : NULL;
        pfn_adpf_create create_s = lib ? (pfn_adpf_create)dlsym(lib, "APerformanceHint_createSession") : NULL;
        g_adpf_update = lib ? (pfn_adpf_update)dlsym(lib, "APerformanceHint_updateTargetWorkDuration") : NULL;
        g_adpf_report = lib ? (pfn_adpf_report)dlsym(lib, "APerformanceHint_reportActualWorkDuration") : NULL;
        APerformanceHintManager *mgr = get_mgr ? get_mgr() : NULL;
        if (mgr && create_s && g_adpf_report) {
            int32_t tid = (int32_t)syscall(SYS_gettid);
            g_adpf_sess = create_s(mgr, &tid, 1, target_ns);
            if (g_adpf_sess) {
                g_adpf_target_ns = target_ns;
                w64_log("[adpf] session active (tid=%d, target=%.2f ms)", tid, target_ns / 1e6);
            } else {
                w64_log("[adpf] createSession returned NULL (device/ROM unsupported)");
            }
        } else {
            w64_log("[adpf] unavailable on this Android API/device");
        }
    }
    if (!g_adpf_sess) return;
    if (__builtin_expect(target_ns != g_adpf_target_ns && g_adpf_update, 0)) {
        g_adpf_update(g_adpf_sess, target_ns);
        g_adpf_target_ns = target_ns;
    }
    /* Clamp extreme spikes (e.g., pause/resume) to avoid misleading scheduler boosts. */
    if (actual_ns > 150000000LL) actual_ns = 150000000LL;
    g_adpf_report(g_adpf_sess, actual_ns);
}

static int phdr_dxvk_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    uint64_t me = (uint64_t)(uintptr_t)data;
    uint64_t lo = ~0ull, hi = 0, clo = ~0ull, chi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type != PT_LOAD) continue;
        uint64_t a = info->dlpi_addr + p->p_vaddr, b = a + p->p_memsz;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
        if (p->p_flags & PF_X) { if (a < clo) clo = a; if (b > chi) chi = b; }
    }
    if (me >= clo && me < chi) {
        g_dxvk_img_lo = lo; g_dxvk_img_hi = hi;
        g_dxvk_code_lo = clo; g_dxvk_code_hi = chi;
        return 1;
    }
    return 0;
}

int hp_dxvk_load_backend(const char *ver, const char *userdir, void *vk_gipa)
{
    if (g_dxvk) return 0;
    int want_269 = (ver && (ver[0] == '2' || strstr(ver, "gpl") || strstr(ver, "269")));
    const char *first = want_269 ? "libhp_dxvk_269.so" : "libhp_dxvk_192.so";
    const char *fallback = want_269 ? "libhp_dxvk_192.so" : NULL;

    g_dxvk_dl = dlopen(first, RTLD_NOW | RTLD_LOCAL);
    if (!g_dxvk_dl) {
        w64_log("[dxvk-loader] failed to load %s: %s", first, dlerror());
        if (fallback) {
            w64_log("[dxvk-loader] falling back to %s", fallback);
            g_dxvk_dl = dlopen(fallback, RTLD_NOW | RTLD_LOCAL);
        }
    }
    if (!g_dxvk_dl) {
        w64_log("[dxvk-loader] FATAL: no DXVK backend available (%s)", dlerror());
        return -1;
    }
    hp_dxvk_get_backend_fn get_fn = (hp_dxvk_get_backend_fn)dlsym(g_dxvk_dl, "hp_dxvk_get_backend");
    if (!get_fn || !(g_dxvk = get_fn())) {
        w64_log("[dxvk-loader] FATAL: hp_dxvk_get_backend missing");
        return -1;
    }
    hp_host_api_t host;
    memset(&host, 0, sizeof host);
    host.userdir = userdir;
    host.log_line = host_log_line;
    host.dxvk_log = hp_dxvk_log;
    host.sem_create = hp_dxvk_sem_create;
    host.sem_release = hp_dxvk_sem_release;
    host.handle_close = hp_dxvk_handle_close;
    host.user32_mode = w64_user32_mode;
    host.qpc = w64_qpc;
    host.adpf_report_frame = host_adpf_report_frame;
    host.vk_gipa = vk_gipa;
    g_dxvk->bind_host(&host);
    if (g_dxvk->code_anchor) dl_iterate_phdr(phdr_dxvk_cb, g_dxvk->code_anchor);
    w64_log("[dxvk-loader] loaded DXVK backend: %s (code=%#llx..%#llx)",
            g_dxvk->name ? g_dxvk->name : "?",
            (unsigned long long)g_dxvk_code_lo, (unsigned long long)g_dxvk_code_hi);
    return 0;
}

const char *hp_dxvk_backend_name(void) { return (g_dxvk && g_dxvk->name) ? g_dxvk->name : "unloaded"; }
void *hp_wsi_set_window(void *anw) { return g_dxvk ? g_dxvk->wsi_set_window(anw) : NULL; }
int hp_wsi_has_window(void) { return g_dxvk ? g_dxvk->wsi_has_window() : 0; }
void hp_wsi_set_screen(uint32_t w, uint32_t h) { if (g_dxvk) g_dxvk->wsi_set_screen(w, h); }
void hp_wsi_set_hz(uint32_t hz) { if (g_dxvk) g_dxvk->wsi_set_hz(hz); }
void hp_wsi_pause(int paused, int wait_ms) { if (g_dxvk) g_dxvk->wsi_pause(paused, wait_ms); }
void hp_dxvk_save_pipeline_cache(void) { if (g_dxvk && g_dxvk->save_pipeline_cache) g_dxvk->save_pipeline_cache(); }
unsigned long hp_present_count(void) { return g_dxvk ? g_dxvk->present_count() : 0; }

static int hp_native_classify(void *self, uint64_t fn) { return g_dxvk ? g_dxvk->native_classify(self, fn) : 1; }
static int32_t hp_native_desc_call(int kind, void *self, uint64_t fn, void *out) { return g_dxvk ? g_dxvk->native_desc_call(kind, self, fn, out) : -1; }
static uint64_t hp_native_trace(int kind, uint64_t fn, const uint64_t *a) { return g_dxvk ? g_dxvk->native_trace(kind, fn, a) : 0; }
static int32_t hp_native_present(int kind, void *self, uint64_t fn, uint32_t sync, uint32_t flags, const void *params) { return g_dxvk ? g_dxvk->native_present(kind, self, fn, sync, flags, params) : -1; }
static int32_t hp_d3d11_create_device(void *adapter, uint32_t driver, uint32_t flags, const void *levels, uint32_t nlevels,
                                      uint32_t sdk, void **device, void *level, void **context) {
    return g_dxvk ? g_dxvk->d3d11_create_device(adapter, driver, flags, levels, nlevels, sdk, device, level, context) : -1;
}
static int32_t hp_dxgi_create_factory(uint32_t flags, const void *riid, void **out) {
    return g_dxvk ? g_dxvk->dxgi_create_factory(flags, riid, out) : -1;
}
#else
int hp_native_classify(void *self, uint64_t fn);                       /* gfx/hp_d3d11.cpp */
int32_t hp_native_desc_call(int kind, void *self, uint64_t fn, void *out);
uint64_t hp_native_trace(int kind, uint64_t fn, const uint64_t *a);
int32_t hp_native_present(int kind, void *self, uint64_t fn, uint32_t sync, uint32_t flags, const void *params);
int32_t hp_d3d11_create_device(void *adapter, uint32_t driver, uint32_t flags, const void *levels, uint32_t nlevels,
                               uint32_t sdk, void **device, void *level, void **context);
int32_t hp_dxgi_create_factory(uint32_t flags, const void *riid, void **out);
#endif

enum { NK_UNKNOWN = 0, NK_GENERIC, NK_CLEAR_DSV, NK_SET_MINLOD, NK_GET_MINLOD, NK_PRESENT, NK_PRESENT1, NK_CREATE_SC, NK_CREATE_SC_HWND, NK_RESIZE_BUFFERS, NK_REG4, NK_REG8, NK_DESC_FIRST = 16 };

/* ---- the native image: code range (call targets) and whole range (vtables) ---- */
static uint64_t g_code_lo, g_code_hi, g_img_lo, g_img_hi;
static int phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    uint64_t me = (uint64_t)(uintptr_t)data;
    uint64_t lo = ~0ull, hi = 0, clo = ~0ull, chi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type != PT_LOAD) continue;
        uint64_t a = info->dlpi_addr + p->p_vaddr, b = a + p->p_memsz;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
        if (p->p_flags & PF_X) { if (a < clo) clo = a; if (b > chi) chi = b; }
    }
    if (me >= clo && me < chi) { g_img_lo = lo; g_img_hi = hi; g_code_lo = clo; g_code_hi = chi; return 1; }
    return 0;
}
static void range_init(void)
{
    dl_iterate_phdr(phdr_cb, (void *)(uintptr_t)&range_init);
    if (!g_code_hi) w64_fatal(NULL, "native_call: own image not found");
}
int w64_native_code(uint64_t va)
{
    if (!g_code_hi) range_init();
    /* lifted guest code never shares addresses with the host image or loaded DXVK plugin */
    if (va >= g_code_lo && va < g_code_hi) return 1;
#ifdef __ANDROID__
    if (g_dxvk_code_hi && va >= g_dxvk_code_lo && va < g_dxvk_code_hi) return 1;
#endif
    return 0;
}
int w64_native_image(uint64_t va)
{
    if (!g_code_hi) range_init();
    if (va >= g_img_lo && va < g_img_hi) return 1;
#ifdef __ANDROID__
    if (g_dxvk_img_hi && va >= g_dxvk_img_lo && va < g_dxvk_img_hi) return 1;
#endif
    return 0;
}

/* ---- method address -> kind, filled on first call ---- */
#define KBITS 14
static struct { uint64_t key; int kind; } g_kinds[1 << KBITS];
static pthread_mutex_t g_kmu = PTHREAD_MUTEX_INITIALIZER;
/* Non-TLS tear-free 512-entry L1 direct-mapped cache: packs 48-bit code VA + 16-bit kind into
 * a single atomic uint64_t (zero TLSDESC overhead, zero lock, zero torn reads across threads). */
#define KFAST_N 512
#define KFAST_VA_MASK 0x0000FFFFFFFFFFFFull
static uint64_t g_kfast[KFAST_N];
extern volatile int g_w64_prof_enabled;
extern uint64_t g_w64_com_calls;

static inline int kind_of(CPU *c, uint64_t fn)
{
    uint32_t ci = (uint32_t)((fn >> 4) ^ (fn >> 11)) & (KFAST_N - 1);
    uint64_t ent = __atomic_load_n(&g_kfast[ci], __ATOMIC_RELAXED);
    if (__builtin_expect((ent & KFAST_VA_MASK) == fn && ent != 0, 1))
        return (int)(ent >> 48);
    uint32_t h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
    for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
        uint64_t key = __atomic_load_n(&g_kinds[h].key, __ATOMIC_ACQUIRE);
        if (key == fn) {
            int kd = g_kinds[h].kind;
            if ((fn >> 48) == 0)
                __atomic_store_n(&g_kfast[ci], fn | ((uint64_t)(uint32_t)kd << 48), __ATOMIC_RELAXED);
            return kd;
        }
        if (!key) break;
    }
    /* first call of this method: `this` is the object it is called on */
    int kind = NK_GENERIC;
    void *self = (void *)(uintptr_t)c->rcx;
    if (self && c->rcx > 0x10000 && w64_native_image(rd64(c->rcx))) kind = hp_native_classify(self, fn);
    if (kind <= 0) kind = NK_GENERIC;
    pthread_mutex_lock(&g_kmu);
    h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
    for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
        if (g_kinds[h].key == fn) break;
        if (!g_kinds[h].key) {
            g_kinds[h].kind = kind;
            __atomic_store_n(&g_kinds[h].key, fn, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_unlock(&g_kmu);
    if ((fn >> 48) == 0)
        __atomic_store_n(&g_kfast[ci], fn | ((uint64_t)(uint32_t)kind << 48), __ATOMIC_RELAXED);
    if (kind != NK_GENERIC && w64_trace) w64_log("[native] %#llx kind %d", (unsigned long long)fn, kind);
    return kind;
}

typedef uint64_t (*ncall4_t)(uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall8_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

/* Zero-copy fast path for hot DXVK COM calls directly on SeCpu.r[16]/xmm[16]
 * (NK_REG4, NK_REG8, NK_CLEAR_DSV, NK_SET_MINLOD, NK_GET_MINLOD),
 * avoiding 768-byte SeCpu<->CPU + XMM copy on thousands of per-frame D3D11 calls. */
int w64_native_call_fast_r(uint64_t *r, uint8_t (*xmm)[16], uint64_t fn)
{
    int in_host = (g_code_hi && fn >= g_code_lo && fn < g_code_hi);
#ifdef __ANDROID__
    if (!in_host && g_dxvk_code_hi && fn >= g_dxvk_code_lo && fn < g_dxvk_code_hi)
        in_host = 1;
#endif
    if (__builtin_expect(!in_host, 0))
        return 0;
    uint32_t ci = (uint32_t)((fn >> 4) ^ (fn >> 11)) & (KFAST_N - 1);
    uint64_t ent = __atomic_load_n(&g_kfast[ci], __ATOMIC_RELAXED);
    int kind = 0;
    if (__builtin_expect((ent & KFAST_VA_MASK) == fn && ent != 0, 1)) {
        kind = (int)(ent >> 48);
    } else {
        uint32_t h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
        for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
            uint64_t key = __atomic_load_n(&g_kinds[h].key, __ATOMIC_ACQUIRE);
            if (key == fn) {
                kind = g_kinds[h].kind;
                if ((fn >> 48) == 0)
                    __atomic_store_n(&g_kfast[ci], fn | ((uint64_t)(uint32_t)kind << 48), __ATOMIC_RELAXED);
                break;
            }
            if (!key) return 0; /* first call of this method: classify on full path */
        }
    }
    if (__builtin_expect(kind == NK_REG4, 1)) {
        if (__builtin_expect(g_w64_prof_enabled, 0))
            __atomic_fetch_add(&g_w64_com_calls, 1, __ATOMIC_RELAXED);
        r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_REG8, 0)) {
        if (__builtin_expect(g_w64_prof_enabled, 0))
            __atomic_fetch_add(&g_w64_com_calls, 1, __ATOMIC_RELAXED);
        uint64_t sp = r[4];
        r[0] = ((ncall8_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9],
                                         rd64(sp + 0x28), rd64(sp + 0x30), rd64(sp + 0x38), rd64(sp + 0x40));
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_CLEAR_DSV, 0)) {
        if (__builtin_expect(g_w64_prof_enabled, 0))
            __atomic_fetch_add(&g_w64_com_calls, 1, __ATOMIC_RELAXED);
        float depth;
        memcpy(&depth, xmm[3], 4);
        ((void (*)(void *, void *, uint32_t, float, uint8_t))(uintptr_t)fn)(
            (void *)(uintptr_t)r[1], (void *)(uintptr_t)r[2], (uint32_t)r[8],
            depth, (uint8_t)rd64(r[4] + 0x28));
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_SET_MINLOD, 0)) {
        if (__builtin_expect(g_w64_prof_enabled, 0))
            __atomic_fetch_add(&g_w64_com_calls, 1, __ATOMIC_RELAXED);
        float lod;
        memcpy(&lod, xmm[2], 4);
        ((void (*)(void *, void *, float))(uintptr_t)fn)(
            (void *)(uintptr_t)r[1], (void *)(uintptr_t)r[2], lod);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_GET_MINLOD, 0)) {
        if (__builtin_expect(g_w64_prof_enabled, 0))
            __atomic_fetch_add(&g_w64_com_calls, 1, __ATOMIC_RELAXED);
        float res = ((float (*)(void *, void *))(uintptr_t)fn)(
            (void *)(uintptr_t)r[1], (void *)(uintptr_t)r[2]);
        memset(xmm[0], 0, 16);
        memcpy(xmm[0], &res, 4);
        r[4] += 8;
        return 1;
    }
    return 0;
}

void w64_native_call(CPU *c, uint64_t fn)
{
    if (__builtin_expect(g_w64_prof_enabled, 0))
        __atomic_fetch_add(&g_w64_com_calls, 1, __ATOMIC_RELAXED);
    int kind = kind_of(c, fn);
    if (__builtin_expect(kind == NK_REG4, 1)) {
        c->rax = ((ncall4_t)(uintptr_t)fn)(c->rcx, c->rdx, c->r8, c->r9);
        c->rsp += 8;
        return;
    }
    if (__builtin_expect(kind == NK_REG8, 0)) {
        uint64_t sp = c->rsp;
        c->rax = ((ncall8_t)(uintptr_t)fn)(c->rcx, c->rdx, c->r8, c->r9,
                                           rd64(sp + 0x28), rd64(sp + 0x30), rd64(sp + 0x38), rd64(sp + 0x40));
        c->rsp += 8;
        return;
    }
    switch (kind) {
    case NK_CLEAR_DSV:          /* (this, dsv, UINT flags, FLOAT depth, UINT8 stencil) */
        ((void (*)(void *, void *, uint32_t, float, uint8_t))(uintptr_t)fn)(AP(0), AP(1), AU(2), c->xmm[3].f32[0], (uint8_t)A(4));
        break;
    case NK_SET_MINLOD:         /* (this, resource, FLOAT) */
        ((void (*)(void *, void *, float))(uintptr_t)fn)(AP(0), AP(1), c->xmm[2].f32[0]);
        break;
    case NK_GET_MINLOD: {       /* FLOAT (this, resource) */
        float r = ((float (*)(void *, void *))(uintptr_t)fn)(AP(0), AP(1));
        c->xmm[0].u64[0] = 0; c->xmm[0].u64[1] = 0; c->xmm[0].f32[0] = r;
        break;
    }
    case NK_PRESENT:
    case NK_PRESENT1:
        c->rax = (uint64_t)(uint32_t)hp_native_present(kind, AP(0), fn, AU(1), AU(2), AP(3));
        break;
    case NK_CREATE_SC:          /* (this, device, DXGI_SWAP_CHAIN_DESC*, out) */
        w64_log("[dxgi] CreateSwapChain %ux%u fmt %u, %u buffers, effect %u, flags %#x, windowed %u, hwnd %#llx",
                rd32(A(2)), rd32(A(2) + 4), rd32(A(2) + 16), rd32(A(2) + 40), rd32(A(2) + 64), rd32(A(2) + 68), rd32(A(2) + 56),
                (unsigned long long)rd64(A(2) + 48));
        goto generic;
    case NK_CREATE_SC_HWND:     /* (this, device, hwnd, DXGI_SWAP_CHAIN_DESC1*, fullscreen desc*, output, out) */
        w64_log("[dxgi] CreateSwapChainForHwnd %#llx: %ux%u fmt %u, %u buffers, scaling %u, effect %u, flags %#x, fullscreen desc %s windowed %u",
                (unsigned long long)A(2), rd32(A(3)), rd32(A(3) + 4), rd32(A(3) + 8), rd32(A(3) + 24), rd32(A(3) + 28),
                rd32(A(3) + 32), rd32(A(3) + 40), A(4) ? "yes" : "no", A(4) ? rd32(A(4) + 16) : 1);
        goto generic;
    case NK_RESIZE_BUFFERS:     /* (this, count, w, h, fmt, flags) */
        w64_log("[dxgi] ResizeBuffers(%u, %ux%u, fmt %u, flags %#x)", AU(1), AU(2), AU(3), AU(4), AU(5));
        goto generic;
    generic:
    default:
        if (kind >= 40) {
            uint64_t a[14];
            for (int i = 0; i < 14; i++) a[i] = A(i);
            c->rax = hp_native_trace(kind, fn, a);
            break;
        }
        if (kind >= NK_DESC_FIRST) { c->rax = (uint64_t)(uint32_t)hp_native_desc_call(kind, AP(0), fn, AP(1)); break; }
        c->rax = ((ncall_t)(uintptr_t)fn)(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7), A(8), A(9), A(10), A(11), A(12), A(13));
        break;
    }
    c->rsp += 8;
}

/* ---- d3d11.dll / dxgi.dll ---- */
static void D3D11CreateDevice_(CPU *c)
{
    /* (pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion,
     *  ppDevice, pFeatureLevel, ppImmediateContext) */
    if (AU(3) & 0x800u /* D3D11_CREATE_DEVICE_VIDEO_SUPPORT */) {
        if (AP(7)) *(void **)AP(7) = NULL;
        if (AP(9)) *(void **)AP(9) = NULL;
        w64_log("[d3d11] D3D11CreateDevice(flags=0x%x VIDEO_SUPPORT) -> DXGI_ERROR_UNSUPPORTED", AU(3));
        RET(0x887A0004u);
    }
    int32_t hr = hp_d3d11_create_device(AP(0), AU(1), AU(3), AP(4), AU(5), AU(6), (void **)AP(7), AP(8), (void **)AP(9));
    /* who creates devices (Unity creates more than one): stay strictly below TEB StackBase */
    extern __thread uint8_t *w64_teb;
    uint64_t stack_top = w64_teb ? rd64((uint64_t)(uintptr_t)w64_teb + 8) : (c->rsp + 0x200);
    uint64_t scan_end = c->rsp + 0x1000;
    if (stack_top > c->rsp && stack_top < scan_end) scan_end = stack_top;
    char who[256]; int n = 0, k = 0;
    who[0] = 0;
    for (uint64_t p = c->rsp; k < 8 && p + 8 <= scan_end; p += 8) {
        uint64_t v = rd64(p);
        w64_module_t *m = w64_module_by_va(v);
        if (m && v > m->base + 0x1000) { n += snprintf(who + n, sizeof who - (size_t)n, " %#llx", (unsigned long long)v); k++; }
    }
    w64_log("[d3d11] device created from%s", who);
    RET((uint32_t)hr);
}
static void D3D11CreateDeviceAndSwapChain_(CPU *c) { w64_log("[d3d11] D3D11CreateDeviceAndSwapChain not supported"); RET(0x80004001u); }
static void CreateDXGIFactory_(CPU *c) { RET((uint32_t)hp_dxgi_create_factory(0, AP(0), (void **)AP(1))); }
static void CreateDXGIFactory2_(CPU *c) { RET((uint32_t)hp_dxgi_create_factory(AU(0), AP(1), (void **)AP(2))); }
static void DXGIGetDebugInterface1_(CPU *c) { RET(0x80004002u); }      /* E_NOINTERFACE */
static void D3DPerf_(CPU *c) { RET(0); }

/* DXVK waitable objects as guest handles (gfx/dxvk/prepare.py) */
uint64_t w64_sem_create(int32_t initial, int32_t max);
void w64_sem_release(uint64_t h);
void *hp_dxvk_sem_create(uint32_t initial, uint32_t max)
{
    uint64_t h = w64_sem_create((int32_t)initial, (int32_t)max);
    w64_log("[dxgi] frame latency waitable object %#llx (initial %u)", (unsigned long long)h, initial);
    return (void *)(uintptr_t)h;
}
void hp_dxvk_sem_release(void *h) { w64_sem_release((uint64_t)(uintptr_t)h); }
void hp_dxvk_event_set(void *h) { w64_sem_release((uint64_t)(uintptr_t)h); }
void hp_dxvk_handle_close(void *h) { w64_handle_close((uint64_t)(uintptr_t)h); }
/* DXVK also writes every line to stderr itself; on Android that goes nowhere, so the runtime log
 * (logcat) gets warnings and errors. */
void hp_dxvk_log(int level, const char *line)
{
#ifdef __ANDROID__
    static int min = -1;
    if (min < 0) { const char *e = getenv("HP_DXVK_LOG"); min = e && *e ? atoi(e) : 3; }   /* 2 = info */
    if (level < min) return;
    if (line && strstr(line, "CopyImage: Incompatible texel size")) {
        static uint32_t s_copy_img_cnt = 0;
        if (__atomic_add_fetch(&s_copy_img_cnt, 1, __ATOMIC_RELAXED) > 5) return;
    }
    w64_log("[dxvk] %s", line);
#else
    (void)level; (void)line;
#endif
}

static const w64_export_t d3d_exports[] = {
    { "d3d11.dll", "D3D11CreateDevice", D3D11CreateDevice_ },
    { "d3d11.dll", "D3D11CreateDeviceAndSwapChain", D3D11CreateDeviceAndSwapChain_ },
    { "dxgi.dll", "CreateDXGIFactory", CreateDXGIFactory_ },
    { "dxgi.dll", "CreateDXGIFactory1", CreateDXGIFactory_ },
    { "dxgi.dll", "CreateDXGIFactory2", CreateDXGIFactory2_ },
    { "dxgi.dll", "DXGIGetDebugInterface1", DXGIGetDebugInterface1_ },
    { "d3d9.dll", "D3DPERF_BeginEvent", D3DPerf_ }, { "d3d9.dll", "D3DPERF_EndEvent", D3DPerf_ },
    { 0 }
};
__attribute__((constructor(102))) static void native_call_init(void) { w64_register(d3d_exports); }

/* DXVK (gfx/dxvk/prepare.py): what to do when the game changes render targets.
 *   0 = DXVK's own timer-driven implicit flush, 1 = end the render pass + full barrier,
 *   2 = a submission (Flush). Adreno drivers draw some passes wrongly when several render
 *   passes sharing attachments sit in one command buffer (see trackmania-port-android). */
int hp_rp_mode(void)
{
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("HP_RP_MODE");
        m = e && *e ? atoi(e) : 0;
        w64_log("[d3d11] render-target change: %s", m == 2 ? "flush" : m == 1 ? "barrier" : "DXVK default");
    }
    return m;
}

const char *hp_userdir(void) { return w64_userdir; }
