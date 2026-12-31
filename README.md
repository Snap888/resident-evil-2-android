<p align="center">
  <img src="docs/icon_512.png" width="128" alt="Resident Evil 2 Android Icon" />
</p>

# Resident Evil 2 — Android ARM64 (Clean-Room Lazy JIT & Self-Build AOT)

**[Deutsch (README.de.md)](README.de.md)**

A clean-room x86-64 → ARM64 recompilation runtime for **Resident Evil 2 / Biohazard RE:2** (PC Steam **DirectX 11 non-RT** branch, AppID `883710`) on Android — offering **both** a prebuilt 100% clean-room **Lazy JIT APK** and a reproducible **Self-Build ARM64 AOT APK** path (with automatic Lazy-JIT fallback). No Wine, no Box64, no x86 emulator, and **zero copyrighted game files** in this repository or release APK.

> **Legal Notice:** You must own a legal PC copy of *Resident Evil 2 / Biohazard RE:2* (Steam DX11 non-RT beta branch: `dx11_non-rt`). The APK contains only open-source engine/runtime code and compiles functions on-device from your own `re2.exe` into a persistent local cache.


## Graphics backend selection

The launcher lets you switch between **DXVK Native 1.9.2b (Stable)**, selected by default, and **DXVK 2.6.9 GPLALL** as an optional backend. Both are built as separate ARM64 shared plugins (`libhp_dxvk_192.so` and `libhp_dxvk_269.so`) and selected at runtime; if the 2.6.9 plugin cannot be loaded, the runtime falls back to 1.9.2. DXVK 2.6.9 requires a Vulkan 1.3-capable driver.

**Cache isolation:** DXVK pipeline caches and Mesa's shader cache are partitioned by graphics preset, resolution, Vulkan driver selection, device and Android API. The 1.9.2 and 2.6.9 caches are also stored in separate roots (`user/dxvk_cache/` and `user/dxvk269_cache/`), so switching backend or quality profile does not reuse another profile's cache. Vulkan's own cache-header validation remains enabled; an incompatible or damaged cache is recreated instead of disabling caching. The launcher cache-clear action removes all profile variants. A shared **35 GiB graphics-cache quota** covers both DXVK roots, Vulkan pipeline-cache blobs, Mesa shader-cache files, and existing Vulkan/pipeline/texture cache roots in both user and app cache directories. Oldest-modified cache files are removed at game startup when combined usage exceeds the quota. This is a disk-cache quota, not a 35 GiB GPU texture-memory allocation; the current runtime does not yet implement a separate persistent texture-cache writer.

The DXVK D3D11 bridge also has a bounded **256 MiB in-process immutable texture reuse cache**. It hashes the full descriptor and supplied subresource bytes, and reuses a retained COM texture only for identical `D3D11_USAGE_IMMUTABLE` shader-resource textures. Mutable/default-usage textures, render targets, depth resources and UAVs are excluded to avoid stale-content reuse. The cache is cleared when a D3D11 device is recreated, preventing cross-device resource reuse. The cache is LRU-evicted and is runtime-only (it is not a persistent disk texture cache); `HP_TEXTURE_CACHE=0` disables it. Hit/miss and resident-size telemetry is emitted periodically as `[texture-cache]`.

The RE Engine resource path uses a **64 MiB** bounded in-process PAK read-block cache with hit/miss/admission/eviction/invalidation statistics. Persistent full-file PAK duplication is **disabled in every launch mode**: the runtime never scans or copies archives in the background, even if an old `RE2_PAK_DISK_CACHE=1` setting remains in the environment. This avoids multi-GiB duplicate files and background I/O competing with gameplay. Existing archives are read directly; the OS page cache and bounded 64 MiB RAM block cache handle reuse. The immutable D3D11 texture reuse cache is budgeted by backend from measured hit rates: **32 MiB** for DXVK 1.9.2 and **96 MiB** for DXVK 2.6.9, with LRU eviction counters. Mesa shader storage is capped at **4 GiB** and emits cache statistics at process exit.

## Android ARM64 Hardware Screenshots (AYN Odin3 · Adreno 830 & Galaxy Tab S8 Ultra · Adreno 730)

| Playable 3D Gas Station (`59.8 fps` · Odin3 720p Balanced) | MIZOIL Interior & Flashlight (`59.8 fps` · Odin3 720p Balanced) |
|---|---|
| ![Gas Station 3D Gameplay](docs/images/android-gas-station-3d.jpg) | ![Gas Station Flashlight Interior](docs/images/android-gas-station-flashlight.jpg) |

