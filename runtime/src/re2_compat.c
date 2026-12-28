/*
 * re2_compat.c - Resident Evil 3 (RE Engine, Win64) compatibility exports:
 *   - CONCRT140.dll _Concurrent_queue_base_v4 (ABI-exact vtable callbacks)
 *   - amd_ags_x64.dll (clean non-AMD fallback to standard D3D11)
 *   - SETUPAPI.dll / HID.DLL / D3DKMT* / IMM32 / WINHTTP / CRYPT32 / MFPlat / MFReadWrite
 *   - Missing UCRT (__stdio_common_vsscanf, towupper) & KERNEL32/USER32 helpers
 */
#define _GNU_SOURCE
#include "w64.h"
#include <ctype.h>
#include <math.h>
#ifdef __ANDROID__
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#endif
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

extern void w64_shutdown(int code);

static void msvcp_Random_device_(CPU *c)
{
    uint32_t value = ((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ (uint32_t)time(NULL);
    RET(value);
}

/* ---- CONCRT140.dll: Concurrency::details::_Concurrent_queue_base_v4 ---- */
typedef struct cq_node {
    struct cq_node *next;
    uint64_t _pad;
    uint8_t page[16]; /* 16-byte _Page header followed by item_size bytes */
} cq_node_t;

typedef struct {
    pthread_mutex_t mu;
    cq_node_t *head;
    cq_node_t *tail;
    size_t item_size;
} cq_rep_t;

static cq_rep_t *cq_get_rep(uint64_t self)
{
    return (cq_rep_t *)(uintptr_t)rd64(self + 0x08);
}

static void concrt_cq_ctor_(CPU *c)
{
    uint64_t self = A(0);
    size_t item_size = (size_t)A(1);
    cq_rep_t *rep = (cq_rep_t *)calloc(1, sizeof(*rep));
    pthread_mutex_init(&rep->mu, NULL);
    rep->item_size = item_size ? item_size : 16;
    wr64(self + 0x08, (uint64_t)(uintptr_t)rep);
    wr64(self + 0x10, (uint64_t)rep->item_size);
    wr64(self + 0x18, 1); /* _M_items_per_page = 1 */
    RET(self);
}

/* Internal queue cleanup must not execute RETV(): callers may be another
 * HLE implementation (not a guest Win64 call frame). */
static void concrt_cq_finish_clear_impl_(CPU *c, uint64_t self)
{
    cq_rep_t *rep = cq_get_rep(self);
    if (!rep) return;
    for (;;) {
        pthread_mutex_lock(&rep->mu);
        cq_node_t *n = rep->head;
        if (n) {
            rep->head = n->next;
            if (!rep->head) rep->tail = NULL;
        }
        pthread_mutex_unlock(&rep->mu);
        if (!n) break;
        uint64_t vt = rd64(self);
        uint64_t assign_destroy = vt ? rd64(vt + 16) : 0;
        if (assign_destroy)
            w64_call(c, assign_destroy, 4, self, 0, (uint64_t)(uintptr_t)n->page, 0);
        free(n);
    }
}

static void concrt_cq_finish_clear_(CPU *c)
{
    concrt_cq_finish_clear_impl_(c, A(0));
    RETV();
}

static void concrt_cq_dtor_(CPU *c)
{
    uint64_t self = A(0);
    cq_rep_t *rep = cq_get_rep(self);
    if (rep) {
        concrt_cq_finish_clear_impl_(c, self);
        pthread_mutex_destroy(&rep->mu);
        free(rep);
        wr64(self + 0x08, 0);
    }
    RETV();
}

static void concrt_cq_push_(CPU *c)
{
    uint64_t self = A(0), src = A(1);
    cq_rep_t *rep = cq_get_rep(self);
    if (!rep) RETV();
    cq_node_t *n = (cq_node_t *)calloc(1, sizeof(cq_node_t) + rep->item_size + 16);
    uint64_t vt = rd64(self);
    uint64_t copy_fn = vt ? rd64(vt + 8) : 0; /* vtable[1] = _Copy_item */
    if (copy_fn)
        w64_call(c, copy_fn, 4, self, (uint64_t)(uintptr_t)n->page, 0, src);
    else if (src)
        memcpy(n->page + 16, (const void *)(uintptr_t)src, rep->item_size);
    pthread_mutex_lock(&rep->mu);
    if (rep->tail) rep->tail->next = n;
    else rep->head = n;
    rep->tail = n;
    pthread_mutex_unlock(&rep->mu);
    RETV();
}

static void concrt_cq_pop_(CPU *c)
{
    uint64_t self = A(0), dst = A(1);
    cq_rep_t *rep = cq_get_rep(self);
    if (!rep) RET(0);
    pthread_mutex_lock(&rep->mu);
    cq_node_t *n = rep->head;
    if (n) {
        rep->head = n->next;
        if (!rep->head) rep->tail = NULL;
    }
    pthread_mutex_unlock(&rep->mu);
    if (!n) RET(0);
    uint64_t vt = rd64(self);
    uint64_t assign_destroy = vt ? rd64(vt + 16) : 0; /* vtable[2] = _Assign_and_destroy_item */
    if (assign_destroy)
        w64_call(c, assign_destroy, 4, self, dst, (uint64_t)(uintptr_t)n->page, 0);
    else if (dst)
        memcpy((void *)(uintptr_t)dst, n->page + 16, rep->item_size);
    free(n);
    RET(1);
}

static void concrt_cq_empty_(CPU *c)
{
    uint64_t self = A(0);
    cq_rep_t *rep = cq_get_rep(self);
    if (!rep) RET(1);
    pthread_mutex_lock(&rep->mu);
    int empty = (rep->head == NULL);
    pthread_mutex_unlock(&rep->mu);
    RET(empty ? 1 : 0);
}

static void concrt_cq_throw_(CPU *c)
{
    w64_log("[concrt140] _Internal_throw_exception called");
    RETV();
}

/* ---- UCRT: __stdio_common_vsscanf / __stdio_common_vswscanf / towupper ---- */
static void crt_vsscanf_(CPU *c)
{
    /* int __stdio_common_vsscanf(uint64_t opts, const char *buf, size_t buflen,
     *                            const char *fmt, _locale_t loc, va_list ap) */
    const char *buf = AS(1);
    size_t buflen = (size_t)A(2);
    const char *fmt = AS(3);
    const uint64_t *ap = (const uint64_t *)AP(5);
    if (!buf || !fmt) RET(-1);
    char stack_tmp[1024];
    char *sbuf = stack_tmp;
    if (buflen != (size_t)-1 && buflen < sizeof(stack_tmp) - 1) {
        size_t n = strnlen(buf, buflen);
        memcpy(stack_tmp, buf, n);
        stack_tmp[n] = 0;
    } else if (buflen == (size_t)-1) {
        sbuf = (char *)buf;
    } else {
        size_t n = strnlen(buf, buflen);
        sbuf = (char *)malloc(n + 1);
        memcpy(sbuf, buf, n);
        sbuf[n] = 0;
    }
    /* Pass up to 16 pointer arguments from Win64 va_list (each slot is 8-byte pointer). */
    void *p[16] = {0};
    if (ap) {
        int nspec = 0;
        for (const char *q = fmt; *q && nspec < 16; q++) {
            if (*q == '%') {
                q++;
                if (*q == '%' || *q == 0) continue;
                if (*q == '*') continue;
                p[nspec] = (void *)(uintptr_t)ap[nspec];
                nspec++;
            }
        }
    }
    int r = sscanf(sbuf, fmt,
                   p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                   p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
    if (sbuf != stack_tmp && sbuf != buf) free(sbuf);
    RET((uint32_t)r);
}

static void crt_vswscanf_(CPU *c)
{
    const uint16_t *wbuf = AW(1);
    const uint16_t *wfmt = AW(3);
    const uint64_t *ap = (const uint64_t *)AP(5);
    if (!wbuf || !wfmt) RET(-1);
    char *buf = w16_to_utf8(wbuf, -1);
    char *fmt = w16_to_utf8(wfmt, -1);
    void *p[16] = {0};
    if (ap && fmt) {
        int nspec = 0;
        for (const char *q = fmt; *q && nspec < 16; q++) {
            if (*q == '%') {
                q++;
                if (*q == '%' || *q == 0) continue;
                if (*q == '*') continue;
                p[nspec] = (void *)(uintptr_t)ap[nspec];
                nspec++;
            }
        }
    }
    int r = (buf && fmt) ? sscanf(buf, fmt,
                   p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                   p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]) : -1;
    free(buf);
    free(fmt);
    RET((uint32_t)r);
}

static void crt_towupper_(CPU *c)
{
    uint16_t ch = (uint16_t)A(0);
    if (ch >= 'a' && ch <= 'z') RET(ch - 32);
    RET((uint16_t)towupper(ch));
}

static void crt_wcslwr_(CPU *c)
{
    uint16_t *s = (uint16_t *)AP(0);
    if (s) {
        for (uint16_t *p = s; *p; p++) {
            if (*p >= 'A' && *p <= 'Z') *p += 32;
            else if (*p >= 128) *p = (uint16_t)towlower(*p);
        }
    }
    RET(A(0));
}

static void crt_wcsupr_(CPU *c)
{
    uint16_t *s = (uint16_t *)AP(0);
    if (s) {
        for (uint16_t *p = s; *p; p++) {
            if (*p >= 'a' && *p <= 'z') *p -= 32;
            else if (*p >= 128) *p = (uint16_t)towupper(*p);
        }
    }
    RET(A(0));
}

static void crt_wcsncat_s_(CPU *c)
{
    /* errno_t wcsncat_s(wchar_t *dst, size_t dstsz, const wchar_t *src, size_t count) */
    uint16_t *dst = (uint16_t *)AP(0);
    size_t dstsz = (size_t)A(1);
    const uint16_t *src = AW(2);
    size_t count = (size_t)A(3);
    if (!dst || !dstsz) RET(22); /* EINVAL */
    size_t dlen = 0;
    while (dlen < dstsz && dst[dlen]) dlen++;
    if (dlen >= dstsz) { dst[0] = 0; RET(22); }
    if (src) {
        size_t i = 0;
        while (src[i] && i < count && dlen + i + 1 < dstsz) {
            dst[dlen + i] = src[i];
            i++;
        }
        dst[dlen + i] = 0;
    }
    RET(0);
}

static void crt_ldiv_(CPU *c)
{
    int32_t num = AI(0), den = AI(1);
    int32_t q = den ? (num / den) : 0;
    int32_t r = den ? (num % den) : 0;
    RET((uint64_t)(uint32_t)q | ((uint64_t)(uint32_t)r << 32));
}

static void m_exp2f_(CPU *c) { RETF(exp2f(AF(0))); }
static void m_log2f_(CPU *c) { RETF(log2f(AF(0))); }
static void m_log2l_(CPU *c) { RETD(log2(AD(0))); }
static void m_cbrtf_(CPU *c) { RETF(cbrtf(AF(0))); }
static void m_copysignf_(CPU *c) { RETF(copysignf(AF(0), AF(1))); }
static void m_hypotf_(CPU *c) { RETF(hypotf(AF(0), AF(1))); }
static void m_ceilf_(CPU *c) { RETF(ceilf(AF(0))); }
static void m_sinhf_(CPU *c) { RETF(sinhf(AF(0))); }
static void m_coshf_(CPU *c) { RETF(coshf(AF(0))); }
static void m_tanhf_(CPU *c) { RETF(tanhf(AF(0))); }
static void m_sinh_(CPU *c) { RETD(sinh(AD(0))); }
static void m_cosh_(CPU *c) { RETD(cosh(AD(0))); }
static void m_tanh_(CPU *c) { RETD(tanh(AD(0))); }
static void m_dsign_(CPU *c) { RET(signbit(AD(0)) ? 1 : 0); }
static void m_dtest_(CPU *c)
{
    double v = A(0) ? *(const double *)AP(0) : 0.0;
    int cls = fpclassify(v);
    RET(cls == FP_NAN ? 2 : cls == FP_INFINITE ? 1 : cls == FP_ZERO ? 0 : cls == FP_SUBNORMAL ? -2 : -1);
}
static void m_fpclass_(CPU *c)
{
    double v = AD(0);
    if (isnan(v)) RET(0x0002);
    if (isinf(v)) RET(signbit(v) ? 0x0004 : 0x0200);
    if (v == 0.0) RET(signbit(v) ? 0x0020 : 0x0040);
    RET(signbit(v) ? 0x0008 : 0x0100);
}

static void crt_wcsncat_(CPU *c)
{
    uint16_t *dst = (uint16_t *)AP(0);
    const uint16_t *src = AW(1);
    size_t count = (size_t)A(2);
    if (dst && src) {
        size_t dl = 0; while (dst[dl]) dl++;
        size_t i = 0;
        while (i < count && src[i]) { dst[dl + i] = src[i]; i++; }
        dst[dl + i] = 0;
    }
    RET(A(0));
}
static void crt_itow_s_(CPU *c)
{
    int32_t val = AI(0);
    uint16_t *buf = (uint16_t *)AP(1);
    size_t cap = (size_t)A(2);
    int32_t radix = AI(3);
    if (!buf || cap == 0 || radix < 2 || radix > 36) RET(22); /* EINVAL */
    char tmp[40];
    if (radix == 10) snprintf(tmp, sizeof tmp, "%d", val);
    else if (radix == 16) snprintf(tmp, sizeof tmp, "%x", (uint32_t)val);
    else {
        uint32_t u = (uint32_t)val;
        int n = 0;
        do {
            uint32_t d = u % (uint32_t)radix;
            tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + (d - 10));
            u /= (uint32_t)radix;
        } while (u && n < 38);
        for (int i = 0; i < n / 2; i++) { char t = tmp[i]; tmp[i] = tmp[n - 1 - i]; tmp[n - 1 - i] = t; }
        tmp[n] = 0;
    }
    size_t len = strlen(tmp);
    if (len + 1 > cap) { buf[0] = 0; RET(34); /* ERANGE */ }
    for (size_t i = 0; i <= len; i++) buf[i] = (uint16_t)(unsigned char)tmp[i];
    RET(0);
}

/* ---- KERNEL32 additions ---- */
static void k32_SetProcessAffinityMask_(CPU *c) { RET(1); }
static void k32_FileTimeToLocalFileTime_(CPU *c)
{
    if (A(0) && A(1)) wr64(A(1), rd64(A(0)));
    RET(1);
}
static void k32_GetUserDefaultLangID_(CPU *c) { RET(0x0409); /* en-US */ }
static void xinput_GetKeystroke_(CPU *c) { RET(0x000010D2u); /* ERROR_EMPTY */ }
static void iphlp_NotifyAddrChange_(CPU *c) { RET(997); /* ERROR_IO_PENDING */ }
static void k32_GetLargePageMinimum_(CPU *c) { RET(0); }
static void k32_ProcessIdToSessionId_(CPU *c) { if (A(1)) wr32(A(1), 1); RET(1); }
static void k32_CreateToolhelp32Snapshot_(CPU *c) { RET(0xFFFFFFFFFFFFFFFFull); }
static void k32_Module32FirstW_(CPU *c) { RET(0); }
static void k32_Module32NextW_(CPU *c) { RET(0); }
static void k32_K32EnumProcessModules_(CPU *c) { if (A(3)) wr32(A(3), 0); RET(1); }
static void k32_K32GetModuleFileNameExA_(CPU *c)
{
    static const char *p = "C:\\Game\\re3.exe";
    uint32_t sz = AU(3);
    if (A(2) && sz > 0) {
        size_t n = strlen(p);
        if (n >= sz) n = sz - 1;
        memcpy(AP(2), p, n); ((char *)AP(2))[n] = 0;
        RET((uint32_t)n);
    }
    RET(0);
}
static void k32_WriteProcessMemory_(CPU *c)
{
    uint64_t dst = A(1), src = A(2), sz = A(3), out = A(4);
    if (dst && src && sz) memcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, (size_t)sz);
    if (out) wr64(out, sz);
    RET(1);
}
static void k32_FatalAppExitW_(CPU *c)
{
    char *msg = A(1) ? w16_to_utf8(AW(1), -1) : NULL;
    w64_log("[re2] FatalAppExitW: %s", msg ? msg : "");
    free(msg);
    w64_shutdown(1);
}

