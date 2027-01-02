// hp_d3d11.cpp - Direct3D 11 + DXGI for the recompiled 64-bit guest, backed by DXVK native.
//
// No wrapper objects: the guest is identity-mapped and receives DXVK's own interface pointers
// (runtime/src/native_call.c forwards its vtable calls). This file creates the device and the
// factory, and knows the handful of methods the generic forwarding cannot call:
//   - float arguments / results (ClearDepthStencilView, Set/GetResourceMinLOD),
//   - DXGI descriptions with WCHAR names (DXVK native: 4-byte wchar_t, Windows: 2 bytes).
#include <cstdint>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <atomic>
#include <cstdarg>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <list>
#include "hp_dxvk_api.h"

#ifdef HP_DXVK_PLUGIN
static hp_host_api_t g_host;
extern "C" {
char w64_userdir[1024];
void dxvkAndroidSetInstanceProcAddr(void* entry);
void hp_dxvk_save_pipeline_cache(void) __attribute__((weak));
void* hp_wsi_set_window(void* window);
int hp_wsi_has_window(void);
void hp_wsi_set_screen(uint32_t w, uint32_t h);
void hp_wsi_get_screen(uint32_t* w, uint32_t* h);
void hp_wsi_set_hz(uint32_t hz);
void hp_wsi_pause(int paused, int wait_ms);
void* hp_wsi_host_open(uint32_t w, uint32_t h);
void* hp_wsi_window_handle(void);
void hp_wsi_present_begin(void);
void hp_wsi_present_end(void);

void w64_log(const char* fmt, ...) {
    if (!g_host.log_line) return;
    char buf[1536];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_host.log_line(buf);
}
void hp_dxvk_log(int level, const char* line) {
    if (g_host.dxvk_log) g_host.dxvk_log(level, line);
}
void* hp_dxvk_sem_create(uint32_t initial, uint32_t max) {
    return g_host.sem_create ? g_host.sem_create(initial, max) : nullptr;
}
void hp_dxvk_sem_release(void* h) {
    if (g_host.sem_release) g_host.sem_release(h);
}
void hp_dxvk_event_set(void* h) {
    if (g_host.sem_release) g_host.sem_release(h);
}
void hp_dxvk_handle_close(void* h) {
    if (g_host.handle_close) g_host.handle_close(h);
}
void w64_sem_release(uint64_t h) {
    if (g_host.sem_release) g_host.sem_release(reinterpret_cast<void*>(uintptr_t(h)));
}
int w64_user32_mode(int i, int* w, int* h) {
    return g_host.user32_mode ? g_host.user32_mode(i, w, h) : 0;
}
void w64_user32_set_screen(int w, int h) {
    if (g_host.user32_set_screen) g_host.user32_set_screen(w, h);
}
uint64_t w64_qpc(void) {
    return g_host.qpc ? g_host.qpc() : 0;
}
int hp_rp_mode(void) {
    static int m = -1;
    if (m < 0) {
        const char* e = std::getenv("HP_RP_MODE");
        m = (e && *e) ? std::atoi(e) : 0;
        w64_log("[d3d11] render-target change: %s", m == 2 ? "flush" : m == 1 ? "barrier" : "DXVK default");
    }
    return m;
}
const char* hp_userdir(void) {
    return w64_userdir;
}
}
#else
extern "C" {
extern char w64_userdir[1024];
void w64_log(const char* fmt, ...);
void* hp_wsi_host_open(uint32_t w, uint32_t h);
void* hp_wsi_window_handle(void);
void hp_wsi_present_begin(void);
void hp_wsi_present_end(void);
void w64_sem_release(uint64_t h);
}
#endif

extern "C" uint64_t w64_pak_cache_resident_bytes(void) __attribute__((weak));
extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID, void**);

namespace {
enum { NK_GENERIC = 1, NK_CLEAR_DSV, NK_SET_MINLOD, NK_GET_MINLOD, NK_PRESENT, NK_PRESENT1, NK_CREATE_SC, NK_CREATE_SC_HWND, NK_RESIZE_BUFFERS, NK_REG4, NK_REG8, NK_DESC_FIRST = 16,
       NK_TR_MAP = 40, NK_TR_UPD, NK_TR_UPD1, NK_TR_DI, NK_TR_D, NK_TR_DII, NK_TR_DIN, NK_TEX2D, NK_TEX1D, NK_TEX3D, NK_BUF, NK_GPU_DISPATCH = 60, NK_GPU_DISPATCH_INDIRECT, NK_GPU_DRAW_INDEXED_INDIRECT, NK_GPU_DRAW_INDIRECT, NK_GPU_COPY_STRUCTURE_COUNT, NK_GPU_CS_UAV, NK_GPU_DRAW, NK_GPU_DRAW_INDEXED, NK_GPU_DRAW_INSTANCED, NK_GPU_DRAW_INDEXED_INSTANCED, NK_GPU_CLEAR_STATE = 70, NK_RTTRACE = 80 };
enum { D_ADAPTER, D_ADAPTER1, D_ADAPTER2, D_ADAPTER3, D_OUTPUT, D_OUTPUT1 };

// vtable index of a virtual method from its pointer-to-member (Itanium C++ ABI; AArch64 uses the
// ARM variant with the virtual flag in the adjustment).
template <class T, class M> int vidx(M T::*pm) {
    struct { uintptr_t ptr; intptr_t adj; } r;
    static_assert(sizeof(pm) == sizeof(r), "pointer to member layout");
    std::memcpy(&r, &pm, sizeof r);
#if defined(__aarch64__) || defined(__arm__)
    return (r.adj & 1) ? int(r.ptr / sizeof(void*)) : -1;
#else
    return (r.ptr & 1) ? int((r.ptr - 1) / sizeof(void*)) : -1;
#endif
}

struct Slot { int idx, kind; };

// Is `self` (exactly) an object of interface T, and fn its method at one of the slots?
template <class T> int probe(void* self, uint64_t fn, const Slot* slots, int n) {
    IUnknown* u = static_cast<IUnknown*>(self);
    void** vt0 = *reinterpret_cast<void***>(self);
    int cand = 0;       // only ask the object (QueryInterface) when fn sits in one of the slots
    for (int i = 0; i < n; i++)
        if (slots[i].idx >= 0 && reinterpret_cast<uint64_t>(vt0[slots[i].idx]) == fn) cand = 1;
    if (!cand) return 0;
    void* p = nullptr;
    if (FAILED(u->QueryInterface(__uuidof(T), &p)) || !p) return 0;
    bool same = p == self;
    static_cast<IUnknown*>(p)->Release();
    if (!same) return 0;
    void** vt = *reinterpret_cast<void***>(self);
    for (int i = 0; i < n; i++)
        if (slots[i].idx >= 0 && reinterpret_cast<uint64_t>(vt[slots[i].idx]) == fn) return slots[i].kind;
    return 0;
}

bool g_logged_slots = false;
}  // namespace

// ---- D3D11 trace (HP_D3DTRACE="first-last" frames): draw parameters and hashes of the data the
// GPU reads, to compare the host (x86-64, lavapipe) with a device draw by draw.
static unsigned long g_frame;
static unsigned g_draw_no;
static int g_tr_first = -1, g_tr_last = -1;
static bool trace_on() {
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("HP_D3DTRACE");
        on = e && std::sscanf(e, "%d-%d", &g_tr_first, &g_tr_last) == 2;
        if (on) w64_log("[trace] D3D11 trace for frames %d-%d", g_tr_first, g_tr_last);
    }
    return on > 0;
}
static bool tr_now() { return trace_on() && (long)g_frame >= g_tr_first && (long)g_frame <= g_tr_last; }
struct Mem { const uint8_t* p = nullptr; size_t n = 0; std::vector<uint8_t> copy; };
static std::mutex g_tr_mu;
static std::unordered_map<void*, Mem> g_mem;      // buffer -> CPU-side contents
static uint64_t fnv(const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
static size_t buf_size(ID3D11Resource* r) {
    D3D11_RESOURCE_DIMENSION d; r->GetType(&d);
    if (d != D3D11_RESOURCE_DIMENSION_BUFFER) return 0;
    D3D11_BUFFER_DESC bd; static_cast<ID3D11Buffer*>(r)->GetDesc(&bd);
    return bd.ByteWidth;
}
static const uint8_t* mem_of(void* buf, size_t* n) {
    auto it = g_mem.find(buf);
    if (it == g_mem.end()) { *n = 0; return nullptr; }
    *n = it->second.n;
    return it->second.copy.empty() ? it->second.p : it->second.copy.data();
}
static void tr_draw(ID3D11DeviceContext* c, const char* what, UINT count, UINT start, INT base, UINT inst) {
    std::lock_guard<std::mutex> l(g_tr_mu);
    ID3D11Buffer* ib = nullptr; DXGI_FORMAT fmt; UINT ioff = 0;
    c->IAGetIndexBuffer(&ib, &fmt, &ioff);
    ID3D11Buffer* vb[2] = {}; UINT st[2] = {}, vo[2] = {};
    c->IAGetVertexBuffers(0, 2, vb, st, vo);
    char line[1024]; int o = 0;
    o += std::snprintf(line + o, sizeof line - o, "[tr] f%lu d%u %s n=%u s=%u b=%d i=%u", g_frame, g_draw_no, what, count, start, base, inst);
    long lo = 0, hi = -1;
    if (ib && (what[0] == 'I')) {
        size_t n; const uint8_t* m = mem_of(ib, &n);
        UINT isz = fmt == DXGI_FORMAT_R16_UINT ? 2 : 4;
        size_t a = ioff + (size_t)start * isz, len = (size_t)count * isz;
        if (m && a + len <= n) {
            lo = 0x7fffffff; hi = -1;
            for (UINT k = 0; k < count; k++) {
                uint32_t v = isz == 2 ? *reinterpret_cast<const uint16_t*>(m + a + k * 2) : *reinterpret_cast<const uint32_t*>(m + a + k * 4);
                if ((long)v < lo) lo = v; if ((long)v > hi) hi = v;
            }
            o += std::snprintf(line + o, sizeof line - o, " ih=%016llx[%ld..%ld]", (unsigned long long)fnv(m + a, len), lo, hi);
        } else o += std::snprintf(line + o, sizeof line - o, " ih=?");
    } else if (what[0] != 'I') { lo = start; hi = (long)start + count - 1; }
    for (int s = 0; s < 2; s++) {
        if (!vb[s]) continue;
        size_t n; const uint8_t* m = mem_of(vb[s], &n);
        long f = lo + (what[0] == 'I' ? base : 0), t = hi + (what[0] == 'I' ? base : 0);
        size_t a = vo[s] + (size_t)(f < 0 ? 0 : f) * st[s], len = (t >= f) ? (size_t)(t - f + 1) * st[s] : 0;
        if (m && len && a + len <= n) o += std::snprintf(line + o, sizeof line - o, " v%d=%016llx/%u", s, (unsigned long long)fnv(m + a, len), st[s]);
        else o += std::snprintf(line + o, sizeof line - o, " v%d=?/%u", s, st[s]);
    }
    ID3D11DeviceContext1* c1 = nullptr;
    c->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&c1));
    for (int stage = 0; stage < 2; stage++) {
        ID3D11Buffer* cb[4] = {}; UINT first[4] = {}, num[4] = {};
        if (c1) { if (stage) c1->PSGetConstantBuffers1(0, 4, cb, first, num); else c1->VSGetConstantBuffers1(0, 4, cb, first, num); }
        for (int k = 0; k < 4; k++) {
            if (!cb[k]) continue;
            size_t n; const uint8_t* m = mem_of(cb[k], &n);
            size_t a = (size_t)first[k] * 16, len = num[k] ? (size_t)num[k] * 16 : n;
            if (m && a < n) { if (a + len > n) len = n - a; o += std::snprintf(line + o, sizeof line - o, " %c%d=%016llx", stage ? 'p' : 'v', k, (unsigned long long)fnv(m + a, len)); }
            else o += std::snprintf(line + o, sizeof line - o, " %c%d=?", stage ? 'p' : 'v', k);
            cb[k]->Release();
        }
    }
    if (c1) c1->Release();
    if (ib) ib->Release();
    for (auto* b : vb) if (b) b->Release();
    w64_log("%s", line);
}

// ---- render target dump (HP_D3DDUMP="frame:first-last" draw numbers within that frame) -------
// After each selected draw the first bound render target is copied to a staging texture and
// written raw to <user dir>/dump/f<frame>_d<draw>.raw (header: w h dxgi-format row-pitch).
extern "C" const char* hp_userdir(void);
static long g_dump_frame = -1, g_dump_a = 0, g_dump_b = -1;
static void dump_rt(ID3D11DeviceContext* c) {
    static int init = 0;
    if (!init) { init = 1; const char* e = getenv("HP_D3DDUMP"); if (e) std::sscanf(e, "%ld:%ld-%ld", &g_dump_frame, &g_dump_a, &g_dump_b); }
    if ((long)g_frame != g_dump_frame || (long)g_draw_no < g_dump_a || (long)g_draw_no > g_dump_b) return;
    ID3D11RenderTargetView* rtv = nullptr;
    c->OMGetRenderTargets(1, &rtv, nullptr);
    if (!rtv) return;
    ID3D11Resource* res = nullptr; rtv->GetResource(&res);
    D3D11_RENDER_TARGET_VIEW_DESC vd; rtv->GetDesc(&vd);
    rtv->Release();
    ID3D11Texture2D* tex = nullptr;
    if (!res || FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex)))) { if (res) res->Release(); return; }
    res->Release();
    D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d);
    UINT mip = vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D ? vd.Texture2D.MipSlice : 0;
    UINT slice = vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY ? vd.Texture2DArray.FirstArraySlice : 0;
    D3D11_TEXTURE2D_DESC sd = d;
    sd.Width = std::max(1u, d.Width >> mip); sd.Height = std::max(1u, d.Height >> mip);
    sd.MipLevels = 1; sd.ArraySize = 1; sd.SampleDesc.Count = 1; sd.SampleDesc.Quality = 0;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
    ID3D11Device* dev = nullptr; c->GetDevice(&dev);
    ID3D11Texture2D* st = nullptr;
    if (dev && d.SampleDesc.Count == 1 && SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &st))) {
        c->CopySubresourceRegion(st, 0, 0, 0, 0, tex, D3D11CalcSubresource(mip, slice, d.MipLevels), nullptr);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(c->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            char path[1200];
            std::snprintf(path, sizeof path, "%s/dump", hp_userdir());
            mkdir(path, 0777);
            std::snprintf(path, sizeof path, "%s/dump/f%lu_d%03u.raw", hp_userdir(), g_frame, g_draw_no);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fprintf(f, "%u %u %u %u\n", sd.Width, sd.Height, unsigned(d.Format), m.RowPitch);
                std::fwrite(m.pData, 1, (size_t)m.RowPitch * sd.Height, f);
                std::fclose(f);
                w64_log("[trace] dumped draw %u: %ux%u fmt %u (view fmt %u) mip %u slice %u -> %s", g_draw_no, sd.Width, sd.Height,
                        unsigned(d.Format), unsigned(vd.Format), mip, slice, path);
            }
            c->Unmap(st, 0);
        }
        st->Release();
    }
    if (dev) dev->Release();
    tex->Release();
}