| Galaxy Tab S8 Ultra (`30.0 fps` locked · Adreno 730 · Turnip 26) | Native 720p High (`50.5 fps` · Odin3 4 GB Tex) |
|---|---|
| ![Tab S8 Ultra Gas Station 30 FPS](docs/images/android-tabs8u-gas-station-30fps.jpg) | ![Gas Station 720p High](docs/images/android-gas-station-high.jpg) |

| Verified `8.00 GB` VRAM & Graphics Settings | Bilingual Android Launcher (DE / EN) |
|---|---|
| ![Graphics VRAM Settings](docs/images/android-graphics-vram.jpg) | ![Android Launcher](docs/images/android-launcher-de.jpg) |

> **Hardware Verification (`v0.3.2`):**
> - **AYN Odin3 (Snapdragon 8 Elite · Adreno 830 · 16 GB RAM · Android 15 · System Vulkan):** **`59.7–59.8 fps`** at **720p Low**, **`58.9–59.8 fps`** at **720p Balanced** (Default: `3 GB` High textures, HBAO+, SSR, SSSS, Contact Shadows, `75–78%` GPU @ `1050 MHz`, `thermal_pwrlevel=0`), **`55.6–56.4 fps`** at **900p Balanced** (`p99 19.0 ms`, `thermal_pwrlevel=2`), and **`50.3–50.5 fps`** at **720p High** (`4 GB` textures, Native 100%, `thermal_pwrlevel=0`).
> - **Samsung Galaxy Tab S8 Ultra (Snapdragon 8 Gen 1 · Adreno 730 · 8 GB RAM · Android 16 · Auto Mesa Turnip 26):** **`29.7–30.0 fps`** out of the box at **1080p Balanced** (`1920×1200` → `1920×1080`, `68%` GPU @ `734 MHz`, `3.68 GB` PSS, `0/1000` AAudio underruns across a 2+ min live MIZOIL flashlight soak), **`29.2–30.0 fps`** at **900p Balanced** even under sustained `599–640 MHz` thermal clamp (`-41%` GPU frame time vs `v0.3.1`), and **locked `30.0 fps`** across 1,200 consecutive frames at **720p Low** (`thermal_pwrlevel=0`, even holding `30.0 fps` at worst-case `492 MHz` `pwrlevel=6` clamp).

## Performance, Thermals & Efficiency

Measured on real Android ARM64 hardware during live 3D Gas Station & MIZOIL flashlight gameplay (SD-card 23.5 GB PAK on Tab S8 Ultra; internal storage on Odin3; `0/1000` AAudio underruns across every profile):

| Device / SoC / Driver | Resolution & Preset | Sustained FPS | Frame Time (`p50` / `p99`) | GPU Load & Clock | Thermal State | Memory (PSS / RSS) |
|---|---|---|---|---|---|---|
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **720p Low** (`1280×720`) | **59.7–59.8 fps** | `16.5 / 21.3 ms` | `59%` @ `1050 MHz` | `thermal_pwrlevel=0` (unthrottled) | — |
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **720p Balanced** *(12+ GB Default)* | **58.9–59.8 fps** | `16.5 / 19.8–21.8 ms` | `75–78%` @ `1050 MHz` | `thermal_pwrlevel=0` (unthrottled) | `3.35 GB` VRAM |
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **900p Balanced** (`1600×896`) | **55.6–56.4 fps** | `17.7 / 19.0 ms` | `99%` @ `967 MHz` | `thermal_pwrlevel=2` (mild) | — |
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **720p High** *(Native 100%, 4 GB tex)* | **50.3–50.5 fps** | `19.8 / 20.5 ms` | `99%` @ `1100 MHz` | `thermal_pwrlevel=0` (unthrottled) | — |
| **Galaxy Tab S8 Ultra** (SD 8 Gen 1 · Adreno 730 · Turnip 26) | **1080p Balanced** *(8 GB ≥2400px Default)* | **29.7–30.0 fps** *(2+ min soak)* | `~33.3 ms` | `68%` @ `734 MHz` | Sustained (no thermal drop) | `3.68 GB` / `3.02 GB` |
| **Galaxy Tab S8 Ultra** (SD 8 Gen 1 · Adreno 730 · Turnip 26) | **900p Balanced** (`1600×1000` → `1600×900`) | **29.2–30.0 fps** | `31.4 ms` GPU span | `599–640 MHz` | Holds ~30 fps under sustained clamp | — |
| **Galaxy Tab S8 Ultra** (SD 8 Gen 1 · Adreno 730 · Turnip 26) | **720p Low** (`1280×800`) | **30.0 fps locked** *(1,200/1,200)* | `33.3 / 33.7–34.3 ms` | `75–77%` @ `599–791 MHz` | `thermal_pwrlevel=0` (also `30.0 fps` @ `492 MHz` `pwrlevel=6`) | `3.48 GB` / `2.90 GB` |

