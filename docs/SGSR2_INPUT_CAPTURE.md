# SGSR2 input-capture build

This branch is a one-run diagnostic APK for mapping RE Engine D3D11 inputs before wiring the SGSR2 Vulkan passes. It does not enable or claim a working upscaler.

## Captured automatically

The Android launcher enables `HP_SGSR2_TRACE=1` unless overridden by the app environment property. The DXVK D3D11 bridge records:

- RTV and DSV resource identity, dimensions, DXGI format, sample count and bind flags.
- SRV bindings in VS, PS, CS, GS, HS and DS stages; CS and OM UAV bindings.
- Active shader object pointers and hashes of created VS/PS/CS/GS/HS/DS bytecode.
- Constant-buffer stage, slot, object pointer, byte width, usage and bind flags.
- Frame/draw correlation for resource and constant-buffer binding records.

Records are bounded to avoid unbounded log growth.

## One capture session

1. Install the APK artifact from this branch's **Build Lazy JIT APK** workflow.
2. Start RE2 and load into a normal playable scene (not only the title screen).
3. Leave the scene running and move the camera briefly so camera constants and motion-related resources are rebound.
4. Exit normally and export the app log.

## Log lines to retain

Keep every line beginning with:

- `[sgsr2-capture]`
- `[sgsr2-resource]`
- `[sgsr2-cbuffer]`
- `[sgsr2-shader]`
- `[sgsr2-pass]`
- `[fsr-telemetry]`

The capture is intended to identify the actual scene color, depth, velocity/motion resources, active scene shaders, and camera constant-buffer slots. A buffer is not classified as motion vectors or camera data from dimensions alone; the resource binding sequence and shader identity must agree before the runtime path is enabled.
