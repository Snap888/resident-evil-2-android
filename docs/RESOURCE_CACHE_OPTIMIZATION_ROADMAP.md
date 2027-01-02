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
- Stage 2, PAK RAM read cache: bounded 96 MiB LRU for repeated immutable PAK ranges from 32 KiB to 256 KiB (admission ceiling updated 2026-12-31 after device telemetry). It now serves both OVERLAPPED and non-OVERLAPPED reads. Non-OVERLAPPED reads use a per-file mutex around file-pointer reads/seeks, then `pread` for cacheable ranges so Win32 file-position semantics are preserved. Cache keys include device/inode, file size, nanosecond mtime/ctime, offset, and exact read size. A fixed 1024-bucket hash index avoids a linear LRU scan on the read hot path; the LRU list remains responsible for bounded eviction. Cache hits avoid repeated filesystem/FUSE reads; data remains compressed and RE Engine still decompresses it.
- Stage 4, pipeline-cache bootstrap: Android creates separate app-private cache directories before DXVK initialization. DXVK 1.9.2 receives `DXVK_STATE_CACHE_PATH`; DXVK 2.6.9 receives `DXVK_STATE_CACHE_PATH_269`.
- Stage 4, pipeline-cache recovery and durability: DXVK 2.6.9 retries with an empty Vulkan pipeline cache if stored data is rejected. Both DXVK backends flush and fsync temporary cache files before atomic rename.
- Build status (latest verified 2026-12-28): APK workflow run #354 (`52181305821`, head `6d108c2`) completed with `startup_failure`; the run API reports `jobs=0` and the artifacts endpoint reports `artifacts=0`. The workflow definition itself is present and its public workflow metadata reports `state=active`; the source YAML includes a `push` trigger for `feature/re2-resource-cache`. A separate APK workflow (`build-mod-apk.yml`) also reports `state=active`. Therefore this is not explained by a missing/disabled workflow file, and no Gradle/compiler step was reached. Public run metadata does not expose the repository's Actions policy, billing/runner eligibility, or page-level annotations. The next diagnostic requires an authenticated maintainer browser session to inspect the run summary annotations and repository Settings → Actions; the browser profile is not yet signed in to GitHub. Do not keep adding dummy workflows or altering Gradle/native build code until this pre-job failure is explained. No APK artifact has been produced from the current branch.
- Static-analysis correction (2026-12-28): cross-section `.text` references to the `.rdata` string `beginCompress` were disassembled and traced to an AK `WriteBytesMem` routine, not `via.storage.CompressionService`; another apparent match was an unaligned instruction-byte false positive. These references are excluded as evidence for a decompression hook. No native method pointer/ABI has been established.
- 2026-12-31 follow-up audit: the original re2.exe PE contains 253,362 x64 unwind/runtime-function entries (median span 80 bytes; p90 327; p99 2,057), 35 ordinary import DLLs (514 named + 28 ordinal imports), and delay imports for steam_api64.dll and d3d12.dll. Use unwind entries as AOT boundary seeds, not as an instruction to precompile every function. See docs/RE2_ENGINE_RESOURCE_MAP.md.
- 2026-12-31 safety fixes: HP_TEXTURE_CACHE=0 now bypasses the immutable-texture hash/lookup path; texture evictions release COM objects outside the cache mutex; graphics-cache quota traversal skips symlinks.
- Texture-cache constraint: the checked-in bridge sees D3D11 texture creation only after RE Engine has prepared/decompressed initial subresource data. The PAK cache is a compressed-block I/O cache, not a decoded-texture cache and does not skip decompression. The user supplied the actual re2.exe (123,804,584 bytes; SHA-256 128ce3a6a98498cf1f693ece2e6ddcdbdd846cfdd744842750f43dfed0d00df1) in the ChatGPT Library. Static analysis confirms TextureResource streaming metadata and CompressionService-related reflected name/parameter metadata, but not the concrete native beginDecompress/endDecompress function pointers or callable wrappers; see docs/RE2_ENGINE_RESOURCE_MAP.md and tools/re2_resource_probe.py. The executable is available for analysis but is not committed to the clean-room repository. The concrete decompressor implementation, ABI, output-buffer lifetime, and stable asset key are not yet proven, so no unsafe binary patch or misleading texture-cache toggle has been added.

## 2027-01-01 diagnostic instrumentation follow-up

- Added opt-in `HP_D3D11_PROFILE=1` timing/count aggregates for intercepted bridge calls; enabled by the launcher's existing Full diagnostics mode. The fast dispatcher buckets 10/11 remain grouped because those slots intentionally cover many vtable methods.
- Added byte totals to immutable texture-cache hit/miss reports. The primary fingerprint is calculated during the normal content scan; a second independently seeded fingerprint is checked only when a primary-key candidate exists. A primary collision or secondary mismatch is a miss and never returns the cached COM object.
- Added DXVK 2.6.9 graphics/compute `vkCreate*Pipelines` timing hooks to the preparation patch. These are required because the 2.6.9 backend does not inherit the 1.9.2 pipeline profiler patch automatically.
- These changes improve observability and collision safety; they do not yet prove a reduction in transition stalls. The new APK must build and the next device log must correlate D3D11 CPU time, pipeline compile time, resource misses and frame percentiles before changing cache admission thresholds.

## 2027-01-01 adaptive PAK readahead follow-up