**Why it stays cool & sustained on mobile SoCs:**
- **Mobile Thermal CPU Cap (`v0.3.5`, `w64_reported_cpus()`):** Exposes **`4` CPUs at 30 FPS** (and max `6` at 60 FPS on all-big 8-core Oryon SoCs like Snapdragon 8 Elite / Gen 5, `4/8` on SD 8 Gen 1), preventing 8-worker all-core boost while cutting kernel `sys` CPU from `273% → 96%`.
- **Adaptive `Sleep(0)` Idle Backoff & Zero-Spin 30 FPS Pacer (`v0.3.5`):** Replaces tight `sched_yield()` busy-spins with `100–300 µs` backoff + zero-spin `clock_nanosleep` at 30 FPS (`dxvk.numCompilerThreads = 2`, `60 Hz` display hint), cutting big-core clocks from **`2496 MHz → 1209–1440 MHz` (`-42%` to `-52%`)** on Galaxy Tab S8 Ultra.
- **Zero-Syscall `_setjmp`/`_longjmp` & Lock-Free Futex Sync (`v0.3.2`):** Avoids Bionic's `SYS_rt_sigprocmask` syscall on every Win64 C++ EH entry and fiber switch, cutting kernel `sys` CPU by another `-79%` (`224% → 145%`) and tripling idle CPU headroom (`86% → 248%`).
- **Mobile TBDR & Render-Pass-Aware Flush (`HP_DXVK_RP_SAFE_FLUSH=1`):** Eliminates mid-pass GMEM tile splits (`rps: 88 → 51–62`, color loads `64 → 29–36`, depth loads `46 → 19–25`, fullscreen `LOAD_OP_DONT_CARE` `1 → 14–15`/frame), cutting DDR bandwidth and GPU power draw (`-41%` GPU frame time at 900p Balanced vs `v0.3.1`).

See [port/RECOMP_STATUS.md](port/RECOMP_STATUS.md) for the full verification ledger.

## Architecture
- **On-Device Cranelift ARM64 Lazy JIT (`jit/`, `re2jit-v4`):** `iced-x86` decoder + Cranelift `0.138` ARM64 backend with automatic mega-function chunk splitting (`MAX_INSNS = 4096`), full live `XMM0–XMM15` NEON vectorization, inline `LOCK`/atomic RMW/CAS, fused `CMP`/`TEST` branches, ARM64 x86-TSO acquire/release ordering default ON (`SE64_JIT_TSO=3`), per-thread L1 `CodeTable` cache, W^X 4 MiB slabs, Win64 SEH (`eh64.c`), cross-frame `setjmp`/`longjmp`, and persistent disk code cache (auto-cleaning older cache versions).
- **Direct3D 11 → Vulkan (`gfx/dxvk/`, `gfx/hp_d3d11.cpp`):** DXVK-Native `1.9.2b` with mobile TBDR optimizations (`VK_ATTACHMENT_STORE_OP_NONE` read-only depth, opaque fullscreen `LOAD_OP_DONT_CARE`, subpass dependency narrowing, `NO_ROBUST`/`NO_INVPOS`, `d3d11.floatControls = False`, `d3d11.relaxedBarriers = True`, `dxgi.maxFrameLatency = 3`, precision monotonic `30/60 FPS` frame pacer, Adreno UMA `VK_EXT_memory_budget` fallback, mega-compute guard, zero-copy `ID3D11DeviceContext` fast paths, `libadrenotools` Auto-Turnip 26 on Adreno 6xx & legacy-Vulkan `< 1.3` Adreno 7xx + System on Adreno 7xx `>= 1.3`/8xx & Mali + Custom `.zip`/`.so` import).
- **Win64 Runtime (`runtime/src/`):** Big.LITTLE performance-core CPU reporting (`w64_reported_cpus()`), lock-free atomic+futex SRW locks, `H_EVENT`, and recursive `CRITICAL_SECTION`, real per-thread Win32 message queues (`PostThreadMessageW`), thread-safe `re2_config.ini` INI persistence (`game_overlay/` COW with `DirectX11` guard), RAM-aware `SetupDi`/`D3DKMT` VRAM reporting (`8.00 GB` on 12+ GB / `3.00 GB` on 8 GB), WASAPI 48 kHz stereo float → SDL3 AAudio, native XInput + Raw Input, and offline async `ISteamRemoteStorage014` saves in `Android/media/ch.plum.re2recomp/saves/`.
- **Storage, Presets & Lifecycle (`Launcher.java`, `Re2Activity.java`, `GameImporter.java`):** Automatically detects removable SD cards (`getExternalFilesDirs`) for the ~23.5 GB `re_chunk_000.pak`, supports SAF folder import, ZIP/ZIP64 packs, USB/SD copy, `Low / Balanced / High` presets, `540p / 720p / 900p / 1080p / Native` scaling, isolated `:game` process for clean restarts without Force-Stop, 1-Tap Copy Log, and **Export Log (GitHub)** via Android SAF (`ACTION_CREATE_DOCUMENT`).

