# RE2 Android resource and frame-time optimization roadmap

Target branch: `feature/re2-resource-cache`
Base: `feature/re2-frame-profiler`
Scope: performance and resource caching only. Game graphics quality, texture quality, resolution, effects, and user-selected graphics settings must not be changed.

## Workstreams

Work is split into independently reviewable workstreams and integrated serially where shared interfaces are involved:
- D3D11 resource lifetime, immutable-resource classification, upload path.
- DXVK/Vulkan pipeline and descriptor/memory allocation behavior.
- Android cache storage, limits, settings, and localization.
- Build/CI integration and regression checks.

## Current implementation record (2026-12-28)

- Stage 0: isolated branch created; workflow triggers on this branch.
- Stage 2, PAK RAM read cache: bounded 32 MiB LRU for repeated immutable PAK ranges from 32 KiB to 1 MiB. It now serves both OVERLAPPED and non-OVERLAPPED reads. Non-OVERLAPPED reads use a per-file mutex around file-pointer reads/seeks, then `pread` for cacheable ranges so Win32 file-position semantics are preserved. Cache keys include device/inode, file size, nanosecond mtime/ctime, offset, and exact read size. A fixed 1024-bucket hash index avoids a linear LRU scan on the read hot path; the LRU list remains responsible for bounded eviction. Cache hits avoid repeated filesystem/FUSE reads; data remains compressed and RE Engine still decompresses it.
- Stage 4, pipeline-cache bootstrap: Android creates separate app-private cache directories before DXVK initialization. DXVK 1.9.2 receives `DXVK_STATE_CACHE_PATH`; DXVK 2.6.9 receives `DXVK_STATE_CACHE_PATH_269`.
- Stage 4, pipeline-cache recovery and durability: DXVK 2.6.9 retries with an empty Vulkan pipeline cache if stored data is rejected. Both DXVK backends flush and fsync temporary cache files before atomic rename.
- Build status (latest verified 2026-12-28): APK workflow run #354 (`52181305821`, head `6d108c2`) completed with `startup_failure`; the run API reports `jobs=0` and the artifacts endpoint reports `artifacts=0`. The workflow definition itself is present and its public workflow metadata reports `state=active`; the source YAML includes a `push` trigger for `feature/re2-resource-cache`. A separate APK workflow (`build-mod-apk.yml`) also reports `state=active`. Therefore this is not explained by a missing/disabled workflow file, and no Gradle/compiler step was reached. Public run metadata does not expose the repository's Actions policy, billing/runner eligibility, or page-level annotations. The next diagnostic requires an authenticated maintainer browser session to inspect the run summary annotations and repository Settings → Actions; the browser profile is not yet signed in to GitHub. Do not keep adding dummy workflows or altering Gradle/native build code until this pre-job failure is explained. No APK artifact has been produced from the current branch.
- Static-analysis correction (2026-12-28): cross-section `.text` references to the `.rdata` string `beginCompress` were disassembled and traced to an AK `WriteBytesMem` routine, not `via.storage.CompressionService`; another apparent match was an unaligned instruction-byte false positive. These references are excluded as evidence for a decompression hook. No native method pointer/ABI has been established.
- 2026-12-31 follow-up audit: the original re2.exe PE contains 253,362 x64 unwind/runtime-function entries (median span 80 bytes; p90 327; p99 2,057), 35 ordinary import DLLs (514 named + 28 ordinal imports), and delay imports for steam_api64.dll and d3d12.dll. Use unwind entries as AOT boundary seeds, not as an instruction to precompile every function. See docs/RE2_ENGINE_RESOURCE_MAP.md.
- 2026-12-31 safety fixes: HP_TEXTURE_CACHE=0 now bypasses the immutable-texture hash/lookup path; texture evictions release COM objects outside the cache mutex; graphics-cache quota traversal skips symlinks.
- Texture-cache constraint: the checked-in bridge sees D3D11 texture creation only after RE Engine has prepared/decompressed initial subresource data. The PAK cache is a compressed-block I/O cache, not a decoded-texture cache and does not skip decompression. The user supplied the actual re2.exe (123,804,584 bytes; SHA-256 128ce3a6a98498cf1f693ece2e6ddcdbdd846cfdd744842750f43dfed0d00df1) in the ChatGPT Library. Static analysis confirms TextureResource streaming metadata and CompressionService-related reflected name/parameter metadata, but not the concrete native beginDecompress/endDecompress function pointers or callable wrappers; see docs/RE2_ENGINE_RESOURCE_MAP.md and tools/re2_resource_probe.py. The executable is available for analysis but is not committed to the clean-room repository. The concrete decompressor implementation, ABI, output-buffer lifetime, and stable asset key are not yet proven, so no unsafe binary patch or misleading texture-cache toggle has been added.

## Stages and completion criteria