// ---- HP_RESLOG: live D3D11 resource memory by kind ---------------------------------------------
// Every created buffer/texture gets a private-data object whose last Release (when DXVK destroys
// the resource) takes its estimated size off again; hp_reslog_report() logs the totals.
enum { RK_TEX, RK_CUBE, RK_RT, RK_DEPTH, RK_UAVTEX, RK_TEX3D, RK_STAGING, RK_DYNAMIC, RK_VB, RK_IB, RK_CB, RK_SBUF, RK_BUF, RK_N };
static const char* const rk_name[RK_N] = { "tex", "cube", "rt", "depth", "uav-tex", "tex3d", "staging", "dynamic", "vb", "ib", "cb", "sbuf", "buf" };
static std::atomic<int64_t> g_rk_bytes[RK_N], g_rk_count[RK_N], g_rk_peak;
static const GUID HP_RES_GUID = { 0x5e7d0001, 0x48b2, 0x4c1e, { 0x9a, 0x51, 0x68, 0x70, 0x2d, 0x72, 0x65, 0x73 } };
struct ResTrack final : public IUnknown {
    std::atomic<ULONG> ref{ 1 }; int kind = 0; int64_t bytes = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** p) override { if (p) *p = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref;
        if (!r) { g_rk_bytes[kind] -= bytes; g_rk_count[kind]--; delete this; }
        return r;
    }
};
static uint32_t fmt_bits(DXGI_FORMAT f, bool* bc) {
    *bc = false;
    switch (f) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM: *bc = true; return 4;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB: *bc = true; return 8;
    default: break;
    }
    if (f >= DXGI_FORMAT_R32G32B32A32_TYPELESS && f <= DXGI_FORMAT_R32G32B32A32_SINT) return 128;
    if (f >= DXGI_FORMAT_R32G32B32_TYPELESS && f <= DXGI_FORMAT_R32G32B32_SINT) return 96;
    if (f >= DXGI_FORMAT_R16G16B16A16_TYPELESS && f <= DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) return 64;
    if (f >= DXGI_FORMAT_R10G10B10A2_TYPELESS && f <= DXGI_FORMAT_X24_TYPELESS_G8_UINT) return 32;
    if (f >= DXGI_FORMAT_R8G8_TYPELESS && f <= DXGI_FORMAT_R16_SINT) return 16;
    if (f >= DXGI_FORMAT_R8_TYPELESS && f <= DXGI_FORMAT_A8_UNORM) return 8;
    if (f >= DXGI_FORMAT_B5G6R5_UNORM && f <= DXGI_FORMAT_B5G5R5A1_UNORM) return 16;
    return 32;
}
static int64_t tex_bytes(uint32_t w, uint32_t h, uint32_t d, uint32_t mips, uint32_t arr, DXGI_FORMAT f) {
    bool bc; uint32_t bits = fmt_bits(f, &bc);
    if (!mips) { uint32_t m = std::max(w, std::max(h, d)); mips = 1; while (m > 1) { m >>= 1; mips++; } }
    int64_t t = 0;
    for (uint32_t i = 0; i < mips; i++) {
        uint64_t mw = std::max(1u, w >> i), mh = std::max(1u, h >> i), md = std::max(1u, d >> i);
        t += bc ? (int64_t)((mw + 3) / 4 * ((mh + 3) / 4) * bits * 2 * md) : (int64_t)(mw * mh * md * bits / 8);
    }
    return t * arr;
}
extern "C" void hp_reslog_report(void) {
    char line[1024]; int o = 0; int64_t tot = 0;
    for (int k = 0; k < RK_N; k++) {
        int64_t b = g_rk_bytes[k];
        tot += b;
        if (g_rk_count[k]) o += std::snprintf(line + o, sizeof line - o, " %s %lld MB/%lld", rk_name[k], (long long)(b >> 20), (long long)g_rk_count[k].load());
    }
    if (tot > g_rk_peak) g_rk_peak = tot;
    w64_log("[res] live %lld MB (peak %lld):%s", (long long)(tot >> 20), (long long)(g_rk_peak >> 20), line);
}
static bool resource_tracking_enabled() {
    /* The resource tracker allocates a COM private-data object per resource.
     * Do not pay that cost in normal gameplay when both diagnostics are off.
     * Parse values, not just getenv() presence: the launcher exports "0". */
    static const bool enabled = [] {
        const char* tex = std::getenv("HP_TEXLOG");
        const char* res = std::getenv("HP_RESLOG");
        return (tex && *tex && std::atoi(tex) != 0)
            || (res && *res && std::atoi(res) != 0);
    }();
    return enabled;
}
static bool texture_log_enabled() {
    static const bool enabled = [] {
        const char* e = std::getenv("HP_TEXLOG");
        return e && *e && std::atoi(e) != 0;
    }();
    return enabled;
}
static void res_track(uint64_t out, int kind, int64_t bytes) {
    if (!resource_tracking_enabled()) return;
    auto* r = out ? *reinterpret_cast<ID3D11Resource**>(out) : nullptr;
    if (!r) return;
    g_rk_bytes[kind] += bytes; g_rk_count[kind]++;
    auto* t = new ResTrack; t->kind = kind; t->bytes = bytes;
    r->SetPrivateDataInterface(HP_RES_GUID, t);
    t->Release();
    static std::atomic<unsigned> n{ 0 };
    if (++n % 2000 == 0 || bytes >= (32 << 20)) {
        if (bytes >= (32 << 20)) w64_log("[res] big %s %lld MB", rk_name[kind], (long long)(bytes >> 20));
        hp_reslog_report();
    }
}
static int tex_kind(UINT usage, UINT bind, UINT misc, bool is3d) {
    if (usage == D3D11_USAGE_STAGING) return RK_STAGING;
    if (bind & D3D11_BIND_DEPTH_STENCIL) return RK_DEPTH;
    if (bind & D3D11_BIND_RENDER_TARGET) return RK_RT;
    if (bind & D3D11_BIND_UNORDERED_ACCESS) return RK_UAVTEX;
    if (is3d) return RK_TEX3D;
    if (misc & D3D11_RESOURCE_MISC_TEXTURECUBE) return RK_CUBE;
    if (usage == D3D11_USAGE_DYNAMIC) return RK_DYNAMIC;
    return RK_TEX;
}

static int hp_fsr_config_mode()
{
    static int mode = -2;
    if (mode != -2) return mode;
    mode = -1;
    char path[1200];
    std::snprintf(path, sizeof path, "%s/game_overlay/re2_config.ini", hp_userdir());
    if (FILE* f = std::fopen(path, "rb")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) {
            int value = -1;
            if (std::sscanf(line, "PCFidelityFXResolution=%d", &value) == 1) {
                mode = value;
                break;
            }
        }
        std::fclose(f);
    }
    return mode;
}

static void hp_trace_render_target(ID3D11RenderTargetView* view, const char* role, unsigned index)
{
    if (!view) return;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    if (!resource) return;
    ID3D11Texture2D* texture = nullptr;
    HRESULT hr = resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture));
    resource->Release();
    if (FAILED(hr) || !texture) return;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    texture->Release();
    if (desc.Width < 640 || desc.Height < 360) return;
    uint32_t outw = 0, outh = 0;
    hp_wsi_get_screen(&outw, &outh);
    uint64_t key = (uint64_t(desc.Width) << 32) | uint64_t(desc.Height);
    key ^= (uint64_t(desc.Format) << 17) ^ (role[0] == 'd' ? 0x8000000000000000ull : 0);
    static std::mutex seen_mu;
    static std::vector<uint64_t> seen;
    {
        std::lock_guard<std::mutex> lock(seen_mu);
        if (std::find(seen.begin(), seen.end(), key) != seen.end() || seen.size() >= 32) return;
        seen.push_back(key);
    }
    double sx = outw ? double(outw) / desc.Width : 0.0;
    double sy = outh ? double(outh) / desc.Height : 0.0;
    double aspect = (outw && outh) ? (double(desc.Width) / desc.Height) / (double(outw) / outh) : 0.0;
    w64_log("[fsr-telemetry] target_bind frame=%lu draw=%u role=%s index=%u resource=%p size=%ux%u fmt=%u samples=%u display=%ux%u scale_to_display=%.3fx%.3f aspect_ratio=%.3f config_mode=%d pass_invocation=unverified",
            g_frame, g_draw_no, role, index, texture, desc.Width, desc.Height,
            unsigned(desc.Format), desc.SampleDesc.Count, outw, outh, sx, sy, aspect,
            hp_fsr_config_mode());
}

// ---- immutable runtime texture cache ---------------------------------------------------------
namespace {
struct RuntimeTextureEntry {
    ID3D11Texture2D* texture = nullptr;
    uint64_t bytes = 0;
    uint64_t verify_hash = 0;
    bool protected_entry = false;
    std::list<uint64_t>::iterator lru;
};
static std::mutex g_texture_cache_mu;
static std::unordered_map<uint64_t, RuntimeTextureEntry> g_texture_cache;
// Segmented LRU: first-use resources enter probation; a second use promotes them
// to protected. Streaming one-offs are evicted before repeatedly used textures.
static std::list<uint64_t> g_texture_cache_probation_lru;
static std::list<uint64_t> g_texture_cache_protected_lru;
static uint64_t g_texture_cache_bytes = 0;
static uint64_t g_texture_cache_probation_bytes = 0;
static uint64_t g_texture_cache_protected_bytes = 0;
static std::atomic<uint64_t> g_texture_cache_hits{0}, g_texture_cache_misses{0}, g_texture_cache_evictions{0};
static std::atomic<uint64_t> g_texture_cache_hit_bytes{0}, g_texture_cache_miss_bytes{0};
static std::atomic<uint64_t> g_texture_cache_promotions{0}, g_texture_cache_demotions{0};
static uint64_t texture_cache_limit_bytes() {
    static const uint64_t limit = [] {
        const char* value = std::getenv("HP_TEXTURE_CACHE_LIMIT_MB");
        if (!value || !*value) return uint64_t(64) << 20;
        char* end = nullptr;
        unsigned long mb = std::strtoul(value, &end, 10);
        if (end == value || *end || mb < 8 || mb > 2048) return uint64_t(64) << 20;
        return uint64_t(mb) << 20;
    }();
    return limit;
}
/* One shared CPU-resident budget for the PAK block cache and immutable
 * texture cache. This coordinates cache residency only; it does not claim
 * Vulkan device-local memory is CPU-visible or that optimal images are zero-copy. */
static uint64_t texture_cache_effective_limit_bytes() {
    const uint64_t configured = texture_cache_limit_bytes();
    const uint64_t pak_bytes = w64_pak_cache_resident_bytes
        ? w64_pak_cache_resident_bytes() : 0;
    const uint64_t shared_budget = uint64_t(768) << 20;
    const uint64_t remaining = pak_bytes < shared_budget ? shared_budget - pak_bytes : 0;
    return std::min(configured, remaining);
}
/* Hash both independent 64-bit fingerprints in one pass. Process full
 * words instead of a serial multiply for every byte: texture payloads are
 * large, and this runs synchronously on the D3D11 resource-creation thread.
 * memcpy keeps unaligned row data safe; the cache is process-local, so the
 * native little-endian word representation is sufficient on Android arm64. */
static inline uint64_t texture_hash_rotl(uint64_t x, unsigned r) {
    return (x << r) | (x >> (64 - r));
}
static inline uint64_t texture_hash_avalanche(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}
static void texture_hash_add_pair(uint64_t* h, uint64_t* check, const void* ptr, size_t n) {
    const auto* p = static_cast<const uint8_t*>(ptr);
    /* Two independent lanes per fingerprint let the CPU overlap multiply/rotate
     * dependency chains while reading 16-byte blocks. The final avalanche folds
     * both lanes and the exact byte count into each 64-bit fingerprint. Cache
     * keys are process-local, so this does not change any persisted format. */
    uint64_t a0 = *h, a1 = *h ^ 0x9e3779b97f4a7c15ull;
    uint64_t b0 = *check, b1 = *check ^ 0xc2b2ae3d27d4eb4full;
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        uint64_t x, y;
        std::memcpy(&x, p + i, sizeof(x));
        std::memcpy(&y, p + i + sizeof(x), sizeof(y));
        a0 = texture_hash_rotl(a0 ^ (x * 0x9e3779b185ebca87ull), 27) *
            0xc2b2ae3d27d4eb4full + 0x165667b19e3779f9ull;
        a1 = texture_hash_rotl(a1 ^ (y * 0x9e3779b185ebca87ull), 27) *
            0xc2b2ae3d27d4eb4full + 0x165667b19e3779f9ull;
        b0 = texture_hash_rotl(b0 ^ (x * 0x165667b19e3779f9ull), 31) *
            0x9e3779b185ebca87ull + 0xc2b2ae3d27d4eb4full;
        b1 = texture_hash_rotl(b1 ^ (y * 0x165667b19e3779f9ull), 31) *
            0x9e3779b185ebca87ull + 0xc2b2ae3d27d4eb4full;
    }
    if (i + sizeof(uint64_t) <= n) {
        uint64_t word;
        std::memcpy(&word, p + i, sizeof(word));
        a0 = texture_hash_rotl(a0 ^ (word * 0x9e3779b185ebca87ull), 27) *
            0xc2b2ae3d27d4eb4full + 0x165667b19e3779f9ull;
        b0 = texture_hash_rotl(b0 ^ (word * 0x165667b19e3779f9ull), 31) *
            0x9e3779b185ebca87ull + 0xc2b2ae3d27d4eb4full;
        i += sizeof(uint64_t);
    }
    uint64_t tail = 0;
    for (unsigned shift = 0; i < n; ++i, shift += 8)
        tail |= uint64_t(p[i]) << shift;
    *h = texture_hash_avalanche(a0 ^ texture_hash_rotl(a1, 23) ^ tail ^
        (uint64_t(n) * 0x9e3779b185ebca87ull));
    *check = texture_hash_avalanche(b0 ^ texture_hash_rotl(b1, 37) ^
        (tail + uint64_t(n) * 0xc2b2ae3d27d4eb4full));
}
static bool texture_cache_format_layout(DXGI_FORMAT format, uint32_t* bits, bool* block_compressed) {
    *block_compressed = false;
    if ((format >= DXGI_FORMAT_BC1_TYPELESS && format <= DXGI_FORMAT_BC1_UNORM_SRGB) ||
        (format >= DXGI_FORMAT_BC4_TYPELESS && format <= DXGI_FORMAT_BC4_SNORM)) {
        *block_compressed = true; *bits = 4; return true;
    }
    if ((format >= DXGI_FORMAT_BC2_TYPELESS && format <= DXGI_FORMAT_BC3_UNORM_SRGB) ||
        (format >= DXGI_FORMAT_BC5_TYPELESS && format <= DXGI_FORMAT_BC5_SNORM) ||
        (format >= DXGI_FORMAT_BC6H_TYPELESS && format <= DXGI_FORMAT_BC7_UNORM_SRGB)) {
        *block_compressed = true; *bits = 8; return true;
    }
    if ((format >= DXGI_FORMAT_R32G32B32A32_TYPELESS && format <= DXGI_FORMAT_R32G32B32A32_SINT) ||
        (format >= DXGI_FORMAT_R32G32B32_TYPELESS && format <= DXGI_FORMAT_R32G32B32_SINT)) {
        *bits = format <= DXGI_FORMAT_R32G32B32A32_SINT ? 128 : 96; return true;
    }
    if (format >= DXGI_FORMAT_R16G16B16A16_TYPELESS && format <= DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) { *bits = 64; return true; }
    if (format >= DXGI_FORMAT_R10G10B10A2_TYPELESS && format <= DXGI_FORMAT_X24_TYPELESS_G8_UINT) { *bits = 32; return true; }
    if (format >= DXGI_FORMAT_R8G8_TYPELESS && format <= DXGI_FORMAT_R16_SINT) { *bits = 16; return true; }
    if (format >= DXGI_FORMAT_R8_TYPELESS && format <= DXGI_FORMAT_A8_UNORM) { *bits = 8; return true; }
    if (format >= DXGI_FORMAT_B5G6R5_UNORM && format <= DXGI_FORMAT_B5G5R5A1_UNORM) { *bits = 16; return true; }
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_B8G8R8X8_UNORM || format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ||
        format == DXGI_FORMAT_R11G11B10_FLOAT || format == DXGI_FORMAT_R9G9B9E5_SHAREDEXP) {
        *bits = 32; return true;
    }
    return false;
}
static bool texture_cache_enabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("HP_TEXTURE_CACHE");
        return !(value && *value && std::strcmp(value, "0") == 0);
    }();
    return enabled;
}
static bool immutable_texture_key(const D3D11_TEXTURE2D_DESC* d,
    const D3D11_SUBRESOURCE_DATA* init, uint64_t* key, uint64_t* verify, uint64_t* bytes) {
    if (!texture_cache_enabled() || !d || !init || d->Usage != D3D11_USAGE_IMMUTABLE || !d->MipLevels || !d->ArraySize ||
        d->ArraySize > UINT32_MAX / d->MipLevels ||
        (d->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) ||
        !(d->BindFlags & D3D11_BIND_SHADER_RESOURCE) || (d->MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS))
        return false;
    uint64_t h = 1469598103934665603ull;
    uint64_t check = 0x84222325cbf29ce4ull;
#define TEX_HASH_FIELD(field) texture_hash_add_pair(&h, &check, &d->field, sizeof(d->field))
    TEX_HASH_FIELD(Width); TEX_HASH_FIELD(Height); TEX_HASH_FIELD(MipLevels); TEX_HASH_FIELD(ArraySize);
    TEX_HASH_FIELD(Format); TEX_HASH_FIELD(SampleDesc); TEX_HASH_FIELD(Usage); TEX_HASH_FIELD(BindFlags);
    TEX_HASH_FIELD(CPUAccessFlags); TEX_HASH_FIELD(MiscFlags);
#undef TEX_HASH_FIELD
    // Preflight every subresource before touching texture payload bytes. Large
    // immutable textures that cannot fit the cache are not cache candidates;
    // hashing them only adds synchronous CPU work on the resource-creation path.
    bool block_compressed = false;
    uint32_t bits = 0;
    if (!texture_cache_format_layout(d->Format, &bits, &block_compressed)) return false;
    uint64_t total = 0;
    const uint32_t count = d->MipLevels * d->ArraySize;
    for (uint32_t i = 0; i < count; ++i) {
        if (!init[i].pSysMem) return false;
        const uint32_t mip = i % d->MipLevels;
        const uint32_t width = std::max(1u, d->Width >> mip);
        const uint32_t height = std::max(1u, d->Height >> mip);
        const uint64_t row_bytes = block_compressed
            ? ((uint64_t(width) + 3) / 4) * bits * 2
            : uint64_t(width) * bits / 8;
        const uint64_t rows = block_compressed ? ((uint64_t(height) + 3) / 4) : uint64_t(height);
        if (!row_bytes || !init[i].SysMemPitch || init[i].SysMemPitch < row_bytes ||
            rows > UINT64_MAX / init[i].SysMemPitch) return false;
        const uint64_t n = uint64_t(init[i].SysMemPitch) * rows;
        if (UINT64_MAX - total < n) return false;
        total += n;
        if (total > texture_cache_limit_bytes()) return false;
    }

    // Only cache-sized resources reach the content hash. Descriptor fields
    // were hashed above; row padding remains excluded from the payload hash.
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t mip = i % d->MipLevels;
        const uint32_t width = std::max(1u, d->Width >> mip);
        const uint32_t height = std::max(1u, d->Height >> mip);
        const uint64_t row_bytes = block_compressed
            ? ((uint64_t(width) + 3) / 4) * bits * 2
            : uint64_t(width) * bits / 8;
        const uint64_t rows = block_compressed ? ((uint64_t(height) + 3) / 4) : uint64_t(height);
        texture_hash_add_pair(&h, &check, &init[i].SysMemPitch, sizeof(init[i].SysMemPitch));
        const auto* row = static_cast<const uint8_t*>(init[i].pSysMem);
        if (init[i].SysMemPitch == row_bytes) {
            const uint64_t payload_bytes = row_bytes * rows;
            if (payload_bytes > SIZE_MAX) return false;
            texture_hash_add_pair(&h, &check, row, size_t(payload_bytes));
        } else {
            for (uint64_t y = 0; y < rows; ++y)
                texture_hash_add_pair(&h, &check, row + y * init[i].SysMemPitch, size_t(row_bytes));
        }
    }
    *key = h; *verify = check; *bytes = total;
    return total != 0;
}