- New device logs show that the game files are read from `/storage/emulated/0/Download/Flud/...`, while the previous speculative PAK readahead path was explicitly disabled for all `/storage/` paths. The prefetch worker therefore never warmed the OS page cache for the actual game location.
- Enabled a tightly bounded FUSE-path experiment: only after contiguous 128 KiB-or-larger reads from the same guest thread, issue a 128 KiB readahead hint, at most once per 512 KiB of forward progress.
- The prefetch worker now tracks its in-flight operation as well as queued work; the total outstanding speculative request count remains one. It waits for foreground asynchronous and synchronous PAK demand to finish before starting readahead.
- Demand reads retain priority. This is an OS page-cache hint only: it does not decompress RE Engine resources, populate the D3D11 texture cache, or guarantee that FUSE honors readahead. Validate on device with matched traces before increasing the hint size or worker count.
- The new logs also show expensive D3D11 texture creation (dispatcher kind 47) during initial resource loading; the texture-cache hash and actual DXVK CreateTexture2D call are both inside this measured bucket. Buffer creation is kind 50. Keep the existing texture cache unchanged until per-resource timings and hit-size distributions establish whether hashing or DXVK allocation/upload dominates.

## 2027-01-01 traversal profiling follow-up

- The 13:34 DXVK 1.9.2 and 13:37 DXVK 2.6.9 captures both show CPU-bound frame pacing during traversal: frame windows reach roughly 33–42 ms average with p95 up to 83 ms, while GPU timestamp averages are mostly 6–8 ms and Vulkan queue backpressure remains near zero.
- The PAK readahead worker completed only one hint in each capture. The current sequential/event-backed heuristic is therefore too narrow to materially warm the actual traversal stream; do not increase prefetch depth blindly.
- Texture-cache counters show reuse, but the cache still processes many first-seen resources. Existing D3D11 kind-47 timings cover the native CreateTexture2D call only; hashing, lookup and insertion occur outside that timing and were previously invisible.
- Added opt-in per-150-frame timings for texture key generation, cache lookup and insertion, plus cache-hit count. Also lowered bounded slow-read sampling from 100 ms to 4 ms (first 32 samples, then one in 256) to catch storage stalls large enough to consume a meaningful portion of a 60 Hz frame.
- Next decision must be based on these new subphase timings: optimize cache hashing/lookup only if it is material; optimize storage scheduling only if sampled PAK reads correlate with spikes. GPU pipeline prewarm is not the leading target in these captures.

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


## Runtime log comparison: 2026-12-31 15:40–15:44

Two runs on ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37, 1280x564, Balanced, 60 FPS:

- DXVK 1.9.2 (re2-log-20261231-154417.txt): texture cache ended at 3,443 hits / 3,981 misses (~46.4%), ~1,760 MiB resident, zero evictions. This backend emitted no [wsi-result], [wsi-trace], or GPU timestamp samples despite the generic launcher flags being enabled; those flags must not be interpreted as proof that DXVK 1.9.2 produced those measurements.
- DXVK 2.6.9 (re2-log-20261231-154046.txt): texture cache ended at 3,940 hits / 3,996 misses (~49.6%), ~1,777 MiB resident, zero evictions. Resource live peak was about 620 MiB; this is separate from the texture cache and does not represent total Vulkan/device memory.
- PAK cache was consistently low-value by bytes in both runs: DXVK 1.9.2 ended at 916/28,672 request hits (~3.19%) and 134,676,646 hit bytes versus 6,509,454,154 miss bytes (~2.03% of bytes served from cache). DXVK 2.6.9 ended at 1,079/34,816 request hits (~3.10%) and 164,857,928 hit bytes versus 7,983,838,200 miss bytes (~2.02%).
- Size-class request hit rates show useful locality is concentrated below 256 KiB. In the 2.6.9 run: <64 KiB 240/2,003 (~12.0%); 64–128 KiB 241/2,432 (~9.9%); 128–256 KiB 429/2,779 (~15.4%); 256–512 KiB 169/27,403 (~0.62%); >=512 KiB 0/199. In the 1.9.2 run the 256–512 KiB class was also below 1% and >=512 KiB had zero hits. The shared runtime cache admission ceiling is therefore reduced from 1 MiB to 256 KiB, retaining the 96 MiB quota while avoiding low-yield large streaming blocks.
- Added per-size-class read-byte and hit-byte counters so the next run can verify whether the revised admission boundary improves useful byte hit rate and reduces churn. Do not increase the 96 MiB quota until this is measured.
- DXVK 2.6.9 again returned VK_SUBOPTIMAL_KHR on all sampled present calls while acquire/fence remained successful. Surface currentTransform=0x2, extent 1280x564, supported transforms 0x1ff. Android AOSP source states this result is returned when swapchain preTransform differs from the window transform hint; the current log still does not include either the actual swapchain preTransform or the window hint, so the cause is not yet confirmed. No transform behavior was changed.
- DXVK 2.6.9 GPU timestamp batch averages were generally in the ~5–9 ms range, with occasional maxima around 25–28 ms. Queue-submit averages were around 0.1–0.2 ms and queue-backpressure stayed near zero. Present timing was variable and sometimes averaged 10–13 ms per 150-call sample; investigate Android present/BufferQueue before optimizing queue submission. GPU timestamp duration is not total frame time or a direct FPS measurement.
- No fatal exception, SIGSEGV, device-lost, or OOM marker was found in the captured logcat tails.


## Two-tier PAK cache implementation

- Increased the bounded in-process PAK cache budget from 96 MiB to 256 MiB.
- Added a 64 MiB pinned hot tier. A block is eligible only after the existing ghost-history admission sees a repeated request, and only when its read size is at most 128 KiB. Once admitted, the block is not selected by ordinary LRU eviction.
- Kept a 192 MiB effective LRU allowance for non-pinned entries within the 256 MiB shared ceiling. If the cache cannot make room without evicting pinned entries, it skips the new admission.
- Pinned entries are invalidated when the backing PAK file identity/generation changes. This is process-local RAM caching, not a persistent cache across app restarts.
- Added log fields for hot-tier resident KiB, hot admissions and hot invalidations. Existing total resident, hit/miss, byte and size-class counters remain available.
- This does not itself increase DXVK pipeline-cache use or guarantee higher FPS. DXVK pipeline/state caches and the D3D11 texture reuse cache remain separate systems. The 2048 MiB texture-cache value is a maximum configured budget, not memory guaranteed to be resident.
- Validation still required: compile both DXVK backends and APK; run matched device traces; compare PAK byte-hit ratio, hot-tier occupancy, admission skips, eviction churn, frame-time percentiles, RSS/PSS and Android memory pressure. If the hot tier fills early with low reuse, reduce its budget or tighten admission rather than increasing it blindly.