/* ---- SETUPAPI.dll / HID.DLL (clean empty device list) ---- */
static void ret_zero_(CPU *c) { RET(0); }
static void ret_one_(CPU *c) { RET(1); }
static void ret_enotimpl_(CPU *c) { RET(0x80004001u); } /* E_NOTIMPL */
static void ret_nt_notimpl_(CPU *c) { RET(0xC0000002u); } /* STATUS_NOT_IMPLEMENTED */
static void hid_GetHidGuid_(CPU *c)
{
    /* {4D1E55B2-F16F-11CF-88CB-001111000030} */
    static const uint8_t guid[16] = {
        0xb2,0x55,0x1e,0x4d, 0x6f,0xf1, 0xcf,0x11, 0x88,0xcb, 0x00,0x11,0x11,0x00,0x00,0x30
    };
    if (A(0)) memcpy(AP(0), guid, 16);
    RETV();
}

/* ---- amd_ags_x64.dll (report no AMD driver so RE Engine uses standard D3D11) ---- */
static void ags_Initialize_(CPU *c)
{
    /* AGSReturnCode: AGS_NO_AMD_DRIVER_INSTALLED is enum value 6.
     * AGS signature: (version, config, AGSContext **context, AGSGPUInfo *gpuInfo). */
    if (A(2)) wr64(A(2), 0);
    RET(6);
}
static void ags_DeInitialize_(CPU *c) { RET(0); }
static void ags_Fail_(CPU *c) { RET(1); }

/* MSSpatial.dll is an optional Wwise spatial-audio plug-in. Android uses the
 * regular stereo audio path; expose an empty plug-in-list pointer so Wwise skips
 * the Windows Spatial Audio backend without loading its Windows-only worker. */
static void *g_msspatial_empty_plugin_list;
uint64_t w64_data_import(const char *dll, const char *name)
{
    if (dll && name && !strcasecmp(dll, "MSSpatial.dll") && !strcmp(name, "g_pAKPluginList"))
        return (uint64_t)(uintptr_t)&g_msspatial_empty_plugin_list;
    return 0;
}

/* ---- OpenVR offline fallback (RE3 imports these through Delay Import) ----
 * Report the documented InterfaceNotFound error so optional VR startup fails
 * cleanly instead of jumping through an unresolved delay-IAT entry. */
#define VR_INIT_ERROR_INTERFACE_NOT_FOUND 105u
static void vr_ShutdownInternal_(CPU *c) { RETV(); }
static void vr_InitInternal2_(CPU *c)
{
    if (A(0)) wr32(A(0), VR_INIT_ERROR_INTERFACE_NOT_FOUND);
    RET(0);
}
static void vr_IsInterfaceVersionValid_(CPU *c) { RET(0); }
static void vr_GetGenericInterface_(CPU *c)
{
    if (A(1)) wr32(A(1), VR_INIT_ERROR_INTERFACE_NOT_FOUND);
    RET(0);
}
static void vr_GetInitToken_(CPU *c) { RET(0); }

static void ags_GetVersionNumber_(CPU *c) { RET((6u << 22) | (3u << 12) | 1u); }
static void ags_CheckDriverVersion_(CPU *c) { RET(2); /* AGS_SOFTWAREVERSIONCHECK_UNDEFINED */ }

/* dbghelp ImageDirectoryEntryToData for already mapped PE images. */
static void ImageDirectoryEntryToData_(CPU *c)
{
    uint64_t base = A(0);
    w64_module_t *m = w64_module_by_base(base);
    if (!m) m = w64_module_by_va(base);
    if (A(3)) wr32(A(3), 0);
    if (!m || m->size < 0x100) RET(0);
    uint32_t pe = rd32(m->base + 0x3c);
    if ((uint64_t)pe + 24 + 112 > m->size) RET(0);
    uint64_t opt = m->base + pe + 24;
    uint16_t magic; memcpy(&magic, (const void *)(uintptr_t)opt, sizeof magic);
    uint32_t dir_off = magic == 0x20b ? 112u : (magic == 0x10b ? 96u : 0u);
    uint32_t count_off = magic == 0x20b ? 108u : (magic == 0x10b ? 92u : 0u);
    if (!dir_off) RET(0);
    uint32_t count = rd32(opt + count_off);
    uint32_t index = (uint32_t)A(2);
    if (index >= count || (uint64_t)pe + 24 + dir_off + (uint64_t)index * 8 + 8 > m->size) RET(0);
    uint32_t rva = rd32(opt + dir_off + (uint64_t)index * 8);
    uint32_t size = rd32(opt + dir_off + (uint64_t)index * 8 + 4);
    if (!rva || !size || (uint64_t)rva + size > m->size) RET(0);
    if (A(3)) wr32(A(3), size);
    RET(m->base + rva);
}
/* ---- USER32 display config / raw input helpers ---- */
static void u32_GetDisplayConfigBufferSizes_(CPU *c) { RET(50); /* ERROR_NOT_SUPPORTED */ }
static void u32_QueryDisplayConfig_(CPU *c) { RET(50); }
static void u32_DisplayConfigGetDeviceInfo_(CPU *c) { RET(50); }
static void u32_GetRegisteredRawInputDevices_(CPU *c) { if (A(1)) wr32(A(1), 0); RET(0); }
static void u32_SetRect_(CPU *c)
{
    if (A(0)) {
        wr32(A(0) + 0, AU(1)); wr32(A(0) + 4, AU(2));
        wr32(A(0) + 8, AU(3)); wr32(A(0) + 12, AU(4));
    }
    RET(1);
}
static void u32_AdjustWindowRect_(CPU *c) { RET(1); }
static void u32_IsWindowEnabled_(CPU *c) { RET(1); }
static void u32_SetActiveWindow_(CPU *c) { RET(A(0)); }
static void u32_GetWindow_(CPU *c) { RET(0); }
static void u32_CallWindowProcW_(CPU *c) { RET(0); }
static void u32_SendInput_(CPU *c) { RET(AU(0)); }

/* ---- MFPlat / MFReadWrite clean-room COM shim (IMFAttributes, IMFMediaType, IMFByteStream, IMFSourceReader, IMFDXGIDeviceManager) ---- */
typedef struct { uint32_t d1; uint16_t d2, d3; uint8_t d4[8]; } mf_guid_t;
static const mf_guid_t MF_MT_MAJOR_TYPE_         = { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf,0x11,0x0a,0x74,0xc9,0xf9,0x6a,0x8f } };
static const mf_guid_t MF_MT_SUBTYPE_            = { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7,0x4b,0xcb,0x29,0xd7,0x2c,0x35,0xe5 } };
static const mf_guid_t MF_MT_FRAME_SIZE_         = { 0x1652c33d, 0xd6b2, 0x4012, { 0xb8,0x34,0x72,0x03,0x08,0x49,0xa3,0x7d } };
static const mf_guid_t MF_MT_FRAME_RATE_         = { 0xc459a2e8, 0x3d2c, 0x4e44, { 0xb1,0x32,0xfe,0xe5,0x15,0x6c,0x7b,0xb0 } };
static const mf_guid_t MF_MT_PIXEL_ASPECT_RATIO_ = { 0xc6376a1e, 0x8d0a, 0x4027, { 0xbe,0x45,0x6d,0x9a,0x0a,0xd3,0x9b,0xb6 } };
static const mf_guid_t MF_MT_DEFAULT_STRIDE_     = { 0x644b4e48, 0x1e02, 0x4516, { 0xb0,0xeb,0xc0,0x1c,0xa9,0xd4,0x9a,0xc6 } };
static const mf_guid_t MF_MT_AUDIO_CHANNELS_     = { 0x37e48bf5, 0x645e, 0x4c5b, { 0x89,0xde,0xad,0xa9,0xe2,0x9b,0x69,0x6a } };
static const mf_guid_t MF_MT_AUDIO_RATE_         = { 0x5faeeae7, 0x0290, 0x4c31, { 0x9e,0x8a,0xc5,0x34,0xf6,0x8d,0x9d,0xba } };
static const mf_guid_t MF_MT_AUDIO_BITS_         = { 0xf2deb57f, 0x40fa, 0x4764, { 0xaa,0x33,0xed,0x4f,0x2d,0x1f,0xf6,0x69 } };
static const mf_guid_t MFMediaType_Video_        = { 0x73646976, 0x0000, 0x0010, { 0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71 } };
static const mf_guid_t MFMediaType_Audio_        = { 0x73647561, 0x0000, 0x0010, { 0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71 } };
static const mf_guid_t MFVideoFormat_NV12_       = { 0x3231564e, 0x0000, 0x0010, { 0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71 } };
static const mf_guid_t MFAudioFormat_PCM_        = { 0x00000001, 0x0000, 0x0010, { 0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71 } };