// Both independent fingerprints are produced in one content pass above.
static ID3D11Texture2D* texture_cache_find(uint64_t key,
    uint64_t first_verify, uint64_t bytes) {
    // The key and verification fingerprint are already computed before entering
    // this function. Keep lookup, validation, LRU promotion and AddRef under one
    // lock: the former unlock/relock sequence added contention and required a
    // second hash-table lookup without protecting any external work.
    std::lock_guard<std::mutex> lock(g_texture_cache_mu);
    auto it = g_texture_cache.find(key);
    if (it == g_texture_cache.end() || it->second.verify_hash != first_verify) {
        g_texture_cache_misses.fetch_add(1, std::memory_order_relaxed);
        g_texture_cache_miss_bytes.fetch_add(bytes, std::memory_order_relaxed);
        return nullptr;
    }
    if (it->second.protected_entry) {
        g_texture_cache_protected_lru.splice(g_texture_cache_protected_lru.begin(),
            g_texture_cache_protected_lru, it->second.lru);
        it->second.lru = g_texture_cache_protected_lru.begin();
    } else {
        g_texture_cache_probation_lru.erase(it->second.lru);
        g_texture_cache_probation_bytes -= it->second.bytes;
        g_texture_cache_protected_lru.push_front(key);
        it->second.lru = g_texture_cache_protected_lru.begin();
        it->second.protected_entry = true;
        g_texture_cache_protected_bytes += it->second.bytes;
        g_texture_cache_promotions.fetch_add(1, std::memory_order_relaxed);

        // Keep 25% of the byte budget available to new/probationary resources.
        const uint64_t protected_limit = (texture_cache_limit_bytes() * 3) / 4;
        while (g_texture_cache_protected_bytes > protected_limit &&
               g_texture_cache_protected_lru.size() > 1) {
            const uint64_t demote_key = g_texture_cache_protected_lru.back();
            auto demote = g_texture_cache.find(demote_key);
            if (demote == g_texture_cache.end()) {
                g_texture_cache_protected_lru.pop_back();
                continue;
            }
            g_texture_cache_protected_lru.pop_back();
            g_texture_cache_protected_bytes -= demote->second.bytes;
            g_texture_cache_probation_lru.push_front(demote_key);
            demote->second.protected_entry = false;
            demote->second.lru = g_texture_cache_probation_lru.begin();
            g_texture_cache_probation_bytes += demote->second.bytes;
            g_texture_cache_demotions.fetch_add(1, std::memory_order_relaxed);
        }
    }
    it->second.texture->AddRef();
    g_texture_cache_hits.fetch_add(1, std::memory_order_relaxed);
    g_texture_cache_hit_bytes.fetch_add(bytes, std::memory_order_relaxed);
    return it->second.texture;
}
static void texture_cache_insert(uint64_t key, uint64_t verify, uint64_t bytes, ID3D11Texture2D* texture) {
    const uint64_t effective_limit = texture_cache_effective_limit_bytes();
    if (!texture_cache_enabled() || !texture || !bytes || bytes > effective_limit) return;
    std::vector<ID3D11Texture2D*> release;
    {
        std::lock_guard<std::mutex> lock(g_texture_cache_mu);
        auto existing = g_texture_cache.find(key);
        if (existing != g_texture_cache.end()) return;

        while (g_texture_cache_bytes + bytes > effective_limit) {
            const bool evict_probation = !g_texture_cache_probation_lru.empty();
            auto& lru = evict_probation
                ? g_texture_cache_probation_lru : g_texture_cache_protected_lru;
            if (lru.empty()) break;
            const uint64_t victim_key = lru.back();
            auto victim = g_texture_cache.find(victim_key);
            lru.pop_back();
            if (victim == g_texture_cache.end()) continue;
            g_texture_cache_bytes -= victim->second.bytes;
            if (victim->second.protected_entry)
                g_texture_cache_protected_bytes -= victim->second.bytes;
            else
                g_texture_cache_probation_bytes -= victim->second.bytes;
            if (victim->second.texture) release.push_back(victim->second.texture);
            g_texture_cache.erase(victim);
            g_texture_cache_evictions.fetch_add(1, std::memory_order_relaxed);
        }
        if (g_texture_cache_bytes + bytes <= effective_limit) {
            texture->AddRef();
            g_texture_cache_probation_lru.push_front(key);
            g_texture_cache.emplace(key, RuntimeTextureEntry{
                texture, bytes, verify, false, g_texture_cache_probation_lru.begin()});
            g_texture_cache_bytes += bytes;
            g_texture_cache_probation_bytes += bytes;
        }
    }
    // COM Release can enter DXVK destruction paths; never call it under the cache mutex.
    for (auto* victim : release) victim->Release();
}
static void texture_cache_clear() {
    std::vector<ID3D11Texture2D*> release;
    {
        std::lock_guard<std::mutex> lock(g_texture_cache_mu);
        release.reserve(g_texture_cache.size());
        for (auto& item : g_texture_cache) if (item.second.texture) release.push_back(item.second.texture);
        g_texture_cache.clear();
        g_texture_cache_probation_lru.clear();
        g_texture_cache_protected_lru.clear();
        g_texture_cache_bytes = 0;
        g_texture_cache_probation_bytes = 0;
        g_texture_cache_protected_bytes = 0;
    }
    for (auto* texture : release) texture->Release();
}
static void texture_cache_report() {
    const uint64_t hits = g_texture_cache_hits.load(std::memory_order_relaxed);
    const uint64_t misses = g_texture_cache_misses.load(std::memory_order_relaxed);
    const uint64_t evictions = g_texture_cache_evictions.load(std::memory_order_relaxed);
    const uint64_t hit_bytes = g_texture_cache_hit_bytes.load(std::memory_order_relaxed);
    const uint64_t miss_bytes = g_texture_cache_miss_bytes.load(std::memory_order_relaxed);
    if ((hits + misses) && ((hits + misses) % 256 == 0)) {
        const uint64_t promotions = g_texture_cache_promotions.exchange(0, std::memory_order_relaxed);
        const uint64_t demotions = g_texture_cache_demotions.exchange(0, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(g_texture_cache_mu);
        w64_log("[texture-cache] hits=%llu misses=%llu hit_bytes=%llu miss_bytes=%llu evictions=%llu entries=%zu resident=%llu KiB limit=%llu KiB probation=%llu KiB protected=%llu KiB promotions=%llu demotions=%llu",
            (unsigned long long)hits, (unsigned long long)misses, (unsigned long long)hit_bytes, (unsigned long long)miss_bytes,
            (unsigned long long)evictions, g_texture_cache.size(),
            (unsigned long long)(g_texture_cache_bytes >> 10), (unsigned long long)(texture_cache_effective_limit_bytes() >> 10),
            (unsigned long long)(g_texture_cache_probation_bytes >> 10),
            (unsigned long long)(g_texture_cache_protected_bytes >> 10),
            (unsigned long long)promotions, (unsigned long long)demotions);
    }
}
} // namespace

extern "C" void hp_texture_cache_trim_to(uint64_t max_bytes) {
    max_bytes = std::min(max_bytes, texture_cache_limit_bytes());
    std::vector<ID3D11Texture2D*> release;
    {
        std::lock_guard<std::mutex> lock(g_texture_cache_mu);
        while (g_texture_cache_bytes > max_bytes) {
            const bool evict_probation = !g_texture_cache_probation_lru.empty();
            auto& lru = evict_probation
                ? g_texture_cache_probation_lru : g_texture_cache_protected_lru;
            if (lru.empty()) break;
            const uint64_t victim_key = lru.back();
            auto victim = g_texture_cache.find(victim_key);
            lru.pop_back();
            if (victim == g_texture_cache.end()) continue;
            g_texture_cache_bytes -= victim->second.bytes;
            if (victim->second.protected_entry)
                g_texture_cache_protected_bytes -= victim->second.bytes;
            else
                g_texture_cache_probation_bytes -= victim->second.bytes;
            if (victim->second.texture) release.push_back(victim->second.texture);
            g_texture_cache.erase(victim);
            g_texture_cache_evictions.fetch_add(1, std::memory_order_relaxed);
        }
    }
    for (auto* texture : release) texture->Release();
}

using NFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
// Optional per-kind D3D11 CPU profiler. Disabled by default: no clock reads or
// atomic traffic on the normal guest-call path.
static std::atomic<uint64_t> g_d3d11_calls[96]{};
static std::atomic<uint64_t> g_d3d11_ns[96]{};
static std::atomic<uint64_t> g_d3d11_wall_ns[96]{};
/* Texture-cache work happens before the native CreateTexture2D call and was
 * therefore invisible in the per-kind host-call profiler. Keep separate
 * opt-in counters for hashing, lookup and insertion. */
static std::atomic<uint64_t> g_tex_key_calls{0}, g_tex_key_ns{0};
static std::atomic<uint64_t> g_tex_find_calls{0}, g_tex_find_ns{0}, g_tex_cache_hits{0};
static std::atomic<uint64_t> g_tex_insert_calls{0}, g_tex_insert_ns{0};
/* CreateBuffer host-call cost alone does not identify which resource classes
 * dominate. Record descriptor usage and bytes only while full diagnostics run. */
static std::atomic<uint64_t> g_buf_calls[4]{}, g_buf_bytes[4]{}, g_buf_initial[4]{};
/* Per-CreateBuffer diagnostics: fixed logarithmic latency buckets and a bounded
 * descriptor signature table. No heap allocation and no global mutex on this path. */
static std::atomic<uint64_t> g_buf_latency[32]{};
static std::atomic<uint64_t> g_buf_max_ns{0}, g_buf_slow{0};
static std::atomic<uint64_t> g_buf_repeat_hits{0}, g_buf_repeat_unique{0};
struct BufferSigSlot { std::atomic<uint64_t> key{0}; std::atomic<uint64_t> count{0}; };
static BufferSigSlot g_buf_signatures[1024];
static uint64_t buffer_signature(const D3D11_BUFFER_DESC& d) {
    uint64_t h = 1469598103934665603ull;
    const uint32_t fields[] = {d.ByteWidth, uint32_t(d.Usage), d.BindFlags, d.CPUAccessFlags, d.MiscFlags, d.StructureByteStride};
    for (uint32_t v : fields) { h ^= v; h *= 1099511628211ull; }
    return h ? h : 1;
}
static void buffer_signature_record(const D3D11_BUFFER_DESC& d) {
    const uint64_t key = buffer_signature(d);
    size_t slot = size_t(key) & 1023u;
    for (size_t probe = 0; probe < 8; ++probe, slot = (slot + 1) & 1023u) {
        uint64_t expected = 0;
        if (g_buf_signatures[slot].key.compare_exchange_strong(expected, key, std::memory_order_relaxed) || expected == key) {
            const uint64_t count = g_buf_signatures[slot].count.fetch_add(1, std::memory_order_relaxed) + 1;
            if (count > 1) g_buf_repeat_hits.fetch_add(1, std::memory_order_relaxed);
            else g_buf_repeat_unique.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}
static void buffer_latency_record(uint64_t ns) {
    unsigned bucket = 0;
    uint64_t v = ns;
    while (v > 1000 && bucket < 31) { v >>= 1; ++bucket; }
    g_buf_latency[bucket].fetch_add(1, std::memory_order_relaxed);
    uint64_t old = g_buf_max_ns.load(std::memory_order_relaxed);
    while (ns > old && !g_buf_max_ns.compare_exchange_weak(old, ns, std::memory_order_relaxed)) {}
}
static uint64_t profile_clock_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}
static uint64_t profile_wall_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}
static bool thread_profile_on() {
    static const bool enabled = [] { const char* e = std::getenv("HP_THREAD_PROFILE"); return e && *e && std::atoi(e) != 0; }();
    return enabled;
}
/* Process-wide CPU snapshot is intentionally taken once per 150-frame report,
 * never on each frame. /proc task stat gives per-thread user+system CPU ticks;
 * this identifies compiler/worker contention that THREAD_CPUTIME_ID on Present
 * cannot see. */
