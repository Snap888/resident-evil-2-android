# Project: resident-evil-2-android

Clean-room on-device static/lazy recompilation of **Resident Evil 2 / Biohazard RE:2** (PC Steam, DirectX 11 non-RT branch, AppID `883710`) for Android ARM64 (`ch.plum.re2recomp`).

- **CPU**: Rust `iced-x86` + Cranelift ARM64/x86-64 Lazy JIT (`jit/`, `libre2jit.a`) with automatic mega-function chunk splitting (`MAX_INSNS = 4096`) and persistent disk code cache (`re2jit-v1-<arch>-<sha16>.bin`).
- **Graphics**: Direct3D 11 + DXGI → DXVK-Native 1.9.2b (`gfx/dxvk/`, `gfx/hp_d3d11.cpp`) → Vulkan.
- **Audio**: WASAPI (`runtime/src/wasapi.c`) → SDL3 AAudio/OpenSLES low-latency float stream.
- **Input**: XInput 1.3/1.4 (`runtime/src/xinput.c`) + Win32 Raw Input / mouse / keyboard (`runtime/src/user32.c`), hardware gamepads + RE2 touch overlay (`PadView.java`).
- **Win64 Runtime**: Own portable Win64 runtime (`runtime/src/*.c`), RE Engine additions (`runtime/src/re2_compat.c`: ABI-exact `CONCRT140.dll` `_Concurrent_queue_base_v4`, `amd_ags_x64.dll`, `SETUPAPI`, `HID`, `DINPUT8`, `IMM32`, `WINHTTP`, `UCRT`), transparent SteamStub 3.1 OEP restore, read-only-safe `game_overlay` COW redirection, offline `ISteamRemoteStorage014` save persistence.

## Legal & Clean-Room Boundary
- **Zero copyrighted game files** in git or in the APK. Users supply their own legally owned PC copy of Resident Evil 2 (DX11 non-RT branch: `re2.exe` + `re_chunk_000.pak`).
- Never commit `build/`, `work/`, `out/`, `third_party/`, `ref/`, `gen/`, `jit/target/`, `.exe`, `.dll`, `.pak`, `.so`, `.apk`, `.keystore`, or private LAN IPs/hostnames.
- Always run `python3 tools/audit_clean_tree.py` before committing.

## Build
- Clean-room ARM64 APK (Docker): `./build.sh --lazy` → `out/ResidentEvil2-Android-Lazy-<ver>.apk`
- Linux x86-64 host build: `sh tools/build_host_lazy.sh` → `build/host-lazy/re2-lazy`
- Native Android `.so` only: `ANDROID_SDK=/sdk W64_LAZY_JIT=1 sh tools/build_android_so.sh`

## Android Localization
- Every launcher, importer, progress, and error string must be localized in `android/app/src/main/res/values/strings.xml` (English default), `values-de/strings.xml` (German), and `values-ru/strings.xml` (Russian). Keep resource keys and Java Formatter placeholders identical across locales.\n- Run `python3 tools/check_localizations.py` before building; the `mod` APK workflow runs this check automatically.