typedef struct {
    mf_guid_t key;
    int kind; /* 1=u32, 2=u64, 3=guid, 4=ptr, 5=dbl */
    uint64_t val;
    mf_guid_t gval;
} mf_attr_kv_t;

typedef struct {
    int32_t refs;
    uint32_t len;
    uint8_t data[];
} mf_frame_buf_t;

typedef struct {
#ifdef __ANDROID__
    int fd;
    AMediaExtractor *ex;
    AMediaCodec *codec;
    int32_t stride;
    int32_t slice_h;
    int32_t color_fmt;
    int32_t crop_l, crop_t, crop_r, crop_b;
    int input_eos;
    int output_eos;
#endif
    uint32_t w, h;
    uint32_t fps_num, fps_den;
    uint64_t duration_100ns;
    uint32_t frames_decoded;
    pthread_mutex_t mu;
} mf_vid_t;

typedef struct {
    uint64_t vtbl;
    int32_t refs;
    int kind; /* 0=attr/mediatype, 1=bytestream, 2=sourcereader, 3=dxgimgr, 4=sample, 5=mediabuffer */
    int nkv;
    mf_attr_kv_t kv[32];
    uint8_t wfx[24]; /* WAVEFORMATEX for IMFAudioMediaType::GetAudioFormat */
    uint32_t frame_idx;
    uint32_t total_delivered;
    int is_audio;
    int audio_disabled;
    int first_logged;
    int eos_logged;
    uint64_t guest_istream;
    mf_vid_t *vid;
    mf_frame_buf_t *fbuf;
    uint64_t sample_time_100ns;
    uint64_t sample_dur_100ns;
} mf_obj_t;

static const mf_guid_t IID_IMF2DBuffer_   = { 0x7dc9d5f9, 0x9ed9, 0x44ec, { 0x9b,0xbf,0x06,0x00,0xbb,0x58,0x9f,0xbb } };
static const mf_guid_t IID_IMFDXGIBuffer_ = { 0xe7174cfa, 0x1c9e, 0x48b1, { 0x88,0x66,0x62,0x62,0x26,0xbf,0xc2,0x58 } };

static void mf_fbuf_release(mf_frame_buf_t *fb)
{
    if (fb && __atomic_sub_fetch(&fb->refs, 1, __ATOMIC_ACQ_REL) <= 0)
        free(fb);
}

static void mf_vid_destroy(mf_vid_t *v)
{
    if (!v) return;
#ifdef __ANDROID__
    if (v->codec) {
        AMediaCodec_stop(v->codec);
        AMediaCodec_delete(v->codec);
        v->codec = NULL;
    }
    if (v->ex) {
        AMediaExtractor_delete(v->ex);
        v->ex = NULL;
    }
    if (v->fd >= 0) {
        close(v->fd);
        v->fd = -1;
    }
#endif
    pthread_mutex_destroy(&v->mu);
    free(v);
}

#ifdef __ANDROID__
static void mf_vid_update_format(mf_vid_t *v, AMediaFormat *ofmt)
{
    if (!v || !ofmt) return;
    int32_t ow = (int32_t)v->w, oh = (int32_t)v->h;
    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_WIDTH, &ow);
    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_HEIGHT, &oh);
    if (!AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_STRIDE, &v->stride) || v->stride <= 0)
        v->stride = ow;
    if (!AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &v->slice_h) || v->slice_h <= 0)
        v->slice_h = oh;
    AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, &v->color_fmt);
    int32_t cl = 0, ct = 0, cr = ow - 1, cb = oh - 1;
    if (!AMediaFormat_getRect(ofmt, "crop", &cl, &ct, &cr, &cb)) {
        AMediaFormat_getInt32(ofmt, "crop-left", &cl);
        AMediaFormat_getInt32(ofmt, "crop-top", &ct);
        AMediaFormat_getInt32(ofmt, "crop-right", &cr);
        AMediaFormat_getInt32(ofmt, "crop-bottom", &cb);
    }
    if (cl < 0) cl = 0;
    if (ct < 0) ct = 0;
    if (cr < cl || cr >= v->stride) cr = ow - 1;
    if (cb < ct || cb >= v->slice_h) cb = oh - 1;
    v->crop_l = cl; v->crop_t = ct; v->crop_r = cr; v->crop_b = cb;
    w64_log("[mf-codec] output format: %dx%d stride=%d slice=%d color=%#x crop=(%d,%d,%d,%d)",
            ow, oh, v->stride, v->slice_h, v->color_fmt, cl, ct, cr, cb);
}

static mf_vid_t *mf_vid_open_fd(int fd, uint64_t total_bytes, void *reader_ptr)
{
    AMediaExtractor *ex = AMediaExtractor_new();
    if (!ex) return NULL;
    media_status_t st = AMediaExtractor_setDataSourceFd(ex, fd, 0, (off64_t)total_bytes);
    if (st != AMEDIA_OK) {
        w64_log("[mf-codec] reader %p setDataSourceFd failed (%d, %llu bytes)",
                reader_ptr, (int)st, (unsigned long long)total_bytes);
        AMediaExtractor_delete(ex);
        return NULL;
    }
    size_t ntracks = AMediaExtractor_getTrackCount(ex);
    int vtrack = -1;
    AMediaFormat *vfmt = NULL;
    const char *vmime = NULL;
    for (size_t i = 0; i < ntracks; i++) {
        AMediaFormat *fmt = AMediaExtractor_getTrackFormat(ex, i);
        if (!fmt) continue;
        const char *mime = NULL;
        if (AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime) && mime && strncmp(mime, "video/", 6) == 0) {
            vtrack = (int)i;
            vfmt = fmt;
            vmime = mime;
            break;
        }
        AMediaFormat_delete(fmt);
    }
    if (vtrack < 0 || !vfmt) {
        w64_log("[mf-codec] reader %p no video track found (%zu tracks)", reader_ptr, ntracks);
        AMediaExtractor_delete(ex);
        return NULL;
    }
    int32_t w = 0, h = 0;
    AMediaFormat_getInt32(vfmt, AMEDIAFORMAT_KEY_WIDTH, &w);
    AMediaFormat_getInt32(vfmt, AMEDIAFORMAT_KEY_HEIGHT, &h);
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        w64_log("[mf-codec] reader %p invalid dimensions %dx%d", reader_ptr, w, h);
        AMediaFormat_delete(vfmt);
        AMediaExtractor_delete(ex);
        return NULL;
    }
    int64_t dur_us = 0;
    AMediaFormat_getInt64(vfmt, AMEDIAFORMAT_KEY_DURATION, &dur_us);
    uint32_t fps_num = 30000u, fps_den = 1001u;
    int32_t fps_i = 0;
    float fps_f = 0.0f;
    if (AMediaFormat_getInt32(vfmt, AMEDIAFORMAT_KEY_FRAME_RATE, &fps_i) && fps_i > 0 && fps_i <= 240) {
        fps_num = (uint32_t)fps_i; fps_den = 1u;
    } else if (AMediaFormat_getFloat(vfmt, AMEDIAFORMAT_KEY_FRAME_RATE, &fps_f) && fps_f >= 1.0f && fps_f <= 240.0f) {
        fps_num = (uint32_t)(fps_f * 1000.0f + 0.5f); fps_den = 1000u;
    }

    AMediaExtractor_selectTrack(ex, (size_t)vtrack);

    /* Prefer hardware decoder configured for NV12 (COLOR_FormatYUV420SemiPlanar = 21);
     * fall back to default output format or Google C2 software AVC decoder if needed. */
    AMediaCodec *codec = AMediaCodec_createDecoderByType(vmime);
    if (codec) {
        AMediaFormat_setInt32(vfmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, 21);
        if (AMediaCodec_configure(codec, vfmt, NULL, NULL, 0) != AMEDIA_OK) {
            AMediaCodec_delete(codec);
            codec = AMediaCodec_createDecoderByType(vmime);
            AMediaFormat *vfmt2 = AMediaExtractor_getTrackFormat(ex, (size_t)vtrack);
            if (codec && (!vfmt2 || AMediaCodec_configure(codec, vfmt2, NULL, NULL, 0) != AMEDIA_OK)) {
                AMediaCodec_delete(codec);
                codec = NULL;
            }
            if (vfmt2) AMediaFormat_delete(vfmt2);
        }
    }
    if (!codec && strcmp(vmime, "video/avc") == 0) {
        codec = AMediaCodec_createCodecByName("c2.android.avc.decoder");
        AMediaFormat *vfmt2 = AMediaExtractor_getTrackFormat(ex, (size_t)vtrack);
        if (codec && (!vfmt2 || AMediaCodec_configure(codec, vfmt2, NULL, NULL, 0) != AMEDIA_OK)) {
            AMediaCodec_delete(codec);
            codec = NULL;
        }
        if (vfmt2) AMediaFormat_delete(vfmt2);
    }
    if (!codec || AMediaCodec_start(codec) != AMEDIA_OK) {
        w64_log("[mf-codec] reader %p failed to start decoder for %s %dx%d", reader_ptr, vmime, w, h);
        if (codec) AMediaCodec_delete(codec);
        AMediaFormat_delete(vfmt);
        AMediaExtractor_delete(ex);
        return NULL;
    }

    mf_vid_t *v = (mf_vid_t *)calloc(1, sizeof(*v));
    v->fd = fd;
    v->ex = ex;
    v->codec = codec;
    v->w = (uint32_t)w;
    v->h = (uint32_t)h;
    v->stride = w;
    v->slice_h = h;
    v->color_fmt = 21;
    v->crop_r = w - 1;
    v->crop_b = h - 1;
    v->fps_num = fps_num;
    v->fps_den = fps_den;
    v->duration_100ns = dur_us > 0 ? (uint64_t)dur_us * 10ull : 0ull;
    pthread_mutex_init(&v->mu, NULL);
    AMediaFormat *ofmt = AMediaCodec_getOutputFormat(codec);
    if (ofmt) { mf_vid_update_format(v, ofmt); AMediaFormat_delete(ofmt); }
    w64_log("[mf-codec] reader %p opened %s %ux%u @ %u/%u fps dur=%.2fs (%.2f MiB)",
            reader_ptr, vmime, v->w, v->h, v->fps_num, v->fps_den,
            (double)dur_us / 1e6, (double)total_bytes / (1024.0 * 1024.0));
    AMediaFormat_delete(vfmt);
    return v;
}

static mf_frame_buf_t *mf_vid_repack_nv12(const mf_vid_t *v, const uint8_t *src, size_t src_len)
{
    uint32_t w = v->w, h = v->h;
    uint32_t nv12_len = w * h * 3u / 2u;
    mf_frame_buf_t *fb = (mf_frame_buf_t *)malloc(sizeof(*fb) + nv12_len);
    if (!fb) return NULL;
    fb->refs = 1;
    fb->len = nv12_len;
    uint8_t *dst_y = fb->data;
    uint8_t *dst_uv = fb->data + (size_t)w * h;

    int32_t stride = v->stride > 0 ? v->stride : (int32_t)w;
    int32_t slice_h = v->slice_h > 0 ? v->slice_h : (int32_t)h;
    int32_t cl = v->crop_l & ~1;
    int32_t ct = v->crop_t & ~1;
    uint32_t cw = (uint32_t)(v->crop_r - cl + 1);
    uint32_t ch = (uint32_t)(v->crop_b - ct + 1);
    if (cw == 0 || cw > w) cw = w;
    if (ch == 0 || ch > h) ch = h;

    /* Initialize to black in case cropped region < target */
    if (cw < w || ch < h) {
        memset(dst_y, 0x10, (size_t)w * h);
        memset(dst_uv, 0x80, (size_t)w * h / 2u);
    }

    /* Copy Y plane */
    for (uint32_t y = 0; y < ch; y++) {
        size_t soff = (size_t)(ct + (int32_t)y) * (size_t)stride + (size_t)cl;
        if (soff + cw <= src_len)
            memcpy(dst_y + (size_t)y * w, src + soff, cw);
    }

    /* Copy/convert UV plane */
    uint32_t uv_h = ch / 2u;
    if (v->color_fmt == 19 /* COLOR_FormatYUV420Planar: I420 Y, U, V */) {
        size_t u_stride = (size_t)stride / 2u;
        size_t u_base = (size_t)slice_h * (size_t)stride;
        size_t v_base = u_base + ((size_t)slice_h / 2u) * u_stride;
        uint32_t uv_w = cw / 2u;
        for (uint32_t y = 0; y < uv_h; y++) {
            size_t uoff = u_base + (size_t)(ct / 2 + (int32_t)y) * u_stride + (size_t)(cl / 2);
            size_t voff = v_base + (size_t)(ct / 2 + (int32_t)y) * u_stride + (size_t)(cl / 2);
            uint8_t *d = dst_uv + (size_t)y * w;
            if (uoff + uv_w <= src_len && voff + uv_w <= src_len) {
                const uint8_t *su = src + uoff;
                const uint8_t *sv = src + voff;
                for (uint32_t x = 0; x < uv_w; x++) {
                    d[x * 2u] = su[x];
                    d[x * 2u + 1u] = sv[x];
                }
            }
        }
    } else {
        /* Semi-planar NV12 (21 / 39 / QOMX 0x7FA30C04 / 0x7F420888) */
        size_t uv_base = (size_t)slice_h * (size_t)stride;
        for (uint32_t y = 0; y < uv_h; y++) {
            size_t soff = uv_base + (size_t)(ct / 2 + (int32_t)y) * (size_t)stride + (size_t)cl;
            if (soff + cw <= src_len)
                memcpy(dst_uv + (size_t)y * w, src + soff, cw);
        }
    }
    return fb;
}