static void hp_thread_cpu_report() {
    static std::mutex snapshot_mu;
    std::lock_guard<std::mutex> snapshot_lock(snapshot_mu);
    static uint64_t previous_process_ns = 0;
    static std::unordered_map<pid_t, uint64_t> previous_ticks;
    struct timespec process_ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &process_ts);
    const uint64_t process_ns = uint64_t(process_ts.tv_sec) * 1000000000ull + uint64_t(process_ts.tv_nsec);
    const uint64_t process_delta = previous_process_ns && process_ns >= previous_process_ns
        ? process_ns - previous_process_ns : 0;
    previous_process_ns = process_ns;
    const long ticks_per_second = std::max<long>(1, sysconf(_SC_CLK_TCK));
    DIR* dir = opendir("/proc/self/task");
    if (!dir) {
        w64_log("[thread-cpu] snapshot unavailable errno=%d process_cpu_ms=%.2f",
            errno, double(process_delta) / 1000000.0);
        return;
    }
    struct Sample { pid_t tid; uint64_t delta; char name[32]; };
    std::vector<Sample> samples;
    uint64_t thread_delta_ticks = 0;
    unsigned count = 0;
    while (dirent* ent = readdir(dir)) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        const pid_t tid = pid_t(std::atoi(ent->d_name));
        char path[128], stat_line[2048], comm[64] = "?";
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", int(tid));
        FILE* fp = std::fopen(path, "r");
        if (!fp) continue;
        const bool got = std::fgets(stat_line, sizeof(stat_line), fp) != nullptr;
        std::fclose(fp);
        if (!got) continue;
        char* close = std::strrchr(stat_line, ')');
        if (!close) continue;
        uint64_t utime = 0, stime = 0;
        char* save = nullptr;
        int field = 3;
        for (char* tok = ::strtok_r(close + 1, " ", &save); tok; tok = ::strtok_r(nullptr, " ", &save), ++field) {
            if (field == 14) utime = std::strtoull(tok, nullptr, 10);
            else if (field == 15) { stime = std::strtoull(tok, nullptr, 10); break; }
        }
        const uint64_t ticks = utime + stime;
        auto old = previous_ticks.find(tid);
        const uint64_t delta = old != previous_ticks.end() && ticks >= old->second ? ticks - old->second : 0;
        previous_ticks[tid] = ticks;
        thread_delta_ticks += delta;
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/comm", int(tid));
        fp = std::fopen(path, "r");
        if (fp) { if (std::fgets(comm, sizeof(comm), fp)) comm[std::strcspn(comm, "\r\n")] = 0; std::fclose(fp); }
        Sample item{}; item.tid = tid; item.delta = delta;
        std::snprintf(item.name, sizeof(item.name), "%s", comm);
        samples.push_back(item);
        ++count;
    }
    closedir(dir);
    std::sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) { return a.delta > b.delta; });
    char top[512] = {}; size_t used = 0;
    for (size_t i = 0; i < samples.size() && i < 6; ++i) {
        const double ms = double(samples[i].delta) * 1000.0 / double(ticks_per_second);
        if (ms < 0.05) continue;
        int n = std::snprintf(top + used, sizeof(top) - used, "%s%d:%s:%.2fms",
            used ? "," : "", int(samples[i].tid), samples[i].name, ms);
        if (n > 0) used += std::min(size_t(n), sizeof(top) - used - 1);
        if (used + 48 >= sizeof(top)) break;
    }
    const double thread_ms = double(thread_delta_ticks) * 1000.0 / double(ticks_per_second);
    w64_log("[thread-cpu] snapshot threads=%u process_cpu_ms=%.2f task_sum_ms=%.2f top=[%s]",
        count, double(process_delta) / 1000000.0, thread_ms, top);
}
// GPU-driven flow correlation. Keep canonical COM identities alive for the current
// 150-frame telemetry window: UAVs are normally unbound before an indirect draw,
// so comparing only currently-bound slots misses the actual producer/consumer chain.
static std::mutex g_gpu_flow_mu;
struct GpuFlowContext {
    std::vector<IUnknown*> bound_uavs;
    std::vector<IUnknown*> dispatch_written;
    std::vector<IUnknown*> copy_count_destinations;
    std::unordered_map<void*, IUnknown*> indirect_identity_cache;
};
static std::unordered_map<void*, GpuFlowContext> g_gpu_flow_contexts;
static std::atomic<uint64_t> g_gpu_flow_dispatch_with_uav{0};
static std::atomic<uint64_t> g_gpu_flow_dispatch_written_resources{0};
static std::atomic<uint64_t> g_gpu_flow_indirect_uav_match{0};
static std::atomic<uint64_t> g_gpu_flow_indirect_copy_match{0};
static std::atomic<uint64_t> g_gpu_flow_dispatch_indirect_match{0};
static std::atomic<uint64_t> g_gpu_flow_copy_structure{0};
static std::atomic<uint64_t> g_gpu_flow_copy_from_dispatched_uav{0};
static std::atomic<uint64_t> g_gpu_flow_uav_bind_resources{0};
static std::atomic<uint64_t> g_gpu_flow_indirect_args_created{0};
static std::atomic<uint64_t> g_gpu_flow_indirect_args_uav_created{0};
static std::atomic<uint64_t> g_gpu_flow_unverified_draw_matches{0};
static std::vector<IUnknown*> g_gpu_flow_indirect_arg_buffers;

static std::atomic<uint64_t> g_indirect_run2{0}, g_indirect_run3{0};
static std::atomic<uint64_t> g_indirect_run4plus{0}, g_indirect_candidate_draws{0};
static std::atomic<uint64_t> g_indirect_max_run{0};
struct IndirectRunTls { void* context=nullptr; void* buffer=nullptr; uint32_t next_offset=0; uint32_t count=0; };
static thread_local IndirectRunTls g_indirect_run_tls;
static void gpu_flow_finish_indirect_run() {
    const uint32_t n=g_indirect_run_tls.count;
    if (n>=2) {
        if(n==2) g_indirect_run2.fetch_add(1,std::memory_order_relaxed);
        else if(n==3) g_indirect_run3.fetch_add(1,std::memory_order_relaxed);
        else g_indirect_run4plus.fetch_add(1,std::memory_order_relaxed);
        g_indirect_candidate_draws.fetch_add(n,std::memory_order_relaxed);
        uint64_t old=g_indirect_max_run.load(std::memory_order_relaxed);
        while(old<n && !g_indirect_max_run.compare_exchange_weak(old,n,std::memory_order_relaxed)) {}
    }
    g_indirect_run_tls={};
}
static void gpu_flow_note_indirect_call(int kind,const uint64_t* a) {
    if(kind!=NK_GPU_DRAW_INDEXED_INDIRECT) { gpu_flow_finish_indirect_run(); return; }
    void* context=reinterpret_cast<void*>(a[0]);
    void* buffer=reinterpret_cast<void*>(a[1]);
    const uint32_t offset=uint32_t(a[2]);
    auto& run=g_indirect_run_tls;
    if(run.count && run.context==context && run.buffer==buffer && run.next_offset==offset && offset<=UINT32_MAX-20u) {
        ++run.count; run.next_offset=offset+20u;
    } else {
        gpu_flow_finish_indirect_run();
        run.context=context; run.buffer=buffer; run.count=1;
        run.next_offset=offset<=UINT32_MAX-20u ? offset+20u : UINT32_MAX;
    }
}

