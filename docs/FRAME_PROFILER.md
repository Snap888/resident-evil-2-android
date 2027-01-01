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

Set `HP_D3D11_PROFILE=1` in the app process environment to collect calling-thread CPU
time and call counts for the D3D11 bridge methods intercepted by the native dispatcher.
Durations use `CLOCK_THREAD_CPUTIME_ID`, so time while the thread is descheduled is excluded.
One aggregate is emitted per 150 presented frames as `[d3d11-cpu]`; entries
`kN=count/time_ms` identify dispatcher kinds from `gfx/hp_d3d11.cpp`.
Kinds 10 and 11 are the fast register-forwarding groups (REG4/REG8), not individual
D3D11 methods. Kinds 40–50 identify Map, UpdateSubresource, draw, texture and buffer
creation paths (47=CreateTexture2D, 50=CreateBuffer). Kind 80 is the optional
render-target telemetry wrapper around OMSetRenderTargets; it is not a fast
register-forwarding group. A zero-valued environment variable must not enable
that telemetry. [buffer-create] reports per-150-frame CreateBuffer counts,
descriptor usage (default/immutable/dynamic/staging), total ByteWidth and
whether initial data was supplied. This is bridge-side CPU time only: it does
not include guest-side work before dispatch or asynchronous worker work after
the call returns.
The profiler is disabled by default and adds two monotonic clock reads plus atomic
counter updates to intercepted calls when enabled. Use it for short diagnostic runs,
then turn it off for performance comparisons.

## Native D3D11 fast-call sampling

With `HP_D3D11_PROFILE=1`, the zero-copy `REG4` and `REG8` forwarding paths
now emit sampled `[native-fast-cpu]` records. These hot calls intentionally
bypass `hp_native_trace()`, so the older `[d3d11-cpu]` totals do not include
them. One call in 64 is timed; the record includes total calls, sample count,
sample average and maximum, and a stride-scaled estimated aggregate duration.
The estimate is diagnostic only (sampling can miss rare long-tail calls), and
the clock/counter overhead is present only when full D3D11 profiling is enabled.
Durations use `CLOCK_THREAD_CPUTIME_ID`, not wall-clock time, so scheduler preemption
does not inflate the estimated CPU cost.
Use these records to decide whether native COM forwarding is a meaningful part
of the CPU time between Present calls before changing the fast dispatcher.

## DXVK 2.6.9 pipeline compilation

The 2.6.9 preparation patch now instruments the actual graphics and compute
`vkCreate*Pipelines` calls through the same `hp_stutter_add_pipe` hook used by
the 1.9.2 backend. The totals appear in `[frame-profiler]` as graphics/compute
pipeline counts and milliseconds. This measures synchronous Vulkan pipeline
creation duration, not time spent waiting for an asynchronous worker unless that
wait is separately reported by the suspend hook.

The app-private `vk_pipeline.cache` is a Vulkan pipeline cache blob. On load,
the Vulkan implementation validates its cache header against the current
vendor/device/cache UUID; rejected data is discarded and recreated empty.
This is distinct from Mesa/Turnip's driver-managed shader cache. A successful
app cache load does not prove that the driver cache was reused, and a driver
cache hit cannot be inferred from these counters.

Pipeline prewarm remains intentionally gated: it requires a validated capture
of real pipeline creation inputs and compatible shader/module lifetimes. Replaying
guessed or stale pipeline descriptors could crash or produce invalid rendering.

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

The launcher also exposes an opt-in **Surface transform (2.6.9)** A/B setting:
- **Identity** (default) keeps `VkSwapchainCreateInfoKHR::preTransform = IDENTITY`.
- **Current** sets `preTransform = surfaceCapabilities.currentTransform` through
  `RE2_DXVK_PRETRANSFORM=current`.

The exported launcher diagnostic header records the selected `surface_transform` value so A/B captures can be separated without relying on a transient logcat line.

Use this only to test a confirmed surface/current-transform mismatch. It can alter the
presented image orientation; restart the game after changing it and revert to Identity
if orientation or scaling is incorrect. The setting is ignored by DXVK 1.9.2.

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


## Render-target trace default and buffer profiling correction (2027-01-01)

- The launcher explicitly sets HP_RE2_RT_TRACE=0 by default, but the native classifier previously enabled the trace using only getenv(...) != nullptr. This treated the string "0" as enabled and ran GetResource, QueryInterface, and GetDesc on every intercepted OMSetRenderTargets call. It also emitted FSR target telemetry even though the user had not enabled it.
- Changed the flag to parse a nonzero integer. Applied the same explicit boolean parsing to HP_TEXLOG and HP_RESLOG, so zero-valued diagnostic variables no longer activate resource logging.
- Added opt-in per-150-frame [buffer-create] aggregates to split CreateBuffer calls and bytes by D3D11 usage and initial-data presence. This is measurement-only; no buffer reuse/cache is enabled until the immutable-buffer workload and repeat rate are measured.


## Present CPU attribution (2027-01-01)

The frame profiler now separates three CPU measurements when stutter diagnostics are enabled:

- `thread_cpu_ms`: CPU time consumed by the Present-calling thread between consecutive Present completion samples.
- `present_call_cpu_ms`: CPU time consumed inside the native DXGI Present/Present1 call itself, sampled with `CLOCK_THREAD_CPUTIME_ID` immediately before and after the call.
- `between_present_cpu_ms`: the non-Present remainder of the per-thread CPU interval. It includes guest/render work between presents and small host-side work such as pacing/telemetry; it is not a pure game-thread metric.

The `[spike]` record reports the same split for sampled long frames. This distinguishes active CPU work outside Present from CPU consumed by the WSI/driver call. Compare `present_wall_ms` with `present_call_cpu_ms`: a large wall time with small CPU time indicates blocking/waiting rather than active CPU execution. A large `between_present_cpu_ms` points to work elsewhere on the Present-calling thread and should be correlated with D3D11 per-kind counters and a system trace.

These values do not measure CPU work on other threads. Use Android Performance Analyzer / Perfetto or AGI to inspect all process threads and Adreno GPU queue slices; GPU timestamps should be read asynchronously and not with a blocking wait in the render loop.


## Timing-clock correction (2027-01-01)

The first versions of `[d3d11-cpu]`, `[texture-cache-cpu]` and `[native-fast-cpu]`
used `CLOCK_MONOTONIC`. Those values were elapsed wall time around the calls and could
include time when the render thread was descheduled. They must not be interpreted as
CPU execution cost. The latest implementation uses `CLOCK_THREAD_CPUTIME_ID` for all
three groups, matching the frame profiler's calling-thread CPU accounting. Re-capture
with the corrected build before drawing conclusions from per-kind resource-creation
costs or REG4/REG8 forwarding. Existing 2027-01-01 19:09–19:12 logs predate this
correction; their large per-call maxima may include scheduler delays.

