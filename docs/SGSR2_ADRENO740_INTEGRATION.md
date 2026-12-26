# SGSR 2 integration plan — Adreno 740

## Target and scope

This branch targets Snapdragon 8 Gen 2 / Adreno 740, Android 15, Vulkan, and the existing RE2 path:

`D3D11 game -> DXVK Native -> Vulkan -> Android WSI`.

SGSR 2 is a Qualcomm open-source temporal upscaler. It is independent of Adreno Neural Fusion (ANF); do not treat them as the same SDK or feature.

- Upstream implementation and shader sources: https://github.com/SnapdragonGameStudios/snapdragon-gsr/tree/main/sgsr/v2
- Qualcomm SGSR 2 overview: https://www.qualcomm.com/developer/blog/2024/10/introducing-snapdragon-game-super-resolution-2
- The recommended mobile variant is 2-pass fragment shader (2-pass-fs); 2-pass compute is an alternative if the backend's render-pass integration makes fragment passes unsuitable.

## Hardware compatibility

SGSR 2 is the candidate for Adreno 740. ANF Frame Generation is **not enabled** on this target: Qualcomm's published native ANF SDK currently requires Snapdragon 8 Elite Gen 6 or newer. The device reports Vulkan 1.3, but Vulkan support alone does not imply ANF model/hardware support.

## Required integration contract

SGSR 2 must not be activated until all inputs are real and validated:

1. Current-frame scene color at the internal render extent.
2. Current-frame depth at the same extent, with the depth convention (normal/reverse-Z) identified.
3. Motion vectors in the exact clip-space encoding expected by SGSR 2. A guessed vector buffer or a zero-filled placeholder is not acceptable for a moving scene.
4. Previous/current view-projection transform, Halton jitter, exposure, camera FOV and near plane.
5. Persistent ping-pong history resources; reset on camera cuts, scene changes, swapchain resize, resolution changes, device loss and surface recreation.
6. Upscale scene color before UI composition so HUD/text remain at native output resolution.
7. Vulkan barriers, layouts, queue ownership and lifetime tracking must be correct for both DXVK backends (1.9.2b and 2.6.9).

## Integration sequence

### Stage 1 — instrumentation and input discovery

Instrument DXVK D3D11 resource creation/binding and draw/dispatch transitions to identify the game's scene-color, depth and velocity resources. Record format, extent, sample count, bind flags, lifetime and frame association. Add a diagnostic-only mode first; do not change the default render path.

### Stage 2 — SGSR 2 Vulkan module

Vendor the upstream SGSR 2 GLSL shaders with their license and provenance. Compile the mobile 2-pass-fs variant (and keep 2-pass-cs as a fallback). Create per-swapchain history resources and a descriptor/pipeline cache. Validate formats and device limits at runtime. Keep the feature disabled if any required input is missing or incompatible.

### Stage 3 — integration and opt-in testing

Insert Convert/Upscale after scene rendering and before UI. Add launcher settings for Off / SGSR 2 Quality / SGSR 2 Performance only after Stage 2 is complete. Keep native rendering as an automatic fallback. Measure GPU timestamps, CPU submission time, frame pacing, memory use and thermal behavior against the same scene.

### Stage 4 — release gate

Enable by default only if:
- no visual corruption, black frames, stale history or UI blur;
- no regressions in level loading, surface resize/recreation or save/load;
- repeatable GPU-time improvement at the same output resolution;
- both DXVK backend selections retain a safe fallback;
- clean-tree audit and Android ARM64 APK workflow pass.

## Current status

This commit establishes the target branch and CI build path only. It does **not** claim that SGSR 2 is active in-game yet. The present renderer does not expose a verified scene-color/depth/velocity triplet to an upscaler. Enabling the shader without those inputs would be unsafe and could reduce image quality or break rendering.

ANF Frame Generation remains unavailable on Adreno 740 according to Qualcomm's published platform requirements. Do not expose an ANF toggle for this device.