static IUnknown* gpu_flow_identity(IUnknown* object) {
    if (!object) return nullptr;
    IUnknown* identity = nullptr;
    if (FAILED(object->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&identity))))
        return nullptr;
    return identity; // caller owns one reference
}
static void gpu_flow_release_list(std::vector<IUnknown*>& list) {
    for (IUnknown* object : list) if (object) object->Release();
    list.clear();
}
static void gpu_flow_reset_window() {
    std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
    for (auto& entry : g_gpu_flow_contexts) {
        auto& state = entry.second;
        gpu_flow_release_list(state.dispatch_written);
        gpu_flow_release_list(state.copy_count_destinations);
        for (auto& cached : state.indirect_identity_cache)
            if (cached.second) cached.second->Release();
        state.indirect_identity_cache.clear();
    }
}
static void gpu_flow_clear_context(void* context) {
    std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
    auto it = g_gpu_flow_contexts.find(context);
    if (it == g_gpu_flow_contexts.end()) return;
    auto& state = it->second;
    gpu_flow_release_list(state.bound_uavs);
    gpu_flow_release_list(state.dispatch_written);
    gpu_flow_release_list(state.copy_count_destinations);
    for (auto& cached : state.indirect_identity_cache)
        if (cached.second) cached.second->Release();
    g_gpu_flow_contexts.erase(it);
}
static void gpu_flow_set_uavs(void* context, UINT start, UINT count,
                              ID3D11UnorderedAccessView* const* views) {
    if (!context || start >= D3D11_PS_CS_UAV_REGISTER_COUNT) return;
    const UINT end = std::min<UINT>(D3D11_PS_CS_UAV_REGISTER_COUNT, start + count);
    std::vector<IUnknown*> resources(end - start, nullptr);
    for (UINT i = start; i < end; ++i) {
        ID3D11UnorderedAccessView* view = views ? views[i - start] : nullptr;
        if (!view) continue;
        ID3D11Resource* resource = nullptr;
        view->GetResource(&resource);
        if (resource) {
            resources[i - start] = gpu_flow_identity(resource);
            resource->Release();
        }
    }
    std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
    auto& state = g_gpu_flow_contexts[context];
    if (state.bound_uavs.size() < D3D11_PS_CS_UAV_REGISTER_COUNT)
        state.bound_uavs.resize(D3D11_PS_CS_UAV_REGISTER_COUNT, nullptr);
    for (UINT i = start; i < end; ++i) {
        IUnknown*& old = state.bound_uavs[i];
        if (old) old->Release();
        old = resources[i - start];
        if (old) g_gpu_flow_uav_bind_resources.fetch_add(1, std::memory_order_relaxed);
    }
}
static void gpu_flow_mark_indirect_args(ID3D11Buffer* buffer, const D3D11_BUFFER_DESC* desc) {
    if (!buffer || !desc || !(desc->MiscFlags & D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS)) return;
    IUnknown* identity = gpu_flow_identity(buffer);
    if (!identity) return;
    std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
    if (std::find(g_gpu_flow_indirect_arg_buffers.begin(),
        g_gpu_flow_indirect_arg_buffers.end(), identity) != g_gpu_flow_indirect_arg_buffers.end()) {
        identity->Release();
        return;
    }
    if (g_gpu_flow_indirect_arg_buffers.size() >= 512) {
        identity->Release();
        return;
    }
    g_gpu_flow_indirect_arg_buffers.push_back(identity); // retain identity until process teardown
    g_gpu_flow_indirect_args_created.fetch_add(1, std::memory_order_relaxed);
    if (desc->BindFlags & D3D11_BIND_UNORDERED_ACCESS)
        g_gpu_flow_indirect_args_uav_created.fetch_add(1, std::memory_order_relaxed);
}
static bool gpu_flow_is_indirect_args(IUnknown* identity) {
    return std::find(g_gpu_flow_indirect_arg_buffers.begin(),
        g_gpu_flow_indirect_arg_buffers.end(), identity) != g_gpu_flow_indirect_arg_buffers.end();
}
static void gpu_flow_record_dispatch(void* context) {
    std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
    auto it = g_gpu_flow_contexts.find(context);
    if (it == g_gpu_flow_contexts.end()) return;
    auto& state = it->second;
    bool any = false;
    for (IUnknown* resource : state.bound_uavs) {
        if (!resource) continue;
        any = true;
        if (std::find(state.dispatch_written.begin(), state.dispatch_written.end(), resource)
                == state.dispatch_written.end() && state.dispatch_written.size() < 128) {
            resource->AddRef();
            state.dispatch_written.push_back(resource);
            g_gpu_flow_dispatch_written_resources.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (any) g_gpu_flow_dispatch_with_uav.fetch_add(1, std::memory_order_relaxed);
}
static int gpu_flow_indirect_match(void* context, void* args_buffer) {
    if (!context || !args_buffer) return 0;
    IUnknown* identity = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
        auto it = g_gpu_flow_contexts.find(context);
        if (it != g_gpu_flow_contexts.end()) {
            auto cached = it->second.indirect_identity_cache.find(args_buffer);
            if (cached != it->second.indirect_identity_cache.end()) {
                identity = cached->second;
                if (identity) identity->AddRef();
            }
        }
    }
    if (!identity) {
        IUnknown* queried = gpu_flow_identity(reinterpret_cast<IUnknown*>(args_buffer));
        if (!queried) return 0;
        std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
        auto& cache = g_gpu_flow_contexts[context].indirect_identity_cache;
        if (cache.size() >= 256) {
            identity = queried; // bounded cache: use this temporary reference for this call only
        } else {
            auto inserted = cache.emplace(args_buffer, queried);
            if (inserted.second) {
                identity = queried; // cache owns queried; take a separate local reference
                identity->AddRef();
            } else {
                queried->Release();
                identity = inserted.first->second;
                if (identity) identity->AddRef();
            }
        }
    }
    if (!identity) return 0;
    int match = 0;
    {
        std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
        auto it = g_gpu_flow_contexts.find(context);
        if (it != g_gpu_flow_contexts.end()) {
            const auto& state = it->second;
            const bool is_indirect_args = gpu_flow_is_indirect_args(identity);
            if (std::find(state.dispatch_written.begin(), state.dispatch_written.end(), identity)
                    != state.dispatch_written.end())
                match = is_indirect_args ? 1 : 3;
            else if (std::find(state.copy_count_destinations.begin(),
                    state.copy_count_destinations.end(), identity)
                    != state.copy_count_destinations.end())
                match = is_indirect_args ? 2 : 4;
        }
    }
    identity->Release();
    return match;
}
static void gpu_flow_copy_structure_count(void* context, ID3D11Buffer* destination,
                                          ID3D11UnorderedAccessView* source_view) {
    if (!context || !destination || !source_view) return;
    ID3D11Resource* source_resource = nullptr;
    source_view->GetResource(&source_resource);
    if (!source_resource) return;
    IUnknown* source = gpu_flow_identity(source_resource);
    source_resource->Release();
    IUnknown* dest = gpu_flow_identity(destination);
    if (!source || !dest) {
        if (source) source->Release();
        if (dest) dest->Release();
        return;
    }
    bool source_was_dispatched = false;
    {
        std::lock_guard<std::mutex> lock(g_gpu_flow_mu);
        auto& state = g_gpu_flow_contexts[context];
        source_was_dispatched = std::find(state.dispatch_written.begin(),
            state.dispatch_written.end(), source) != state.dispatch_written.end();
        if (source_was_dispatched && state.copy_count_destinations.size() < 128 &&
            std::find(state.copy_count_destinations.begin(),
                state.copy_count_destinations.end(), dest) == state.copy_count_destinations.end()) {
            state.copy_count_destinations.push_back(dest); // keep the QI reference
            dest = nullptr;
        }
    }
    if (source_was_dispatched)
        g_gpu_flow_copy_from_dispatched_uav.fetch_add(1, std::memory_order_relaxed);
    if (source) source->Release();
    if (dest) dest->Release();
}
static bool d3d11_profile_on() {
    static const bool enabled = [] { const char* e = std::getenv("HP_D3D11_PROFILE"); return e && *e && std::atoi(e) != 0; }();
    return enabled;
}

/* GPU-flow correlation is substantially more invasive than the timing
 * counters: it performs COM identity queries, reference management, mutex
 * locking and resource-set searches on indirect draws. Keep it opt-in even
 * when Full D3D11 profiling is enabled. */
static bool gpu_flow_trace_on() {
    static const bool enabled = [] { const char* e = std::getenv("HP_GPU_FLOW_TRACE"); return e && *e && std::atoi(e) != 0; }();
    return enabled;
}
extern "C" uint64_t hp_native_trace(int kind, uint64_t fn, const uint64_t* a) {
    const bool profile = d3d11_profile_on();
    const bool flow = gpu_flow_trace_on();

    /* In normal gameplay, GPU command forwarding needs no bridge-side
     * inspection. Bypass the profiling lambda and command-kind switch for
     * the hot D3D11 command range when both diagnostic features are off.
     * Resource creation, render-target tracing and texture-cache hooks keep
     * their existing specialized paths below. */
    if (!profile && !flow &&
        ((kind >= NK_GPU_DISPATCH && kind <= NK_GPU_DRAW_INDEXED_INSTANCED) ||
         kind == NK_GPU_CLEAR_STATE))
        return reinterpret_cast<NFn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5],
            a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);

    /* Indirect-run candidate tracking is diagnostic correlation, not runtime
     * work. Keep it behind the invasive GPU-flow switch rather than touching
     * every draw in ordinary Full diagnostics. */
    if (flow) gpu_flow_note_indirect_call(kind, a);
    auto call = [&]() {
        if (!profile)
            return reinterpret_cast<NFn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
        if (kind < 0 || kind >= 96)
            return reinterpret_cast<NFn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);

        /* Four clock_gettime calls around every D3D11 command were materially
         * perturbing the high-frequency indirect-draw path. Keep exact call
         * counts, but time one in 32 calls per thread and scale the elapsed
         * CPU/wall totals. The first call on each thread is sampled. */
        static thread_local uint32_t sample_seq[96]{};
        const bool sample = ((sample_seq[kind]++ & 31u) == 0u);
        g_d3d11_calls[kind].fetch_add(1, std::memory_order_relaxed);
        if (!sample)
            return reinterpret_cast<NFn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);

        struct timespec t0{}, t1{};
        const uint64_t wall0 = profile_wall_ns();
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
        uint64_t result = reinterpret_cast<NFn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1);
        const uint64_t wall1 = profile_wall_ns();
        uint64_t start_ns = (uint64_t)t0.tv_sec * 1000000000ull + (uint64_t)t0.tv_nsec;
        uint64_t end_ns = (uint64_t)t1.tv_sec * 1000000000ull + (uint64_t)t1.tv_nsec;
        uint64_t ns = end_ns >= start_ns ? end_ns - start_ns : 0;
        const uint64_t wall_ns = wall1 >= wall0 ? wall1 - wall0 : 0;
        g_d3d11_ns[kind].fetch_add(ns * 32u, std::memory_order_relaxed);
        g_d3d11_wall_ns[kind].fetch_add(wall_ns * 32u, std::memory_order_relaxed);
        return result;
    };
    auto* c = reinterpret_cast<ID3D11DeviceContext*>(a[0]);
    switch (kind) {
    case NK_GPU_CS_UAV: {
        const UINT start = UINT(a[1]);
        const UINT count = UINT(a[2]);
        ID3D11UnorderedAccessView* const* views = reinterpret_cast<ID3D11UnorderedAccessView* const*>(a[3]);
        if (gpu_flow_trace_on()) gpu_flow_set_uavs(c, start, count, views);
        return call();
    }
    case NK_GPU_DISPATCH:
        if (gpu_flow_trace_on()) gpu_flow_record_dispatch(c);
        return call();
    case NK_GPU_DISPATCH_INDIRECT: {
        if (gpu_flow_trace_on() && gpu_flow_indirect_match(c, reinterpret_cast<void*>(a[1])))
            g_gpu_flow_dispatch_indirect_match.fetch_add(1, std::memory_order_relaxed);
        return call();
    }
    case NK_GPU_DRAW_INDEXED_INDIRECT:
    case NK_GPU_DRAW_INDIRECT: {
        const int match = gpu_flow_trace_on() ? gpu_flow_indirect_match(c, reinterpret_cast<void*>(a[1])) : 0;
        if (match == 1) g_gpu_flow_indirect_uav_match.fetch_add(1, std::memory_order_relaxed);
        else if (match == 2) g_gpu_flow_indirect_copy_match.fetch_add(1, std::memory_order_relaxed);
        else if (match == 3 || match == 4)
            g_gpu_flow_unverified_draw_matches.fetch_add(1, std::memory_order_relaxed);
        return call();
    }
    case NK_GPU_COPY_STRUCTURE_COUNT:
        if (gpu_flow_trace_on()) {
            g_gpu_flow_copy_structure.fetch_add(1, std::memory_order_relaxed);
            gpu_flow_copy_structure_count(c, reinterpret_cast<ID3D11Buffer*>(a[1]),
                reinterpret_cast<ID3D11UnorderedAccessView*>(a[3]));
        }
        return call();
    case NK_GPU_CLEAR_STATE:
        if (gpu_flow_trace_on()) gpu_flow_clear_context(c);
        return call();
    case NK_RTTRACE: {
        uint64_t result = call();
        UINT count = UINT(a[1] > 8 ? 8 : a[1]);
        auto** views = reinterpret_cast<ID3D11RenderTargetView**>(a[2]);
        for (UINT i = 0; views && i < count; i++) hp_trace_render_target(views[i], "color", i);
        hp_trace_render_target(reinterpret_cast<ID3D11RenderTargetView*>(a[3]), "depth", 0);
        return result;
    }
    case NK_TEX2D: {            // (this, desc*, initial data*, out**): texture cache + HP_TEXLOG / HP_RESLOG
        auto* d = reinterpret_cast<const D3D11_TEXTURE2D_DESC*>(a[1]);
        uint64_t texture_key = 0, texture_verify = 0, texture_bytes = 0;
        const auto* initial = reinterpret_cast<const D3D11_SUBRESOURCE_DATA*>(a[2]);
        const bool profile_texture = d3d11_profile_on();
        uint64_t profile_t0 = profile_texture ? profile_clock_ns() : 0;
        const bool cacheable = immutable_texture_key(d, initial, &texture_key, &texture_verify, &texture_bytes);
        if (profile_texture) {
            g_tex_key_calls.fetch_add(1, std::memory_order_relaxed);
            g_tex_key_ns.fetch_add(profile_clock_ns() - profile_t0, std::memory_order_relaxed);
        }
        if (cacheable) {
            profile_t0 = profile_texture ? profile_clock_ns() : 0;
            ID3D11Texture2D* cached = texture_cache_find(texture_key, texture_verify, texture_bytes);
            if (profile_texture) {
                g_tex_find_calls.fetch_add(1, std::memory_order_relaxed);
                g_tex_find_ns.fetch_add(profile_clock_ns() - profile_t0, std::memory_order_relaxed);
            }
            if (cached) {
                if (profile_texture) g_tex_cache_hits.fetch_add(1, std::memory_order_relaxed);
                if (a[3]) *reinterpret_cast<ID3D11Texture2D**>(a[3]) = cached;
                texture_cache_report();
                return S_OK;
            }
        }
        static unsigned long n, bytes;
        if (d && d->Width * d->Height >= 512 * 512 && texture_log_enabled()) {
            n++; bytes += (unsigned long)d->Width * d->Height * d->ArraySize / 1024;
            if (n <= 60 || n % 100 == 0)
                w64_log("[tex] #%lu %ux%u mips %u arr %u fmt %u bind %#x  (sum ~%lu MB of px)", n, d->Width, d->Height, d->MipLevels,
                        d->ArraySize, unsigned(d->Format), d->BindFlags, bytes / 1024);
        }
        uint64_t r = call();
        if (uint32_t(r) == 0 && d) {
            int k = tex_kind(d->Usage, d->BindFlags, d->MiscFlags, false);
            int64_t b = tex_bytes(d->Width, d->Height, 1, d->MipLevels, d->ArraySize, d->Format) * std::max(1u, d->SampleDesc.Count);
            static int verbose = -1;
            if (verbose < 0) { const char* e = getenv("HP_RESLOG"); verbose = e && atoi(e) >= 2; }
            if (verbose && b >= (2 << 20) && k != RK_TEX)
                w64_log("[res] %s %ux%u mips %u arr %u fmt %u ms %u bind %#x misc %#x: %lld KB", rk_name[k], d->Width, d->Height, d->MipLevels,
                        d->ArraySize, unsigned(d->Format), d->SampleDesc.Count, d->BindFlags, d->MiscFlags, (long long)(b >> 10));
            static const bool reslog = resource_tracking_enabled();
            if (reslog) res_track(a[3], k, b);
            if (texture_key && a[3]) {
                auto* created = *reinterpret_cast<ID3D11Texture2D**>(a[3]);
                const uint64_t insert_t0 = profile_texture ? profile_clock_ns() : 0;
                texture_cache_insert(texture_key, texture_verify, texture_bytes, created);
                if (profile_texture) {
                    g_tex_insert_calls.fetch_add(1, std::memory_order_relaxed);
                    g_tex_insert_ns.fetch_add(profile_clock_ns() - insert_t0, std::memory_order_relaxed);
                }
                texture_cache_report();
            }
        }
        return r;
    }
    case NK_TEX1D: {
        auto* d = reinterpret_cast<const D3D11_TEXTURE1D_DESC*>(a[1]);
        uint64_t r = call();
        if (uint32_t(r) == 0 && d) res_track(a[3], tex_kind(d->Usage, d->BindFlags, d->MiscFlags, false), tex_bytes(d->Width, 1, 1, d->MipLevels, d->ArraySize, d->Format));
        return r;
    }
    case NK_TEX3D: {
        auto* d = reinterpret_cast<const D3D11_TEXTURE3D_DESC*>(a[1]);
        uint64_t r = call();
        if (uint32_t(r) == 0 && d) res_track(a[3], tex_kind(d->Usage, d->BindFlags, d->MiscFlags, true), tex_bytes(d->Width, d->Height, d->Depth, d->MipLevels, 1, d->Format));
        return r;
    }
    case NK_BUF: {
        auto* d = reinterpret_cast<const D3D11_BUFFER_DESC*>(a[1]);
        const bool profile_buffer = d3d11_profile_on() && d;
        const uint64_t buffer_t0 = profile_buffer ? profile_clock_ns() : 0;
        if (profile_buffer) {
            const unsigned usage = unsigned(d->Usage);
            if (usage < 4) {
                g_buf_calls[usage].fetch_add(1, std::memory_order_relaxed);
                g_buf_bytes[usage].fetch_add(d->ByteWidth, std::memory_order_relaxed);
                if (a[2]) g_buf_initial[usage].fetch_add(1, std::memory_order_relaxed);
            }
        }
        uint64_t r = call();
        if (profile_buffer) {
            const uint64_t elapsed = profile_clock_ns() - buffer_t0;
            buffer_latency_record(elapsed);
            if (elapsed >= 2000000ull) {
                g_buf_slow.fetch_add(1, std::memory_order_relaxed);
                w64_log("[buffer-slow] frame=%lu cpu_ms=%.3f bytes=%u usage=%u bind=%#x cpu_access=%#x misc=%#x stride=%u initial=%u hr=%#llx",
                    g_frame, double(elapsed) / 1000000.0, d->ByteWidth, unsigned(d->Usage), d->BindFlags,
                    d->CPUAccessFlags, d->MiscFlags, d->StructureByteStride, a[2] ? 1u : 0u,
                    (unsigned long long)r);
            }
        }
        if (uint32_t(r) == 0 && d) {
            if ((d->MiscFlags & D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS) && a[3]) {
                ID3D11Buffer* created = *reinterpret_cast<ID3D11Buffer**>(a[3]);
                if (gpu_flow_trace_on()) gpu_flow_mark_indirect_args(created, d);
            }
            if (profile_buffer) buffer_signature_record(*d);
            int k = d->Usage == D3D11_USAGE_STAGING ? RK_STAGING : (d->BindFlags & D3D11_BIND_VERTEX_BUFFER) ? RK_VB
                  : (d->BindFlags & D3D11_BIND_INDEX_BUFFER) ? RK_IB : (d->BindFlags & D3D11_BIND_CONSTANT_BUFFER) ? RK_CB
                  : (d->MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) || (d->BindFlags & D3D11_BIND_UNORDERED_ACCESS) ? RK_SBUF : RK_BUF;
            res_track(a[3], k, d->ByteWidth);
        }
        return r;
    }
    case NK_TR_MAP: {           // (this, res, sub, type, flags, D3D11_MAPPED_SUBRESOURCE*)
        uint64_t r = call();
        if (uint32_t(r) == 0 && a[5]) {
            auto* res = reinterpret_cast<ID3D11Resource*>(a[1]);
            size_t n = buf_size(res);
            if (n) { std::lock_guard<std::mutex> l(g_tr_mu); Mem& m = g_mem[res]; m.p = *reinterpret_cast<uint8_t**>(a[5]); m.n = n; m.copy.clear(); }
        }
        return r;
    }
    case NK_TR_UPD: case NK_TR_UPD1: {  // (this, dst, sub, box, src, rowpitch, depthpitch[, flags])
        auto* res = reinterpret_cast<ID3D11Resource*>(a[1]);
        size_t n = buf_size(res);
        if (n && a[4]) {
            std::lock_guard<std::mutex> l(g_tr_mu);
            Mem& m = g_mem[res];
            if (m.copy.size() != n) { m.copy.assign(n, 0); }
            m.n = n; m.p = nullptr;
            const D3D11_BOX* box = reinterpret_cast<const D3D11_BOX*>(a[3]);
            size_t lo = box ? box->left : 0, hi = box ? box->right : n;
            if (hi > n) hi = n;
            if (hi > lo) std::memcpy(m.copy.data() + lo, reinterpret_cast<const void*>(a[4]), hi - lo);
        }
        return call();
    }
    case NK_TR_DI: case NK_TR_D: case NK_TR_DII: case NK_TR_DIN:
    case NK_GPU_DRAW: case NK_GPU_DRAW_INDEXED:
    case NK_GPU_DRAW_INSTANCED: case NK_GPU_DRAW_INDEXED_INSTANCED: {
        /* Profiling classifies direct draws even when draw tracing is off.
         * Keep the trace-only bookkeeping out of that normal profile path. */
        const bool trace_draw = kind == NK_TR_DI || kind == NK_TR_D ||
            kind == NK_TR_DII || kind == NK_TR_DIN || trace_on();
        if (!trace_draw) return call();
        static unsigned long last_frame;
        if (g_frame != last_frame) { last_frame = g_frame; g_draw_no = 0; }
        g_draw_no++;
        if (tr_now()) {
            if (kind == NK_TR_DI || kind == NK_GPU_DRAW_INDEXED)
                tr_draw(c, "IDX", uint32_t(a[1]), uint32_t(a[2]), int32_t(a[3]), 1);
            else if (kind == NK_TR_D || kind == NK_GPU_DRAW)
                tr_draw(c, "DRW", uint32_t(a[1]), uint32_t(a[2]), 0, 1);
            else if (kind == NK_TR_DII || kind == NK_GPU_DRAW_INDEXED_INSTANCED)
                tr_draw(c, "IDXI", uint32_t(a[1]), uint32_t(a[3]), int32_t(a[4]), uint32_t(a[2]));
            else tr_draw(c, "DRWI", uint32_t(a[1]), uint32_t(a[3]), 0, uint32_t(a[2]));
        }
        uint64_t r = call();
        dump_rt(c);
        return r;
    }
    }
    return call();
}

