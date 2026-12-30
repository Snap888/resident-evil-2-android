# DXVK mobile tuning profile

The launcher exposes two independent controls:

- **Maximum queued frames** (`dxgi.maxFrameLatency`): 1–4, default 2. This is written by the native bootstrap from `RE2_DXVK_FRAME_LATENCY`.
- **Experimental mobile tuning**: opt-in and OFF by default. Restart the game after changing it.

When experimental tuning is enabled, the generated `dxvk.conf` adds:

| Option | Value | Backend | Notes |
|---|---:|---|---|
| `d3d11.cachedDynamicResources` | `vi` | 1.9.2 + 2.6.9 | Cached system-memory backing for vertex and index buffers. Can increase CPU-side memory use. |
| `d3d11.invariantPosition` | `False` | 1.9.2 + 2.6.9 | Disables invariant vertex-position handling; may expose Z-fighting in affected scenes. |
| `d3d11.maxTessFactor` | `8` | 1.9.2 + 2.6.9 | 8 is the documented minimum. The suggested value `4` is outside the supported 8–64 range. |
| `d3d11.samplerAnisotropy` | `2` | 1.9.2 + 2.6.9 | Forces low anisotropic filtering; may override game sampler choices. |
| `d3d11.relaxedGraphicsBarriers` | `True` | 2.6.9 only | May improve GPU scheduling but can cause rendering hazards/artifacts. |
| `dxvk.tilerMode` | `True` | 2.6.9 only | Experimental tile-based GPU heuristics. Benchmark against Auto. |
| `dxvk.enableGraphicsPipelineLibrary` | `Auto` | 2.6.9 only | Lets DXVK use GPL only when its device capability checks pass. |

The existing baseline config already sets `d3d11.disableMsaa=True`, `d3d11.relaxedBarriers=True`, `d3d11.floatControls=False`, compiler thread count, and `dxgi.maxFrameLatency`. The new toggle does not silently change those existing settings.


## Cache layers and isolation

The runtime cache manager now reports these files independently for each backend namespace:

- `vk_pipeline.cache`: persisted Vulkan `VkPipelineCache` data created by the Android DXVK pipeline-cache patch. It is driver/device-specific and must not be shared across incompatible Vulkan drivers.
- `app_process64.dxvk-cache`: DXVK state cache. It is a different cache format and must not be treated as a Vulkan pipeline-cache blob.
- `nvp_spv/*.nvsp`: game/engine shader blobs. The uploaded sample begins with the `NVSP` signature and contains an embedded SPIR-V 1.6 module (a structurally parseable vertex-stage module). This is not a DXVK state cache or a Vulkan pipeline cache. Its full container layout and compatibility rules are not yet established, so the runtime does not import, rewrite, or merge these files.

DXVK 1.9.2 and 2.6.9 keep separate directories. The manager logs file existence, byte size, and modification time for both DXVK cache files without reading or modifying their contents. A cache file being present is not proof that the next run reuses every entry; verify this with backend load logs and repeat-launch measurements.

## Deliberately not enabled

- `d3d11.maxTessFactor=4`: invalid; the supported range begins at 8.
- `d3d11.ignoreExplicitFlush`: not verified as a supported option in the pinned DXVK sources.
- `dxvk.enableMemoryDefrag` and `dxvk.trackPipelineLifetime`: not verified in the pinned sources; omitted rather than silently writing unknown keys.
- `dxvk.zeroMappedMemory=False`: already the default and not a performance optimization.
- `d3d11.invariantPosition=False`: the Android 1.9.2 preparation already selects this default; no redundant override is added.

## Validation

A successful Android CI build verifies Java/resource linking, native compilation, APK alignment and signing. It does **not** establish that an option improves performance on a physical Adreno device. Compare identical scenes and drivers with the toggle OFF/ON, recording average FPS, 1% lows, CPU/GPU frame time, RSS/PSS, KGSL, shader stalls, and visual correctness. Keep OFF as the default until device testing confirms a benefit.
