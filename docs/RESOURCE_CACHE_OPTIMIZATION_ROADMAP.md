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

## Current implementation record (2026-12-27)

- Stage 0: isolated branch created; workflow triggers on this branch; roadmap committed.
- Stage 2, PAK RAM read cache: added a bounded 32 MiB LRU cache for repeated immutable PAK read ranges (32 KiB–1 MiB). It is shared by synchronous reads and asynchronous OVERLAPPED demand workers, including reads from shared storage. Keys include device/inode, file size, nanosecond mtime, offset, and exact size, so replaced or modified package files do not reuse stale blocks. Cache hits avoid repeated file-system/FUSE reads; the data remains compressed and is still decompressed by RE Engine. Cache statistics are sampled every 1024 eligible requests and logging occurs outside the cache mutex.
- Stage 4, pipeline-cache bootstrap: Android creates separate app-private cache directories before DXVK initialization. DXVK 1.9.2 receives \`DXVK_STATE_CACHE_PATH\`; DXVK 2.6.9 receives \`DXVK_STATE_CACHE_PATH_269\`.
- Stage 4, pipeline-cache recovery and durability: DXVK 2.6.9 retries with an empty Vulkan pipeline cache if stored data is rejected. Both DXVK backends now flush and fsync the temporary cache file before atomic rename.
- Build status: GitHub Actions runs #312–#320 have failed at runner startup before a job was created. This is not a source compilation result; native/APK build validation remains pending.
- Texture-cache constraint: the checked-in bridge sees D3D11 texture creation only after RE Engine has prepared/decompressed initial subresource data. The current PAK RAM cache is a real compressed-block I/O cache, not a decoded-texture cache and does not skip RE Engine decompression. A persistent decoded-texture cache still requires a proven hook into RE Engine's actual resource/decompression path and stable asset identity. No misleading texture-cache toggle has been added.


- Stage 0: isolated branch created; workflow now triggers on this branch; roadmap committed.
- Stage 4, pipeline-cache bootstrap: fixed Android startup so both backend-specific app-private cache directories are created before DXVK initializes. DXVK 1.9.2 receives `DXVK_STATE_CACHE_PATH`; DXVK 2.6.9 receives a separate `DXVK_STATE_CACHE_PATH_269` to prevent cross-version cache collisions.
- Stage 4, corruption recovery: DXVK 2.6.9 now retries pipeline-cache creation with an empty cache if stored Vulkan cache data is rejected, rather than disabling the cache for the whole run.
- Build status: GitHub Actions runs #312–#317 all failed at runner startup before a job was created. This is not a source compilation result; native/APK build validation is still pending.
- Texture-cache constraint: the checked-in bridge sees D3D11 texture creation only after RE Engine has prepared/decompressed initial subresource data. A content cache at that point cannot truthfully skip RE Engine decompression. The actual RE Engine PAK/resource decompressor and stable asset identity must be traced before implementing a persistent texture cache. No fake texture-cache setting has been added.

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