## Runtime texture-cache CPU profiling: 2027-01-01 14:15–14:18

- Compared matched ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37 / 2448x1080 Balanced runs on DXVK 2.6.9 and 1.9.2.
- Both logs expose large CPU cost before native texture creation. The `[texture-cache-cpu]` key phase peaked at 771 ms per 150-frame window on DXVK 2.6.9 and 511 ms on DXVK 1.9.2. Lookup also showed substantial cost in some windows (up to roughly 216 ms), while insert time was negligible.
- Root cause in `gfx/hp_d3d11.cpp`: `immutable_texture_key` traversed each texture's full pixel data twice, once for each independent FNV-1a fingerprint. On a cache candidate, `texture_cache_find` then traversed the same immutable initial-data buffers a third time to recompute the secondary fingerprint. The caller buffer and descriptors are consumed synchronously in the same CreateTexture2D call; re-reading the same input immediately after its fingerprints were computed added no useful protection against a valid caller and doubled work on cache hits.
- Changed key construction to update both independent 64-bit fingerprints during a single pass over each row. Cache lookup now compares both precomputed fingerprints against the stored entry and retains the mutex-protected revalidation before returning the COM object. The two-fingerprint collision check is preserved; redundant full-content rehash on hits is removed.
- Expected effect: reduce repeated texture-data traversal and hashing on the game/resource-creation thread. This is a source-level optimization only until the APK build succeeds and matched device logs confirm lower `key`/`find` times. Do not claim FPS improvement before that measurement.
- The same logs still show CPU-side D3D11 resource creation and command forwarding costs during traversal. PAK cache hit bytes remain low and sampled PAK reads are mostly a few milliseconds, so PAK readahead is not yet the primary target.
- Required validation: clean-room APK build for the exact optimization commit; compare the same traversal route with DXVK 2.6.9 and 1.9.2, recording `[texture-cache-cpu]`, frame p50/p95/p99, resource-creation buckets, and PAK hit bytes. Also run the cache-disabled control (`HP_TEXTURE_CACHE=0`) if available to quantify whether the cache's hash overhead is outweighed by reuse.


## Runtime audit: 2027-01-01 14:42–14:44

- Device/settings matched across logs: ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37 / 2448x1080 / Balanced / 60 FPS. One log uses DXVK 2.6.9 GPLALL; the other uses DXVK 1.9.2.
- Texture fingerprint optimization is present in these runs. [texture-cache-cpu] key cost is generally about 20–149 ms per 150-frame window, with lookup and insertion typically below 1 ms. The previous build's combined first+secondary content hashing and lookup verification had reached roughly 0.5–1.0 seconds in some 150-frame windows. This is a large CPU-side reduction, but key generation remains measurable.
- Texture reuse is workload-dependent. At the end of the 2.6.9 log the cache reports 1,797 hits / 3,067 misses, ~498 MiB hit bytes and ~1.15 GiB miss bytes. This is about 37% of requests and 30% of bytes, not a universal hit rate. Early windows have very few hits, so the cache still hashes many unique resources before creating them.
- Native D3D11 resource creation is a larger remaining cost in several windows: kind 47 is CreateTexture2D, kind 50 is CreateBuffer. DXVK 2.6.9 includes windows around 510 ms for 223 texture creations and 312 ms for 481 buffer creations. DXVK 1.9.2 includes a window around 1,147 ms for 193 texture creations. These are sums across each 150-frame window, not a single-call latency. The resource creation cost is not explained by PAK cache lookup or Vulkan pipeline wait counters.
- Critical profiler mapping correction: kind 80 is NK_RTTRACE (OMSetRenderTargets target telemetry), not REG4/REG8. REG4/REG8 are kinds 10/11. The launcher sets HP_RE2_RT_TRACE=0 by default, but the old classifier checked only whether getenv returned a pointer, inadvertently enabling target QueryInterface/GetDesc work despite the zero value. Fixed the flag parsing so zero means disabled. This removes unnecessary render-target telemetry work from normal runs.
- Added [buffer-create] diagnostic counters split by D3D11 usage, total ByteWidth and initial-data presence. They are opt-in with full diagnostics and allow the next log to determine whether immutable buffers are a worthwhile safe cache target. No buffer cache is introduced yet because caching dynamic/default resources or buffers with different device/lifetime semantics would be unsafe.
- WSI timing is valid only for DXVK 2.6.9 in this comparison: its trace reports QueuePresent averages varying from sub-ms to ~14.5 ms, while Acquire and fence waits are usually below 0.1 ms. DXVK 1.9.2 did not emit WSI trace samples, so its Present timings cannot be compared as an equivalent measurement. 2.6.9 reports VK_SUBOPTIMAL_KHR on present in the sampled calls, with acquire/fence successful; the patch treats SUBOPTIMAL as usable. Investigate the present timing separately from D3D11 resource creation and do not infer GPU execution time from it.
- PAK cache remains a low-value path in these traces: after warm-up the 2.6.9 run serves ~67 MiB from cache against ~1.66 GiB misses; the 1.9.2 run ~67 MiB against ~1.66 GiB misses. Prefetch worker completed only one operation. This is not evidence that readahead is improving traversal stalls. Do not expand PAK cache memory further without a measured byte-hit increase.
- The logs include very long frame intervals (up to multi-second pauses) with low Present/pipeline wait on some samples. This points to work outside the measured Vulkan wait path, but the existing profiler does not attribute all guest/JIT worker CPU. Keep per-frame spikes and D3D11 creation windows correlated before changing async resource lifetimes.

## 2027-01-01 16:41–16:44 runtime audit (DXVK 1.9.2 vs 2.6.9)

