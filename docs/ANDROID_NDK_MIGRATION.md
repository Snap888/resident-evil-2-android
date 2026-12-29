# Android NDK host migration (SDL3 -> GameActivity + Vulkan + Oboe)

Target branch: re3 (fast-forward merged from re3_ndk; based on main).

## Goal
Replace SDL3 in the Android host layer with AndroidX GameActivity / NDK native app glue, ANativeWindow + Vulkan WSI, Oboe audio, and NDK input translation.

This is a host-layer replacement. Preserve the Win64 runtime, Cranelift JIT, DXVK 1.9.2/2.6.9, Vulkan driver selection, PAK/cache code, save system and game ABI.

## Current baseline
The source currently uses SDL3 3.2.12, not SDL2. SDL3 is used by android/native/android_main.c for entry, window, lifecycle, event pump, gamepad and audio; Re2Activity.java extends SDLActivity; CMake, fetch_deps.sh and build_android_so.sh build and package SDL3.

Do not remove the SDL3 path until the equivalent NDK path is wired and tested. Keep it as a temporary fallback during migration.

## Target native modules

### 1. GameActivity host
- Add a dedicated GameActivity subclass and native app glue entry (lifecycle host is present; full guest-runtime handoff remains a migration gate).
- Preserve game directory, user directory and storage mode passed from Launcher.
- Run guest runtime on a dedicated native worker; never block the Android main thread.
- Handle APP_CMD_INIT_WINDOW, APP_CMD_TERM_WINDOW, APP_CMD_GAINED_FOCUS, APP_CMD_LOST_FOCUS and destruction.
- Retain/release ANativeWindow references correctly and recreate Vulkan surface/swapchain only when required.
- Preserve landscape immersive mode and touch overlay; migrate touch delivery without changing the launcher contract.

### 2. Vulkan WSI
- Feed the GameActivity-owned ANativeWindow to the existing hp_wsi_set_window integration.
- Keep Vulkan instance/device creation in the existing DXVK/Vulkan path.
- Preserve identity preTransform; do not reintroduce the portrait rotation regression.
- Make surface-loss/recreation safe and log dimensions, transform, acquire and present results.

### 3. Oboe audio
- Oboe 1.9.3 is fetched and statically linked into libmain for the ARM64 NDK build.
- WASAPI output now feeds a bounded lock-free SPSC ring buffer consumed by the Oboe low-latency callback using float PCM, game sample rate and channel count.
- SDL remains enabled for window, event and gamepad handling; SDL audio initialization/output has been removed.
- Use a bounded lock-free SPSC ring buffer between WASAPI producer and Oboe callback.
- Callback must not allocate, lock, log, or call guest/runtime code.
- Prefer low-latency mode where supported, with shared mode fallback; negotiate actual format and report stream properties.
- Implement pause/flush/resume and underrun/overrun counters.

### 4. Input
- Translate GameActivity key, motion, joystick and gamepad events to existing w64_user32_* and w64_xinput_set APIs.
- Preserve keyboard, mouse, touch and controller support.
- Keep touch overlay controls and launcher preferences stable while removing SDL event delivery.

## Migration gates
1. Baseline and dependencies: build current branch; pin GameActivity and Oboe; verify Prefab/CMake integration.
2. GameActivity + WSI: launch native host, acquire/release window, render/present Vulkan clear frame, verify rotation and lifecycle.
3. Input parity: keyboard, mouse, touch and gamepad mapping tests.
4. Oboe: audio start/stop, format negotiation, ring-buffer stress, underrun telemetry and lifecycle tests (compile integration added; device stress verification still required).
5. Runtime integration: move guest boot and event handling to new host; preserve launcher/import/save/JIT/cache behavior.
6. SDL removal: remove SDL3 Java sources, CMake target, fetch and packaging only after parity tests pass.
7. Clean build: run clean-tree audit and GitHub Actions ARM64 APK build; inspect APK for absence of SDL3 libraries/classes.

## Acceptance criteria
- No SDL3 dependency in final host build or APK.
- GameActivity owns lifecycle and native input; Vulkan WSI uses the current Android native window.
- Oboe is the only Android audio output backend; SDL3 is retained for window/input/gamepad.
- Existing DXVK, custom Vulkan driver, JIT, PAK, saves and English/German/Russian localization remain functional.
- No regression in orientation, surface recreation, audio stability or controller/touch input.
- Build and runtime evidence is required before declaring migration complete.