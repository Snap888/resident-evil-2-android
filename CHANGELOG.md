## Vulkan / DXVK 2.6.9
- Add an opt-in WSI transform A/B switch (`RE2_DXVK_PRETRANSFORM=current`) for device testing. Identity remains the default; currentTransform is never forced because the game renderer has no verified rotation compensation for viewport/scissor and shader coordinates.
- Extend Android WSI capability telemetry to report `VK_QCOM_render_pass_transform` support. This is diagnostic-only: no transform is forced until the renderer can correctly rotate render coordinates, viewport/scissor state, and shader coordinate semantics.

- PAK cache reuse: add a bounded probationary LRU for first-touch reads up to 64 KiB; a real second read is now served from RAM and promotes the block into the protected hot tier. Larger blocks keep repeat-before-admit behavior, avoiding pinning one-pass streaming data. Log probationary admissions separately; retain the 64 MiB hot and 256 MiB total limits.
## DXVK GPLALL 2.6.9 runtime profile

- Apply the validated DXVK 2.6.9 settings through `DXVK_CONFIG` at game startup; the 1.9.2 backend is not given GPLALL-only options.
- Keep MSAA disabled, relaxed UAV barriers disabled, mapped-memory zeroing disabled, GPL in Auto mode, GPL async cache enabled, and GPL compiler threads at two.
- Tie `dxgi.maxFrameLatency` to the launcher's existing frame-latency setting so the runtime config and Android pacing control cannot drift apart.
- Preserve the port's separate `DXVK_ASYNC` switch and its two-worker asynchronous pipeline compiler.
- Do not force `d3d11.cachedDynamicResources=vi` or `dxvk.minSwapchainLatency`: the former can regress GPU-bound workloads; the latter cannot reduce the Android surface's required minimum image count in the current patched presenter.

## Unreleased

- Android Vulkan performance profile: select FIFO instead of forcing MAILBOX. The runtime's single monotonic frame pacer remains authoritative; MAILBOX stays available as an explicit A/B option. This avoids assuming that a replacement-frame queue is faster on Android when the surface already reports a high minimum image count.
- PAK cache admission tuning: expanded the bounded ghost history to four ways per hash bucket so interleaved files/blocks are less likely to overwrite a block's second-read evidence; expanded hot-tier eligibility from 128 KiB to 256 KiB while retaining the 64 MiB pinned-hot budget and 256 MiB total cap. No payload-cache limit increase.
- Frame-latency control: added a localized launcher selector for 1–4 DXVK frames in flight (default 2), passed through `RE2_DXVK_FRAME_LATENCY` to both DXVK backends. This enables controlled latency/throughput A/B tests without changing the existing default.
- Diagnostics localization: corrected GPU timestamp labels and help text; DXVK 2.6.9 timestamp queries are available when GPU profiling is enabled, while Present remains a separate CPU/WSI measurement.
- Vulkan WSI audit: log the Android surface's supported present modes and formats at surface creation, plus the exact DXVK 2.6.9 swapchain extent, format, color space, present mode, preTransform, composite alpha and usage. These startup-only diagnostics isolate persistent `VK_SUBOPTIMAL_KHR` and presentation-path behavior without changing driver capabilities or adding work to each frame.
- Vulkan diagnostics correction: emit swapchain fields only after `VkSwapchainCreateInfoKHR` has been populated. Earlier diagnostic output sampled the structure immediately after only `minImageCount` was assigned and therefore printed zero/default values; it must not be used to infer the selected mode or transform.
- In-game overlay: replaced the standalone Pad toggle with a compact menu containing Pad visibility and confirmed Exit. Exit queues SDL_QUIT so the native shutdown path flushes Lazy-JIT and DXVK Vulkan pipeline caches before process termination; menu labels and confirmation are localized in EN/RU/DE.
- Frame pacing: reduced the default 60 FPS spin tail from 150 µs to 40 µs and made the absolute sleep retry EINTR with a deadline fallback. Explicit `HP_PACER_SPIN_US` overrides remain available.
- Diagnostics: when WSI tracing is enabled, the frame profiler now records render-thread CPU time and estimated non-CPU wait time alongside frame/present percentiles, helping separate CPU-bound frames from GPU/WSI stalls.
- Mobile graphics policy: pass the physical panel resolution independently from the capped render surface. On Adreno 7xx devices with a 1920px+ panel, RE Engine temporal interlacing can now activate at 720p render mode too; `HP_RE2_INTERLACED` and `HP_RE2_MOBILE_PERF=0` remain available for A/B and compatibility fallback.