extern "C" int hp_native_classify(void* self, uint64_t fn) {
    static const Slot ctx[] = {
        { vidx(&ID3D11DeviceContext::ClearDepthStencilView), NK_CLEAR_DSV },
        { vidx(&ID3D11DeviceContext::SetResourceMinLOD), NK_SET_MINLOD },
        { vidx(&ID3D11DeviceContext::GetResourceMinLOD), NK_GET_MINLOD },
    };
    static const Slot adapter[] = {
        { vidx(&IDXGIAdapter::GetDesc), NK_DESC_FIRST + D_ADAPTER },
        { vidx(&IDXGIAdapter1::GetDesc1), NK_DESC_FIRST + D_ADAPTER1 },
        { vidx(&IDXGIAdapter2::GetDesc2), NK_DESC_FIRST + D_ADAPTER2 },
        { vidx(&IDXGIAdapter4::GetDesc3), NK_DESC_FIRST + D_ADAPTER3 },
    };
    static const Slot output[] = {
        { vidx(&IDXGIOutput::GetDesc), NK_DESC_FIRST + D_OUTPUT },
        { vidx(&IDXGIOutput6::GetDesc1), NK_DESC_FIRST + D_OUTPUT1 },
    };
    static const Slot swap[] = {
        { vidx(&IDXGISwapChain::Present), NK_PRESENT },
        { vidx(&IDXGISwapChain1::Present1), NK_PRESENT1 },
        { vidx(&IDXGISwapChain::ResizeBuffers), NK_RESIZE_BUFFERS },
    };
    static const Slot factory[] = {
        { vidx(&IDXGIFactory::CreateSwapChain), NK_CREATE_SC },
        { vidx(&IDXGIFactory2::CreateSwapChainForHwnd), NK_CREATE_SC_HWND },
    };
    if (!g_logged_slots) {
        g_logged_slots = true;
        w64_log("[d3d11] vtable slots: ClearDSV %d MinLOD %d/%d, adapter desc %d/%d/%d/%d, output desc %d/%d",
                ctx[0].idx, ctx[1].idx, ctx[2].idx, adapter[0].idx, adapter[1].idx, adapter[2].idx, adapter[3].idx,
                output[0].idx, output[1].idx);
    }
    int k;
    if ((k = probe<ID3D11DeviceContext>(self, fn, ctx, 3))) return k;
    /* Environment lookups may take libc locks. These switches are immutable
     * for the process lifetime, so resolve them once instead of on every
     * guest D3D11 call (the classifier is on the render-thread hot path). */
    /* getenv() only tests presence: launcher deliberately exports "0" for
     * disabled diagnostics. Treat "0" as off or NK_RTTRACE performs GetResource,
     * QueryInterface and GetDesc on every OMSetRenderTargets hot-path call. */
    static const bool rt_trace_enabled = [] {
        const char* e = getenv("HP_RE2_RT_TRACE");
        return e && *e && atoi(e) != 0;
    }();
    static const bool resource_log_enabled = [] {
        const char* tex = getenv("HP_TEXLOG");
        const char* res = getenv("HP_RESLOG");
        return (tex && *tex && atoi(tex) != 0) || (res && *res && atoi(res) != 0);
    }();
    if (rt_trace_enabled) {
        static const Slot rt_trace[] = { { vidx(&ID3D11DeviceContext::OMSetRenderTargets), NK_RTTRACE } };
        if ((k = probe<ID3D11DeviceContext>(self, fn, rt_trace, 1))) return k;
    }
    static const bool texture_cache_enabled = [] {
        const char* e = getenv("HP_TEXTURE_CACHE");
        return !e || (atoi(e) != 0);
    }();
    if (resource_log_enabled || texture_cache_enabled) {
        static const Slot dev[] = {
            { vidx(&ID3D11Device::CreateTexture2D), NK_TEX2D }, { vidx(&ID3D11Device::CreateTexture1D), NK_TEX1D },
            { vidx(&ID3D11Device::CreateTexture3D), NK_TEX3D }, { vidx(&ID3D11Device::CreateBuffer), NK_BUF },
        };
        if ((k = probe<ID3D11Device>(self, fn, dev, 4))) return k;
    }
    /* GPU-driven command telemetry is opt-in with the D3D11 profiler. These
     * are classified separately from the generic fast path so reports can tell
     * whether the game submits direct draws, compute, and indirect work. No extra probes
     * or clocks are used when HP_D3D11_PROFILE is disabled. */
    if (d3d11_profile_on()) {
        static const Slot gpu_commands[] = {
            { vidx(&ID3D11DeviceContext::Dispatch), NK_GPU_DISPATCH },
            { vidx(&ID3D11DeviceContext::DispatchIndirect), NK_GPU_DISPATCH_INDIRECT },
            { vidx(&ID3D11DeviceContext::DrawIndexedInstancedIndirect), NK_GPU_DRAW_INDEXED_INDIRECT },
            { vidx(&ID3D11DeviceContext::DrawInstancedIndirect), NK_GPU_DRAW_INDIRECT },
            { vidx(&ID3D11DeviceContext::CopyStructureCount), NK_GPU_COPY_STRUCTURE_COUNT },
            { vidx(&ID3D11DeviceContext::CSSetUnorderedAccessViews), NK_GPU_CS_UAV },
            { vidx(&ID3D11DeviceContext::Draw), NK_GPU_DRAW },
            { vidx(&ID3D11DeviceContext::DrawIndexed), NK_GPU_DRAW_INDEXED },
            { vidx(&ID3D11DeviceContext::DrawInstanced), NK_GPU_DRAW_INSTANCED },
            { vidx(&ID3D11DeviceContext::DrawIndexedInstanced), NK_GPU_DRAW_INDEXED_INSTANCED },
            { vidx(&ID3D11DeviceContext::ClearState), NK_GPU_CLEAR_STATE },
        };
        if ((k = probe<ID3D11DeviceContext>(self, fn, gpu_commands,
                int(sizeof(gpu_commands) / sizeof(gpu_commands[0]))))) return k;
    }
    if (trace_on()) {
        static const Slot tr[] = {
            { vidx(&ID3D11DeviceContext::Map), NK_TR_MAP },
            { vidx(&ID3D11DeviceContext::UpdateSubresource), NK_TR_UPD },
            { vidx(&ID3D11DeviceContext1::UpdateSubresource1), NK_TR_UPD1 },
            { vidx(&ID3D11DeviceContext::DrawIndexed), NK_TR_DI },
            { vidx(&ID3D11DeviceContext::Draw), NK_TR_D },
            { vidx(&ID3D11DeviceContext::DrawIndexedInstanced), NK_TR_DII },
            { vidx(&ID3D11DeviceContext::DrawInstanced), NK_TR_DIN },
        };
        if ((k = probe<ID3D11DeviceContext1>(self, fn, tr, 7))) return k;
    }
    // Fast register-only dispatch for hot ID3D11DeviceContext1 methods (avoids 10 guest stack reads/call)
    static const Slot ctx_fast[] = {
        { vidx(&ID3D11DeviceContext::VSSetConstantBuffers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::PSSetShaderResources), NK_REG4 },
        { vidx(&ID3D11DeviceContext::PSSetShader), NK_REG4 },
        { vidx(&ID3D11DeviceContext::PSSetSamplers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::VSSetShader), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DrawIndexed), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Draw), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Unmap), NK_REG4 },
        { vidx(&ID3D11DeviceContext::PSSetConstantBuffers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::IASetInputLayout), NK_REG4 },
        { vidx(&ID3D11DeviceContext::IASetIndexBuffer), NK_REG4 },
        { vidx(&ID3D11DeviceContext::GSSetConstantBuffers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::GSSetShader), NK_REG4 },
        { vidx(&ID3D11DeviceContext::IASetPrimitiveTopology), NK_REG4 },
        { vidx(&ID3D11DeviceContext::VSSetShaderResources), NK_REG4 },
        { vidx(&ID3D11DeviceContext::VSSetSamplers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::OMSetRenderTargets), NK_REG4 },
        { vidx(&ID3D11DeviceContext::OMSetBlendState), NK_REG4 },
        { vidx(&ID3D11DeviceContext::OMSetDepthStencilState), NK_REG4 },
        { vidx(&ID3D11DeviceContext::RSSetState), NK_REG4 },
        { vidx(&ID3D11DeviceContext::RSSetViewports), NK_REG4 },
        { vidx(&ID3D11DeviceContext::RSSetScissorRects), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ClearRenderTargetView), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CopyResource), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Dispatch), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Flush), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CSSetShader), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CSSetShaderResources), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CSSetConstantBuffers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CSSetSamplers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::GSSetShaderResources), NK_REG4 },
        { vidx(&ID3D11DeviceContext::GSSetSamplers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::HSSetShader), NK_REG4 },
        { vidx(&ID3D11DeviceContext::HSSetShaderResources), NK_REG4 },
        { vidx(&ID3D11DeviceContext::HSSetSamplers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::HSSetConstantBuffers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DSSetShader), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DSSetShaderResources), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DSSetSamplers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DSSetConstantBuffers), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DrawIndexedInstancedIndirect), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DrawInstancedIndirect), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DispatchIndirect), NK_REG4 },
        { vidx(&ID3D11DeviceContext::FinishCommandList), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ExecuteCommandList), NK_REG4 },
        { vidx(&ID3D11DeviceContext1::DiscardView), NK_REG4 },
        { vidx(&ID3D11DeviceContext1::DiscardResource), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Begin), NK_REG4 },
        { vidx(&ID3D11DeviceContext::End), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ClearUnorderedAccessViewUint), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ClearUnorderedAccessViewFloat), NK_REG4 },
        { vidx(&ID3D11DeviceContext::GenerateMips), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ClearState), NK_REG4 },
        { vidx(&ID3D11DeviceContext::SetPredication), NK_REG4 },
        { vidx(&ID3D11DeviceContext::SOSetTargets), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CopyStructureCount), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Map), NK_REG8 },
        { vidx(&ID3D11DeviceContext::IASetVertexBuffers), NK_REG8 },
        { vidx(&ID3D11DeviceContext::DrawIndexedInstanced), NK_REG8 },
        { vidx(&ID3D11DeviceContext::DrawInstanced), NK_REG8 },
        { vidx(&ID3D11DeviceContext::UpdateSubresource), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::UpdateSubresource1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::VSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::PSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::CSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::GSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::HSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::DSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext::CSSetUnorderedAccessViews), NK_REG8 },
        { vidx(&ID3D11DeviceContext::OMSetRenderTargetsAndUnorderedAccessViews), NK_REG8 },
        { vidx(&ID3D11DeviceContext::GetData), NK_REG8 },
        { vidx(&ID3D11DeviceContext::ResolveSubresource), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::ClearView), NK_REG8 },
    };
    if ((k = probe<ID3D11DeviceContext1>(self, fn, ctx_fast, (int)(sizeof ctx_fast / sizeof ctx_fast[0])))) return k;
    if ((k = probe<IDXGIAdapter4>(self, fn, adapter, 4))) return k;
    if ((k = probe<IDXGIAdapter1>(self, fn, adapter, 2))) return k;
    if ((k = probe<IDXGIOutput6>(self, fn, output, 2))) return k;
    if ((k = probe<IDXGIOutput>(self, fn, output, 1))) return k;
    if ((k = probe<IDXGISwapChain1>(self, fn, swap, 3))) return k;
    if ((k = probe<IDXGISwapChain>(self, fn, swap, 3))) return k;
    if ((k = probe<IDXGIFactory2>(self, fn, factory, 2))) return k;
    if ((k = probe<IDXGIFactory>(self, fn, factory, 1))) return k;

    /* IUnknown methods (QueryInterface, AddRef, Release) on any D3D11/DXGI COM object: <=3 args */
    void** vt = *reinterpret_cast<void***>(self);
    if (vt && (reinterpret_cast<uint64_t>(vt[0]) == fn ||
               reinterpret_cast<uint64_t>(vt[1]) == fn ||
               reinterpret_cast<uint64_t>(vt[2]) == fn))
        return NK_REG4;
    return NK_GENERIC;
}

// GetDesc*(this, out): call with a native-layout struct, convert the name to UTF-16.
extern "C" int32_t hp_native_desc_call(int kind, void* self, uint64_t fn, void* out) {
    alignas(16) uint8_t buf[2048];
    std::memset(buf, 0, sizeof buf);
    using F = HRESULT (*)(void*, void*);
    HRESULT hr = reinterpret_cast<F>(fn)(self, out ? buf : nullptr);
    if (FAILED(hr) || !out) return hr;
    size_t nchars = 0, nsize = 0;
    switch (kind - NK_DESC_FIRST) {
    case D_ADAPTER:  nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC); break;
    case D_ADAPTER1: nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC1); break;
    case D_ADAPTER2: nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC2); break;
    case D_ADAPTER3: nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC3); break;
    case D_OUTPUT:   nchars = 32;  nsize = sizeof(DXGI_OUTPUT_DESC); break;
    case D_OUTPUT1:  nchars = 32;  nsize = sizeof(DXGI_OUTPUT_DESC1); break;
    default: return hr;
    }
    const WCHAR* name = reinterpret_cast<const WCHAR*>(buf);
    uint16_t* g = static_cast<uint16_t*>(out);
    for (size_t i = 0; i < nchars; i++) g[i] = uint16_t(name[i]);
    std::memcpy(static_cast<uint8_t*>(out) + nchars * 2, buf + nchars * sizeof(WCHAR), nsize - nchars * sizeof(WCHAR));
    return hr;
}

extern "C" int32_t hp_d3d11_create_device(void* adapter, uint32_t driver, uint32_t flags, const void* levels,
                                          uint32_t nlevels, uint32_t sdk, void** device, void* level, void** context) {
    // Never return resources created by a previous D3D11 device after a device reset/recreate.
    texture_cache_clear();
    if (!getenv("DXVK_STATE_CACHE_PATH") && w64_userdir[0]) setenv("DXVK_STATE_CACHE_PATH", w64_userdir, 0);
#ifndef __ANDROID__
    // host test: present into an X window (Xvfb), sized like the runtime's screen
    if (!hp_wsi_window_handle()) {
        uint32_t w = 1280, h = 720;
        if (const char* s = getenv("W64_SCREEN")) std::sscanf(s, "%ux%u", &w, &h);
        hp_wsi_host_open(w, h);
    }
#endif
    flags &= ~uint32_t(D3D11_CREATE_DEVICE_DEBUG);
    HRESULT hr = D3D11CreateDevice(static_cast<IDXGIAdapter*>(adapter), D3D_DRIVER_TYPE(driver), nullptr, flags,
                                   static_cast<const D3D_FEATURE_LEVEL*>(levels), nlevels, sdk,
                                   reinterpret_cast<ID3D11Device**>(device), static_cast<D3D_FEATURE_LEVEL*>(level),
                                   reinterpret_cast<ID3D11DeviceContext**>(context));
    unsigned fl = 0;
    if (device && *device) fl = static_cast<ID3D11Device*>(*device)->GetFeatureLevel();
    w64_log("[d3d11] D3D11CreateDevice(adapter %p, driver %u, flags %#x, %u levels) -> %#x, feature level %#x",
            adapter, driver, flags, nlevels, unsigned(hr), fl);
    return hr;
}

static std::mutex g_dxgi_factory_mu;
static IDXGIFactory1* g_dxgi_factory = nullptr;

extern "C" int32_t hp_dxgi_create_factory(uint32_t flags, const void* riid, void** out) {
    if (!riid || !out) return E_INVALIDARG;
    std::lock_guard<std::mutex> lk(g_dxgi_factory_mu);
    if (!g_dxgi_factory) {
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&g_dxgi_factory));
        w64_log("[dxgi] CreateDXGIFactory(flags %#x) -> %#x %p", flags, unsigned(hr), g_dxgi_factory);
        if (FAILED(hr)) { *out = nullptr; return hr; }
    }
    return g_dxgi_factory->QueryInterface(*static_cast<const IID*>(riid), out);
}

