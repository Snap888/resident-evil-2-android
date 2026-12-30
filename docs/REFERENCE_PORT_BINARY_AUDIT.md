# Vulkan preflight and driver audit

The uploaded reference port contains a dedicated `libre3_gpucheck.so`. Its strings and imports show a pre-launch Vulkan probe that checks driver loading, instance/device entry points, selected optional features, queue submission, host-visible memory, and GPU readback. It also distinguishes System Vulkan, bundled Turnip, and custom drivers and falls back to System Vulkan when a custom driver fails.

RE3 adopts the safe, source-level subset in `android/native/vk_preflight.cpp`:

- Runs once after the selected Vulkan loader is resolved and before DXVK initialization.
- Enumerates physical devices, Vulkan/driver versions, queue families, memory type capabilities, and selected extension availability.
- By default, performs capability enumeration only; no logical device or GPU work is created.
- The optional 64-byte `vkCmdFillBuffer` -> queue submit -> fence wait -> mapped-memory readback smoke test is available only when `RE2_VK_PREFLIGHT_SUBMIT=1` is explicitly supplied.
- The reference checker uses a forked probe path to contain driver faults. RE3 does not run the submit probe in-process by default because a broken driver can stall inside `vkQueueSubmit` before a fence timeout is observable.
- Logs the failing stage and VkResult when the opt-in smoke test cannot complete.
- Cleans up all temporary Vulkan objects before DXVK creates its own device.
- Is diagnostic only. Missing optional extensions or a failed smoke test are logged but do not reject a driver or prevent game launch.

Set `RE2_VK_PREFLIGHT=0` to disable capability enumeration. Set `RE2_VK_PREFLIGHT_SUBMIT=1` only for an explicit diagnostic run; if the driver has no host-visible buffer memory, the readback test is reported as not passed rather than treating that as a fatal driver failure.

## What is not copied

The uploaded `libre3_static_patch.so` exports 200+ game-address-named `re7_fn_*` functions. Those are title/build-specific static patch entry points and cannot safely be applied to RE3. The file redirect, GSL allocation, linker hooks, and `libhp_native_vk.so` are also not transplanted as binaries: they have different runtime integration, ABI, dependencies, and unknown redistribution terms. Their architectural ideas are documented for selective clean-room reimplementation.

DXVK 3.2.1 is not added as a selectable backend by this change. The supplied binary is a stripped Android shared library without matching source/build integration; simply loading it beside the project's 1.9.2/2.6.9 builds would not establish compatibility with the current DXVK loader, WSI, cache namespaces, or RE3 runtime.

## Reference architecture observed in the archive

- GPU preflight service: JNI entry points for Vulkan probe, driver load, driver summary, and backend flags.
- DXVK variants: separate 1.9.2, 2.6.9, and 3.2.1 shared libraries.
- Native Vulkan facade: exported `nvk_SetVulkanLoader`, `nvk_SetNativeWindow`, `nvk_SetGameResolution`, `nvk_SetCacheDir`, `nvk_SetQuirks`, `nvk_PreloadToBackground`, `nvk_PreloadProgress`, `nvk_SavePipelineCache`, `nvk_GpuProfileReport`, and DXGI/D3D11 factory entry points.
- Runtime instrumentation: process RSS/swap/thread sampling, thread profiling, GPU workload counters, DXVK cache warm-up, and explicit file/memory hooks.

These are observed symbols/strings, not proof that each feature is enabled or stable in every game scene. Performance gains must be verified on-device with matched cold/warm runs.
