# RE2 Android frame profiler

This branch adds a low-overhead CPU-side frame profiler for the Android DXVK bridge.

## Runtime telemetry

The runtime sets `HP_FRAME_PROFILER=1` (and keeps the legacy `HP_STUTTER=1` alias).
The profiler emits one aggregate for every 150 presented frames, rather than logging each
frame. Search the exported runtime log for `[frame-profiler]`.

Fields:

- `frame_ms`: wall-clock interval between completed Present calls. It includes work performed
  outside the Present-calling thread, driver waits and the configured frame pacer.
- `present_thread_cpu_ms`: CPU time consumed only by the thread calling Present, sampled with
  `CLOCK_THREAD_CPUTIME_ID`. It is not total game CPU usage and must not be used to infer
  aggregate worker-thread load. The old `wait_est_avg` field was removed because subtracting
  one thread's CPU time from a wall-clock interval is not a valid wait-time measurement.
- `present_ms`: wall-clock time spent inside the DXGI Present call.
- `gate_avg`: time waiting for the Android surface/pause gate.
- `pace_avg`: time spent in the frame limiter after Present.
- `buckets`: frame-interval distribution (<20, 20–30, 30–45, 45–80, 80–150, >150 ms).
- `pipeline`: sampled graphics/compute pipeline and suspend wait totals accumulated by the
  existing DXVK hooks.

The in-game HUD now shows both sampled FPS and reciprocal frame interval in milliseconds.
This is a presentation interval estimate, not a GPU execution measurement.

## D3D11 CPU-call profiling

Set `HP_D3D11_PROFILE=1` in the app process environment to collect CPU wall-time
and call counts for the D3D11 bridge methods intercepted by the native dispatcher.
One aggregate is emitted per 150 presented frames as `[d3d11-cpu]`; entries
`kN=count/time_ms` identify dispatcher kinds from `gfx/hp_d3d11.cpp`.
Kinds 10 and 11 are the fast register-forwarding groups (REG4/REG8), not individual
D3D11 methods. Kinds 40–50 identify Map, UpdateSubresource, draw, texture and buffer
creation paths. This is bridge-side CPU time only: it does not include guest-side
work before dispatch or asynchronous worker work after the call returns.
The profiler is disabled by default and adds two monotonic clock reads plus atomic
counter updates to intercepted calls when enabled. Use it for short diagnostic runs,
then turn it off for performance comparisons.

## PAK cache phase timing

Set `RE2_PAK_PROFILE=1` in the app process environment to emit `[pak-profile]` aggregates
once per 1024 cache lookups. The fields report average and maximum time spent in `fstat`,
waiting to acquire the cache mutex, holding the mutex, and copying a hit payload. Profiling is
disabled by default. It adds clock reads to the PAK lookup path when enabled; compare runs
with profiling off before judging performance. Store/admission work and storage `pread` time
are not included in these four phase measurements.

## Vulkan WSI diagnostics

The existing optional WSI trace is controlled by the launcher setting
**WSI timing diagnostics** (`RE2_WSI_TRACE=1`). With DXVK 2.6.9 it records sampled
150-call aggregates for AcquireNextImage, fence waits and QueuePresent, including
`VK_SUCCESS`, `VK_SUBOPTIMAL_KHR`, unexpected results, average and maximum call duration.
The existing 2.6.9 preparation patch deliberately treats `VK_SUBOPTIMAL_KHR` as a
usable image/present result and does not request swapchain recreation for it.

## Important measurement boundary

True GPU execution time is **not yet reported** by this profiler. The existing
`RE2_GPU_PROFILE` launcher preference is not sufficient to establish GPU time by itself.
A valid GPU measurement still needs timestamp query writes around submitted render work,
query-result collection after completion, and a check of
`VkPhysicalDeviceLimits.timestampComputeAndGraphics` plus queue-family timestamp support.
Do not interpret Present duration or frame interval as GPU time.

## Build

The clean-room Lazy JIT APK workflow is enabled for this branch. It runs the repository
clean-tree audit before building and uploads the APK plus SHA256 manifest as an Actions
artifact. Device performance and stability still require on-device testing.