// IDXGISwapChain::Present / IDXGISwapChain1::Present1. Waits while the app has no surface
// (paused), and keeps the frame latency waitable object counting when DXVK skips a present
// (DXGI_STATUS_OCCLUDED, no swap chain): on Windows it is signalled for every Present, and Unity
// waits on it before each frame.
extern "C" unsigned long hp_present_count(void) { return __atomic_load_n(&g_frame, __ATOMIC_RELAXED); }
static std::atomic<uint32_t> g_st_gp_n{0}, g_st_cp_n{0}, g_st_sp_n{0};
static std::atomic<uint64_t> g_st_gp_us{0}, g_st_cp_us{0}, g_st_sp_us{0};
static int stutter_on() {
    static int on = -1;
    if (on < 0) {
        const char* profile = getenv("HP_FRAME_PROFILER");
        const char* legacy = getenv("HP_STUTTER");
        on = profile ? (atoi(profile) != 0) : (legacy && atoi(legacy) != 0);
    }
    return on;
}
extern "C" void hp_stutter_add_pipe(int is_compute, uint64_t us) {
    if (!stutter_on()) return;
    if (is_compute) { g_st_cp_n.fetch_add(1, std::memory_order_relaxed); g_st_cp_us.fetch_add(us, std::memory_order_relaxed); }
    else            { g_st_gp_n.fetch_add(1, std::memory_order_relaxed); g_st_gp_us.fetch_add(us, std::memory_order_relaxed); }
}
extern "C" void hp_stutter_add_susp(uint64_t us) {
    if (!stutter_on()) return;
    g_st_sp_n.fetch_add(1, std::memory_order_relaxed);
    g_st_sp_us.fetch_add(us, std::memory_order_relaxed);
}
static uint64_t mono_ns() {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static uint64_t mono_us() { return mono_ns() / 1000ull; }
/* Precision monotonic frame pacer driven by W64_FPS_CAP (or HP_FPS_LIMIT override; 0 = uncapped).
 * Prevents 120 Hz MAILBOX displays from spinning menus/loading at 150-300 fps and heating the SoC,
 * and locks 30 FPS mode to exact 33.33 ms intervals (4x divider on 120 Hz, 2x on 60 Hz). */
static void pace_frame_if_capped() {
    static int cap = -2;
    if (cap == -2) {
        const char* ovr = getenv("HP_FPS_LIMIT");
        if (ovr && *ovr) {
            cap = atoi(ovr);
        } else {
            const char* e = getenv("W64_FPS_CAP");
            cap = (e && *e) ? atoi(e) : 0;
        }
        if (cap > 0) w64_log("[dxgi] frame pacer active: %d fps (%.2f ms)", cap, 1000.0 / cap);
    }
    if (cap <= 0) return;
    static uint64_t next_ns = 0;
    static uint32_t trace_frames = 0;
    static uint32_t wait_frames = 0, late_frames = 0;
    static uint64_t requested_wait_ns = 0, actual_wait_ns = 0;
    static uint64_t overshoot_max_ns = 0, late_max_ns = 0;
    const uint64_t period_ns = 1000000000ull / (uint64_t)cap;
    static int spin_us = -1;
    if (spin_us < 0) {
        const char* e = getenv("HP_PACER_SPIN_US");
        spin_us = (e && *e) ? atoi(e) : (cap <= 30 ? 0 : 40);
        if (spin_us < 0) spin_us = 0;
        if (spin_us > 500) spin_us = 500;
        w64_log("[dxgi] pacer sleep-tail=%d us", spin_us);
    }
    uint64_t now = mono_ns();
    uint64_t requested_ns = 0, actual_ns = 0, overshoot_ns = 0, late_ns = 0;
    if (next_ns == 0) {
        next_ns = now + period_ns;
    } else if (now > next_ns + period_ns) {
        late_ns = now - next_ns;
        next_ns = now + period_ns;
    } else {
        if (now < next_ns) {
            requested_ns = next_ns - now;
            const uint64_t tail_ns = (uint64_t)spin_us * 1000ull;
            if (spin_us == 0) {
                /* At 30 FPS the sleep itself is the frame deadline. Retry an
                 * interrupted absolute sleep instead of burning CPU in the
                 * old post-sleep yield loop. TIMER_ABSTIME keeps the deadline
                 * stable across EINTR and avoids accumulating frame drift. */
                struct timespec deadline;
                deadline.tv_sec = (time_t)(next_ns / 1000000000ull);
                deadline.tv_nsec = (long)(next_ns % 1000000000ull);
                int sleep_rc;
                do {
                    sleep_rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr);
                } while (sleep_rc == EINTR);
                now = mono_ns();
            } else {
                if (requested_ns > tail_ns) {
                    uint64_t wake = next_ns - tail_ns;
                    struct timespec ts;
                    ts.tv_sec = (time_t)(wake / 1000000000ull);
                    ts.tv_nsec = (long)(wake % 1000000000ull);
                    int sleep_rc;
                    /* clock_nanosleep returns EINTR directly on Android. Retry the
                     * same absolute wake deadline; on an unexpected timer error,
                     * sleep to the frame deadline rather than spinning the remainder. */
                    do {
                        sleep_rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
                    } while (sleep_rc == EINTR);
                    if (sleep_rc != 0) {
                        struct timespec deadline;
                        deadline.tv_sec = (time_t)(next_ns / 1000000000ull);
                        deadline.tv_nsec = (long)(next_ns % 1000000000ull);
                        do {
                            sleep_rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr);
                        } while (sleep_rc == EINTR);
                    }
                }
                while ((now = mono_ns()) < next_ns) {
#if defined(__aarch64__)
                    __asm__ __volatile__("yield" ::: "memory");
#endif
                }
            }
            actual_ns = now - (next_ns - requested_ns);
            if (now > next_ns) overshoot_ns = now - next_ns;
        } else {
            late_ns = now - next_ns;
        }
        next_ns += period_ns;
    }
    /* Pacer telemetry is diagnostic-only. Keep the production frame path free
     * of periodic synchronous log writes and rolling-stat updates unless opted in. */
    static int trace_enabled = -1;
    if (trace_enabled < 0) {
        const char* e = getenv("HP_PACER_TRACE");
        trace_enabled = e && *e && atoi(e) != 0;
    }
    if (trace_enabled) {
        if (requested_ns) {
            wait_frames++;
            requested_wait_ns += requested_ns;
            actual_wait_ns += actual_ns;
        }
        if (late_ns) {
            late_frames++;
            if (late_ns > late_max_ns) late_max_ns = late_ns;
        }
        if (overshoot_ns > overshoot_max_ns) overshoot_max_ns = overshoot_ns;
        if (++trace_frames == 150u) {
            w64_log("[pacer-trace] cap=%d frames=150 wait_frames=%u requested_wait_avg_ms=%.3f actual_wait_avg_ms=%.3f overshoot_max_ms=%.3f late_frames=%u late_max_ms=%.3f",
                cap, wait_frames,
                double(requested_wait_ns) / 150000000.0,
                double(actual_wait_ns) / 150000000.0,
                double(overshoot_max_ns) / 1000000.0,
                late_frames, double(late_max_ns) / 1000000.0);
            trace_frames = wait_frames = late_frames = 0;
            requested_wait_ns = actual_wait_ns = overshoot_max_ns = late_max_ns = 0;
        }
    }
}
extern "C" int32_t hp_native_present(int kind, void* self, uint64_t fn, uint32_t sync, uint32_t flags, const void* params) {
    static int sync_ovr = -2;
    if (sync_ovr == -2) {
        const char* e = getenv("HP_SYNC_INTERVAL");
#ifdef __ANDROID__
        /* Default to sync=0 on Android: our monotonic pace_frame_if_capped() paces 30/48/60 fps
         * cleanly without FIFO VSync queuing 2-4 frames of controller latency. */
        sync_ovr = (e && *e) ? atoi(e) : 0;
#else
        sync_ovr = (e && *e) ? atoi(e) : -1;
#endif
    }
    if (sync_ovr >= 0) sync = (uint32_t)sync_ovr;
    int st = stutter_on();
    uint64_t gate0 = st ? mono_us() : 0;
    hp_wsi_present_begin();
    uint64_t gate1 = st ? mono_us() : 0;
    uint64_t present_cpu_before_ns = 0, present_cpu_after_ns = 0;
    if (st) {
        struct timespec ts = { 0, 0 };
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        present_cpu_before_ns = uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
    }
    HRESULT hr;
    if (kind == NK_PRESENT1)
        hr = reinterpret_cast<HRESULT (*)(void*, UINT, UINT, const void*)>(fn)(self, sync, flags, params);
    else
        hr = reinterpret_cast<HRESULT (*)(void*, UINT, UINT)>(fn)(self, sync, flags);
    if (st) {
        struct timespec ts = { 0, 0 };
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        present_cpu_after_ns = uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
    }
    hp_wsi_present_end();
    uint64_t present1 = st ? mono_us() : 0;
    if (!(flags & DXGI_PRESENT_TEST)) {
#ifdef HP_DXVK_PLUGIN
        if (g_host.adpf_report_frame) {
            static uint64_t s_prev_adpf_ns = 0;
            uint64_t now_ns = mono_ns();
            if (s_prev_adpf_ns) {
                int64_t act_ns = (int64_t)(now_ns - s_prev_adpf_ns);
                if (act_ns > 1000000LL && act_ns < 250000000LL) {
                    static int64_t s_tgt_ns = -1;
                    if (s_tgt_ns < 0) {
                        const char* e = getenv("W64_FPS_CAP");
                        int c = (e && *e) ? atoi(e) : 60;
                        s_tgt_ns = (c == 30) ? 33333333LL : (c == 48) ? 20833333LL : 16666667LL;
                    }
                    g_host.adpf_report_frame(act_ns, s_tgt_ns);
                }
            }
            s_prev_adpf_ns = now_ns;
        }
#endif
        pace_frame_if_capped();
    }
    uint64_t pt1 = st ? mono_us() : 0;
    /* Present may be called from more than one guest thread. Keep frame numbering
     * process-wide, but keep all interval/profiler state thread-local: CLOCK_THREAD_CPUTIME_ID
     * is a per-thread clock and must never be differenced across threads. */
    static std::atomic<unsigned long> global_present_count{0};
    static thread_local unsigned long bad = 0;
    const unsigned long frame_no = global_present_count.fetch_add(1, std::memory_order_relaxed) + 1;
    __atomic_store_n(&g_frame, frame_no, __ATOMIC_RELAXED);
    if (st && !(flags & DXGI_PRESENT_TEST)) {
        if (present1 >= gate1 && present1 - gate1 >= 20000ull) {
            static thread_local uint32_t outlier_logs = 0;
            if (outlier_logs++ < 32u)
                w64_log("[present-outlier] tid=%ld frame=%lu result=%#x flags=%#x gate_ms=%.2f dxvk_present_wall_ms=%.2f dxvk_present_cpu_ms=%.2f pacer_ms=%.2f sync=%u",
                    (long)gettid(), frame_no, unsigned(hr), flags, double(gate1 >= gate0 ? gate1 - gate0 : 0) / 1000.0,
                    double(present1 - gate1) / 1000.0,
                    double(present_cpu_after_ns >= present_cpu_before_ns ? present_cpu_after_ns - present_cpu_before_ns : 0) / 1000000.0,
                    double(pt1 >= present1 ? pt1 - present1 : 0) / 1000.0, sync);
        }
        static thread_local uint64_t prev_t = 0;
        static thread_local float dts[150], presents[150], thread_cpu[150], present_cpu[150], work_cpu[150];
        static thread_local int dti = 0;
        static thread_local uint64_t prev_thread_cpu_ns = 0;
        static thread_local uint32_t bkt[6], w_gp_n, w_cp_n, w_sp_n;
        static thread_local uint64_t w_gp_us, w_cp_us, w_sp_us, w_gate_us, w_pace_us;
        uint32_t gp_n = g_st_gp_n.exchange(0, std::memory_order_relaxed);
        uint64_t gp_us = g_st_gp_us.exchange(0, std::memory_order_relaxed);
        uint32_t cp_n = g_st_cp_n.exchange(0, std::memory_order_relaxed);
        uint64_t cp_us = g_st_cp_us.exchange(0, std::memory_order_relaxed);
        uint32_t sp_n = g_st_sp_n.exchange(0, std::memory_order_relaxed);
        uint64_t sp_us = g_st_sp_us.exchange(0, std::memory_order_relaxed);
        uint64_t gate_us = gate1 >= gate0 ? gate1 - gate0 : 0;
        uint64_t present_us = present1 >= gate1 ? present1 - gate1 : 0;
        uint64_t pace_us = pt1 >= present1 ? pt1 - present1 : 0;
        w_gp_n += gp_n; w_gp_us += gp_us; w_cp_n += cp_n; w_cp_us += cp_us; w_sp_n += sp_n; w_sp_us += sp_us;
        w_gate_us += gate_us; w_pace_us += pace_us;
        /* Sample the per-thread CPU clock on every Present so its delta is aligned
         * with the same two completion timestamps used by dt (including the first
         * interval after the thread enters the profiler). */
        struct timespec thread_cpu_ts = { 0, 0 };
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &thread_cpu_ts);
        uint64_t thread_cpu_now = (uint64_t)thread_cpu_ts.tv_sec * 1000000000ull
                                + (uint64_t)thread_cpu_ts.tv_nsec;
        float thread_cpu_ms = prev_thread_cpu_ns && thread_cpu_now >= prev_thread_cpu_ns
            ? (float)(thread_cpu_now - prev_thread_cpu_ns) / 1000000.0f : 0.0f;
        const float present_cpu_ms = present_cpu_after_ns >= present_cpu_before_ns
            ? (float)(present_cpu_after_ns - present_cpu_before_ns) / 1000000.0f : 0.0f;
        const float work_cpu_ms = thread_cpu_ms > present_cpu_ms
            ? thread_cpu_ms - present_cpu_ms : 0.0f;
        prev_thread_cpu_ns = thread_cpu_now;
        if (prev_t) {
            float dt = (float)(pt1 - prev_t) / 1000.0f;
            float gate_ms = (float)gate_us / 1000.0f;
            float present_ms = (float)present_us / 1000.0f;
            float pace_ms = (float)pace_us / 1000.0f;
            int bi = dt < 20 ? 0 : dt < 30 ? 1 : dt < 45 ? 2 : dt < 80 ? 3 : dt < 150 ? 4 : 5;
            bkt[bi]++;
            if (dt >= 55.0f) {
                /* w64_log flushes synchronously. A burst of hundreds of per-frame
                 * spike lines can itself stall the render/worker threads on Android
                 * storage, so retain a bounded sample and rely on the 150-frame
                 * percentile aggregates for the full distribution. */
                static thread_local uint32_t spike_seq = 0;
                uint32_t sample = spike_seq++;
                if (sample < 64u && (sample & 3u) == 0u)
                    w64_log("[spike] tid=%ld f%lu dt=%.1fms gate=%.1fms present=%.1fms pace=%.1fms thread_cpu=%.1fms present_cpu=%.1fms work_cpu=%.1fms sync=%u | gp=%u(%.1fms) cp=%u(%.1fms) susp=%u(%.1fms)",
                            (long)gettid(), frame_no, dt, gate_ms, present_ms, pace_ms, thread_cpu_ms, present_cpu_ms, work_cpu_ms, sync, gp_n, gp_us / 1000.0, cp_n, cp_us / 1000.0, sp_n, sp_us / 1000.0);
            }
            dts[dti] = dt;
            presents[dti] = present_ms;
            thread_cpu[dti] = thread_cpu_ms;
            present_cpu[dti] = present_cpu_ms;
            work_cpu[dti] = work_cpu_ms;
            dti++;
            if (dti == 150) {
                double frame_sum = 0.0, present_sum = 0.0, thread_cpu_sum = 0.0;
                double present_cpu_sum = 0.0, work_cpu_sum = 0.0;
                for (int k = 0; k < 150; k++) {
                    frame_sum += dts[k];
                    present_sum += presents[k];
                    thread_cpu_sum += thread_cpu[k];
                    present_cpu_sum += present_cpu[k];
                    work_cpu_sum += work_cpu[k];
                }
                const double thread_cpu_avg = thread_cpu_sum / 150.0;
                std::sort(dts, dts + 150);
                std::sort(presents, presents + 150);
                std::sort(thread_cpu, thread_cpu + 150);
                std::sort(present_cpu, present_cpu + 150);
                std::sort(work_cpu, work_cpu + 150);
                w64_log("[frame-profiler] 150f tid=%ld sync=%u frame_ms avg=%.2f p50=%.1f p95=%.1f p99=%.1f max=%.1f | thread_cpu_ms avg=%.2f p50=%.2f p95=%.2f p99=%.2f max=%.2f | present_call_cpu_ms avg=%.2f p50=%.2f p95=%.2f p99=%.2f max=%.2f | between_present_cpu_ms avg=%.2f p50=%.2f p95=%.2f p99=%.2f max=%.2f | present_wall_ms avg=%.2f p50=%.1f p95=%.1f p99=%.1f max=%.1f | gate_avg=%.2f pace_avg=%.2f | buckets(<20,20-30,30-45,45-80,80-150,>150)=%u,%u,%u,%u,%u,%u | pipeline gp=%u(%.0fms) cp=%u(%.0fms) suspend=%u(%.0fms)",
                        (long)gettid(), sync, frame_sum / 150.0, dts[75], dts[142], dts[148], dts[149],
                        thread_cpu_avg, thread_cpu[75], thread_cpu[142], thread_cpu[148], thread_cpu[149],
                        present_cpu_sum / 150.0, present_cpu[75], present_cpu[142], present_cpu[148], present_cpu[149],
                        work_cpu_sum / 150.0, work_cpu[75], work_cpu[142], work_cpu[148], work_cpu[149],
                        present_sum / 150.0, presents[75], presents[142], presents[148], presents[149],
                        w_gate_us / 150000.0, w_pace_us / 150000.0,
                        bkt[0], bkt[1], bkt[2], bkt[3], bkt[4], bkt[5],
                        w_gp_n, w_gp_us / 1000.0, w_cp_n, w_cp_us / 1000.0, w_sp_n, w_sp_us / 1000.0);
                if (d3d11_profile_on()) {
                    static bool sample_note = false;
                    if (!sample_note) {
                        w64_log("[d3d11-profiler] command timing samples=1/32 per thread; call counts exact, CPU/wall totals estimated");
                        sample_note = true;
                    }
                    const uint64_t tex_calls = g_d3d11_calls[NK_TEX2D].load(std::memory_order_relaxed);
                    const uint64_t tex_cpu_ns = g_d3d11_ns[NK_TEX2D].load(std::memory_order_relaxed);
                    const uint64_t tex_wall_ns = g_d3d11_wall_ns[NK_TEX2D].load(std::memory_order_relaxed);
                    const uint64_t buf_calls = g_d3d11_calls[NK_BUF].load(std::memory_order_relaxed);
                    const uint64_t buf_cpu_ns = g_d3d11_ns[NK_BUF].load(std::memory_order_relaxed);
                    const uint64_t buf_wall_ns = g_d3d11_wall_ns[NK_BUF].load(std::memory_order_relaxed);
                    char detail[768]; size_t used = 0;
                    for (int k = 1; k < 96; ++k) {
                        /* GPU command kinds are emitted in their own named summary below. */
                        if (k >= NK_GPU_DISPATCH && k <= NK_GPU_DRAW_INDEXED_INSTANCED) continue;
                        uint64_t calls = g_d3d11_calls[k].exchange(0, std::memory_order_relaxed);
                        uint64_t ns = g_d3d11_ns[k].exchange(0, std::memory_order_relaxed);
                        uint64_t wall_ns = g_d3d11_wall_ns[k].exchange(0, std::memory_order_relaxed);
                        if (!calls) continue;
                        int n = std::snprintf(detail + used, sizeof(detail) - used, " k%d=%llu/cpu%.2f/wall%.2fms", k,
                            (unsigned long long)calls, double(ns) / 1000000.0, double(wall_ns) / 1000000.0);
                        if (n > 0) used += std::min((size_t)n, sizeof(detail) - used - 1);
                        if (used + 48 >= sizeof(detail)) break;
                    }
                    if (used) w64_log("[d3d11-cpu] 150f%s", detail);
                    static const int gpu_kinds[] = {
                        NK_GPU_DISPATCH, NK_GPU_DISPATCH_INDIRECT,
                        NK_GPU_DRAW_INDEXED_INDIRECT, NK_GPU_DRAW_INDIRECT,
                        NK_GPU_COPY_STRUCTURE_COUNT, NK_GPU_CS_UAV,
                        NK_GPU_DRAW, NK_GPU_DRAW_INDEXED,
                        NK_GPU_DRAW_INSTANCED, NK_GPU_DRAW_INDEXED_INSTANCED
                    };
                    static const char* const gpu_names[] = {
                        "dispatch", "dispatch_indirect", "draw_indexed_indirect",
                        "draw_indirect", "copy_structure_count", "cs_uav_bind",
                        "draw", "draw_indexed", "draw_instanced", "draw_indexed_instanced"
                    };
                    char gpu_detail[768] = {}; size_t gpu_used = 0;
                    uint64_t gpu_dispatches = 0, gpu_indirect_draws = 0, gpu_direct_draws = 0;
                    for (size_t gi = 0; gi < sizeof(gpu_kinds) / sizeof(gpu_kinds[0]); ++gi) {
                        const int kind = gpu_kinds[gi];
                        const uint64_t calls = g_d3d11_calls[kind].exchange(0, std::memory_order_relaxed);
                        const uint64_t cpu_ns = g_d3d11_ns[kind].exchange(0, std::memory_order_relaxed);
                        const uint64_t wall_ns = g_d3d11_wall_ns[kind].exchange(0, std::memory_order_relaxed);
                        if (kind == NK_GPU_DISPATCH || kind == NK_GPU_DISPATCH_INDIRECT) gpu_dispatches += calls;
                        if (kind == NK_GPU_DRAW_INDEXED_INDIRECT || kind == NK_GPU_DRAW_INDIRECT) gpu_indirect_draws += calls;
                        if (kind == NK_GPU_DRAW || kind == NK_GPU_DRAW_INDEXED ||
                            kind == NK_GPU_DRAW_INSTANCED || kind == NK_GPU_DRAW_INDEXED_INSTANCED)
                            gpu_direct_draws += calls;
                        if (!calls) continue;
                        const int n = std::snprintf(gpu_detail + gpu_used, sizeof(gpu_detail) - gpu_used,
                            " %s=%llu/cpu%.2f/wall%.2fms", gpu_names[gi],
                            (unsigned long long)calls, double(cpu_ns) / 1000000.0,
                            double(wall_ns) / 1000000.0);
                        if (n > 0) gpu_used += std::min(size_t(n), sizeof(gpu_detail) - gpu_used - 1);
                    }
                    const uint64_t flow_dispatch = g_gpu_flow_dispatch_with_uav.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_written = g_gpu_flow_dispatch_written_resources.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_match = g_gpu_flow_indirect_uav_match.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_copy_match = g_gpu_flow_indirect_copy_match.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_dispatch_indirect_match = g_gpu_flow_dispatch_indirect_match.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_copy = g_gpu_flow_copy_structure.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_copy_source = g_gpu_flow_copy_from_dispatched_uav.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_unverified = g_gpu_flow_unverified_draw_matches.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_args_created = g_gpu_flow_indirect_args_created.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_args_uav = g_gpu_flow_indirect_args_uav_created.exchange(0, std::memory_order_relaxed);
                    const uint64_t flow_uav = g_gpu_flow_uav_bind_resources.exchange(0, std::memory_order_relaxed);
                    w64_log("[gpu-driven-d3d11] 150f dispatch_total=%llu direct_draw_total=%llu indirect_draw_total=%llu%s",
                        (unsigned long long)gpu_dispatches, (unsigned long long)gpu_direct_draws,
                        (unsigned long long)gpu_indirect_draws,
                        gpu_used ? gpu_detail : " (no compute/indirect/draw/UAV calls observed)");
                    if (gpu_flow_trace_on()) {
                        w64_log("[gpu-flow] 150f dispatch_with_bound_uav=%llu dispatch_written_resources=%llu dispatch_indirect_args_match=%llu draw_indirect_args_match_confirmed_dispatch_uav=%llu draw_indirect_args_match_confirmed_copy_count=%llu draw_indirect_args_match_unverified=%llu indirect_args_buffers_created=%llu indirect_args_uav_buffers_created=%llu cs_uav_resource_binds=%llu copy_structure_count=%llu copy_from_dispatched_uav=%llu",
                            (unsigned long long)flow_dispatch, (unsigned long long)flow_written,
                            (unsigned long long)flow_dispatch_indirect_match,
                            (unsigned long long)flow_match, (unsigned long long)flow_copy_match,
                            (unsigned long long)flow_unverified,
                            (unsigned long long)flow_args_created, (unsigned long long)flow_args_uav,
                            (unsigned long long)flow_uav, (unsigned long long)flow_copy,
                            (unsigned long long)flow_copy_source);
                    } else {
                        w64_log("[gpu-flow] disabled (set HP_GPU_FLOW_TRACE=1 to enable invasive COM/resource correlation)");
                    }
                    if (gpu_flow_trace_on()) {
                        const uint64_t ir2=g_indirect_run2.exchange(0,std::memory_order_relaxed);
                        const uint64_t ir3=g_indirect_run3.exchange(0,std::memory_order_relaxed);
                        const uint64_t ir4=g_indirect_run4plus.exchange(0,std::memory_order_relaxed);
                        const uint64_t idraw=g_indirect_candidate_draws.exchange(0,std::memory_order_relaxed);
                        const uint64_t imax=g_indirect_max_run.exchange(0,std::memory_order_relaxed);
                        w64_log("[indirect-batch-candidates] 150f runs2=%llu runs3=%llu runs4plus=%llu candidate_draws=%llu max_run=%llu state_compatibility=not_proven",
                            (unsigned long long)ir2,(unsigned long long)ir3,(unsigned long long)ir4,
                            (unsigned long long)idraw,(unsigned long long)imax);
                    } else {
                        w64_log("[indirect-batch-candidates] disabled with GPU-flow tracing; DXVK multi-draw counters remain available");
                    }
                    if (gpu_flow_trace_on()) gpu_flow_reset_window();
                    if (tex_calls || buf_calls)
                        w64_log("[resource-phase] 150f CreateTexture2D calls=%llu native_cpu_ms=%.2f native_wall_ms=%.2f | CreateBuffer calls=%llu native_cpu_ms=%.2f native_wall_ms=%.2f",
                            (unsigned long long)tex_calls, double(tex_cpu_ns) / 1000000.0, double(tex_wall_ns) / 1000000.0,
                            (unsigned long long)buf_calls, double(buf_cpu_ns) / 1000000.0, double(buf_wall_ns) / 1000000.0);
                    const uint64_t key_n = g_tex_key_calls.exchange(0, std::memory_order_relaxed);
                    const uint64_t key_ns = g_tex_key_ns.exchange(0, std::memory_order_relaxed);
                    const uint64_t find_n = g_tex_find_calls.exchange(0, std::memory_order_relaxed);
                    const uint64_t find_ns = g_tex_find_ns.exchange(0, std::memory_order_relaxed);
                    const uint64_t cache_hits = g_tex_cache_hits.exchange(0, std::memory_order_relaxed);
                    const uint64_t insert_n = g_tex_insert_calls.exchange(0, std::memory_order_relaxed);
                    const uint64_t insert_ns = g_tex_insert_ns.exchange(0, std::memory_order_relaxed);
                    if (key_n || find_n || insert_n)
                        w64_log("[texture-cache-cpu] 150f key=%llu/%.2fms find=%llu/%.2fms hits=%llu insert=%llu/%.2fms",
                            (unsigned long long)key_n, double(key_ns) / 1000000.0,
                            (unsigned long long)find_n, double(find_ns) / 1000000.0,
                            (unsigned long long)cache_hits,
                            (unsigned long long)insert_n, double(insert_ns) / 1000000.0);
                    static const char* const usage_name[4] = { "default", "immutable", "dynamic", "staging" };
                    char buffer_detail[512]; size_t buffer_used = 0;
                    for (unsigned u = 0; u < 4; ++u) {
                        const uint64_t calls = g_buf_calls[u].exchange(0, std::memory_order_relaxed);
                        const uint64_t bytes = g_buf_bytes[u].exchange(0, std::memory_order_relaxed);
                        const uint64_t initial = g_buf_initial[u].exchange(0, std::memory_order_relaxed);
                        if (!calls) continue;
                        const int n = std::snprintf(buffer_detail + buffer_used, sizeof(buffer_detail) - buffer_used,
                            " %s=%llu/%lluKiB/init%llu", usage_name[u],
                            (unsigned long long)calls, (unsigned long long)(bytes >> 10),
                            (unsigned long long)initial);
                        if (n > 0) buffer_used += std::min((size_t)n, sizeof(buffer_detail) - buffer_used - 1);
                    }
                    if (buffer_used) w64_log("[buffer-create] 150f%s", buffer_detail);
                    uint64_t total_buf_samples = 0;
                    for (unsigned b = 0; b < 32; ++b) total_buf_samples += g_buf_latency[b].load(std::memory_order_relaxed);
                    uint64_t p95_target = (total_buf_samples * 95 + 99) / 100, cumulative = 0;
                    unsigned p95_bucket = 0;
                    for (; p95_bucket < 32; ++p95_bucket) {
                        cumulative += g_buf_latency[p95_bucket].load(std::memory_order_relaxed);
                        if (cumulative >= p95_target) break;
                    }
                    const double p95_us = p95_bucket >= 31 ? 2147483.0 : (1000.0 * double(uint64_t(1) << p95_bucket));
                    w64_log("[buffer-latency] samples=%llu p95_bucket_us<=%.0f max_cpu_ms=%.3f slow_ge2ms=%llu repeated_signature_hits=%llu unique_signatures=%llu",
                        (unsigned long long)total_buf_samples, p95_us,
                        double(g_buf_max_ns.exchange(0, std::memory_order_relaxed)) / 1000000.0,
                        (unsigned long long)g_buf_slow.exchange(0, std::memory_order_relaxed),
                        (unsigned long long)g_buf_repeat_hits.exchange(0, std::memory_order_relaxed),
                        (unsigned long long)g_buf_repeat_unique.exchange(0, std::memory_order_relaxed));
                    for (unsigned b = 0; b < 32; ++b) g_buf_latency[b].store(0, std::memory_order_relaxed);
                }
                if (thread_profile_on()) hp_thread_cpu_report();
                dti = 0; std::memset(bkt, 0, sizeof bkt);
                w_gp_n = w_cp_n = w_sp_n = 0;
                w_gp_us = w_cp_us = w_sp_us = 0;
                w_gate_us = w_pace_us = 0;
            }
        }
        prev_t = pt1;
    }
    if (hr != S_OK && !(flags & DXGI_PRESENT_TEST)) {
        if (bad++ < 20) w64_log("[dxgi] Present #%lu (sync %u flags %#x) -> %#x", frame_no, sync, flags, unsigned(hr));
        IDXGISwapChain2* sc2 = nullptr;
        if (SUCCEEDED(static_cast<IUnknown*>(self)->QueryInterface(__uuidof(IDXGISwapChain2), reinterpret_cast<void**>(&sc2))) && sc2) {
            HANDLE h = sc2->GetFrameLatencyWaitableObject();
            if (h) w64_sem_release(reinterpret_cast<uint64_t>(h));
            sc2->Release();
        }
    }
    if (frame_no == 1 || frame_no == 100 || frame_no == 1000) w64_log("[dxgi] %lu presents", frame_no);
    /* Synchronous log delivery can stall the render thread. Keep periodic FPS
     * sampling opt-in; the frame profiler has its own bounded aggregates. */
    static thread_local int fps_trace = -1;
    if (fps_trace < 0) {
        const char* e = getenv("HP_FPS_TRACE");
        fps_trace = e && *e && atoi(e) != 0;
    }
    static thread_local struct timespec t0;
    if (fps_trace && frame_no % 300 == 1) {
        struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        if (frame_no > 1) w64_log("[dxgi] %.1f fps", 300.0 / ((t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9));
        t0 = t;
    }
    return hr;
}

