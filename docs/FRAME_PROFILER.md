# RE2 Android frame profiler

This branch adds a low-overhead CPU-side frame profiler for the Android DXVK bridge.

## Runtime telemetry

The runtime sets `HP_FRAME_PROFILER=1` (and keeps the legacy `HP_STUTTER=1` alias).
The profiler emits one aggregate for every 150 presented frames, rather than logging each
frame. Search the exported runtime log for `[frame-profiler]`.

Fields:

- `frame_ms`: CPU-side interval between completed Present calls. This includes engine work,
  driver waits and the configured frame pacer; it is not pure game-thread execution time.
- `present_ms`: time spent inside the DXGI Present call.
- `gate_avg`: time waiting for the Android surface/pause gate.
- `pace_avg`: time spent in the frame limiter after Present.
- `buckets`: frame-interval distribution (<20, 20–30, 30–45, 45–80, 80–150, >150 ms).
- `pipeline`: sampled graphics/compute pipeline and suspend wait totals accumulated by the
  existing DXVK hooks.

The in-game HUD now shows both sampled FPS and reciprocal frame interval in milliseconds.
This is a presentation interval estimate, not a GPU execution measurement.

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
