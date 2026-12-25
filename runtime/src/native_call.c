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

int hp_native_classify(void *self, uint64_t fn);                       /* gfx/hp_d3d11.cpp */
int32_t hp_native_desc_call(int kind, void *self, uint64_t fn, void *out);
uint64_t hp_native_trace(int kind, uint64_t fn, const uint64_t *a);
int32_t hp_native_present(int kind, void *self, uint64_t fn, uint32_t sync, uint32_t flags, const void *params);
int32_t hp_d3d11_create_device(void *adapter, uint32_t driver, uint32_t flags, const void *levels, uint32_t nlevels,
                               uint32_t sdk, void **device, void *level, void **context);
int32_t hp_dxgi_create_factory(uint32_t flags, const void *riid, void **out);

enum { NK_UNKNOWN = 0, NK_GENERIC, NK_CLEAR_DSV, NK_SET_MINLOD, NK_GET_MINLOD, NK_PRESENT, NK_PRESENT1, NK_CREATE_SC, NK_CREATE_SC_HWND, NK_RESIZE_BUFFERS, NK_REG4, NK_REG8, NK_DESC_FIRST = 16 };

/* ---- native ELF image ranges ----
 *
 * dlopen()/android_dlopen_ext() may add ELF images after the first game call.
 * Keep an append-only snapshot: the hot lookup is lock-free, and only a miss
 * takes the refresh mutex and asks the dynamic loader for its current images.
 * Never classify anonymous executable mappings as callbacks here; those need
 * an explicit ABI/registration path, not merely PROT_EXEC.
 */
#define NATIVE_RANGES_MAX 1024
typedef struct { uint64_t lo, hi; } native_range_t;
static native_range_t g_exec_ranges[NATIVE_RANGES_MAX];
static native_range_t g_image_ranges[NATIVE_RANGES_MAX];
static unsigned g_exec_count, g_image_count;
static pthread_mutex_t g_range_mu = PTHREAD_MUTEX_INITIALIZER;

static int range_seen(const native_range_t *ranges, unsigned count,
                      uint64_t lo, uint64_t hi)
{
    for (unsigned i = 0; i < count; i++)
        if (ranges[i].lo == lo && ranges[i].hi == hi) return 1;
    return 0;
}

static int phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size; (void)data;
    uint64_t lo = ~0ull, hi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type != PT_LOAD || !p->p_memsz) continue;
        uint64_t a = (uint64_t)info->dlpi_addr + p->p_vaddr;
        uint64_t b = a + p->p_memsz;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
        if (p->p_flags & PF_X) {
            unsigned n = __atomic_load_n(&g_exec_count, __ATOMIC_RELAXED);
            if (n < NATIVE_RANGES_MAX && !range_seen(g_exec_ranges, n, a, b)) {
                g_exec_ranges[n] = (typeof(g_exec_ranges[0])){ a, b };
                __atomic_store_n(&g_exec_count, n + 1, __ATOMIC_RELEASE);
            }
        }
    }
    if (lo < hi) {
        unsigned n = __atomic_load_n(&g_image_count, __ATOMIC_RELAXED);
        if (n < NATIVE_RANGES_MAX && !range_seen(g_image_ranges, n, lo, hi)) {
            g_image_ranges[n] = (typeof(g_image_ranges[0])){ lo, hi };
            __atomic_store_n(&g_image_count, n + 1, __ATOMIC_RELEASE);
        }
    }
    return 0;
}

static void range_refresh(void)
{
    pthread_mutex_lock(&g_range_mu);
    dl_iterate_phdr(phdr_cb, NULL);
    pthread_mutex_unlock(&g_range_mu);
}

static int range_contains(const native_range_t *ranges,
                          unsigned count, uint64_t va)
{
    for (unsigned i = 0; i < count; i++)
        if (va >= ranges[i].lo && va < ranges[i].hi) return 1;
    return 0;
}

int w64_native_code(uint64_t va)
{
    /* Guest PE dispatch is the hot path; never rescan the dynamic loader for it. */
    if (w64_module_by_va(va) || W64_IS_SENTINEL(va)) return 0;
    unsigned n = __atomic_load_n(&g_exec_count, __ATOMIC_ACQUIRE);
    if (range_contains(g_exec_ranges, n, va)) return 1;
    range_refresh(); /* a library may have been loaded since the previous lookup */
    n = __atomic_load_n(&g_exec_count, __ATOMIC_ACQUIRE);
    return range_contains(g_exec_ranges, n, va);
}

int w64_native_image(uint64_t va)
{
    unsigned n = __atomic_load_n(&g_image_count, __ATOMIC_ACQUIRE);
    if (range_contains(g_image_ranges, n, va)) return 1;
    range_refresh();
    n = __atomic_load_n(&g_image_count, __ATOMIC_ACQUIRE);
    return range_contains(g_image_ranges, n, va);
}