Device/settings in both captures: ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37 / 2448x1080 / Balanced / 60 FPS / MAILBOX. The logs are not a strict backend A/B: capture duration and runtime phase differ, and only 2.6.9 emits the GPU timestamp and WSI trace stream.

### Findings

- Both runs reach late 150-frame windows with frame interval averages around 29–39 ms. The Present-calling thread CPU average rises to roughly 22–34 ms in those windows. This is CPU-side time between Present calls, not time spent inside Vulkan QueuePresent.
- DXVK 2.6.9 GPU timestamp averages in later windows are mostly around 7–10 ms, while acquire and fence waits are generally well below 1 ms. Queue backpressure is negligible. This points to a substantial CPU-side bottleneck; do not attribute the full frame loss to GPU execution or Vulkan queue waits.
- 2.6.9 QueuePresent averages vary by window (sub-ms to around 7 ms), with all sampled results VK_SUBOPTIMAL_KHR; the backend treats this result as usable. DXVK 1.9.2 does not emit the same WSI timing stream, so these measurements are not directly comparable.
- Texture cache reaches 1.16–1.17 GiB resident. At the end of the captures, 1.9.2 records 1,777 hits / 3,087 misses and 474 MiB hit bytes / 1.19 GiB miss bytes; 2.6.9 records 1,755 hits / 3,109 misses and 469 MiB hit bytes / 1.20 GiB miss bytes. Hit ratio is meaningful, but the content-key pass still costs roughly 39–127 ms per 150-frame window in later samples. Lookup and insertion remain comparatively cheap.
- PAK cache ends around 247–259 MiB resident, with roughly 67–68 MB hit bytes against 1.66 GB misses. Its measured lock and memcpy costs are low; do not grow the cache or add aggressive readahead based on these captures.
- Buffer creation is dominated by D3D11_USAGE_DEFAULT, often hundreds to over 2,000 calls per 150 frames. Immutable buffers are only a tiny fraction (typically a few KiB to low hundreds of KiB), so an immutable-buffer cache is not justified by this workload.

### Correctness/performance fix

The D3D11 wrapper called `res_track()` after successful CreateBuffer/CreateTexture1D/CreateTexture3D calls even when `HP_RESLOG=0`. `res_track()` allocates a private COM object and attaches it with `SetPrivateDataInterface`; that work was outside the measured native-call duration (`k50`/other D3D11 kind counters), so the profiler understated wrapper overhead. The texture-2D path also used getenv-presence checks for `HP_TEXLOG`/`HP_RESLOG`, meaning exported string value `"0"` could still enable tracking.

Commit `27b0cec41fe6231dcc93c6f36daaacb1516458d6` adds a single cached nonzero-value gate for resource tracking and a separate nonzero-value gate for large-texture logging. When both resource diagnostics are disabled, resource tracking returns before allocation or COM private-data calls. Explicit diagnostics remain available.

### Next measurement

Repeat the same traversal route with both resource diagnostics disabled and compare:
1. Present-thread CPU average/p95 and frame_ms p95 in equivalent scene sections.
2. D3D11 CreateBuffer/CreateTexture2D counts and native-call time.
3. Whether periodic `[res] live` lines disappear when `HP_RESLOG=0`.
4. GPU timestamps, QueuePresent, acquire and fence in the 2.6.9 run.

No FPS gain is claimed until a same-route device capture confirms it.


## Runtime audit: 2027-01-01 17:07–17:09 (DXVK 1.9.2 vs 2.6.9)

- Matched device/profile: ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37 / 2448x1080 / Balanced / 60 FPS / MAILBOX. These are separate backend captures, not a strict simultaneous A/B.
- Both backends show the same broad late-run CPU limitation. DXVK 2.6.9 late 150-frame windows reach roughly 35–47 ms average frame intervals, with Present-calling-thread CPU averages around 28–37 ms. DXVK 1.9.2 late windows reach roughly 34–42 ms frame intervals and 29–37 ms Present-thread CPU. This is not evidence of a Vulkan queue-wait bottleneck by itself.
- DXVK 2.6.9 WSI present averages vary roughly 2–8 ms in the later windows, while the 1.9.2 capture reports much lower native Present-call time in comparable late windows. The backends have different WSI instrumentation, so do not compare those values as identical scopes. GPU/pipeline wait counters remain small in the sampled windows.
- The strongest repeatable resource CPU signal is texture fingerprint generation: later windows show approximately 90–300 ms of `[texture-cache-cpu] key` work per 150 frames, while lookup and insertion remain below 1 ms. In the same periods, `CreateTexture2D` totals can exceed 100–230 ms per window. These are aggregated costs, not single-call latency.
- Buffer creation is overwhelmingly `D3D11_USAGE_DEFAULT`; individual windows show roughly 900–2,300 calls and tens to >120 MiB of declared ByteWidth. Immutable buffers remain negligible (usually a few calls and tens of KiB), so an immutable-buffer cache is still not justified. Do not cache default/dynamic/staging buffers.
- Texture cache reaches about 1.12–1.16 GiB resident with ~1.7k hits and ~3.1k misses. Hit bytes are around 0.48 GiB versus ~1.19 GiB misses. No evictions occur with the 2 GiB configured limit. This is a substantial retained resource set, but the logs do not prove Android memory pressure; do not claim that reducing the budget will improve FPS without a controlled run.
- PAK cache ends near 261 MiB resident with ~63–67 MB hit bytes against ~1.67 GB misses. PAK profile lock waits are very low; occasional memcpy/lock-hold maxima are isolated. PAK caching is not the primary bottleneck in these captures.
- Several multi-second frame intervals occur with low Present/pipeline wait. They should be treated as application/CPU scheduling or guest-work stalls, not GPU render times. One 2.6.9 spike is ~8 s and the 1.9.2 trace includes ~29.7 s and ~44 s intervals; the profiler only attributes CPU for the Present-calling thread and cannot identify the exact guest worker or OS scheduling cause.
- Optimization: replaced the byte-at-a-time dual FNV-1a fingerprint loop with a dual 64-bit word-at-a-time rolling hash. It reads each unaligned payload safely with `memcpy`, processes 8-byte words, preserves two independent 64-bit fingerprints, and keeps the cache key process-local. This targets the measured 90–300 ms key-generation cost without moving D3D11 creation off the caller thread or changing resource lifetime semantics.
- Validation required: clean-room APK build for the exact commit, then repeat the same route and compare `[texture-cache-cpu] key` time, CreateTexture2D time, frame p50/p95/p99, and texture hit/miss totals. Also verify identical cache behavior and no rendering corruption. No FPS gain is claimed until device logs confirm it.