## Required PC Files
Switch your Steam copy to the **`dx11_non-rt`** beta branch (DirectX 11, non-raytraced) and provide your PC folder containing at minimum:
- `re2.exe` (~150.7 MB, DX11 non-RT build)
- `re_chunk_000.pak` (~23.0 GB) + any `patch_*.pak` and `re2_config_default.ini`

## Building from Source (Docker — Linux, macOS & Windows/WSL2)

### Option A: Clean-Room Lazy JIT APK (Zero PC Game Files Needed)
```sh
./build.sh --lazy
```
Outputs a 16-KiB-aligned, v2+v3-signed clean-room ARM64 APK (`0` lifted symbols) to `out/ResidentEvil2-Android-Lazy-<version>.apk` alongside `out/SHA256SUMS.txt`.

### Option B: Self-Build ARM64 AOT APK (With Automatic Lazy-JIT Fallback)
Precompiles all `.pdata` functions of your legally owned `re2.exe` (~314,000 functions, streamed in `< 2 GB` host RAM) into an ASLR-safe relocatable ARM64 AOT bundle (`re2jit-v4-aarch64-aot-c<caps>-t3-<sha16>.bin`) embedded inside your personal APK — eliminating first-launch and in-game JIT compilation stutters while keeping full `re2jit-v4` Lazy-JIT fallback for any unharvested targets. **Never share or redistribute AOT APKs compiled from your game copy:**

```sh
# Portable ARMv8-A AOT (runs on every ARM64 Android device):
./build.sh --aot "/path/to/RESIDENT EVIL 2  BIOHAZARD RE2"
# Shorthand (folder, ZIP, or re2.exe):
./build.sh "/path/to/RESIDENT EVIL 2  BIOHAZARD RE2"

# Optional: enable ARMv8.1+ LSE/FP16/DotProd instructions for modern Snapdragon 8 Gen 1/2/3/Elite:
./build.sh --aot "/path/to/RESIDENT EVIL 2  BIOHAZARD RE2" --caps 7
```
Outputs a 16-KiB-aligned, v2+v3-signed personal APK to `out/ResidentEvil2-Android-AOT-<version>.apk` alongside `out/SHA256SUMS.txt`. Temporary `assets/aot/` files are removed automatically when the build exits so your checkout remains 100% clean-room.

Run the clean-tree check before committing:
```sh
python3 tools/audit_clean_tree.py
```

## License
Original runtime, JIT glue, Android launcher, and tools are licensed under the [MIT License](LICENSE). Third-party dependencies fetched at build time (`dxvk-native`, `SDL3`, `libadrenotools`, `Mesa Turnip`, `Cranelift`, `iced-x86`) retain their respective open-source licenses.


## External game folders (internal storage, SD and USB OTG)

Use the launch-from-folder picker to select a game folder from primary phone storage, removable SD or USB OTG. The launcher supports direct read-only launch when Android exposes a native path and all-files access is granted. For other SAF document providers or when native access is unavailable, it automatically imports the selected folder into app-private storage instead of rejecting the provider. SAF read permission is persisted. The importer validates non-empty boot-critical files, re-copies `re2.exe` and `re_chunk_000.pak` rather than trusting a same-size stale copy, fsyncs completed files, and checks copied lengths before enabling Play. Folder discovery accepts nested game roots up to four levels deep. For removable media used for direct launch, keep the USB/SD volume connected for the full game session.

## Android validation for storage, cache and runtime

The Android build workflow validates the clean-room tree, Rust JIT archive, both pinned DXVK preparation scripts, native ARM64 libraries, Java/resources, APK alignment and signing. On-device validation is still required for USB OTG/FUSE throughput, Vulkan driver compatibility, swapchain pacing and cold-versus-warm shader compilation.

For external-folder launch, verify the selected SAF tree contains `re2.exe` and `re_chunk_000.pak`; keep removable media mounted while playing when using direct launch. PAK disk-copy caching is removed from the launch path; use the bounded 64 MiB RAM block-cache statistics and compare cold/warm launches with the same DXVK version, graphics preset, resolution and Vulkan driver.