/* Fatal-path-only memory probe. Never dereference the guest object/vtable
 * until /proc/self/maps confirms the complete word is readable. */
static int native_readable(uint64_t address, size_t bytes)
{
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return 0;
    char line[1024], perms[8];
    unsigned long long lo, hi;
    int ok = 0;
    while (fgets(line, sizeof line, maps)) {
        if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) == 3 &&
            perms[0] == 'r' && address >= lo && address <= hi &&
            bytes <= hi - address) { ok = 1; break; }
    }
    fclose(maps);
    return ok;
}

/* Called only on a fatal dispatch miss. Include the caller and the mapping
 * containing the target so logs distinguish an ELF callback, anonymous JIT
 * mapping, readable data, and an unmapped/corrupt pointer. */
void w64_native_log_unknown(CPU *c, uint64_t target)
{
    /* The NT CALL helper has already pushed the guest return address at [RSP].
     * c->rip can still contain the dispatched target here, so use the guest
     * stack to recover the actual caller instead of labelling target as caller. */
    uint64_t caller = 0, caller_off = 0;
    if (c) {
        /* The JIT bridge can enter dispatch with Win64 shadow-space still visible.
         * Do not assume [RSP] is the return address: locate the nearest PE return
         * address in the first 0x400 bytes of the guest stack. */
        for (uint64_t off = 0; off <= 0x400; off += 8) {
            if (!native_readable(c->rsp + off, 8)) break;
            uint64_t v = rd64(c->rsp + off);
            if (w64_module_by_va(v)) { caller = v; caller_off = off; break; }
        }
        uint64_t s0 = native_readable(c->rsp, 8) ? rd64(c->rsp) : 0;
        uint64_t s1 = native_readable(c->rsp + 8, 8) ? rd64(c->rsp + 8) : 0;
        uint64_t s2 = native_readable(c->rsp + 16, 8) ? rd64(c->rsp + 16) : 0;
        uint64_t s3 = native_readable(c->rsp + 24, 8) ? rd64(c->rsp + 24) : 0;
        w64_log("[dispatch] context target=%#llx rip=%#llx rsp=%#llx stack0=%#llx stack1=%#llx stack2=%#llx stack3=%#llx caller_guess=%#llx caller_stack_off=%#llx rdi=%#llx rsi=%#llx r8=%#llx r9=%#llx",
                (unsigned long long)target, (unsigned long long)c->rip,
                (unsigned long long)c->rsp, (unsigned long long)s0,
                (unsigned long long)s1, (unsigned long long)s2,
                (unsigned long long)s3, (unsigned long long)caller,
                (unsigned long long)caller_off, (unsigned long long)c->rdi,
                (unsigned long long)c->rsi, (unsigned long long)c->r8,
                (unsigned long long)c->r9);
        if (caller && caller >= 16 && native_readable(caller - 16, 32)) {
            char bytes[128]; size_t n = 0;
            const uint8_t *p = (const uint8_t *)(uintptr_t)(caller - 16);
            for (int i = 0; i < 32; i++)
                n += (size_t)snprintf(bytes + n, sizeof bytes - n, "%02x", p[i]);
            w64_module_t *m = w64_module_by_va(caller);
            w64_log("[dispatch] caller_code module_base=%#llx rva=%#llx bytes[-16..+15]=%s",
                    (unsigned long long)(m ? m->base : 0),
                    (unsigned long long)(m ? caller - m->base : 0), bytes);
        }
    }
    if (native_readable(target, 32)) {
        const uint64_t *p = (const uint64_t *)(uintptr_t)target;
        w64_log("[dispatch] target_data qwords=%#llx,%#llx,%#llx,%#llx",
                (unsigned long long)p[0], (unsigned long long)p[1],
                (unsigned long long)p[2], (unsigned long long)p[3]);
    }
    if (c && c->rax <= UINT64_MAX - 0x28 &&
        native_readable(c->rax + 0x28, 8)) {
        w64_log("[dispatch] rax_slot28 address=%#llx value=%#llx",
                (unsigned long long)(c->rax + 0x28),
                (unsigned long long)rd64(c->rax + 0x28));
    }
    Dl_info di;
    if (dladdr((void *)(uintptr_t)target, &di) && di.dli_fname)
        w64_log("[dispatch] target=%#llx dladdr=%s symbol=%s caller=%#llx rsi=%#llx rcx=%#llx rax=%#llx",
                (unsigned long long)target, di.dli_fname, di.dli_sname ? di.dli_sname : "?",
                (unsigned long long)(c ? c->rip : 0), (unsigned long long)(c ? c->rsi : 0),
                (unsigned long long)(c ? c->rcx : 0), (unsigned long long)(c ? c->rax : 0));
    else
        w64_log("[dispatch] target=%#llx dladdr=<none> caller=%#llx rsi=%#llx rcx=%#llx rax=%#llx",
                (unsigned long long)target, (unsigned long long)(c ? c->rip : 0),
                (unsigned long long)(c ? c->rsi : 0), (unsigned long long)(c ? c->rcx : 0),
                (unsigned long long)(c ? c->rax : 0));

    if (c && native_readable(c->rsi, sizeof(uint64_t))) {
        uint64_t vt = rd64(c->rsi), slot = 0;
        int have_slot = vt <= UINT64_MAX - 0x30 &&
                        native_readable(vt + 0x28, sizeof(uint64_t));
        if (have_slot) slot = rd64(vt + 0x28);
        w64_log("[dispatch] vcall object=%#llx vtable=%#llx slot28=%s%#llx",
                (unsigned long long)c->rsi, (unsigned long long)vt,
                have_slot ? "" : "<unreadable> ",
                (unsigned long long)slot);
    } else if (c) {
        w64_log("[dispatch] vcall object=%#llx unreadable",
                (unsigned long long)c->rsi);
    }

    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return;
    char line[1024];
    while (fgets(line, sizeof line, maps)) {
        unsigned long long lo = 0, hi = 0;
        char perms[8] = {0};
        if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) == 3 &&
            target >= lo && target < hi) {
            line[strcspn(line, "\n")] = 0;
            w64_log("[dispatch] target_mapping=%s", line);
            break;
        }
    }
    fclose(maps);
}