### 0. Isolated implementation branch and CI
- Keep all changes on this branch.
- Ensure push builds run for this branch.
- Preserve clean-room audit and existing APK artifact workflow.

### 1. Resource-path audit and cache contract
- Trace D3D11 CreateTexture*, initial-subresource data, UpdateSubresource, Map/Unmap, resource lifetime, and DXVK Vulkan upload.
- Define cache keys with device/driver/backend/version compatibility and resource metadata.
- Explicitly exclude render targets, depth/stencil, UAV, staging, dynamic, shared, and mutable resources.
- No cache feature is enabled until resource identity and lifetime semantics are safe.

### 2. Safe RAM resource cache
- Implement bounded, thread-safe LRU storage for eligible immutable CPU upload payloads or backend objects only where object reuse preserves D3D11 semantics.
- Enforce byte budget, pressure trimming, hit/miss/eviction counters, and zero work on the draw hot path.
- Never alias independently-created COM resources unless the API semantics are proven safe.

### 3. Persistent disk cache
- App-private location: `files/cache/`.
- Versioned, checksummed records; atomic temp-file rename; corruption recovery; bounded size and LRU cleanup.
- Cache only data whose reuse actually skips an expensive preparation step. Do not claim decompression is skipped if the RE Engine archive/decompression layer is not intercepted.
- Invalidate on game content, backend, driver, format, or cache schema mismatch as appropriate.

### 4. DXVK/Vulkan pipeline and allocation improvements
- Verify existing pipeline-cache load/save path and device/driver identity.
- Improve cache persistence and failure recovery where missing.
- Audit descriptor pools, staging/upload buffers, command submission, memory reuse, and synchronization.
- Preserve correct fences/resource lifetime; avoid global waits on the per-frame path.

### 5. Android controls and localization
- Add only controls for implemented features.
- Report effective RAM/disk limits and cache status.
- Update default, Russian, and German string resources together; preserve matching resource names and format arguments.

### 6. Integration and release validation
- Build both configured DXVK backends and the Lazy JIT APK.
- Run clean-tree audit, native compile/link, Android Gradle build, artifact upload, and inspect Actions logs.
- Fix every source/build failure before calling the stage complete.
- Confirm APK artifact and SHA256 file exist. Device-side FPS/stutter improvement remains unclaimed until real device logs verify it.

## Non-goals / safety invariants
- No lowering resolution, texture quality, shadows, effects, or graphics presets.
- No unsafe reuse of render-target/depth/UAV/dynamic resources.
- No synchronous disk I/O, hashing, or cache maintenance in Draw/Present hot paths.
- No fake UI toggles or telemetry-only features presented as optimization.
- A stage is complete only after code, integration, and its stated validation criteria are complete.


## Runtime log comparison: 2026-12-31 14:18–14:20

Two matching Adreno 740 / Turnip Gen8 V37 / 1280x564 / balanced / 60 FPS runs were inspected.

- DXVK 2.6.9: immutable texture cache ended at 3,538 hits / 3,118 misses (53.2%), ~1,332 MiB resident, zero evictions. GPU timestamp batches averaged ~6.9–9.0 ms with maxima ~25–37 ms. Queue-submit averages were ~0.11–0.18 ms and queue-backpressure was effectively zero. A 60 FPS target is therefore not limited by queue-submit congestion; GPU spikes and CPU/game work still need separate frame-time telemetry.
- DXVK 1.9.2: texture cache ended at 4,282 hits / 3,142 misses (57.7%), ~1,335 MiB resident, zero evictions. Its GPU timestamp query ring is disabled, so there is no directly comparable GPU execution measurement in that run.
- Both runs show XAudio2 underruns=0 and resource live memory around 573–606 MiB (the resource counter is not a complete Vulkan/texture memory total).
- PAK-cache request hit ratios remain low: ~8.4% for the 2.6.9 sample and ~7.4% for 1.9.2. The 2.6.9 sample recorded 432 evictions; the 1.9.2 sample 756. Request counts and session duration differ, so raw eviction counts are not a direct backend performance comparison. Added hit/miss byte totals, stored/evicted bytes, and request-size histograms to the next logs before changing admission or capacity.
- DXVK 2.6.9 returned VK_SUBOPTIMAL_KHR on every sampled QueuePresent call while acquire and fence returned VK_SUCCESS. Surface currentExtent and actual swapchain buffer size both equal 1280x564. The current surface transform was 0x2; Android's transform hint had not previously been logged. Android's WSI implementation returns SUBOPTIMAL when swapchain preTransform differs from NATIVE_WINDOW_TRANSFORM_HINT, not simply because extents differ. Added transform-hint logging to both WSI bridges; do not change preTransform until the next run confirms the mismatch and image orientation behavior.
- FSR target-bind telemetry includes several unrelated render targets and every record says pass_invocation=unverified. It is not proof that FSR is actually executing; do not tune an upscaler based on these target-bind records alone.