## 2027-01-01 17:58–18:01 runtime follow-up

Device/settings: ASUS_AI2205_C / Snapdragon 8 Gen 2 / Adreno 740 / Turnip Gen8 V37 / 2448x1080 / Balanced / 60 FPS / MAILBOX. These are different gameplay windows, not a controlled backend A/B.

- Present CPU attribution confirms that native DXGI Present itself is not the source of the high CPU time: in DXVK 2.6.9 late windows, `present_call_cpu_ms` is generally ~0.1–0.4 ms average, while `between_present_cpu_ms` ranges roughly 15–36 ms average and has P95 values above 60 ms in the heaviest windows. This is CPU time on the Present-calling thread outside Present, not total process CPU.
- DXVK 2.6.9 has early windows with frame averages around 38–44 ms and P95 around 78–87 ms, followed by later steady windows around 32.8–33.3 ms. DXVK 1.9.2 late windows vary widely; one reaches ~20–25 ms average, but the captures are not matched scene/time intervals.
- Correct interpretation of D3D11 creation counters: `k47` and `k50` are aggregate bridge-call wall durations over 150 frames. A window with `k50=2358/578.39ms` means ~3.86 ms/frame summed across CreateBuffer calls, not 578 ms for one buffer. In the same window the buffer counters report ~134.5 MiB of DEFAULT buffers and 970 initial-data calls. Another heavy 2.6.9 window shows `k50=495/212.17ms` (~1.41 ms/frame). CreateBuffer is worth profiling by descriptor, but these counters alone do not prove it is the dominant source of the 15–36 ms/frame CPU interval. Texture creation is similarly variable; a high total in one window must be normalized by 150 frames and call count.
- In DXVK 2.6.9, QueuePresent repeatedly returns `VK_SUBOPTIMAL_KHR` (150/150 samples), while Acquire and fence return `VK_SUCCESS`. The logged swapchain uses `preTransform=1` (IDENTITY), while surface capabilities report `currentTransform=0x2`. This is a concrete transform mismatch candidate. Vulkan defines SUBOPTIMAL as a still-usable swapchain whose surface properties no longer match exactly; it does not require recreation on every frame. See the Vulkan WSI specification.
- QueuePresent wall duration varies materially across the capture: early windows average ~13–15 ms, later windows fall below ~1–5.5 ms. Acquire/fence remain mostly below 0.1 ms. This suggests WSI/compositor timing can affect some windows, but it does not explain the sustained CPU time outside Present.
- The DXVK 2.6.9 prep script already supports an opt-in `RE2_DXVK_PRETRANSFORM=current` experiment. The launcher now exposes this as an A/B toggle, defaulting to IDENTITY. Selecting CURRENT may change image orientation; only test it as an explicit experiment and revert to IDENTITY if the image rotates/flips or becomes incorrectly scaled. The experiment is restricted to DXVK 2.6.9.
- The immutable texture cache lookup was simplified to one mutex acquisition and one hash-table lookup while validating the verification fingerprint, promoting the LRU entry and AddRef'ing the cached COM texture under the same lock. This removes a redundant unlock/relock and second lookup without changing cache admission or resource identity.
- Russian, English and German launcher strings were updated for the optional surface-transform setting. No default rendering behavior changes unless the user explicitly selects CURRENT.


## Runtime log audit: 2027-01-01 18:42–18:45

Two new captures were inspected on ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37, native 2448x1080, Balanced, 60 FPS, MAILBOX. The 18:42 capture used DXVK 2.6.9 and the 18:45 capture used DXVK 1.9.2; they are not a matched A/B scene and must not be used to rank the backends.

- In late traversal windows on both backends, `between_present_cpu_ms` commonly reaches ~25–39 ms average per 150-frame batch, while `present_call_cpu_ms` remains much lower (~0.05–0.35 ms). GPU timestamp batches in the 2.6.9 capture are mostly ~7.5–10.7 ms average. The leading measured issue is therefore CPU work outside the native Present call, not GPU queue backpressure.
- DXVK 2.6.9 still returns `VK_SUBOPTIMAL_KHR` for every sampled QueuePresent call in the 18:42 capture. The launcher setting remained `surface_transform=identity`; the Current-surface-transform experiment was not exercised in these logs. Keep Identity as the safe default and request a matched orientation-checked A/B run before changing it.
- The texture-cache key-generation cost is modest in these batches: late windows show roughly 4.6–16.6 ms total per 150 frames, while lookup and insertion are generally well below 1 ms per batch. Do not replace the hash or cache lookup based on these samples.
- D3D11 CreateTexture2D/CreateBuffer host-call aggregates are generally much smaller than the per-thread CPU interval, with a few isolated texture-creation batches (for example 22 calls / 190.10 ms in one 2.6.9 batch). These are worth correlating with the exact frame spikes, but do not explain sustained 25–39 ms average CPU time across all windows.
- The existing `[d3d11-cpu]` instrumentation does not include the hot zero-copy `REG4`/`REG8` COM forwarding paths, because those paths intentionally bypass `hp_native_trace()`. Added opt-in 1-in-64 sampled timing for those paths, reported as `[native-fast-cpu]` when `HP_D3D11_PROFILE=1`. The estimate is diagnostic and must be interpreted with its sample count and maximum; it is not an exact per-frame attribution.
- PAK cache ended around 603/9,216 request hits and 59.6 MB hit bytes versus 1.67 GB miss bytes in the 1.9.2 capture; the 2.6.9 capture was similarly low. Lock wait remained small. Do not increase the cache quota or readahead depth; the current 256 MiB cache is not the main explanation for frame CPU time.
- No fatal, Vulkan error, allocation failure or OOM marker was found in the captured runtime/logcat tails.