/* Returns: 1 = decoded frame, 0 = EOS, -1 = error */
static int mf_vid_decode_next(mf_vid_t *v, mf_frame_buf_t **out_fb, uint64_t *out_ts_100ns)
{
    if (!v || !v->codec || !v->ex) return -1;
    pthread_mutex_lock(&v->mu);
    if (v->output_eos) { pthread_mutex_unlock(&v->mu); return 0; }

    for (int iter = 0; iter < 400; iter++) {
        if (!v->input_eos) {
            ssize_t in_idx = AMediaCodec_dequeueInputBuffer(v->codec, 2000);
            if (in_idx >= 0) {
                size_t in_cap = 0;
                uint8_t *in_buf = AMediaCodec_getInputBuffer(v->codec, (size_t)in_idx, &in_cap);
                if (in_buf && in_cap > 0) {
                    ssize_t n = AMediaExtractor_readSampleData(v->ex, in_buf, in_cap);
                    if (n < 0) {
                        AMediaCodec_queueInputBuffer(v->codec, (size_t)in_idx, 0, 0, 0,
                                                     AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        v->input_eos = 1;
                    } else {
                        int64_t pts = AMediaExtractor_getSampleTime(v->ex);
                        uint32_t flags = AMediaExtractor_getSampleFlags(v->ex);
                        AMediaCodec_queueInputBuffer(v->codec, (size_t)in_idx, 0, (size_t)n,
                                                     pts > 0 ? (uint64_t)pts : 0ull, flags);
                        AMediaExtractor_advance(v->ex);
                    }
                }
            }
        }

        AMediaCodecBufferInfo info;
        memset(&info, 0, sizeof info);
        ssize_t out_idx = AMediaCodec_dequeueOutputBuffer(v->codec, &info, v->input_eos ? 10000 : 2000);
        if (out_idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat *ofmt = AMediaCodec_getOutputFormat(v->codec);
            if (ofmt) { mf_vid_update_format(v, ofmt); AMediaFormat_delete(ofmt); }
            continue;
        }
        if (out_idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED || out_idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
            continue;
        if (out_idx < 0) {
            pthread_mutex_unlock(&v->mu);
            return -1;
        }

        size_t out_cap = 0;
        uint8_t *out_buf = AMediaCodec_getOutputBuffer(v->codec, (size_t)out_idx, &out_cap);
        int is_eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        if (info.size > 0 && out_buf && (size_t)info.offset < out_cap) {
            size_t avail = out_cap - (size_t)info.offset;
            size_t copy_len = (size_t)info.size < avail ? (size_t)info.size : avail;
            mf_frame_buf_t *fb = mf_vid_repack_nv12(v, out_buf + info.offset, copy_len);
            AMediaCodec_releaseOutputBuffer(v->codec, (size_t)out_idx, false);
            if (is_eos) v->output_eos = 1;
            v->frames_decoded++;
            if (out_fb) *out_fb = fb;
            if (out_ts_100ns) *out_ts_100ns = info.presentationTimeUs > 0 ? (uint64_t)info.presentationTimeUs * 10ull : 0ull;
            pthread_mutex_unlock(&v->mu);
            return fb ? 1 : -1;
        }
        AMediaCodec_releaseOutputBuffer(v->codec, (size_t)out_idx, false);
        if (is_eos) {
            v->output_eos = 1;
            pthread_mutex_unlock(&v->mu);
            return 0;
        }
    }
    pthread_mutex_unlock(&v->mu);
    return 0;
}
#endif

static uint64_t g_mf_vt_attr[40];
static uint64_t g_mf_vt_bs[20];
static uint64_t g_mf_vt_sr[16];
static uint64_t g_mf_vt_dxgi[12];
static uint64_t g_mf_vt_sample[48];
static uint64_t g_mf_vt_buf[12];
static pthread_once_t g_mf_once = PTHREAD_ONCE_INIT;
/* Shared 640x360 black NV12 video frame (Y=0x10, UV=0x80) and 1/30s 48kHz stereo PCM silence */
#define MF_NV12_W 640u
#define MF_NV12_H 360u
#define MF_NV12_BYTES (MF_NV12_W * MF_NV12_H * 3u / 2u)
#define MF_PCM_BYTES (1600u * 4u)
static uint8_t *g_mf_nv12_frame;
static uint8_t g_mf_pcm_silence[MF_PCM_BYTES];

static mf_attr_kv_t *mf_find_kv(mf_obj_t *o, const mf_guid_t *k, int create)
{
    if (!o || !k) return NULL;
    for (int i = 0; i < o->nkv; i++)
        if (memcmp(&o->kv[i].key, k, 16) == 0) return &o->kv[i];
    if (!create || o->nkv >= 32) return NULL;
    mf_attr_kv_t *e = &o->kv[o->nkv++];
    memset(e, 0, sizeof *e);
    memcpy(&e->key, k, 16);
    return e;
}

static void mf_set_u32_raw(mf_obj_t *o, const mf_guid_t *k, uint32_t v)
{
    mf_attr_kv_t *e = mf_find_kv(o, k, 1);
    if (e) { e->kind = 1; e->val = v; }
}
static void mf_set_u64_raw(mf_obj_t *o, const mf_guid_t *k, uint64_t v)
{
    mf_attr_kv_t *e = mf_find_kv(o, k, 1);
    if (e) { e->kind = 2; e->val = v; }
}
static void mf_set_guid_raw(mf_obj_t *o, const mf_guid_t *k, const mf_guid_t *v)
{
    mf_attr_kv_t *e = mf_find_kv(o, k, 1);
    if (e && v) { e->kind = 3; memcpy(&e->gval, v, 16); }
}

static mf_obj_t *mf_new_obj(int kind, uint64_t *vt)
{
    mf_obj_t *o = (mf_obj_t *)calloc(1, sizeof(*o));
    o->vtbl = (uint64_t)(uintptr_t)vt;
    o->refs = 1;
    o->kind = kind;
    /* Standard 48 kHz 16-bit stereo PCM WAVEFORMATEX */
    uint16_t fmt = 1, ch = 2, align = 4, bits = 16, cb = 0;
    uint32_t rate = 48000, avg = 48000 * 4;
    memcpy(o->wfx + 0, &fmt, 2); memcpy(o->wfx + 2, &ch, 2);
    memcpy(o->wfx + 4, &rate, 4); memcpy(o->wfx + 8, &avg, 4);
    memcpy(o->wfx + 12, &align, 2); memcpy(o->wfx + 14, &bits, 2);
    memcpy(o->wfx + 16, &cb, 2);
    return o;
}

static mf_obj_t *mf_new_video_type_for(const mf_vid_t *v)
{
    uint32_t w = (v && v->w) ? v->w : MF_NV12_W;
    uint32_t h = (v && v->h) ? v->h : MF_NV12_H;
    uint32_t fn = (v && v->fps_num) ? v->fps_num : 30u;
    uint32_t fd = (v && v->fps_den) ? v->fps_den : 1u;
    mf_obj_t *o = mf_new_obj(0, g_mf_vt_attr);
    mf_set_guid_raw(o, &MF_MT_MAJOR_TYPE_, &MFMediaType_Video_);
    mf_set_guid_raw(o, &MF_MT_SUBTYPE_, &MFVideoFormat_NV12_);
    mf_set_u64_raw(o, &MF_MT_FRAME_SIZE_, ((uint64_t)w << 32) | (uint64_t)h);
    mf_set_u64_raw(o, &MF_MT_FRAME_RATE_, ((uint64_t)fn << 32) | (uint64_t)fd);
    mf_set_u64_raw(o, &MF_MT_PIXEL_ASPECT_RATIO_, (1ull << 32) | 1ull);
    mf_set_u32_raw(o, &MF_MT_DEFAULT_STRIDE_, w);
    return o;
}

static mf_obj_t *mf_new_audio_type(void)
{
    mf_obj_t *o = mf_new_obj(0, g_mf_vt_attr);
    mf_set_guid_raw(o, &MF_MT_MAJOR_TYPE_, &MFMediaType_Audio_);
    mf_set_guid_raw(o, &MF_MT_SUBTYPE_, &MFAudioFormat_PCM_);
    mf_set_u32_raw(o, &MF_MT_AUDIO_CHANNELS_, 2u);
    mf_set_u32_raw(o, &MF_MT_AUDIO_RATE_, 48000u);
    mf_set_u32_raw(o, &MF_MT_AUDIO_BITS_, 16u);
    return o;
}

static void mf_QI_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    const mf_guid_t *iid = (const mf_guid_t *)AP(1);
    if (!o || !A(2)) RET(0x80004003u);
    /* Reject IMF2DBuffer / IMFDXGIBuffer on media buffers so RE Engine uses 1D IMFMediaBuffer::Lock cleanly */
    if (o->kind == 5 && iid &&
        (memcmp(iid, &IID_IMF2DBuffer_, 16) == 0 || memcmp(iid, &IID_IMFDXGIBuffer_, 16) == 0)) {
        wr64(A(2), 0);
        RET(0x80004002u); /* E_NOINTERFACE */
    }
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
    wr64(A(2), (uint64_t)(uintptr_t)o);
    RET(0);
}
static void mf_AddRef_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    RET(o ? (uint32_t)__atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED) : 0);
}
static void mf_Release_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    if (!o) RET(0);
    int32_t r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    if (r <= 0) {
        if (o->kind == 2) {
            w64_log("[mf] IMFSourceReader::Release %p destroyed (delivered %u samples, decoded=%u)",
                    (void *)o, o->total_delivered, o->vid ? o->vid->frames_decoded : 0u);
            mf_vid_destroy(o->vid);
            o->vid = NULL;
        }
        if (o->kind == 1 && o->guest_istream) {
            uint64_t vt = rd64(o->guest_istream);
            if (vt) w64_call(c, rd64(vt + 16), 1, o->guest_istream); /* IUnknown::Release */
            o->guest_istream = 0;
        }
        if (o->fbuf) {
            mf_fbuf_release(o->fbuf);
            o->fbuf = NULL;
        }
        free(o);
        RET(0);
    }
    RET((uint32_t)r);
}
static void mf_ok_(CPU *c) { RET(0); }
static void mf_attr_GetUINT32_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    const mf_guid_t *k = (const mf_guid_t *)AP(1);
    mf_attr_kv_t *e = mf_find_kv(o, k, 0);
    if (e && A(2)) { wr32(A(2), (uint32_t)e->val); RET(0); }
    if (A(2)) wr32(A(2), 0);
    RET(0xC00D36E6u); /* MF_E_ATTRIBUTENOTFOUND */
}
static void mf_attr_GetUINT64_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    const mf_guid_t *k = (const mf_guid_t *)AP(1);
    mf_attr_kv_t *e = mf_find_kv(o, k, 0);
    if (e && A(2)) { wr64(A(2), e->val); RET(0); }
    if (k && A(2)) {
        if (memcmp(k, &MF_MT_FRAME_SIZE_, 16) == 0) { wr64(A(2), (640ull << 32) | 360ull); RET(0); }
        if (memcmp(k, &MF_MT_FRAME_RATE_, 16) == 0) { wr64(A(2), (30ull << 32) | 1ull); RET(0); }
        if (memcmp(k, &MF_MT_PIXEL_ASPECT_RATIO_, 16) == 0) { wr64(A(2), (1ull << 32) | 1ull); RET(0); }
        wr64(A(2), 0);
    }
    RET(0xC00D36E6u);
}
static void mf_attr_GetGUID_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    const mf_guid_t *k = (const mf_guid_t *)AP(1);
    mf_attr_kv_t *e = mf_find_kv(o, k, 0);
    if (e && A(2)) { memcpy(AP(2), &e->gval, 16); RET(0); }
    if (A(2)) memset(AP(2), 0, 16);
    RET(0xC00D36E6u);
}
static void mf_attr_SetUINT32_(CPU *c) { mf_set_u32_raw((mf_obj_t *)AP(0), (const mf_guid_t *)AP(1), AU(2)); RET(0); }
static void mf_attr_SetUINT64_(CPU *c) { mf_set_u64_raw((mf_obj_t *)AP(0), (const mf_guid_t *)AP(1), A(2)); RET(0); }
static void mf_attr_SetGUID_(CPU *c) { mf_set_guid_raw((mf_obj_t *)AP(0), (const mf_guid_t *)AP(1), (const mf_guid_t *)AP(2)); RET(0); }
static void mf_attr_SetUnknown_(CPU *c)
{
    mf_attr_kv_t *e = mf_find_kv((mf_obj_t *)AP(0), (const mf_guid_t *)AP(1), 1);
    if (e) { e->kind = 4; e->val = A(2); }
    RET(0);
}
static void mf_attr_GetCount_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    if (A(1)) wr32(A(1), o ? (uint32_t)o->nkv : 0);
    RET(0);
}
static void mf_mt_GetMajorType_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    mf_attr_kv_t *e = mf_find_kv(o, &MF_MT_MAJOR_TYPE_, 0);
    if (A(1)) memcpy(AP(1), e ? &e->gval : &MFMediaType_Video_, 16);
    RET(0);
}
static void mf_mt_GetAudioFormat_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    RET(o ? (uint64_t)(uintptr_t)o->wfx : 0);
}
static void mf_sr_GetStreamSelection_(CPU *c) { if (A(2)) wr32(A(2), 1); RET(0); }
static void mf_sr_SetStreamSelection_(CPU *c)
{
    mf_obj_t *sr = (mf_obj_t *)AP(0);
    uint32_t stream = AU(1);
    if (sr && (stream == 1u || stream == 0xFFFFFFFDu))
        sr->audio_disabled = (AI(2) == 0);
    RET(0);
}
static void mf_sr_GetNativeMediaType_(CPU *c)
{
    mf_obj_t *sr = (mf_obj_t *)AP(0);
    uint32_t stream = AU(1), idx = AU(2);
    if (!A(3)) RET(0x80004003u);
    if (idx > 0) { wr64(A(3), 0); RET(0xC00D36B9u); /* MF_E_NO_MORE_TYPES */ }
    if (stream == 0 || stream == 0xFFFFFFFCu) {
        wr64(A(3), (uint64_t)(uintptr_t)mf_new_video_type_for(sr ? sr->vid : NULL));
        RET(0);
    }
    if (stream == 1 || stream == 0xFFFFFFFDu) {
        wr64(A(3), (uint64_t)(uintptr_t)mf_new_audio_type());
        RET(0);
    }
    wr64(A(3), 0);
    RET(0xC00D36B9u); /* terminates RE Engine stream scan cleanly */
}
static void mf_sr_GetCurrentMediaType_(CPU *c)
{
    mf_obj_t *sr = (mf_obj_t *)AP(0);
    uint32_t stream = AU(1);
    if (!A(2)) RET(0x80004003u);
    if (stream == 1 || stream == 0xFFFFFFFDu) {
        wr64(A(2), (uint64_t)(uintptr_t)mf_new_audio_type());
        RET(0);
    }
    wr64(A(2), (uint64_t)(uintptr_t)mf_new_video_type_for(sr ? sr->vid : NULL));
    RET(0);
}
static void mf_buf_Lock_(CPU *c)
{
    /* Lock(this, BYTE **ppbBuffer, DWORD *pcbMaxLength, DWORD *pcbCurrentLength) */
    mf_obj_t *o = (mf_obj_t *)AP(0);
    uint8_t *ptr;
    uint32_t len;
    if (o && o->fbuf) {
        ptr = o->fbuf->data;
        len = o->fbuf->len;
    } else {
        int is_aud = o && o->is_audio;
        ptr = is_aud ? g_mf_pcm_silence : g_mf_nv12_frame;
        len = is_aud ? MF_PCM_BYTES : MF_NV12_BYTES;
    }
    if (A(1)) wr64(A(1), (uint64_t)(uintptr_t)ptr);
    if (A(2)) wr32(A(2), len);
    if (A(3)) wr32(A(3), len);
    RET(0);
}
static void mf_buf_GetLen_(CPU *c)
{
    mf_obj_t *o = (mf_obj_t *)AP(0);
    uint32_t len = (o && o->fbuf) ? o->fbuf->len : ((o && o->is_audio) ? MF_PCM_BYTES : MF_NV12_BYTES);
    if (A(1)) wr32(A(1), len);
    RET(0);
}
static void mf_sample_GetTime_(CPU *c)
{
    mf_obj_t *s = (mf_obj_t *)AP(0);
    if (A(1)) wr64(A(1), s ? s->sample_time_100ns : 0ull);
    RET(0);
}
static void mf_sample_GetDur_(CPU *c)
{
    mf_obj_t *s = (mf_obj_t *)AP(0);
    if (A(1)) wr64(A(1), (s && s->sample_dur_100ns) ? s->sample_dur_100ns : 333333ull);
    RET(0);
}
static void mf_sample_ConvertToContiguousBuffer_(CPU *c)
{
    mf_obj_t *s = (mf_obj_t *)AP(0);
    if (!A(1)) RET(0x80004003u);
    mf_obj_t *b = mf_new_obj(5, g_mf_vt_buf);
    b->is_audio = s ? s->is_audio : 0;
    if (s && s->fbuf) {
        __atomic_add_fetch(&s->fbuf->refs, 1, __ATOMIC_RELAXED);
        b->fbuf = s->fbuf;
    }
    wr64(A(1), (uint64_t)(uintptr_t)b);
    RET(0);
}
static void mf_sample_GetBufferByIndex_(CPU *c)
{
    mf_obj_t *s = (mf_obj_t *)AP(0);
    if (!A(2)) RET(0x80004003u);
    mf_obj_t *b = mf_new_obj(5, g_mf_vt_buf);
    b->is_audio = s ? s->is_audio : 0;
    if (s && s->fbuf) {
        __atomic_add_fetch(&s->fbuf->refs, 1, __ATOMIC_RELAXED);
        b->fbuf = s->fbuf;
    }
    wr64(A(2), (uint64_t)(uintptr_t)b);
    RET(0);
}
static void mf_sample_GetBufferCount_(CPU *c) { if (A(1)) wr32(A(1), 1); RET(0); }
static void mf_sample_GetTotalLength_(CPU *c)
{
    mf_obj_t *s = (mf_obj_t *)AP(0);
    uint32_t len = (s && s->fbuf) ? s->fbuf->len : ((s && s->is_audio) ? MF_PCM_BYTES : MF_NV12_BYTES);
    if (A(1)) wr32(A(1), len);
    RET(0);
}
static void mf_sr_SetCurrentPosition_(CPU *c)
{
    mf_obj_t *sr = (mf_obj_t *)AP(0);
    if (sr) {
        sr->frame_idx = 0;
#ifdef __ANDROID__
        if (sr->vid && sr->vid->ex && sr->vid->codec) {
            int64_t pos_us = 0;
            uint64_t pv = A(2);
            if (pv) {
                uint16_t vt = rd16(pv);
                if (vt == 20 || vt == 21) pos_us = (int64_t)(rd64(pv + 8) / 10ull);
            }
            pthread_mutex_lock(&sr->vid->mu);
            AMediaExtractor_seekTo(sr->vid->ex, pos_us, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
            AMediaCodec_flush(sr->vid->codec);
            sr->vid->input_eos = 0;
            sr->vid->output_eos = 0;
            sr->eos_logged = 0;
            pthread_mutex_unlock(&sr->vid->mu);
        }
#endif
    }
    RET(0);
}
static void mf_sr_Flush_(CPU *c)
{
    mf_obj_t *sr = (mf_obj_t *)AP(0);
#ifdef __ANDROID__
    if (sr && sr->vid && sr->vid->codec) {
        pthread_mutex_lock(&sr->vid->mu);
        AMediaCodec_flush(sr->vid->codec);
        pthread_mutex_unlock(&sr->vid->mu);
    }
#endif
    RET(0);
}
static void mf_sr_ReadSample_(CPU *c)
{
    /* ReadSample(this, dwStreamIndex, dwControlFlags, pdwActualStreamIndex, pdwStreamFlags, pllTimestamp, ppSample) */
    mf_obj_t *sr = (mf_obj_t *)AP(0);
    uint32_t stream = AU(1);
    uint64_t pActual = A(3), pFlags = A(4), pTs = A(5), pSample = A(6);
    uint32_t idx = sr ? sr->frame_idx : 99u;
    int req_audio = (stream == 1u || stream == 0xFFFFFFFDu);
    int req_any = (stream == 0xFFFFFFFEu);

#ifdef __ANDROID__
    if (sr && sr->vid && !req_audio) {
        mf_frame_buf_t *fb = NULL;
        uint64_t ts_100ns = 0;
        int dr = mf_vid_decode_next(sr->vid, &fb, &ts_100ns);
        if (dr == 1 && fb) {
            if (!sr->first_logged) {
                sr->first_logged = 1;
                w64_log("[mf-codec] reader %p delivering first real video frame (%ux%u NV12, stream=%#x, ts=%.3fs)",
                        (void *)sr, sr->vid->w, sr->vid->h, stream, (double)ts_100ns / 1e7);
            }
            sr->frame_idx++;
            sr->total_delivered++;
            mf_obj_t *samp = mf_new_obj(4, g_mf_vt_sample);
            samp->is_audio = 0;
            samp->fbuf = fb;
            samp->sample_time_100ns = ts_100ns;
            samp->sample_dur_100ns = (sr->vid->fps_num > 0)
                ? (10000000ull * sr->vid->fps_den / sr->vid->fps_num) : 333333ull;
            if (pActual) wr32(pActual, 0u);
            if (pFlags) wr32(pFlags, 0u);
            if (pTs) wr64(pTs, ts_100ns);
            if (pSample) wr64(pSample, (uint64_t)(uintptr_t)samp);
            RET(0);
        }
        if (!sr->eos_logged) {
            sr->eos_logged = 1;
            w64_log("[mf-codec] reader %p reached EOS after %u decoded frames (rc=%d)",
                    (void *)sr, sr->vid->frames_decoded, dr);
        }
        if (pActual) wr32(pActual, 0u);
        if (pFlags) wr32(pFlags, 0x00000002u); /* MF_SOURCE_READERF_ENDOFSTREAM */
        if (pTs) wr64(pTs, (uint64_t)idx * 333333ull);
        if (pSample) wr64(pSample, 0);
        RET(0);
    }
#endif

    if (req_audio && idx < 4u) {
        if (sr && !sr->first_logged) {
            sr->first_logged = 1;
            w64_log("[mf] shim reader %p delivering first sample (audio, stream=%#x)", (void *)sr, stream);
        }
        if (sr) { sr->frame_idx++; sr->total_delivered++; }
        mf_obj_t *samp = mf_new_obj(4, g_mf_vt_sample);
        samp->is_audio = 1;
        if (pActual) wr32(pActual, 1u);
        if (pFlags) wr32(pFlags, 0u);
        if (pTs) wr64(pTs, (uint64_t)idx * 333333ull);
        if (pSample) wr64(pSample, (uint64_t)(uintptr_t)samp);
        RET(0);
    }
    if (!req_audio && idx == 0u && req_any && (!sr || !sr->audio_disabled)) {
        /* Prime audio stream timestamp ([rbx+0x4538] = 0) on the first ANY_STREAM read. */
        if (sr && !sr->first_logged) {
            sr->first_logged = 1;
            w64_log("[mf] shim reader %p delivering first sample (audio prime, stream=%#x)", (void *)sr, stream);
        }
        if (sr) { sr->frame_idx++; sr->total_delivered++; }
        mf_obj_t *samp = mf_new_obj(4, g_mf_vt_sample);
        samp->is_audio = 1;
        if (pActual) wr32(pActual, 1u);
        if (pFlags) wr32(pFlags, 0u);
        if (pTs) wr64(pTs, 0ull);
        if (pSample) wr64(pSample, (uint64_t)(uintptr_t)samp);
        RET(0);
    }
    if (!req_audio && idx <= 16u) {
        /* Deliver 16 valid black NV12 video frames (satisfies [rdi+0x68] >= 15 prebuffer gate). */
        if (sr && !sr->first_logged) {
            sr->first_logged = 1;
            w64_log("[mf] shim reader %p delivering first sample (video, stream=%#x)", (void *)sr, stream);
        }
        uint32_t vframe = (req_any && idx > 0u) ? (idx - 1u) : idx;
        if (sr) { sr->frame_idx++; sr->total_delivered++; }
        mf_obj_t *samp = mf_new_obj(4, g_mf_vt_sample);
        samp->is_audio = 0;
        if (pActual) wr32(pActual, 0u);
        if (pFlags) wr32(pFlags, 0u);
        if (pTs) wr64(pTs, (uint64_t)vframe * 333333ull);
        if (pSample) wr64(pSample, (uint64_t)(uintptr_t)samp);
        RET(0);
    }
    if (sr && !sr->eos_logged) {
        sr->eos_logged = 1;
        w64_log("[mf] shim reader %p reached EOS after %u samples", (void *)sr, idx);
    }
    if (pActual) wr32(pActual, req_audio ? 1u : 0u);
    if (pFlags) wr32(pFlags, 0x00000002u); /* MF_SOURCE_READERF_ENDOFSTREAM */
    if (pTs) wr64(pTs, (uint64_t)idx * 333333ull);
    if (pSample) wr64(pSample, 0);
    RET(0);
}
static void mf_sr_GetPresAttr_(CPU *c)
{
    /* GetPresentationAttribute(this, dwStreamIndex, guidAttribute, pvarAttribute) */
    mf_obj_t *sr = (mf_obj_t *)AP(0);
    uint64_t pv = A(3);
    if (pv) {
        memset(AP(3), 0, 24);
        wr16(pv, 21 /* VT_UI8 */);
        uint64_t dur = (sr && sr->vid && sr->vid->duration_100ns > 0) ? sr->vid->duration_100ns : 500000ull;
        wr64(pv + 8, dur);
    }
    RET(0);
}
static void mf_dxgi_OpenHandle_(CPU *c) { if (A(1)) wr64(A(1), 1); RET(0); }

static void mf_init_vtables(void)
{
    if (!g_mf_nv12_frame) {
        g_mf_nv12_frame = (uint8_t *)malloc(MF_NV12_BYTES);
        if (g_mf_nv12_frame) {
            memset(g_mf_nv12_frame, 0x10, MF_NV12_W * MF_NV12_H); /* NV12 Y plane: black */
            memset(g_mf_nv12_frame + MF_NV12_W * MF_NV12_H, 0x80, MF_NV12_W * MF_NV12_H / 2u); /* NV12 UV plane: neutral */
        }
    }
    for (int i = 0; i < 40; i++) g_mf_vt_attr[i] = w64_hostfn("IMFAttributes::stub", mf_ok_);
    g_mf_vt_attr[0] = w64_hostfn("IMFAttributes::QueryInterface", mf_QI_);
    g_mf_vt_attr[1] = w64_hostfn("IMFAttributes::AddRef", mf_AddRef_);
    g_mf_vt_attr[2] = w64_hostfn("IMFAttributes::Release", mf_Release_);
    g_mf_vt_attr[7] = w64_hostfn("IMFAttributes::GetUINT32", mf_attr_GetUINT32_);
    g_mf_vt_attr[8] = w64_hostfn("IMFAttributes::GetUINT64", mf_attr_GetUINT64_);
    g_mf_vt_attr[10] = w64_hostfn("IMFAttributes::GetGUID", mf_attr_GetGUID_);
    g_mf_vt_attr[21] = w64_hostfn("IMFAttributes::SetUINT32", mf_attr_SetUINT32_);
    g_mf_vt_attr[22] = w64_hostfn("IMFAttributes::SetUINT64", mf_attr_SetUINT64_);
    g_mf_vt_attr[24] = w64_hostfn("IMFAttributes::SetGUID", mf_attr_SetGUID_);
    g_mf_vt_attr[27] = w64_hostfn("IMFAttributes::SetUnknown", mf_attr_SetUnknown_);
    g_mf_vt_attr[30] = w64_hostfn("IMFAttributes::GetCount", mf_attr_GetCount_);
    g_mf_vt_attr[33] = w64_hostfn("IMFMediaType::GetMajorType", mf_mt_GetMajorType_);
    g_mf_vt_attr[38] = w64_hostfn("IMFAudioMediaType::GetAudioFormat", mf_mt_GetAudioFormat_);

    for (int i = 0; i < 20; i++) g_mf_vt_bs[i] = w64_hostfn("IMFByteStream::stub", mf_ok_);
    g_mf_vt_bs[0] = w64_hostfn("IMFByteStream::QueryInterface", mf_QI_);
    g_mf_vt_bs[1] = w64_hostfn("IMFByteStream::AddRef", mf_AddRef_);
    g_mf_vt_bs[2] = w64_hostfn("IMFByteStream::Release", mf_Release_);

    for (int i = 0; i < 16; i++) g_mf_vt_sr[i] = w64_hostfn("IMFSourceReader::stub", mf_ok_);
    g_mf_vt_sr[0] = w64_hostfn("IMFSourceReader::QueryInterface", mf_QI_);
    g_mf_vt_sr[1] = w64_hostfn("IMFSourceReader::AddRef", mf_AddRef_);
    g_mf_vt_sr[2] = w64_hostfn("IMFSourceReader::Release", mf_Release_);
    g_mf_vt_sr[3] = w64_hostfn("IMFSourceReader::GetStreamSelection", mf_sr_GetStreamSelection_);
    g_mf_vt_sr[4] = w64_hostfn("IMFSourceReader::SetStreamSelection", mf_sr_SetStreamSelection_);
    g_mf_vt_sr[5] = w64_hostfn("IMFSourceReader::GetNativeMediaType", mf_sr_GetNativeMediaType_);
    g_mf_vt_sr[6] = w64_hostfn("IMFSourceReader::GetCurrentMediaType", mf_sr_GetCurrentMediaType_);
    g_mf_vt_sr[7] = w64_hostfn("IMFSourceReader::SetCurrentMediaType", mf_ok_);
    g_mf_vt_sr[8] = w64_hostfn("IMFSourceReader::SetCurrentPosition", mf_sr_SetCurrentPosition_);
    g_mf_vt_sr[9] = w64_hostfn("IMFSourceReader::ReadSample", mf_sr_ReadSample_);
    g_mf_vt_sr[10] = w64_hostfn("IMFSourceReader::Flush", mf_sr_Flush_);
    g_mf_vt_sr[11] = w64_hostfn("IMFSourceReader::GetServiceForStream", ret_enotimpl_);
    g_mf_vt_sr[12] = w64_hostfn("IMFSourceReader::GetPresentationAttribute", mf_sr_GetPresAttr_);

    for (int i = 0; i < 48; i++) g_mf_vt_sample[i] = (i < 33) ? g_mf_vt_attr[i] : w64_hostfn("IMFSample::stub", mf_ok_);
    g_mf_vt_sample[35] = w64_hostfn("IMFSample::GetSampleTime", mf_sample_GetTime_);
    g_mf_vt_sample[37] = w64_hostfn("IMFSample::GetSampleDuration", mf_sample_GetDur_);
    g_mf_vt_sample[38] = w64_hostfn("IMFSample::GetBufferCount", mf_sample_GetBufferCount_);
    g_mf_vt_sample[39] = w64_hostfn("IMFSample::GetBufferByIndex", mf_sample_GetBufferByIndex_);
    g_mf_vt_sample[41] = w64_hostfn("IMFSample::ConvertToContiguousBuffer", mf_sample_ConvertToContiguousBuffer_);
    g_mf_vt_sample[46] = w64_hostfn("IMFSample::GetTotalLength", mf_sample_GetTotalLength_);

    for (int i = 0; i < 12; i++) g_mf_vt_buf[i] = w64_hostfn("IMFMediaBuffer::stub", mf_ok_);
    g_mf_vt_buf[0] = w64_hostfn("IMFMediaBuffer::QueryInterface", mf_QI_);
    g_mf_vt_buf[1] = w64_hostfn("IMFMediaBuffer::AddRef", mf_AddRef_);
    g_mf_vt_buf[2] = w64_hostfn("IMFMediaBuffer::Release", mf_Release_);
    g_mf_vt_buf[3] = w64_hostfn("IMFMediaBuffer::Lock", mf_buf_Lock_);
    g_mf_vt_buf[4] = w64_hostfn("IMFMediaBuffer::Unlock", mf_ok_);
    g_mf_vt_buf[5] = w64_hostfn("IMFMediaBuffer::GetCurrentLength", mf_buf_GetLen_);
    g_mf_vt_buf[7] = w64_hostfn("IMFMediaBuffer::GetMaxLength", mf_buf_GetLen_);

    for (int i = 0; i < 12; i++) g_mf_vt_dxgi[i] = w64_hostfn("IMFDXGIDeviceManager::stub", mf_ok_);
    g_mf_vt_dxgi[0] = w64_hostfn("IMFDXGIDeviceManager::QueryInterface", mf_QI_);
    g_mf_vt_dxgi[1] = w64_hostfn("IMFDXGIDeviceManager::AddRef", mf_AddRef_);
    g_mf_vt_dxgi[2] = w64_hostfn("IMFDXGIDeviceManager::Release", mf_Release_);
    g_mf_vt_dxgi[5] = w64_hostfn("IMFDXGIDeviceManager::LockDevice", ret_enotimpl_);
    g_mf_vt_dxgi[6] = w64_hostfn("IMFDXGIDeviceManager::OpenDeviceHandle", mf_dxgi_OpenHandle_);
}

static void mf_Startup_(CPU *c) { pthread_once(&g_mf_once, mf_init_vtables); RET(0); /* S_OK */ }
static void mf_Shutdown_(CPU *c) { RET(0); }
static void mf_CreateAttributes_(CPU *c)
{
    pthread_once(&g_mf_once, mf_init_vtables);
    if (!A(0)) RET(0x80004003u);
    wr64(A(0), (uint64_t)(uintptr_t)mf_new_obj(0, g_mf_vt_attr));
    RET(0);
}
static void mf_CreateMediaType_(CPU *c)
{
    pthread_once(&g_mf_once, mf_init_vtables);
    if (!A(0)) RET(0x80004003u);
    wr64(A(0), (uint64_t)(uintptr_t)mf_new_obj(0, g_mf_vt_attr));
    RET(0);
}
static void mf_CreateByteStream_(CPU *c)
{
    pthread_once(&g_mf_once, mf_init_vtables);
    uint64_t istream = A(0);
    uint64_t out_pp = A(1);
    if (!out_pp) RET(0x80004003u);
    mf_obj_t *bs = mf_new_obj(1, g_mf_vt_bs);
    bs->guest_istream = istream;
    if (istream) {
        uint64_t vt = rd64(istream);
        if (vt) w64_call(c, rd64(vt + 8), 1, istream); /* IUnknown::AddRef */
    }
    wr64(out_pp, (uint64_t)(uintptr_t)bs);
    RET(0);
}
static void mf_CreateSourceReader_(CPU *c)
{
    pthread_once(&g_mf_once, mf_init_vtables);
    uint64_t bs_arg = A(0);
    uint64_t out_pp = A(2);
    if (!out_pp) RET(0x80004003u);
    mf_obj_t *sr = mf_new_obj(2, g_mf_vt_sr);

#ifdef __ANDROID__
    if (bs_arg) {
        uint64_t vt = rd64(bs_arg);
        uint64_t guest_obj = 0;
        int is_istream = 0;
        if (vt == (uint64_t)(uintptr_t)g_mf_vt_bs) {
            mf_obj_t *bs = (mf_obj_t *)(uintptr_t)bs_arg;
            if (bs->guest_istream) {
                guest_obj = bs->guest_istream;
                is_istream = 1;
            }
        } else if (vt != 0) {
            /* Direct guest-implemented IMFByteStream */
            guest_obj = bs_arg;
            is_istream = 0;
        }
        if (guest_obj) {
            uint64_t gvt = rd64(guest_obj);
            char tmpp[1400];
            snprintf(tmpp, sizeof tmpp, "%s/.mf_vid_XXXXXX", w64_userdir[0] ? w64_userdir : "/data/local/tmp");
            int fd = mkstemp(tmpp);
            if (fd >= 0) {
                unlink(tmpp); /* auto-freed when fd closes */
                uint8_t *chunk = (uint8_t *)malloc(262144);
                uint64_t *pos_out = (uint64_t *)calloc(2, sizeof(uint64_t));
                uint32_t *got_out = (uint32_t *)calloc(2, sizeof(uint32_t));
                uint64_t total = 0;
                uint8_t hdr[16] = { 0 };
                if (chunk && pos_out && got_out && gvt) {
                    if (is_istream) {
                        /* IStream::Seek(this, 0, STREAM_SEEK_SET=0, &pos) -> slot 5 */
                        uint64_t seek_fn = rd64(gvt + 5 * 8);
                        if (seek_fn) w64_call(c, seek_fn, 4, guest_obj, 0ull, 0ull, (uint64_t)(uintptr_t)pos_out);
                    } else {
                        /* IMFByteStream::SetCurrentPosition(this, 0) -> slot 10 */
                        uint64_t seek_fn = rd64(gvt + 10 * 8);
                        if (seek_fn) w64_call(c, seek_fn, 2, guest_obj, 0ull);
                    }
                    uint64_t read_fn = rd64(gvt + (is_istream ? 3 * 8 : 5 * 8));
                    while (read_fn && total < (512ull << 20)) {
                        *got_out = 0;
                        int32_t hr = (int32_t)w64_call(c, read_fn, 4, guest_obj,
                                                       (uint64_t)(uintptr_t)chunk, 262144ull,
                                                       (uint64_t)(uintptr_t)got_out);
                        uint32_t got = *got_out;
                        if (got == 0 || hr < 0) break;
                        if (total == 0) memcpy(hdr, chunk, got < 16 ? got : 16);
                        uint32_t off = 0;
                        while (off < got) {
                            ssize_t wr = write(fd, chunk + off, got - off);
                            if (wr <= 0) { total = 0; break; }
                            off += (uint32_t)wr;
                        }
                        if (off < got) break;
                        total += got;
                        if (hr == 1 /* S_FALSE */) break;
                    }
                }
                free(chunk); free(pos_out); free(got_out);
                if (total > 64) {
                    lseek(fd, 0, SEEK_SET);
                    w64_log("[mf-codec] reader %p: buffered %.2f MiB from %s (hdr=%02x%02x%02x%02x '%c%c%c%c')",
                            (void *)sr, (double)total / (1024.0 * 1024.0),
                            is_istream ? "IStream" : "IMFByteStream",
                            hdr[0], hdr[1], hdr[2], hdr[3],
                            isprint(hdr[4]) ? hdr[4] : '.', isprint(hdr[5]) ? hdr[5] : '.',
                            isprint(hdr[6]) ? hdr[6] : '.', isprint(hdr[7]) ? hdr[7] : '.');
                    sr->vid = mf_vid_open_fd(fd, total, sr);
                    if (!sr->vid) close(fd);
                } else {
                    w64_log("[mf-codec] reader %p: stream empty/short (%llu bytes), using shim fallback",
                            (void *)sr, (unsigned long long)total);
                    close(fd);
                }
            }
        }
    }
#endif

    wr64(out_pp, (uint64_t)(uintptr_t)sr);
    if (!sr->vid)
        w64_log("[mf] MFCreateSourceReaderFromByteStream -> shim reader %p (16 NV12 frames + EOS)", (void *)sr);
    RET(0);
}
static void mf_CreateDXGIDeviceManager_(CPU *c)
{
    pthread_once(&g_mf_once, mf_init_vtables);
    if (A(0)) wr32(A(0), 1);
    if (A(1)) wr64(A(1), (uint64_t)(uintptr_t)mf_new_obj(3, g_mf_vt_dxgi));
    RET(0);
}
static void dinput8_Create_(CPU *c) { if (A(3)) wr64(A(3), 0); RET(0x80004001u); }

#define R(dll, fn, impl) { dll, fn, impl }
/* ---- SETUPAPI + GDI32 D3DKMT (RE Engine VRAM budget detection on DX11) ----
 * RE Engine enumerates display adapters via SetupDiGetClassDevsW(GUID_DISPLAY_DEVICE_ARRIVAL),
 * opens the adapter with D3DKMTOpenAdapterFromDeviceName, and queries segment CommitLimit
 * via D3DKMTQueryStatistics(Type=0 ADAPTER, Type=3 SEGMENT). Returning the device's real
 * safe UMA VRAM budget (50% of physical RAM, clamped to 2..8 GiB) fixes the "0.00 GB" red
 * VRAM warning in Options -> Graphics and unlocks Medium/High texture streaming cleanly. */
#define FAKE_DISPLAY_DEVINFO 0x53455401ull
static const uint8_t kGuidDisplayArrival[16] = {
    0x80, 0x51, 0xa0, 0x1c, 0x99, 0xa6, 0x0a, 0x45,
    0x9a, 0x0c, 0xde, 0x4f, 0xbe, 0x3d, 0xdd, 0x89
};
static uint64_t re2_vram_budget_bytes(void)
{
    long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    uint64_t ram = (pages > 0 && ps > 0) ? (uint64_t)pages * (uint64_t)ps : (8ull << 30);
    /* Keep 8 GB Android devices safely below LMK kill thresholds (3 GiB VRAM budget)
     * while 12-24 GB devices get up to 8 GiB. */
    uint64_t vram = (ram <= (9ull << 30)) ? (3ull << 30) : (ram / 2);
    if (vram < (2ull << 30)) vram = 2ull << 30;
    if (vram > (8ull << 30)) vram = 8ull << 30;
    return vram;
}
static void setupdi_GetClassDevsW_(CPU *c)
{
    const void *guid = AP(0);
    if (guid && memcmp(guid, kGuidDisplayArrival, 16) == 0) RET(FAKE_DISPLAY_DEVINFO);
    RET(0);
}
static void setupdi_EnumDeviceInterfaces_(CPU *c)
{
    /* (hDevInfo, pDevInfoData, pInterfaceClassGuid, memberIndex, pInterfaceData) */
    if (A(0) != FAKE_DISPLAY_DEVINFO || AU(3) != 0) RET(0);
    uint8_t *out = (uint8_t *)AP(4);
    if (out) {
        memcpy(out + 4, kGuidDisplayArrival, 16);
        wr32((uint64_t)(uintptr_t)(out + 20), 1); /* SPINT_ACTIVE */
    }
    RET(1);
}
static void setupdi_GetDeviceInterfaceDetailW_(CPU *c)
{
    /* (hDevInfo, pIfData, pDetail, detailSize, pReqSize, pDevInfoData) */
    if (A(0) != FAKE_DISPLAY_DEVINFO) RET(0);
    static const uint16_t kDevPath[] = { '\\','\\','?','\\','D','I','S','P','L','A','Y','1',0 };
    uint32_t need = 4u + (uint32_t)sizeof(kDevPath);
    if (A(4)) wr32(A(4), need);
    uint64_t devinfo = w64_arg(c, 5);
    if (devinfo) {
        memcpy((uint8_t *)(uintptr_t)devinfo + 4, kGuidDisplayArrival, 16);
        wr32(devinfo + 20, 1); /* DevInst */
    }
    if (!A(2) || AU(3) < need) RET(0);
    memcpy((uint8_t *)AP(2) + 4, kDevPath, sizeof(kDevPath));
    RET(1);
}
static void setupdi_GetDeviceRegistryPropertyW_(CPU *c)
{
    /* (hDevInfo, pDevInfoData, prop, pRegDataType, pBuf, bufSize, pReqSize) */
    if (A(0) != FAKE_DISPLAY_DEVINFO) RET(0);
    static const uint16_t kDesc[] = { 'A','n','d','r','o','i','d',' ','V','u','l','k','a','n',' ','G','P','U',0 };
    uint32_t need = (uint32_t)sizeof(kDesc);
    if (A(3)) wr32(A(3), 1); /* REG_SZ */
    if (w64_arg(c, 6)) wr32(w64_arg(c, 6), need);
    if (!A(4) || AU(5) < need) RET(0);
    memcpy(AP(4), kDesc, sizeof(kDesc));
    RET(1);
}
static void d3dkmt_OpenAdapterFromDeviceName_(CPU *c)
{
    /* D3DKMT_OPENADAPTERFROMDEVICENAME: +0 pDeviceName, +8 hAdapter, +12 AdapterLuid(8) */
    uint64_t p = A(0);
    if (!p) RET(0xC000000Du);
    wr32(p + 8, 1);     /* hAdapter */
    wr64(p + 12, 0);    /* AdapterLuid matching DXVK native LUID {0,0} */
    RET(0);             /* STATUS_SUCCESS */
}
static void d3dkmt_QueryStatistics_(CPU *c)
{
    /* D3DKMT_QUERYSTATISTICS (Win64): +0 Type, +4 AdapterLuid(8), +16 hProcess(8), +24 QueryResult */
    uint64_t p = A(0);
    if (!p) RET(0xC000000Du);
    uint32_t type = rd32(p);
    if (type == 0) {
        /* D3DKMT_QUERYSTATISTICS_ADAPTER: +0x18 NbSegments, +0x1c NodeCount */
        wr32(p + 0x18, 1);
        wr32(p + 0x1c, 1);
        RET(0);
    }
    if (type == 3) {
        /* D3DKMT_QUERYSTATISTICS_SEGMENT: +0x18 CommitLimit (u64), +0x40 Aperture (u32, 0 = dedicated VRAM) */
        uint64_t vram = re2_vram_budget_bytes();
        wr64(p + 0x18, vram);
        wr64(p + 0x20, 0); /* BytesCommitted */
        wr64(p + 0x28, 0); /* BytesResident */
        wr32(p + 0x38, 0); /* Win7 Aperture offset */
        wr32(p + 0x40, 0); /* Win8+ Aperture = 0 (dedicated local VRAM) */
        static int logged = 0;
        if (!logged) {
            logged = 1;
            w64_log("[d3dkmt] reporting dedicated VRAM budget: %llu MiB", (unsigned long long)(vram >> 20));
        }
        RET(0);
    }
    RET(0);
}

static const w64_export_t re2_compat_exports[] = {
    /* Complete AMD AGS exports for dynamic GetProcAddress lookups. */
    R("amd_ags_x64.dll", "agsCheckDriverVersion", ags_CheckDriverVersion_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_CreateBuffer", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_CreateFromDevice", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_CreateTexture1D", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_CreateTexture2D", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_CreateTexture3D", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_Destroy", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_GetMaxClipRects", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_IASetPrimitiveTopology", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_MultiDrawInstancedIndirect", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_MultiDrawInstancedIndirectCountIndirect", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_NotifyResourceBeginAllAccess", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_NotifyResourceEndAllAccess", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_NotifyResourceEndWrites", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_NumPendingAsyncCompileJobs", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_SetClipRects", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_SetDiskShaderCacheEnabled", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_SetMaxAsyncCompileThreadCount", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_SetViewBroadcastMasks", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_CreateFromDevice", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_Destroy", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_SetMarker", ags_Fail_),
    R("amd_ags_x64.dll", "agsGetVersionNumber", ags_GetVersionNumber_),
    /* openvr_api.dll: RE3 optional VR path is unavailable on Android. */
    R("openvr_api.dll", "VR_ShutdownInternal", vr_ShutdownInternal_),
    R("openvr_api.dll", "VR_InitInternal2", vr_InitInternal2_),
    R("openvr_api.dll", "VR_IsInterfaceVersionValid", vr_IsInterfaceVersionValid_),
    R("openvr_api.dll", "VR_GetGenericInterface", vr_GetGenericInterface_),
    R("openvr_api.dll", "VR_GetInitToken", vr_GetInitToken_),
    R("MSVCP140.dll", "?_Random_device@std@@YAIXZ", msvcp_Random_device_),
    /* CONCRT140.dll */
    R("CONCRT140.dll", "??0_Concurrent_queue_base_v4@details@Concurrency@@IEAA@_K@Z", concrt_cq_ctor_),
    R("CONCRT140.dll", "??1_Concurrent_queue_base_v4@details@Concurrency@@MEAA@XZ", concrt_cq_dtor_),
    R("CONCRT140.dll", "?_Internal_push@_Concurrent_queue_base_v4@details@Concurrency@@IEAAXPEBX@Z", concrt_cq_push_),
    R("CONCRT140.dll", "?_Internal_pop_if_present@_Concurrent_queue_base_v4@details@Concurrency@@IEAA_NPEAX@Z", concrt_cq_pop_),
    R("CONCRT140.dll", "?_Internal_empty@_Concurrent_queue_base_v4@details@Concurrency@@IEBA_NXZ", concrt_cq_empty_),
    R("CONCRT140.dll", "?_Internal_finish_clear@_Concurrent_queue_base_v4@details@Concurrency@@IEAAXXZ", concrt_cq_finish_clear_),
    R("CONCRT140.dll", "?_Internal_throw_exception@_Concurrent_queue_base_v4@details@Concurrency@@IEBAXXZ", concrt_cq_throw_),

    /* UCRT */
    R("api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsscanf", crt_vsscanf_),
    R("api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vswscanf", crt_vswscanf_),
    R("api-ms-win-crt-string-l1-1-0.dll", "towupper", crt_towupper_),
    R("api-ms-win-crt-string-l1-1-0.dll", "_wcslwr", crt_wcslwr_),
    R("api-ms-win-crt-string-l1-1-0.dll", "_wcsupr", crt_wcsupr_),
    R("api-ms-win-crt-string-l1-1-0.dll", "wcsncat_s", crt_wcsncat_s_),
    R("api-ms-win-crt-string-l1-1-0.dll", "wcsncat", crt_wcsncat_),
    R("api-ms-win-crt-convert-l1-1-0.dll", "_itow_s", crt_itow_s_),
    R("api-ms-win-crt-utility-l1-1-0.dll", "ldiv", crt_ldiv_),
    R("api-ms-win-crt-math-l1-1-0.dll", "exp2f", m_exp2f_),
    R("api-ms-win-crt-math-l1-1-0.dll", "log2f", m_log2f_),
    R("api-ms-win-crt-math-l1-1-0.dll", "log2l", m_log2l_),
    R("api-ms-win-crt-math-l1-1-0.dll", "cbrtf", m_cbrtf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "copysignf", m_copysignf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "_hypotf", m_hypotf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "ceilf", m_ceilf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "sinhf", m_sinhf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "coshf", m_coshf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "tanhf", m_tanhf_),
    R("api-ms-win-crt-math-l1-1-0.dll", "sinh", m_sinh_),
    R("api-ms-win-crt-math-l1-1-0.dll", "cosh", m_cosh_),
    R("api-ms-win-crt-math-l1-1-0.dll", "tanh", m_tanh_),
    R("api-ms-win-crt-math-l1-1-0.dll", "_dsign", m_dsign_),
    R("api-ms-win-crt-math-l1-1-0.dll", "_dtest", m_dtest_),
    R("api-ms-win-crt-math-l1-1-0.dll", "_fpclass", m_fpclass_),
    R("ucrtbase.dll", "__stdio_common_vsscanf", crt_vsscanf_),
    R("ucrtbase.dll", "__stdio_common_vswscanf", crt_vswscanf_),
    R("ucrtbase.dll", "towupper", crt_towupper_),
    R("ucrtbase.dll", "_wcslwr", crt_wcslwr_),
    R("ucrtbase.dll", "_wcsupr", crt_wcsupr_),
    R("ucrtbase.dll", "wcsncat_s", crt_wcsncat_s_),
    R("ucrtbase.dll", "ldiv", crt_ldiv_),

    /* KERNEL32 */
    R("KERNEL32.dll", "SetProcessAffinityMask", k32_SetProcessAffinityMask_),
    R("KERNEL32.dll", "FileTimeToLocalFileTime", k32_FileTimeToLocalFileTime_),
    R("KERNEL32.dll", "LocalFileTimeToFileTime", k32_FileTimeToLocalFileTime_),
    R("KERNEL32.dll", "GetUserDefaultLangID", k32_GetUserDefaultLangID_),
    R("SHELL32.dll", "DragAcceptFiles", ret_zero_),
    R("XINPUT1_3.dll", "#6", xinput_GetKeystroke_),
    R("XINPUT1_3.dll", "XInputGetKeystroke", xinput_GetKeystroke_),
    R("IPHLPAPI.DLL", "NotifyAddrChange", iphlp_NotifyAddrChange_),
    R("KERNEL32.dll", "GetLargePageMinimum", k32_GetLargePageMinimum_),
    R("KERNEL32.dll", "ProcessIdToSessionId", k32_ProcessIdToSessionId_),
    R("KERNEL32.dll", "CreateToolhelp32Snapshot", k32_CreateToolhelp32Snapshot_),
    R("KERNEL32.dll", "Module32FirstW", k32_Module32FirstW_),
    R("KERNEL32.dll", "Module32NextW", k32_Module32NextW_),
    R("KERNEL32.dll", "K32EnumProcessModules", k32_K32EnumProcessModules_),
    R("KERNEL32.dll", "K32GetModuleFileNameExA", k32_K32GetModuleFileNameExA_),
    R("KERNEL32.dll", "WriteProcessMemory", k32_WriteProcessMemory_),
    R("KERNEL32.dll", "FatalAppExitW", k32_FatalAppExitW_),

    /* SETUPAPI & HID */
    R("SETUPAPI.dll", "SetupDiGetClassDevsW", setupdi_GetClassDevsW_),
    R("SETUPAPI.dll", "SetupDiEnumDeviceInterfaces", setupdi_EnumDeviceInterfaces_),
    R("SETUPAPI.dll", "SetupDiGetDeviceInterfaceDetailW", setupdi_GetDeviceInterfaceDetailW_),
    R("SETUPAPI.dll", "SetupDiEnumDeviceInfo", ret_zero_),
    R("SETUPAPI.dll", "SetupDiGetDeviceRegistryPropertyW", setupdi_GetDeviceRegistryPropertyW_),
    R("SETUPAPI.dll", "SetupDiGetDeviceInstanceIdW", ret_zero_),
    R("SETUPAPI.dll", "SetupDiDestroyDeviceInfoList", ret_one_),
    R("HID.DLL", "HidD_GetHidGuid", hid_GetHidGuid_),
    R("HID.DLL", "HidD_GetAttributes", ret_zero_),
    R("HID.DLL", "HidD_GetPreparsedData", ret_zero_),
    R("HID.DLL", "HidD_FreePreparsedData", ret_one_),
    R("HID.DLL", "HidP_GetCaps", ret_zero_),

    /* GDI32 D3DKMT */
    R("GDI32.dll", "D3DKMTOpenAdapterFromDeviceName", d3dkmt_OpenAdapterFromDeviceName_),
    R("GDI32.dll", "D3DKMTCloseAdapter", ret_zero_),
    R("GDI32.dll", "D3DKMTQueryStatistics", d3dkmt_QueryStatistics_),

    /* amd_ags_x64.dll */
    R("amd_ags_x64.dll", "agsInitialize", ags_Initialize_),
    R("amd_ags_x64.dll", "agsDeInitialize", ags_DeInitialize_),
    R("amd_ags_x64.dll", "agsSetDisplayMode", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_CreateDevice", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_DestroyDevice", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_BeginUAVOverlap", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_EndUAVOverlap", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_SetDepthBounds", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_WriteBreadcrumb", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_MultiDrawIndexedInstancedIndirect", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX11_MultiDrawIndexedInstancedIndirectCountIndirect", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_CreateDevice", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_DestroyDevice", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_PushMarker", ags_Fail_),
    R("amd_ags_x64.dll", "agsDriverExtensionsDX12_PopMarker", ags_Fail_),

    R("dbghelp.dll", "ImageDirectoryEntryToData", ImageDirectoryEntryToData_),
    /* USER32 */
    R("USER32.dll", "GetDisplayConfigBufferSizes", u32_GetDisplayConfigBufferSizes_),
    R("USER32.dll", "QueryDisplayConfig", u32_QueryDisplayConfig_),
    R("USER32.dll", "DisplayConfigGetDeviceInfo", u32_DisplayConfigGetDeviceInfo_),
    R("USER32.dll", "GetRegisteredRawInputDevices", u32_GetRegisteredRawInputDevices_),
    R("USER32.dll", "SetRect", u32_SetRect_),
    R("USER32.dll", "AdjustWindowRect", u32_AdjustWindowRect_),
    R("USER32.dll", "IsWindowEnabled", u32_IsWindowEnabled_),
    R("USER32.dll", "SetActiveWindow", u32_SetActiveWindow_),
    R("USER32.dll", "GetWindow", u32_GetWindow_),
    R("USER32.dll", "CallWindowProcW", u32_CallWindowProcW_),
    R("USER32.dll", "SendInput", u32_SendInput_),
    R("USER32.dll", "SetPropW", ret_one_),
    R("USER32.dll", "GetPropW", ret_zero_),

    /* DINPUT8 / IMM32 / MFPlat / MFReadWrite / WINHTTP / CRYPT32 / PROPSYS */
    R("DINPUT8.dll", "DirectInput8Create", dinput8_Create_),
    R("IMM32.dll", "ImmAssociateContext", ret_zero_),
    R("IMM32.dll", "ImmGetContext", ret_zero_),
    R("IMM32.dll", "ImmReleaseContext", ret_one_),
    R("IMM32.dll", "ImmGetCompositionStringW", ret_zero_),
    R("IMM32.dll", "ImmNotifyIME", ret_one_),
    R("IMM32.dll", "ImmGetDefaultIMEWnd", ret_zero_),
    R("MFPlat.DLL", "MFStartup", mf_Startup_),
    R("MFPlat.DLL", "MFShutdown", mf_Shutdown_),
    R("MFPlat.DLL", "MFCreateDXGIDeviceManager", mf_CreateDXGIDeviceManager_),
    R("MFPlat.DLL", "MFCreateAttributes", mf_CreateAttributes_),
    R("MFPlat.DLL", "MFCreateMediaType", mf_CreateMediaType_),
    R("MFPlat.DLL", "MFCreateMFByteStreamOnStream", mf_CreateByteStream_),
    R("MFReadWrite.dll", "MFCreateSourceReaderFromByteStream", mf_CreateSourceReader_),
    R("PROPSYS.dll", "PropVariantToStringAlloc", ret_enotimpl_),
    R("CRYPT32.dll", "CertOpenSystemStoreW", ret_zero_),
    R("CRYPT32.dll", "CertEnumCertificatesInStore", ret_zero_),
    R("CRYPT32.dll", "CertGetNameStringW", ret_zero_),
    R("CRYPT32.dll", "CertFreeCertificateContext", ret_one_),
    R("CRYPT32.dll", "CertCloseStore", ret_one_),
    R("WINHTTP.dll", "WinHttpOpen", ret_zero_),
    R("WINHTTP.dll", "WinHttpConnect", ret_zero_),
    R("WINHTTP.dll", "WinHttpOpenRequest", ret_zero_),
    R("WINHTTP.dll", "WinHttpSendRequest", ret_zero_),
    R("WINHTTP.dll", "WinHttpReceiveResponse", ret_zero_),
    R("WINHTTP.dll", "WinHttpQueryHeaders", ret_zero_),
    R("WINHTTP.dll", "WinHttpReadData", ret_zero_),
    R("WINHTTP.dll", "WinHttpCloseHandle", ret_one_),
    R("WINHTTP.dll", "WinHttpSetOption", ret_one_),
    R("WINHTTP.dll", "WinHttpSetTimeouts", ret_one_),
    R("WINHTTP.dll", "WinHttpSetStatusCallback", ret_zero_),
    R("WINHTTP.dll", "WinHttpCheckPlatform", ret_one_),
    R("WINHTTP.dll", "WinHttpCrackUrl", ret_zero_),

    { NULL, NULL, NULL }
};

__attribute__((constructor(104))) static void re2_compat_init(void) { w64_register(re2_compat_exports); }
