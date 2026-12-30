# Runtime performance audit

This audit keeps gameplay graphics profiles unchanged. Diagnostics are opt-in and should be enabled only for a short measurement session because GPU timestamp queries and detailed WSI logging add overhead.

## Launcher diagnostics

- **WSI timing** enables sampled Acquire, fence wait, QueuePresent, queue submission, and queue back-pressure measurements in DXVK 2.6.9.
- **GPU workload profiling** enables a non-blocking timestamp query ring when the selected driver supports timestamp queries.
- The Android launcher forwards both legacy `RE2_*` and DXVK 2.6.9 `HP_*` environment names. Keep these aliases synchronized when adding settings.
- Present mode is forwarded to both backends. DXVK 1.9.2 reads `RE2_DXVK_PRESENT_MODE`; DXVK 2.6.9 reads `HP_DXVK_PRESENT_MODE`.

## Graphics-preset cache isolation

Shader and pipeline caches are separated by the selected `W64_GFX_PRESET` value. The runtime normalizes the preset into a safe directory component and uses this layout:

```text
<userdir>/shader_cache/gfx_<preset>/
  mesa/       # Mesa/Turnip shader cache
  dxvk192/    # DXVK 1.9.2 Vulkan pipeline cache
  dxvk269/    # DXVK 2.6.9 Vulkan pipeline cache
```

DXVK 2.6.9 consumes the dedicated `DXVK_STATE_CACHE_PATH_269` variable. The
launcher also sets the generic `DXVK_STATE_CACHE_PATH` alias for compatibility,
but the dedicated variable is authoritative. This avoids silently falling back
to the old shared `<userdir>/dxvk269_cache` location. Both DXVK backends use
Vulkan's pipeline-cache header validation; incompatible/corrupt cache data is
rejected and rebuilt empty rather than disabling the backend.

Changing Low/Balanced/High therefore selects a different cache namespace; the first launch for each preset is expected to warm its own cache. Existing shared cache files are left untouched and are not copied into the new namespaces. The optional `RE2_MESA_CACHE_DIR` is treated as a root, with the preset directory appended.

PAK disk cache and immutable game-resource caches remain shared because their contents do not depend on graphics quality. Do not duplicate large PAK archives per preset.

## Analyze a runtime log

From the repository root:

```sh
python3 tools/analyze_performance_log.py /path/to/runtime.log
```

The analyzer is read-only. It reports GPU timestamp windows, WSI/queue timing aggregates, memory failure markers, pipeline-cache load/save evidence, PAK redirect evidence, and audio underrun counters. Missing telemetry is reported as missing; it is never treated as a zero or as proof that a subsystem is healthy.

## Interpreting the measurements

- 60 FPS has a 16.667 ms frame budget. GPU timestamp windows above this budget indicate GPU execution pressure, but the timestamp scope must be considered before comparing it with full frame time.
- Long Acquire calls can reflect BufferQueue/compositor pacing or a lack of available swapchain images; correlate them with Present, fence and GPU timings.
- Long queue submission indicates CPU/driver submission overhead. Queue back-pressure means DXVK has reached its configured in-flight command-buffer limit.
- `VK_SUBOPTIMAL_KHR` is not itself a device failure. Repeated swapchain recreation or `VK_ERROR_OUT_OF_DATE_KHR` loops are more significant.
- A pipeline-cache load proves that bytes were read, not that every pipeline was reused. A save event on shutdown and a matching load after restart are needed to establish persistence.
- PAK prefetch completion is not proof of redirected reads. The runtime now emits bounded `[pak-disk-cache] redirect` samples and periodic redirect/miss aggregates, plus RAM-cache hit/miss counters. Require those counters to confirm actual path selection and in-memory reuse.
- Memory allocation failures must be analyzed against both DXVK's internal budget and the Vulkan driver's live budget. Do not disable the heap guard globally: Android system OOM/LMK is worse than a recoverable DXVK allocation failure.

## Repeatable A/B test

1. Keep the same save, scene, resolution, FPS cap, driver and game graphics profile.
2. Run a warm-up pass, then record at least 60 seconds in the same scene.
3. Repeat after a full app restart to test shader/pipeline cache reuse.
4. Compare average and worst GPU timestamp windows, Acquire/Fence/Present, queue submission/back-pressure, memory allocation, cache load/save and audio underruns.
5. Disable diagnostic toggles for normal play and compare an uninstrumented run to detect measurement overhead.

Do not change game graphics profiles during this audit. Never compare DXVK versions using different scenes or different driver versions.