Next step: collect a short traversal capture with `HP_D3D11_PROFILE=1` and inspect `[native-fast-cpu]` alongside `[frame-profiler]`, then use Perfetto/AGI to identify which guest/render thread work dominates if the sampled COM forwarding cost is small. Keep graphics quality and resolution unchanged.


## Runtime log audit: 2027-01-01 19:09–19:12 and profiler clock correction

Captures: ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37 / 2448x1080 / Balanced / 60 FPS / MAILBOX. 19:09 used DXVK 1.9.2; 19:12 used DXVK 2.6.9. They are separate captures, not a matched scene A/B.

- The reliable frame-thread CPU split again points away from Present: in the heavy late windows `between_present_cpu_ms` is approximately 24–35 ms average, while `present_call_cpu_ms` is usually ~0.05–0.32 ms. The 2.6.9 GPU timestamp averages are mostly ~7.5–10.5 ms, with occasional higher maxima. This is consistent with substantial CPU work on the Present-calling thread outside Present, but it does not identify which guest code path or other thread is responsible.
- The 2.6.9 capture still reports `VK_SUBOPTIMAL_KHR` on all sampled QueuePresent calls, but acquire/fence calls succeed and are short. QueuePresent averages vary from <1 ms to ~3.2 ms in the shown windows. This is not enough to attribute the sustained 24–35 ms thread CPU interval to WSI.
- PAK cache reaches ~262 MiB resident and 608 hits / 9,216 reads (~60.8 MB hit bytes vs ~1.67 GB misses). Lock wait averages remain around 0.14–0.15 µs. Increasing the cache budget is not supported by this evidence.
- Important measurement correction: the 19:09–19:12 `[d3d11-cpu]`, `[native-fast-cpu]` and `[texture-cache-cpu]` records were generated with `CLOCK_MONOTONIC`. Their durations included scheduler descheduling and therefore are elapsed wall durations, not pure CPU execution. In particular, large CreateTexture2D aggregates (including 194 calls / 2,054 ms in one 150-frame window) and native REG8 sample maxima cannot be used as proof of CPU cost. The frame-profiler `thread_cpu_ms` / `between_present_cpu_ms` values are separate and use thread CPU time.
- Corrected all D3D11 bridge and texture-cache phase timers, plus REG4/REG8 sampled timers, to use `CLOCK_THREAD_CPUTIME_ID`. New captures are required before ranking CreateTexture2D, CreateBuffer, texture hashing or native fast forwarding by CPU cost. The diagnostic itself remains opt-in; do not use `HP_D3D11_PROFILE=1` for final FPS comparisons because its atomic counters and sampled clocks add overhead.
- The app manifest already contains `<profileable android:shell="true" />`. This allows shell-side CPU profiling on supported Android builds without changing app debuggability. Next useful evidence is a 10–15 second Perfetto CPU callstack sample of `ch.plum.re2recomp:game` during a repeatable heavy traversal, with CPU scheduling and frequency tracks. This can identify guest/JIT hotspots and distinguish running time from runnable-but-unscheduled delays.

No resource cache policy or graphics defaults were changed from these logs. No measured FPS gain is claimed.

## Runtime log audit: 2027-01-02 12:00–12:07 and texture-cache admission experiment

Captures: ASUS_AI2205_C / SM8550 / Adreno 740 / Turnip Gen8 V37 / 1280x564 / Balanced / 60 FPS / MAILBOX. The 12:00 capture used DXVK 1.9.2; the 12:07 capture used DXVK 2.6.9. Both captures have `wsi_trace=false` and `gpu_timestamps=false`; no D3D11 full-profile or GPU-flow records are present, so they cannot establish a compute/graphics bottleneck or validate Vulkan multi-draw batching.

- Both captures report the same runtime texture-cache totals: 657 hits / 4,463 misses (12.8% request hit rate), 218.2 MB hit bytes / 1.912 GB miss bytes (~10.2% of requested bytes served from cache), 3,606 evictions, and ~256 MiB resident against a 256 MiB limit. This is strong evidence of cache churn in this traversal, but not proof that a larger cache would improve FPS.
- Both captures report the same PAK cache totals: 626 hits / 12,288 reads (~5.1%), 71.8 MB hit bytes / 2.378 GB miss bytes (~2.9% of bytes served from cache), ~220.5 MiB resident, and ~65.5 MiB in the pinned hot tier. The 256–512 KiB request class accounts for 7,184 reads but only 136 hits (~1.9%). Do not increase the PAK cache quota based on this trace.
- Sampled PAK reads are mostly reported at 4 ms, with occasional 8 ms samples; these logs do not show a sustained multi-tens-of-milliseconds storage read.
- XAudio2 reports zero underruns in the shown 10-second windows.
- The DXVK 1.9.2 capture emits repeated `D3D11: CopyImage: Incompatible texel size (src fmt=130 sz=8 -> dst fmt=100 sz=4)` warnings; this warning is not present in the 2.6.9 capture. The 1.9.2 patched path returns without issuing the incompatible copy. This is a correctness/format-compatibility investigation, not a performance fix; do not remove the guard or reinterpret/cast the resource without proving D3D11 copy compatibility.
- Replaced the plain immutable-texture LRU with a segmented LRU: first-use resources enter a probationary list; a second use promotes the entry to a protected list. The protected segment is kept near 75% of the configured byte budget; least-recently-used probationary entries are evicted before protected entries. This preserves the second-use cache hit while preventing one-shot streaming textures from displacing repeatedly used resources. The policy uses the existing cache mutex and adds no allocation or hash pass to the draw hot path.
- Added `probation`, `protected`, `promotions`, and `demotions` byte/count fields to the cache report. This is an admission/eviction-policy experiment, not a claimed FPS improvement. Validate both DXVK backends with the same traversal and compare hit bytes, evictions, resident bytes, texture-cache CPU time, CreateTexture2D counts, and frame p50/p95/p99. If protected reuse does not improve or memory pressure increases, revert the policy rather than increasing the memory budget.

