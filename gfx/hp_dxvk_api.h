#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct hp_host_api {
    const char *userdir;
    void (*log_line)(const char *line);
    void (*dxvk_log)(int level, const char *line);
    void *(*sem_create)(uint32_t initial, uint32_t max);
    void (*sem_release)(void *h);
    void (*handle_close)(void *h);
    int (*user32_mode)(int i, int *w, int *h);
    void (*user32_set_screen)(int w, int h);
    uint64_t (*qpc)(void);
    void (*adpf_report_frame)(int64_t actual_ns, int64_t target_ns);
    void *vk_gipa;
} hp_host_api_t;

typedef struct hp_dxvk_backend {
    const char *name;
    void (*bind_host)(const hp_host_api_t *host);
    void *(*wsi_set_window)(void *anw);
    int (*wsi_has_window)(void);
    void (*wsi_set_screen)(uint32_t w, uint32_t h);
    void (*wsi_set_hz)(uint32_t hz);
    void (*wsi_pause)(int paused, int wait_ms);
    void (*save_pipeline_cache)(void);
    unsigned long (*present_count)(void);
    int (*native_classify)(void *self, uint64_t fn);
    int32_t (*native_desc_call)(int kind, void *self, uint64_t fn, void *out);
    uint64_t (*native_trace)(int kind, uint64_t fn, const uint64_t *a);
    int32_t (*native_present)(int kind, void *self, uint64_t fn, uint32_t sync, uint32_t flags, const void *params);
    int32_t (*d3d11_create_device)(void *adapter, uint32_t driver, uint32_t flags, const void *levels, uint32_t nlevels,
                                   uint32_t sdk, void **device, void *level, void **context);
    int32_t (*dxgi_create_factory)(uint32_t flags, const void *riid, void **out);
    void *code_anchor;
} hp_dxvk_backend_t;

typedef const hp_dxvk_backend_t *(*hp_dxvk_get_backend_fn)(void);

#ifdef __cplusplus
}
#endif