- Split the PAK block cache into a 64 MiB non-evicting hot tier and a 192 MiB ordinary LRU tier (256 MiB total). Repeated blocks up to 128 KiB are pinned until their PAK file generation changes; streaming blocks cannot evict pinned entries. Admission remains limited to 256 KiB, and if pinned data prevents a safe admission the new block is skipped. The immutable D3D11 texture reuse cache remains capped at 2048 MiB for both DXVK backends; this is a configured upper bound, not a guaranteed allocation.
- Added PAK cache byte-hit/miss, store/eviction-byte and request-size histogram telemetry to guide admission tuning without blindly increasing RAM use.
- Retained Android WSI surface capability diagnostics (`currentTransform` and supported transforms). The public NDK 27 header does not expose the VNDK-only transform-hint query; `VK_SUBOPTIMAL_KHR` root cause therefore remains unconfirmed until the actual swapchain `preTransform` and platform transform hint can be captured safely.

- Added an optional DXVK 2.6.9 GPLALL ARM64 backend, selectable in the launcher; DXVK Native 1.9.2 remains the default and fallback.
- Built both DXVK versions as isolated shared plugins and separated the 2.6.9 state/pipeline cache under `user/dxvk269_cache`.
- Added Russian, English, and German launcher labels for backend selection.

# Changelog

## 0.3.13 (Texture Cache & Mesa Profiling)
- Tuned the PAK block cache to 32 MiB based on the low 2.4–3.9% hit rates observed on removable-direct game storage (superseded by the 96 MiB Unreleased working-set expansion).
- Made the D3D11 immutable texture reuse cache budget backend-adaptive: 2048 MiB for both DXVK 1.9.2 (about 3.0% previously observed hits) and DXVK 2.6.9 (about 15.5% previously observed hits). Switched texture LRU promotion/eviction to constant-time list operations, added eviction counters and guarded mip/array subresource-count overflow.
- Capped Mesa on-disk shader cache at 4 GiB and enabled Mesa shader-cache statistics for subsequent runs. DXVK 1.9.2/2.6.9 pipeline caches remain profile-isolated.
- CPU decoded-texture caching, persistent texture payload caching, and texture prewarm are not enabled: current D3D11 hook receives already-prepared source bytes only at CreateTexture2D, so a generic persistent/prewarm layer would duplicate data without avoiding the game's asset decode. Existing asynchronous PAK reads/readahead remain separate.
- Bumped Android APK version to 0.3.13 (versionCode 23).

## 0.3.11 (PAK I/O & Memory Cache)
- Removed the full-file PAK disk-cache worker from the game launch path. Archives are never scanned or copied in the background, regardless of legacy environment settings; the game reads original PAK files directly. On startup, safely removes regular files from the obsolete private `user/pak_disk_cache/` directory left by older versions.
- Reduced the bounded PAK read-block cache from 128 MiB to 64 MiB and the immutable D3D11 texture reuse cache from 256 MiB to 128 MiB to reduce memory pressure alongside DXVK.
- Kept cache hit/miss/admission/eviction telemetry for on-device A/B measurement. Swapchain dimension and VK_SUBOPTIMAL_KHR behavior remain a separate validation target; no unverified WSI behavior change is claimed.
- Bumped Android APK version to 0.3.11 (versionCode 21).

## 0.3.10 (Storage Import & PAK Cache Update)
- SAF game-folder selection now falls back to app-private import for arbitrary document providers and folders where Android does not expose a usable native path.
- Import validation rejects empty/unreadable boot-critical files, refreshes the executable and main PAK even when an old file has the same size, fsyncs completed copies and verifies resulting lengths.
- Reduced the PAK RAM block-cache ceiling from 512 MiB to 128 MiB and disabled redundant full-file PAK disk copies by default; disk duplication is opt-in for controlled tests only.
- Bumped Android APK version to 0.3.10 (versionCode 20).

## [Unreleased]

### Fixed
- Honor `HP_TEXTURE_CACHE=0` as a real runtime-cache bypass, avoiding descriptor/data hashing and cache lookups when disabled.
- Release evicted D3D11 texture references after dropping the texture-cache mutex, preventing COM/DXVK destruction work from running under the cache lock.
- Skip symbolic links during graphics-cache quota traversal so cleanup cannot follow a cache link outside the app-owned cache roots.

- Performance: reduce Android DXGI frame-pacer CPU burn for both DXVK backends. The 30 FPS path now uses an absolute monotonic sleep with no busy-spin tail; 48/60 FPS keeps a short 150 µs wake-up guard (tunable with `HP_PACER_SPIN_US=0..500`) to balance CPU residency and deadline jitter.


- Performance: default DXVK/DXGI maximum frame latency to two queued frames on mobile, reducing render-ahead/input latency while retaining the larger internal command-buffer pool required by Adreno render-pass splitting.