## Runtime log audit: 2027-01-02 12:42 (DXVK 2.6.9) and 12:47 (DXVK 1.9.2)

Captures: SM8550 / Adreno 740 / Turnip Gen8 V37 / 1280x564 / Balanced / 60 FPS / MAILBOX. The 2.6.9 capture has WSI and GPU timestamps; the 1.9.2 capture has the D3D11 GPU-flow trace but no WSI/GPU timestamp records.

- Texture-cache policy is active in both captures. Final 2.6.9 window: 532 hits / 4,588 misses, 163.0 MB hit bytes, 1,775.0 MB miss bytes, 3,826 evictions, 133.5 MiB protected. Final 1.9.2 window: 462 hits / 4,146 misses, 158.6 MB hit bytes, 1,641.2 MB miss bytes, 3,350 evictions, 141.6 MiB protected. Both remain pinned at the 256 MiB budget, so additional headroom is justified for a controlled test; this does not establish that the larger budget will improve frame rate.
- Raised the bounded runtime immutable-texture cache from 256 MiB to 384 MiB in `android/native/android_main.c`. This is a 128 MiB increase (not an unbounded allocation); the existing LRU byte cap and protected/probationary eviction rules remain in force.
- GPU-flow in the 2.6.9 capture: 132 × 150-frame windows, cumulative 2,686,790 dispatches with bound UAVs and 52,341,900 indirect draws whose argument resources were matched to a prior Dispatch UAV write. The 1.9.2 capture: 102 windows, 2,118,372 such dispatches and 42,114,226 matching indirect draws. These are profiler event totals, not unique objects or culled instances. They confirm a compute-produced indirect-argument path exists, but do not prove those arguments specifically encode frustum/occlusion culling or reveal the full producer-consumer barrier sequence.
- DXVK 2.6.9 GPU timestamp: 440 × 150-frame samples; mean of per-window execution averages 7.64 ms, maximum individual sample 113.25 ms; 25.9% of samples are >=8 ms, 19.6% >=16 ms, 3.5% >=33 ms, 0.35% >=50 ms. This is command-buffer execution time, not isolated compute time.
- 2.6.9 WSI: acquire and fence waits are generally sub-millisecond; queue-backpressure averages remain around 0.0003 ms. Present windows have a mean per-window average near 1.87 ms, with isolated long outliers. This does not indicate persistent queue backpressure as the primary bottleneck.
- Frame-profiler windows in the heavy sections show thread CPU averages reaching roughly 24–46 ms and frame averages roughly 43–65 ms. CPU-side command submission / guest work remains material alongside GPU execution. The current GPU-flow trace should be extended to identify Vulkan multi-draw batch sizes and compute-to-indirect barriers before changing command semantics.
- PAK cache reaches ~211 MiB in the 2.6.9 capture and ~189 MiB in the 1.9.2 capture without evictions; keep its quota unchanged while evaluating the larger texture cache to avoid confounding memory changes.
- The 2.6.9 capture contains repeated MediaCodec `setDataSourceFd failed (-10000)` messages for large video assets. Treat as a separate video playback/decoder compatibility issue, not a graphics-cache or Vulkan error.

Validation plan after the 384 MiB build: repeat the same traversal and compare texture hit rate by bytes, evictions, protected bytes, process memory/LMK behavior, frame p50/p95/p99, CPU time, and GPU timestamps. If memory pressure rises or frame percentiles do not improve, reduce the budget to 320 MiB or restore 256 MiB.


## Follow-up cache CPU audit: 2027-01-02

The pre-384 MiB captures show that texture content-key generation is measurable but not the dominant per-frame cost. The final DXVK 2.6.9 150-frame window reported 214 key calculations / 21.50 ms, 209 lookups / 0.46 ms, and 178 insertions / 1.32 ms (about 0.14 ms of key-generation CPU time per frame in that window). DXVK 1.9.2 reported 111 key calculations / 12.70 ms, 111 lookups / 0.41 ms, and 40 insertions / 0.18 ms in its final window. These are window-local measurements, not controlled A/B comparisons.

Do not replace the full-content hash with descriptor-only matching or a partial hash: equal dimensions/format/usage do not establish equal texture contents. The next cache decision is gated on a runtime capture with the 384 MiB limit: compare hit bytes, evictions, resident/protected bytes, process memory/LMK, and frame percentiles. Keep PAK cache unchanged during this test. The 384 MiB build is still awaiting CI completion at the time of this audit; no runtime result is claimed.


## Runtime log audit: 2027-01-02 13:13 / 13:19 (384 MiB)

Captures: `re2-log-20270102-131340.txt` (DXVK 2.6.9-gplall, 120 × 150-frame frame-profiler windows) and `re2-log-20270102-131919.txt` (DXVK 1.9.2, 110 × 150-frame windows); SM8550 / Adreno740v2 / Turnip Gen8 V37 / 1280x564 / Balanced / MAILBOX. Both logs explicitly report `budget=384 MiB` and resident texture-cache usage at approximately 384 MiB.