/* ---- method address -> kind, filled on first call ---- */
#define KBITS 14
static struct { uint64_t key; int kind; } g_kinds[1 << KBITS];
static pthread_mutex_t g_kmu = PTHREAD_MUTEX_INITIALIZER;
static __thread struct { uint64_t fn; int kind; } t_kcache[64];
static int kind_of(CPU *c, uint64_t fn)
{
    uint32_t ci = (uint32_t)((fn >> 4) ^ (fn >> 10)) & 63u;
    if (__builtin_expect(t_kcache[ci].fn == fn, 1)) return t_kcache[ci].kind;
    uint32_t h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
    for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
        uint64_t key = __atomic_load_n(&g_kinds[h].key, __ATOMIC_ACQUIRE);
        if (key == fn) { int kd = g_kinds[h].kind; t_kcache[ci].fn = fn; t_kcache[ci].kind = kd; return kd; }
        if (!key) break;
    }
    /* first call of this method: `this` is the object it is called on */
    int kind = NK_GENERIC;
    if (w64_native_code(fn)) {
        Dl_info di;
        if (dladdr((void *)(uintptr_t)fn, &di) && di.dli_fname)
            w64_log("[native] callback target=%#llx image=%s symbol=%s",
                    (unsigned long long)fn, di.dli_fname, di.dli_sname ? di.dli_sname : "?");
    }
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
    t_kcache[ci].fn = fn; t_kcache[ci].kind = kind;
    if (kind != NK_GENERIC && w64_trace) w64_log("[native] %#llx kind %d", (unsigned long long)fn, kind);
    return kind;
}

typedef uint64_t (*ncall4_t)(uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall8_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

/* Zero-copy fast path for hot DXVK COM calls directly on SeCpu.r[16] (NK_REG4 / NK_REG8),
 * avoiding 768-byte SeCpu<->CPU + XMM copy on thousands of per-frame D3D11 calls. */
int w64_native_call_fast_r(uint64_t *r, uint64_t fn)
{
    if (__builtin_expect(!w64_native_code(fn), 0))
        return 0;
    uint32_t ci = (uint32_t)((fn >> 4) ^ (fn >> 10)) & 63u;
    int kind = 0;
    if (__builtin_expect(t_kcache[ci].fn == fn, 1)) {
        kind = t_kcache[ci].kind;
    } else {
        uint32_t h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
        for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
            uint64_t key = __atomic_load_n(&g_kinds[h].key, __ATOMIC_ACQUIRE);
            if (key == fn) { kind = g_kinds[h].kind; t_kcache[ci].fn = fn; t_kcache[ci].kind = kind; break; }
            if (!key) return 0; /* first call of this method: classify on full path */
        }
    }
    if (__builtin_expect(kind == NK_REG4, 1)) {
        r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_REG8, 0)) {
        uint64_t sp = r[4];
        r[0] = ((ncall8_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9],
                                         rd64(sp + 0x28), rd64(sp + 0x30), rd64(sp + 0x38), rd64(sp + 0x40));
        r[4] += 8;
        return 1;
    }
    return 0;
}

void w64_native_call(CPU *c, uint64_t fn)
{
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
    if (level >= min) w64_log("[dxvk] %s", line);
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