- Performance: enable RE Engine temporal interlaced rendering and FSR Ultra Quality by default for high-resolution Adreno 7xx sessions (including Adreno 740), reducing deferred-rendering workload; can be disabled with `HP_RE2_MOBILE_PERF=0` or overridden with `HP_RE2_INTERLACED`.
- Media Foundation video prebuffer fix: replaced the immediate-EOS `IMFSourceReader` stub with a functional clean-room reader that returns 16 valid black NV12 prebuffer frames and timestamped silent PCM samples before EOS, satisfying RE Engine's cutscene initialization gate.
- Added Android Media NDK extraction/decoding when the supplied byte stream contains a supported video, with safe NV12 repacking, stream timestamps, seeking/flush handling, and fallback to synthetic frames if decoding is unavailable.
- Linked Android `mediandk` and added diagnostics for source buffering, decoder initialization, first delivered frame, and EOS.

## 0.3.5 (Thermal & Power Efficiency Update · 4-Core 30 FPS Cap · Adaptive Yield Backoff · Zero-Spin 30 FPS Pacer)
- **Mobile Thermal CPU Cap for All-Big Oryon & Flagship SoCs (`runtime/src/k32_misc.c`):**
  - On all-big 8-core SoCs where every core exceeds 50% capacity (e.g. **Snapdragon 8 Elite / 8 Elite Gen 5** Oryon) and on big.LITTLE SoCs with `> 4` perf cores (SD 8 Gen 2/3), `w64_reported_cpus()` now caps reported CPUs to **`4` at 30 FPS** (and **`6` at 60 FPS**), preventing RE Engine from spawning 8 full-clock job workers and driving sustained all-core thermal boost. (`W64_MAX_CPUS` still overrides manually.)
- **Adaptive Idle Backoff for `Sleep(0)` / `SleepEx(0)` / `SwitchToThread()` & Leaner Wait Spins (`runtime/src/k32_sync.c`):**
  - Replaced raw `sched_yield()` busy-spin loops (which return in `< 1 µs` on Linux/Android and keep cores pinned at max boost clocks) with a per-thread adaptive backoff: first 4 consecutive yields remain zero-latency `sched_yield()`, then escalate to `100–300 µs` `nanosleep()` so Android EAS drops CPU frequencies and enters idle C-states cleanly.
  - Reduced pre-futex userspace spin counts in `sem_wait_fast()` / `event_wait_fast()` (`512/256 → 64/32`) at 30 FPS.
- **Zero-Spin 30 FPS Frame Pacer, 60 Hz Display Hint & Lean DXVK Threads (`gfx/hp_d3d11.cpp`, `Re2Activity.java`, `android_main.c`):**
  - Eliminated the `400 µs` per-frame `mono_ns()` busy-spin tail at `<= 30 FPS` (pure `clock_nanosleep(TIMER_ABSTIME)`) and trimmed the 60 FPS tail to `150 µs`.
  - Request `preferredRefreshRate = 60f` (exact 2× integer divider) when `fpsCap <= 30` so 120 Hz OLED phones do not reject `30 Hz` and fall back to 120 Hz.
  - Configured `dxvk.numCompilerThreads = 2` and `dxgi.maxFrameLatency = 2` at 30 FPS (`3` / `3` at 60 FPS) instead of spawning 6–8 DXVK compiler threads on 8-core SoCs.
- **Hardware-Verified Before/After on Galaxy Tab S8 Ultra (Snapdragon 8 Gen 1 · 1080p Balanced · 30 FPS):**
  - Big Gold core clocks dropped **`2496 / 2496 / 2419 MHz → 1440 / 1209 / 1440 MHz` (`-42%` to `-52%`)**, background worker peak dropped **`76.9% → 15.6%`**, main render thread CPU time dropped **`-23%`** (`10.15 s → 7.82 s`), while holding smooth `29.5–30.0 fps` with `0/1000` AAudio underruns.

## 0.3.4 (117–119 MB `re2.exe` Locale Crash Fix · XAudio2.9 Wwise Callbacks · Right Analog Stick · First-Boot JIT Progress)
- **Fixed `v0.3.3` Startup Crash on ~117–119 MB DX11 Non-RT `re2.exe` Builds (`runtime/src/ue5_compat.c`, Issues `#2`, `#4`, `#5`, `#8`, `#9`, `#11`, `#13`, `#15`):**
  - Fixed `msvcp_ret_sret_loc_()` to populate **both** `sr + 0x00` and `sr + 0x08` (`std::locale::_Ptr` in MSVC x64 ABI), eliminating the `SIGSEGV (addr=0x30e800000002d9)` crash at `??Bid@locale@std@@QEAA_KXZ` (`rip 0x1400481e8`).
  - Properly initialized `g_msvcp_locimp` (`vtable`, `_Refs=1`, 32-entry `_Facetvec`, `_Facetcount=32`), `g_msvcp_facet` (`vtable` with dtor/`_Incref`/`_Decref`), and 16-byte `g_msvcp_locale_obj[2]` for `_Ploc`/`_Plocale`.
  - Exported `MSVCP140.dll!?_Getfacet@locale@std@@QEBAPEBVfacet@12@_K@Z` and `MSVCP140.dll!?get@?$basic_istream@DU?$char_traits@D@std@@@std@@QEAAHXZ`.
