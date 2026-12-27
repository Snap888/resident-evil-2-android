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