#ifdef HP_DXVK_PLUGIN
static void hp_plugin_bind_host(const hp_host_api_t* host) {
    if (!host) return;
    g_host = *host;
    if (host->userdir) {
        std::snprintf(w64_userdir, sizeof w64_userdir, "%s", host->userdir);
    }
    if (host->vk_gipa) {
        dxvkAndroidSetInstanceProcAddr(host->vk_gipa);
    }
}
static void hp_plugin_save_pipeline_cache(void) {
    if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
}
static const hp_dxvk_backend_t g_hp_backend = {
#ifdef HP_DXVK_VER_269
    "2.6.9-gplall",
#else
    "1.9.2",
#endif
    hp_plugin_bind_host,
    hp_wsi_set_window,
    hp_wsi_has_window,
    hp_wsi_set_screen,
    hp_wsi_set_hz,
    hp_wsi_pause,
    hp_plugin_save_pipeline_cache,
    hp_present_count,
    hp_native_classify,
    hp_native_desc_call,
    hp_native_trace,
    hp_native_present,
    hp_d3d11_create_device,
    hp_dxgi_create_factory,
    reinterpret_cast<void*>(&hp_native_present),
};
extern "C" __attribute__((visibility("default"))) const hp_dxvk_backend_t* hp_dxvk_get_backend(void) {
    return &g_hp_backend;
}
#endif