- **XAudio2.9 Wwise Engine & Voice Processing-Pass Callbacks (`runtime/src/xaudio2.c`, Issue `#13`):**
  - Implemented real `IXAudio2::RegisterForCallbacks` / `UnregisterForCallbacks` and invoked `OnProcessingPassStart`/`End` + `OnVoiceProcessingPassStart`/`End` on each audio quantum (outside the mixer mutex with live-callback guards) so Wwise on the 117 MB `re2.exe` receives processing-pass ticks instead of resetting `XAudio2Create` in a silent loop.
- **Dedicated Right Analog Stick on Touch Pad (`PadView.java`, Issue `#10`):**
  - Added a visible Right Analog Stick driving XInput `rx`/`ry` camera look cleanly between the D-Pad and face buttons (mirroring `LS`/`RS`), while keeping free touch-drag camera look and quick menu taps on empty screen space.
- **Live First-Boot JIT Progress Overlay (`Re2Activity.java`, `android_main.c`, `hp_d3d11.cpp`, `strings.xml`, `values-de/strings.xml`, Issues `#12`, `#16`):**
  - Added a non-blocking bilingual EN/DE boot indicator displaying live compiled/cached JIT function counts during cold first-boot compilation and auto-hiding immediately upon the first Vulkan `Present`, so users no longer mistake cold JIT compilation for an infinite black screen.
- **CI Build Fixes (`tools/fetch_deps.sh`, `.github/workflows/build-lazy-apk.yml`, Issue `#13`):**
  - Auto-fetch `third_party/stb/stb_vorbis.c` in `tools/fetch_deps.sh` and removed duplicate host-side `SHA256SUMS.txt` overwrite in GitHub Actions.

## 0.3.3 (Startup Crash Fix for Classic ~119 MB DX11 Non-RT `re2.exe` Builds · Wide-Char `MSVCP140.dll` iostreams)
- **Complete Wide-Char (`wchar_t`) `MSVCP140.dll` iostream / streambuf / ios / ctype / codecvt Suite (`runtime/src/ue5_compat.c`):**
  - Fixed immediate startup `SIGSEGV (addr=0x4)` affecting ~119 MB `dx11_non-rt` `re2.exe` builds (`0x7777000` / `0x7731000`, GitHub Issues `#2`–`#7` across Adreno 6xx/7xx/8xx and Mali GPUs).
  - Implemented ~95 compiler-verified MSVC x64 `wchar_t` (`_W`) exports (`basic_ios<wchar_t>`, `basic_streambuf<wchar_t>`, `basic_ostream<wchar_t>`, `basic_istream<wchar_t>`, `basic_iostream<wchar_t>`, `ctype<wchar_t>`, `codecvt<wchar_t, char, _Mbstatet>`) plus standard stream data imports (`wcout`/`wcerr`/`wclog`/`wcin`/`cout`/`clog`/`cin`, `ctype<wchar_t>::id`, vtables/vbtables).
  - Added exact MSVC x64 `_MostDerived != 0` virtual-base `vbptr` + `basic_ios` vtable initialization in `basic_ostream`, `basic_istream`, and `basic_iostream` constructors (`{0, 8}` / `{0, 16}` / `{0, 24}`), preventing null-`vbptr` dereferences when constructing standalone stack streams.