- Final cumulative cache counters: DXVK 1.9.2 = 757 hits / 4,107 misses, 235.9 MB hit bytes / 1,632.5 MB miss bytes, 2,874 evictions; DXVK 2.6.9 = 973 hits / 4,147 misses, 302.3 MB hit bytes / 1,643.6 MB miss bytes, 2,939 evictions. Hit ratios by request are ~15.6% and ~19.0%; hit-byte ratios ~12.6% and ~15.5%. Compared with the earlier 256 MiB captures these are encouraging directional improvements, but scenes and session lengths differ; do not attribute FPS changes to the cache alone. No memory/LMK telemetry is present, so do not raise the budget further yet.
- Frame-profiler mean of window averages: 38.19 ms for the 1.9.2 session and 34.90 ms for 2.6.9. These are not controlled A/B captures. 2.6.9 GPU timestamp average of window averages is ~7.74 ms across 60,600 samples, with an isolated maximum of 152.1 ms and 180 samples >=33 ms. Queue backpressure remains negligible; vkQueueSubmit has occasional spikes (up to 25.1 ms), while acquire/fence are generally sub-millisecond. WSI present has isolated long outliers, not sustained queue saturation.
- D3D11 profiler normalized over its active windows: DrawIndexedIndirect callback cost is approximately 2.34 ms/frame (2.6.9) and 2.39 ms/frame (1.9.2); CS UAV binding is approximately 0.80 and 0.90 ms/frame. This is meaningful CPU-side submission overhead. The `indirect-batch-candidates` trace sees long same-context/same-buffer/20-byte-offset runs (last 1.9.2 window: 1,010,301 candidate draws, max run 492; last 2.6.9 window: 581,972 candidate draws, max run 492), but state compatibility is explicitly unproven. Do not force batching across D3D11 state changes. Next instrumentation should count actual Vulkan indirect drawCount/multi-draw calls.
- Resource creation is a second clear hitch source. DXVK 2.6.9 had a 150-frame window with 70 CreateTexture2D calls / 16.51 ms CPU and 857 CreateBuffer calls / 38.04 ms CPU; slow CreateBuffer samples include 17.83 ms for a 2.31 MB structured buffer and 13.05 ms for a 22.1 MB structured buffer. DXVK 1.9.2 has a 21.06 ms CreateBuffer sample for a 32 MiB vertex buffer and a 10.14 ms sample for a 22.1 MiB structured buffer. This is bursty allocation/initial-data cost; buffer pooling or reuse is unsafe until resource mutability, initial-data identity, and lifetime are proven. Keep this as a measured target, not a speculative cache.
- PAK cache reaches ~221.8 MiB in 2.6.9 and ~211.3 MiB in 1.9.2, with no evictions. Keep PAK policy unchanged.
- The 2.6.9 session continues to report MediaCodec `setDataSourceFd failed (-10000)` on large video assets; this is separate from rendering. The 1.9.2 session also logs it.

### Texture hash hot-path optimization

The latest 1.9.2 window measured 281 texture key computations / 35.77 ms CPU (about 0.24 ms/frame); 2.6.9's final window measured 79 / 11.84 ms. `immutable_texture_key` previously finalized both fingerprints once per image row even when rows were tightly packed. The code now hashes a tightly packed subresource as one contiguous payload, retaining the same descriptor fields, row-pitch value, payload bytes, and two independent fingerprints. Padded rows still hash only meaningful row bytes, excluding padding. This changes only the in-process hash representation; it does not weaken verification or use descriptor-only matching. Commit: `f69370604974f88558b483c1f9d1e9257588eebd`. Validate next logs by comparing key ms per hashed MiB and per 150-frame window; no FPS gain is claimed before runtime validation.


The slow-buffer trace also identifies a startup allocation burst: both backends spend ~43–45 ms in a single 64 MiB default-usage vertex-buffer CreateBuffer with initial data at frame 0; 1.9.2 additionally reports a 32 MiB vertex buffer at 21.06 ms, and 2.6.9 a 32 MiB one at 22.03 ms. These are startup stalls, distinct from the later 2–18 ms scene-streaming allocations. Do not pool/reuse these DEFAULT buffers by descriptor: later UpdateSubresource/Copy operations may mutate them, and descriptor equality does not establish content or lifetime identity.


## 2027-01-02 follow-up: selectable texture-cache tiers and Vulkan multi-draw validation

- Added a launcher selector for the immutable D3D11 texture cache: 64, 128, 256, 512, 1024 or 2048 MiB. The selected value is passed through the game Activity and validated again in native startup before setting `HP_TEXTURE_CACHE_LIMIT_MB`. Invalid values fall back to 256 MiB. The diagnostic header and runtime log include the effective limit.
- The default is 256 MiB, not 1024/2048 MiB: the cache retains COM texture objects and competes with the PAK cache, Vulkan allocations, game memory and Android's shared-memory budget. Larger tiers are user-selectable but must be validated for memory pressure and LMK before recommending them.
- Updated indirect-draw stride validation in both DXVK preparation pipelines. Both explicit and inferred strides must be at least the Vulkan command structure size and 4-byte aligned; next-offset arithmetic is 64-bit. This preserves the contiguous argument-record requirement while permitting valid padded records larger than 32 bytes.
- Added backend-specific `[dxvk-multidraw]` counters at the actual indexed Vulkan indirect-command recording point. DXVK 1.9.2 counts `drawCount > 1` on its direct path; DXVK 2.6.9 counts only the branch that emits one Vulkan multi-draw command, excluding the order-sensitive barrier fallback that emits separate commands. This replaces candidate-run estimates with actual recorded multi-draw counts.
- The counters report cumulative actual Vulkan multi-draw command calls, indexed draw records and merged draw count every 4096 multi-draw commands. They are gated by Full diagnostics (`HP_DXVK_MULTIDRAW_TRACE`) so normal gameplay does not pay atomic-counter or logging overhead. They are instrumentation, not a performance claim. Compare CPU time per frame and actual command counts in matched device captures.
- No texture-cache tier above 384 MiB is recommended until a 512 MiB run is checked for peak process memory, Vulkan heap budget, Android LMK and texture-cache eviction/hit-byte changes. Do not interpret a higher cache hit ratio alone as proof of higher FPS.
