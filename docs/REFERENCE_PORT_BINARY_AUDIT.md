# Reference port binary audit and safe RE3 transfers

## Archive inventory

The supplied `lib.zip` contains 13 ELF64 AArch64 shared libraries. Twelve are Android API 29 / NDK r27c builds; `libvulkan_turnip.so` is an Android API 35 / NDK r29 build. All files are ARM64, but matching architecture alone does not make a binary ABI- or runtime-compatible with this project.

| Library | Observed role / evidence | RE3 disposition |
|---|---|---|
| `libSDL3.so` | SDL3 shared runtime; depends on Android, OpenSLES, GLES and libc. | Do not copy: RE3 builds its own SDL3 from source. |
| `libfile_redirect_hook.so` | Exports an interposed `fopen`; depends on `libhook_impl.so`. | Do not transplant binary hooks; file redirection needs RE3-specific path policy and tests. |
| `libgsl_alloc_hook.so` | Exports GSL allocation/free entry points. | Allocation ABI and allocator ownership must be matched before any port. |
| `libhook_impl.so` | Shared hook/runtime support and C++ ABI symbols. | Do not transplant: opaque implementation and dependency coupling. |
| `libhp_dxvk_192.so` | DXVK 1.9.2 mobile fork; Sarek GPU profiler, cache warm-up, async compiler and TBDR-related switches. | RE3 already builds its own 1.9.2 backend; reuse ideas only. |
| `libhp_dxvk_269.so` | DXVK 2.6.9 GPLALL; GPL pipeline library, state-cache warm-up, GPU profiler and mobile options. | RE3 already builds its own 2.6.9 backend; reuse ideas only. |
| `libhp_dxvk_321.so` | DXVK 3.2.1 Android fork; GPU profiler, cache warm-up, descriptor-buffer path and mobile TBDR options. | Not loaded: RE3 has no matching 3.2.1 source/build/WSI integration. |
| `libhp_native_vk.so` | Separate native Vulkan/D3D11 facade. Exports `nvk_SetVulkanLoader`, `nvk_SetNativeWindow`, `nvk_SetGameResolution`, `nvk_SetCacheDir`, `nvk_SetQuirks`, `nvk_PreloadToBackground`, `nvk_PreloadProgress`, `nvk_SavePipelineCache`, `nvk_GpuProfileReport`, `nvk_DumpLastFramePpm`, and D3D11/DXGI factory entry points. | Architecture reference only. It is not the DXVK backend API used by RE3. |
| `libmain.so` | Main game/runtime layer; strings show process memory/thread telemetry, stutter and thread profilers, ADPF sessions, state-cache seeding/warm-up, audio telemetry and DXVK backend selection. | Selected diagnostics and safe ideas only; this binary is coupled to a different runtime. |
| `libmain_hook.so` | Interposes `android_dlopen_ext` and `android_load_sphal_library`. | Do not copy: linker namespace bypass is security-sensitive and not needed by RE3's current driver loader. |
| `libre3_gpucheck.so` | JNI Vulkan preflight: driver load/summary, Vulkan entry-point checks, feature/extension probing, queue submission and host-visible readback. Strings show fork/alarm/waitpid isolation controls. | Clean-room subset implemented in RE3; see below. |
| `libre3_static_patch.so` | 204 exported `re7_fn_*` address-named functions plus static-JIT call helpers. | Not applied. No verified mapping to RE3's current executable/build or patch ABI. |
| `libvulkan_turnip.so` | Mesa Turnip `26.0.0-devel (git-5ac41be677)`, Android API 35 / NDK r29. | Not copied into RE3: driver packaging, linker namespace, Android API and source provenance must be reconciled first. |

The archive does not include corresponding source code, build scripts, symbol maps, or license notices for these custom libraries. Binary transplantation would be unsafe and could create redistribution or compatibility problems.

## Techniques observed

### 1. Vulkan preflight and driver fallback

The GPU checker exposes JNI entry points for probing Vulkan, loading a driver, returning a driver summary and reporting backend flags. Its strings show checks for:

- `vkGetInstanceProcAddr`, `vkCreateInstance`, physical-device enumeration and device entry points;
- queue submission, buffer allocation/binding, map/invalidate and readback;
- host-visible memory;
- timeline semaphores, descriptor indexing, scalar block layout, Vulkan memory model, robustness2 and descriptor-buffer features;
- driver-specific selection for System Vulkan, Turnip, custom Adreno, Mali/PanVK and RADV/Xclipse;
- fallback to System Vulkan when a custom driver fails or enumerates no adapter.

RE3 already had a driver loader and basic adapter probe. The new `android/native/vk_preflight.cpp` adds a separate, one-shot capability report before DXVK initialization:

- Vulkan device name, vendor/device IDs, API/driver versions;
- queue-family availability and memory-type counts;
- presence of timeline semaphore, descriptor indexing, robustness2, graphics pipeline library, dynamic rendering and memory-budget extensions;
- `VK_KHR_maintenance5`, `VK_EXT_descriptor_buffer` and the descriptorBuffer feature bit;
- a DXVK 3.2.1 capability *candidate* when Vulkan 1.3, maintenance5, descriptor_buffer and the feature bit are present.

The last check is only a compatibility gate, not proof that DXVK 3.2.1 can run in RE3. Its backend remains unintegrated.

By default the probe only enumerates capabilities; it does not create a logical device or issue GPU work. The reference checker isolates its submit test in a child process. RE3 does not copy that fork-based mechanism into the multithreaded Android game process. An explicit in-process 64-byte fill/submit/fence/readback test exists behind `RE2_VK_PREFLIGHT_SUBMIT=1`, but is opt-in because a broken driver can block inside `vkQueueSubmit` before a fence timeout is observable. Missing optional capabilities never reject a driver or block launch. Set `RE2_VK_PREFLIGHT=0` to disable the capability report.

