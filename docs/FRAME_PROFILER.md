# RE2 Android frame profiler

This branch adds a low-overhead CPU-side frame profiler for the Android DXVK bridge.

## Runtime telemetry

The runtime sets `HP_FRAME_PROFILER=1` (and keeps the legacy `HP_STUTTER=1` alias).
The profiler emits one aggregate for every 150 presented frames, rather than logging each
frame. Search the exported runtime log for `[frame-profiler]`.

Fields:

- `frame_ms`: CPU-side interval between completed Present calls. This includes engine work,
  driver waits and the configured frame pacer; it is not pure game-thread execution time.
- `thread_cpu_ms`: CPU time consumed by the render/game thread between completed Present calls, measured with `CLOCK_THREAD_CPUTIME_ID`. It distinguishes a CPU-busy frame from a frame interval dominated by waits or descheduling.
- `wait_est_avg`: `frame_ms avg - thread_cpu_ms avg`; approximate non-CPU wall time, including waits, scheduling and driver synchronization. It is not a pure GPU-wait measurement.
- `present_ms`: time spent inside the DXGI Present call.
- `gate_avg`: time waiting for the Android surface/pause gate.
- `pace_avg`: time spent in the frame limiter after Present.
- `buckets`: frame-interval distribution (<20, 20–30, 30–45, 45–80, 80–150, >150 ms).
- `pipeline`: sampled graphics/compute pipeline and suspend wait totals accumulated by the
  existing DXVK hooks.

The in-game HUD now shows both sampled FPS and reciprocal frame interval in milliseconds.
This is a presentation interval estimate, not a GPU execution measurement.

## Vulkan WSI diagnostics

The WSI trace is controlled by the launcher setting
**WSI timing diagnostics** (`RE2_WSI_TRACE=1`). In the `re3_1.0` branch it is enabled by default
for a one-time diagnostics migration and can be disabled in launcher settings. With DXVK 2.6.9 it records sampled
150-call aggregates for AcquireNextImage, fence waits and QueuePresent, including
`VK_SUCCESS`, `VK_SUBOPTIMAL_KHR`, unexpected results, average and maximum call duration.
The existing 2.6.9 preparation patch deliberately treats `VK_SUBOPTIMAL_KHR` as a
usable image/present result and does not request swapchain recreation for it.

## Important measurement boundary

DXVK 2.6.9 includes a non-blocking timestamp-query ring around submitted graphics command buffers.
The `GPU timestamp diagnostics` launcher preference (`RE2_GPU_PROFILE=1`) is enabled by default
for a one-time migration on `re3_1.0`; it can be disabled in launcher settings. The backend checks
`timestampComputeAndGraphics` and queue-family timestamp support and reports `[gpu-timestamp]`
aggregates only when query results become available. If the driver does not support timestamps,
the log states that explicitly. Do not interpret Present duration or frame interval as GPU time.

## Additional CPU-side diagnosis

The frame profiler now samples render-thread CPU time with `CLOCK_THREAD_CPUTIME_ID`.
When `frame_ms` is high but `thread_cpu_ms` is low, investigate blocking waits, scheduling,
or driver synchronization. When both are high, investigate game/JIT/driver CPU work.
`wait_est_avg` is a coarse residual and must not be treated as GPU execution time.

The Android native layer owns `dxvk.conf`; Java no longer pre-writes a competing file.
The startup log records the authoritative config path and effective frame-latency/compiler settings.
The precision frame pacer emits one aggregate every 150 frames (`[pacer-trace]`) without per-frame I/O.

## Build

The clean-room Lazy JIT APK workflow is enabled for this branch. It runs the repository
clean-tree audit before building and uploads the APK plus SHA256 manifest as an Actions
artifact. Device performance and stability still require on-device testing.


## Additional targeted profiling (re3_1.0)

- `W64_JIT_PROFILE=1` enables sampled inclusive timings for guest JIT functions. One of every 256 JIT invocations is timed; every 4096 samples the log prints the highest cumulative guest-function costs as `[jit-profile] target=... total_ms=... avg_us=... max_us=...`. This identifies hot guest functions; timings are inclusive and must not be summed across nested functions.
- Lazy JIT compile log records now include `compile_us`, separating first-use compilation from steady-state function execution.
- `W64_PAK_PREFETCH_SHARED=1` enables a tightly bounded shared-storage look-ahead only after two consecutive large reads from the same guest thread. It requests at most 128 KiB through the existing single low-priority readahead worker, never copies archives, never occupies demand-read workers, and remains disableable with `W64_PAK_PREFETCH_SHARED=0`.
- The existing 512 MiB PAK RAM cache remains disabled for `/storage/` paths; this change does not re-enable its low-hit hash/fstat/copy overhead on FUSE storage.


## Android WSI and pipeline capability notes

- Android's logged Adreno 740 surface reports `currentTransform=0x2` (90-degree rotation), but DXVK's Android `SurfaceView` and render coordinates are already landscape (`1280x564`). Applying `currentTransform` again rotates the presented frame into portrait. Keep swapchain `preTransform=IDENTITY`; tolerate the driver's persistent `VK_SUBOPTIMAL_KHR` status without recreating the swapchain. `[wsi-transform]` logs both the native current transform and the selected identity transform. This prioritizes correct orientation over eliminating a benign status.
- The device reports `graphicsPipelineLibrary=1`, but that alone is insufficient for DXVK GPL. DXVK also requires `graphicsPipelineLibraryIndependentInterpolationDecoration`; `[gpl-capability]` now reports that property and the config state. Do not force GPL on if the independent-interpolation property is false.
- Android reports `minImageCount=5` for this surface. The backend already selects the minimum allowed count; the application cannot safely reduce it below the Vulkan surface requirement. FIFO remains the default present mode.