## 0.3.2 (1080p Balanced @ 30 fps on Galaxy Tab S8 Ultra · DXVK TBDR & RP-Safe Flush · Zero-Syscall `_setjmp`/`_longjmp`)
- **Zero-Syscall `_setjmp`/`_longjmp` & Waiter-Tracked `WakeByAddress` (`runtime/src/w64_jit.c`, `runtime/include/eh64.h`, `eh64.c`, `k32_sync.c`):** On Android Bionic, standard `setjmp()`/`longjmp()` follows BSD semantics (`sigsetjmp(buf, 1)`), executing a `SYS_rt_sigprocmask` kernel syscall on every C++ EH function entry and every RE Engine `longjmp` fiber switch. Switching all JIT/EH/thread paths to POSIX `_setjmp`/`_longjmp` and adding a 64-bucket waiter hash table to `WakeByAddressSingle`/`All` slashed kernel `sys` CPU by **`-79%`** (`224% → 145%`, `-42%` to `-73%` `stime` per worker thread) and tripled idle CPU headroom (`86% → 248%`), lifting sustained 1080p Balanced gameplay from `25.3–27.0 fps` to **`29.7–30.0 fps`**.
- **DXVK TBDR Fullscreen `LOAD_OP_DONT_CARE`, Selective Deferred Clears & Render-Pass-Aware Implicit Flush (`gfx/dxvk/prepare.py`):**
  - Fixed `m_hpFsOpaqueHint` (now checks fresh-framebuffer state before `updateFramebuffer()`, hooks both `draw()` and `drawIndexed()` with 0 vertex bindings, allows `VK_COMPARE_OP_ALWAYS`, and matches `colorWriteMask` against each `VkFormat`'s actual channel mask), increasing skipped color GMEM loads (`optLc`) from `1 → 14–15` per frame.
  - Added selective `hpFlushDeferredClearsForImage()` so compute dispatches, SRV binds, and depth prepasses no longer flush unrelated G-buffer MRT clears into standalone 0-draw RAM-write passes (`clrS: 6 → 0`, `clrM: 3 → 7`).
  - Added Render-Pass-Aware Implicit Flush (`HP_DXVK_RP_SAFE_FLUSH=1`, default ON on Android): timer-driven `FlushImplicit()` never splits an active render pass (consolidating all 527 4-MRT G-buffer draws into 1 pass and all 269 shadow draws into 1 pass) and submits immediately at the natural pass boundary (`rps: 88 → 51–62`, `loadC: 64 → 29–36`, `loadD: 46 → 19–25`, keeping `gpu_busy = 95–99%` with zero starvation).
  - Expanded `VK_ATTACHMENT_STORE_OP_NONE_QCOM` to cover single-aspect read-only depth/stencil layouts and rate-limited `D3D11: CopyImage: Incompatible texel size` FUSE logging (`runtime.log` `1+ MB → 25 KB`).
- **1080p Resolution Option, 16:10 Exact Modes, Mesa Cache & Mobile Balanced Defaults (`runtime/src/user32.c`, `android_main.c`, `Re2Activity.java`, `Launcher.java`, `strings.xml`, `values-de/strings.xml`):**
  - Added **`1080p` (`1920 px`)** launcher resolution (`540p | 720p | 900p | 1080p | Native`), added exact `1600×1000` (16:10 900p) mode to `g_modes`, rounded surface height to multiples of 4 (`1600×1000` / `1920×1200` on 16:10), and configured `MESA_SHADER_CACHE_DIR` / `XDG_CACHE_HOME` on internal app cache (`getCacheDir()/mesa_cache`, included in Clear Cache).
  - Upgraded `seed_re2_config()` (`.cfg_re2_v7`) and `<= 8 GB` RAM defaults from `720p Low` to **`1080p Balanced` (`>= 2400 px` displays like Tab S8 Ultra) / `900p Balanced` (`>= 1600 px`) · 30 FPS**: High 1 GB textures, 8× AF, SSAO, Low Volumetrics, Bloom, TAA, 512px Shadows + Shadow Cache, Lens Distortion Off (sharper + faster), Interlaced + resolution-scaled FSR (`UQ @ <=720p`, `Quality @ 900p`, `Balanced @ 1080p+`). `>= 12 GB` flagships (Odin 3) remain untouched at full Progressive 60 FPS.
- **Hardware-Verified on Samsung Galaxy Tab S8 Ultra (`SM-X900` · Snapdragon 8 Gen 1 · Adreno 730 · 8 GB RAM · Android 16):**
  - **1080p (`1920×1200` → `1920×1080`) Balanced · 30 FPS (New Out-of-the-Box Default, Auto Mesa Turnip 26):** **`30.0 → 30.0 → 30.0 → 29.2 → 28.1 → 29.7 fps`** across a 2+ minute live MIZOIL flashlight gameplay soak with camera panning & movement (`68%` GPU busy @ `734 MHz`, `3.68 GB` PSS / `3.02 GB` RSS, `0/1000` AAudio short blocks, `25 KB` runtime log, razor-sharp 1080p output).
  - **900p (`1600×1000` → `1600×900`) Balanced · 30 FPS:** `span = 31.4 ms` (`29.2–30.0 fps` even under sustained `599–640 MHz` thermal clamp; `-41%` GPU frame time vs `v0.3.1`'s `53.35 ms` / `18.8 fps` baseline).

## 0.3.1 (Locked 30 fps on Galaxy Tab S8 Ultra / Adreno 730 · Mesa Turnip 26 Fix · Thermal & Sync Overhaul)
- **Bundled Mesa Turnip 26 ELF Preservation (`android/app/build.gradle.kts`):** Added `keepDebugSymbols += "**/libvulkan_turnip.so"` so AGP's `llvm-strip` no longer corrupts `patchelf`'s `.dynstr` `PT_LOAD` offset alignment (which previously broke `dlopen` on Android 15/16 and caused silent fallback to stock drivers).
- **Auto-Turnip on Legacy-Vulkan Adreno 7xx (`android/native/vk_driver.cpp`, `strings.xml`, `values-de/strings.xml`):** Auto driver mode now also selects bundled Mesa Turnip (`25.99.99`, Vulkan `1.4.335`) on Adreno 7xx devices whose stock driver ships Vulkan `< 1.3` (e.g. Samsung Galaxy Tab S8 / S8+ / S8 Ultra / S22 Adreno 730 on Qualcomm `512.615.98` Vulkan `1.1.128`, eliminating severe green-bloom and doubled-image post-process corruption while saving ~400 MB PSS). Adreno 7xx `>= 1.3`, Adreno 8xx (Odin 3), and Mali/Immortalis/Xclipse stay on System Vulkan.
- **Big.LITTLE Performance-Core Reporting & Lock-Free Win32 Sync (`runtime/src/k32_misc.c`, `win_extra.c`, `k32_sync.c`):** Added `w64_reported_cpus()` (reports performance cores `>= 50%` `cpu_capacity` on heterogeneous big.LITTLE SoCs — `4/8` on Snapdragon 8 Gen 1 while keeping all `8/8` Oryon cores on Snapdragon 8 Elite — cutting RE Engine worker thrashing and kernel `sys` CPU by ~65% from `273% → 96%`). Replaced mutex+condvar `H_EVENT` and `PTHREAD_MUTEX_RECURSIVE` `CRITICAL_SECTION` with lock-free atomic + Linux `FUTEX_PRIVATE` implementations with short userspace spins.
- **DXVK Mobile TBDR & Shader Optimizations (`gfx/dxvk/prepare.py`):** Enabled `VK_QCOM_render_pass_store_ops` / `VK_EXT_load_store_op_none` (`VK_ATTACHMENT_STORE_OP_NONE` on read-only depth), opaque fullscreen `LOAD_OP_DONT_CARE` (`HasDiscard`-checked), subpass dependency narrowing (`HP_DXVK_RP_OPT=2`), Android default `NO_ROBUST` (keeping `nullDescriptor`) + `NO_INVPOS`, and opt-in `HP_GPU_PROF=1` hardware Vulkan timestamp profiler.
- **Single-Source Precision FPS Pacer & 8 GB RAM Defaults (`gfx/hp_d3d11.cpp`, `android_main.c`, `re2_compat.c`, `Launcher.java`):** Added monotonic `clock_nanosleep` frame pacer in `hp_native_present()` (with `PCFrame_Rate=2` Variable in `re2_config.ini` to avoid double-limiting and prevent 150–340 fps menu thermal runaway on 120 Hz `MAILBOX` displays). On `<= 9 GiB` RAM devices, caps reported VRAM at `3072 MiB`, uses lean `0.5–2 GB` texture pools, enables RE Engine native temporal **Interlaced** reconstruction by default on the **Low** preset, and pre-selects `Low · 720p · 30 FPS` out of the box (12+ GB flagships keep `Balanced · 60 FPS`).
- **Hardware-Verified on Samsung Galaxy Tab S8 Ultra (`SM-X900` · Snapdragon 8 Gen 1 · Adreno 730 · 8 GB RAM · Android 16):**
  - **720p (`1280×800`) Low · Interlaced · 30 FPS (Out-of-the-Box Default, Auto Mesa Turnip 26):** **Locked `30.0 fps`** across **1,200 consecutive frames** in 2+ min continuous Gas Station gameplay (`p50 33.3 ms / p95 33.6 ms / p99 33.7–34.3 ms / max 33.9–35.0 ms`, `0` frames `> 45 ms`), `thermal_pwrlevel = 0` (`599–791 MHz @ 75–77%` GPU, even holding `30.0 fps` under worst-case `492 MHz` clamp), `3.48 GB` PSS (`2.90 GB` RSS), `0/1000` AAudio underruns.

## 0.3.0 (60 fps Balanced & High Graphics Optimization · `re2jit-v4`)
- **ARM64 Lazy JIT v4 (`jit/src/`, `re2jit-v4`):** Full live `XMM0–XMM15` NEON register allocation & vectorized SSE/SSE2/SSSE3/SSE4.1 lowering (`shuffle`, `swizzle`, `vhigh_bits`, `bitselect`, saturating ops), inline `LOCK`/atomic RMW/CAS, fused `(CMP|TEST)+(Jcc|CMOVcc|SETcc)`, runtime ARM64 capability detection (LSE/FP16/DotProd), read-only PE section tracking (`ro_ranges`), cold-block hints, per-thread 1024-entry L1 `CodeTable` cache, automatic cleanup of `re2jit-v1..v3` caches, and 5 passing Rust JIT unit tests (`cargo test`).
- **DXVK TBDR & Runtime Fast Paths (`android_main.c`, `gfx/hp_d3d11.cpp`, `native_call.c`, `k32_sync.c`):** Disabled mid-frame `HP_DXVK_IMPLICIT_FLUSH=0` (eliminating TBDR render-pass splits on Adreno/Mali), tuned `dxgi.maxFrameLatency = 3`, expanded zero-copy `ctx_fast[]` with 37 additional hot `ID3D11DeviceContext`/`ID3D11DeviceContext1` methods, and replaced mutex+condvar SRW locks with lock-free atomic+futex SRW locks.
- **Per-Thread Win32 Message Queues (`user32.c`, `hat_win32.c`):** Implemented real 4096-entry thread-targeted `PostThreadMessageW`/`GetMessageW`/`PeekMessageW` queues with condvar microsecond wakeup, fixing RE Engine `0x8010` async I/O deadlocks on `Continue` (`NOW 0%`) and eliminating 100%-CPU background thread spin that thermally throttled the SoC.
- **Real Win32 INI & 8 GB VRAM Reporting (`ue5_compat.c`, `re2_compat.c`, `win_more.c`, `gfx/dxvk/prepare.py`):** Implemented thread-safe `GetPrivateProfileStringW`/`GetPrivateProfileIntW`/`WritePrivateProfileStringW` (with `game_overlay/` write redirection and `DirectX11` guard) so Launcher graphics/resolution settings actually take effect; added `SetupDi*` (`GUID_DISPLAY_DEVICE_ARRIVAL`) + `D3DKMT*` VRAM queries and Adreno `VK_EXT_memory_budget == 0` UMA fallback (`3.35 GB / 8.00 GB` reported cleanly instead of red `0.00 GB`).
- **Graphics Presets & Launcher (`android_main.c`, `Launcher.java`, `strings.xml`, `values-de/strings.xml`):** Rewrote `seed_re2_config()` (`.cfg_re2_v3`) using verified RE Engine DX11 keys & `PCWindowMode=2` (`Borderless Window`), switched default preset to **Balanced** (`3 GB` High textures, `8× AF`, High Mesh/Shadows, HBAO+, Low Volumetrics, SSR, SSSS, Contact Shadows, FXAA+TAA, FSR UQ), upgraded **Low** (`1 GB` crisp textures) and **High** (`4 GB` textures, `16× AF`, Max Mesh/Shadows, Mid Volumetrics, Native 100%).
- **Hardware-Verified Benchmarks on AYN Odin3 (Snapdragon 8 Elite · Adreno 830 · Android 15):**
  - **720p Low**: `59.7–59.8 fps` (`p50 16.5 ms`, `59%` GPU busy, `thermal=0`, `0/1000` audio underruns)
  - **720p Balanced (Default)**: `58.9–59.6 fps` Gas Station exterior (`78%` GPU) & `59.6–59.8 fps` MIZOIL flashlight interior (`p99 19.8 ms`, `75%` GPU, `thermal=0`)
  - **900p Balanced (`1600×896`)**: `55.6–56.4 fps` (`p50 17.7 ms`, `p99 19.0 ms`, `150/150` frames `< 20 ms`)
  - **720p High (Native 100%, 4 GB tex)**: `50.3–50.5 fps` (`p50 19.8 ms`, `p99 20.5 ms`, `99%` GPU @ `1100 MHz`, `thermal=0`)
  - Verified cold-restart `Continue` (`< 10 s`) and clean in-game Exit → Launcher → Relaunch without Force-Stop.

## 0.2.1 (Android ARM64 Playable 3D Release Candidate)
- **Visible Save Filenames (`runtime/src/steam.c`):** Strip leading `.` / `/` / `\` in `steam_save_path()` so offline saves appear visibly in `Android/media/ch.plum.re2recomp/saves/` (`win64_save_data000.bin` instead of hidden dotfiles) and enumerate cleanly via `GetFileCount` / `GetFileNameAndSize`.
- **Isolated `:game` Process (`AndroidManifest.xml`, `Launcher.java`, `Re2Activity.java`):** Run `Re2Activity` in `android:process=":game"` passing settings via `Intent` extras and applying `preferredRefreshRate`, guaranteeing clean native teardown and relaunch without Force-Stop.

## 0.2.0 (Verified Live 3D Gas Station Gameplay on AYN Odin3 / Adreno 830)
- **ARM64 x86-TSO Default ON (`jit/src/lower.rs`, `jit/src/cache.rs`, `re2jit-v3`):** Enabled acquire/release ordering by default on `aarch64` (`SE64_JIT_STRICT_TSO=0` opts out), restricted stack exemption strictly to `RSP` (fixing lock-free `via::threading` spinlocks on `RBP` heap pointers and `RIP`-relative globals), emitted `fence()` on `PAUSE`, and added automatic cleanup of stale `re2jit-v*` cache files on version bumps.
- **Qualcomm Adreno Mega-Compute Guard (`gfx/dxvk/prepare.py`, `android_main.c`):** Fixed `VK_ERROR_DEVICE_LOST` (`Adreno-GSL` GPU watchdog reset) entering Gas Station gameplay on Qualcomm proprietary driver `0800.72` by guarding `≥ 200 KB` SPIR-V mega compute uber-shaders (`HP_ADRENO_SAFE_CS=0` opts out) and enabling DXVK's RE2 `d3d11.relaxedBarriers = True` + `d3d11.floatControls = False` profile.
- **Clean-Room Media Foundation COM Shim & Sync Fixes (`runtime/src/re2_compat.c`, `gms2_compat.c`, `k32_sync.c`, `native_call.c`):** Added `IMFAttributes`, `IMFMediaType`/`IMFAudioMediaType`, `IMFByteStream`, `IMFSourceReader` (clean EOS), `IMFDXGIDeviceManager`, `TryAcquireSRWLockShared`/`RtlTryAcquireSRWLock*`, `TEB->StackBase`-bounded D3D11 stack scan, and clean `DXGI_ERROR_UNSUPPORTED` for `D3D11_CREATE_DEVICE_VIDEO_SUPPORT`.
- **Full Offline Async Steam Saves (`runtime/src/steam.c`):** Implemented `ISteamRemoteStorage014` `FileWriteAsync`, `FileReadAsync`, `FileReadAsyncComplete`, MSVC `CCallbackBase::Run()` dispatch, and `ISteamUtils::IsAPICallCompleted`/`GetAPICallResult` (verified autosaving & reading back `data000.bin`, `data00-1.bin`, `data021Slot.bin` on Odin3 with zero save errors).
- **Audio, Diagnostics & UI Polish (`wasapi.c`, `android_main.c`, `vk_driver.cpp`, `PadView.java`, `Launcher.java`, `VulkanDriverManager.java`):** Adaptive AAudio queue ceiling (`max(4 periods, 3× dev_frames)`) with non-low-latency fallback, ARM64 `SIGSEGV`/`SIGBUS` `on_fault` guest crash dumper, `stderr.log` tail in Copy Log, Turnip fallback verification, ARM64 ELF validation for SAF custom driver import, non-overlapping D-Pad spacing, equalized launcher button rows, and Clear Cache covering JIT + DXVK/Vulkan shader caches.
- **Real ARM64 Hardware Verification (AYN Odin3, Snapdragon 8 Elite / Adreno 830, Android 15):** Verified live from cold boot through 3D Character Select (`121 fps`), 3D Opening Cutscene (`60–88 fps`), and playable **3D Gas Station exterior + MIZOIL interior with dynamic volumetric flashlight at `52.5 fps` SurfaceFlinger displayed**, walking/camera/interact controls, clean AAudio (`0/1000` short blocks), and offline async autosaves.

## 0.1.0 (WIP — Clean-Room Lazy JIT Bring-Up)
- Initial clean-room on-device Cranelift ARM64/x86-64 Lazy JIT port of **Resident Evil 2 / Biohazard RE:2** (PC Steam DX11 non-RT branch, AppID `883710`) for Android (`ch.plum.re2recomp`).
- Added automatic mega-function chunk splitting (`MAX_INSNS = 4096`) in `jit/src/decoder.rs` for RE Engine's 455–579 KB reflection functions.
- Implemented RE Engine Win64 runtime additions (`runtime/src/re2_compat.c`), including ABI-exact `CONCRT140.dll` `_Concurrent_queue_base_v4`, `amd_ags_x64.dll` fallback, cross-frame guest `setjmp`/`longjmp`, cached `IDXGIFactory1`, read-only-safe `game_overlay` COW redirection, and offline `ISteamRemoteStorage014` save persistence.
- Built bilingual EN + DE Android launcher (`ch.plum.re2recomp`) with removable SD-card support (`getExternalFilesDirs`), SAF folder & ZIP/ZIP64 importer, Graphics Presets (`Low / Balanced / High`), Resolution scaling (`540p / 720p / 900p / Native`), FPS cap (`30 / 60`), `libadrenotools` Vulkan driver selector (`Auto` Adreno-6xx Turnip / `Bundled Turnip` / `System` / `Custom .zip/.so` import), accessible saves (`Android/media/ch.plum.re2recomp/saves`), Clear JIT Cache, 1-Tap Copy Log with 6-line diagnostic header, and RE2 touch gamepad overlay with D-Pad quick-weapon slots.
- Verified on Linux x86-64 host through boot logos, interactive setup wizard, real-time 3D rain-lit Leon/Claire character select, difficulty select, and 3D level loading (`55,000+` JIT functions, `61` compute shaders, live WASAPI audio). Real Android hardware gameplay verification pending before release.