### 2. Memory and thread telemetry

The reference runtime contains `[sys]`, `[mem-watch]`, `[mem-smaps]` and thread-sampling output. RE3 now has an opt-in background watcher that samples:

- process `VmRSS`, `VmSwap`, thread count;
- `smaps_rollup` PSS, anonymous/file/shared PSS and swap;
- system `MemAvailable`.

Enable it with `RE2_MEM_WATCH_MS=5000` (valid range 1000–60000). It runs on a detached diagnostics thread, not the render thread, and is disabled by default. This does not claim to report KGSL/driver VRAM; those values need a separately validated driver-specific source.

### 3. DXVK workload profiling

The archive contains GPU profiler implementations for 1.9.2, 2.6.9 and 3.2.1. Strings in 3.2.1 show `[gpu-prof-321]` render-pass/attachment/draw/dispatch counters averaged over 150 frames. The main runtime also contains CPU thread, main-thread, wait and stutter profiling.

RE3 already has a launcher GPU-profile control and backend-specific instrumentation for its pinned 1.9.2 and 2.6.9 builds. The uploaded profiler format is not copied blindly: the 3.2.1 counters are not interchangeable with the existing backends. Keep profiling off during normal play.

### 4. Cache warm-up and cache separation

The reference runtime logs background DXVK state-cache pre-warming, progress, timeout and user skip; it can seed one backend's cache from a selected source. It also has distinct native Vulkan cache paths and an `nvp_spv` shader-pack directory.

RE3 already keeps Mesa, DXVK 1.9.2 and DXVK 2.6.9 cache namespaces separate and preserves real runtime-generated caches. The reference warm-up implementation is not transplanted because its pipeline enumeration, cache format and source/destination compatibility are not established for RE3. Do not merge `.nvsp`, DXVK state-cache and Vulkan pipeline-cache files into one store.

### 5. Native Vulkan facade and NVK tuning

The `libhp_native_vk.so` exports a separate facade and exposes many `NVK_*` controls: async/synchronous submit, compiler threads, frames in flight, descriptor buffer, push descriptors, pipeline cache, SPIR-V/graph dumps, TBDR-safe mode, validation and profiling. It also contains graph-dump and `nvp_spv` shader-pack strings.

These settings belong to that native Vulkan backend, not to stock DXVK. Setting `NVK_*` variables in RE3 would not enable those features. The native facade is not substituted for RE3's existing DXVK host API.

### 6. Runtime hooks and static patches

File redirection, GSL allocation hooks and Android linker hooks are interposed libraries with shared implementation dependencies. They are not copied. The static patch library's address-named functions have no verified symbol map against the RE3 executable and are not applied. No game code or unknown binary patch is introduced by this audit.

## Source audit: Snap888/project-biohazard

The source repository was inspected in addition to the previously supplied binary archive. Its relevant Android/DXVK techniques were compared against this branch rather than copied wholesale.

Already present in RE3 before this transfer:
- Persistent Vulkan pipeline caches for DXVK 1.9.2 and 2.6.9, with backend-specific namespaces and atomic temporary-file replacement.
- DXVK 2.6.9 allocator import locking for image and buffer resources.
- Android WSI surface-generation tracking, VK_SUBOPTIMAL_KHR handling, swapchain image-count control and optional WSI timing traces.
- Android frame-pacing callback plumbing for ADPF in the DXGI Present path.
- Mesa shader-cache separation, process memory telemetry and Vulkan preflight.

Newly transferred from the reference design:
- Save the active DXVK pipeline cache on SDL_EVENT_WILL_ENTER_BACKGROUND, after the WSI present gate is closed. The ANativeWindow/VkSurface remains attached because RE3's Activity hand-off path intentionally retains it.
- Request Android bionic M_PURGE heap reclamation on background transitions only. This is guarded by #ifdef M_PURGE; unsupported NDK/runtime combinations log that the operation was skipped.

Not transplanted:
- Reference binary hooks, alternate native Vulkan facade, static patch blobs and opaque Turnip binaries.
- Surface detachment on background: RE3 deliberately retains its surface to avoid invalidating Vulkan WSI during launcher/game Activity hand-off.
- Haptic and pointer-capture UI changes: not required for the current RE3 graphics/cache task.

The reference project's persistent cache, allocator and WSI fixes were already represented in RE3's source preparation scripts; the transfer therefore focused on the missing lifecycle integration and safe Android heap reclamation. No default graphics settings, cache formats, driver selection policy or user-facing localization were changed.
## Files changed in RE3

- `android/native/vk_preflight.cpp`: one-shot Vulkan capability diagnostics, DXVK 3.2.1 capability candidate check and opt-in process memory watcher.
- `android/native/android_main.c`: runs capability preflight after Vulkan driver selection and starts the memory watcher after the DXVK backend is loaded.
- `android/native/CMakeLists.txt`: compiles the preflight/telemetry source into the native runtime.

No binary from the uploaded archive is copied into the APK. Russian and English launcher localization is unchanged because no new user-facing setting was added; diagnostics are controlled through runtime environment variables.

## Validation still required

- GitHub Actions must compile the new C++ source and produce a fresh APK for the latest branch head.
- On-device logs must confirm the selected driver, Vulkan capabilities and preflight result.
- Run identical cold/warm scenes for both DXVK backends and compare frame-time percentiles, memory snapshots and shader-compilation stalls.
- The opt-in queue-submit test should only be enabled for a controlled diagnostic run. A successful capability report alone does not establish GPU correctness or performance.
