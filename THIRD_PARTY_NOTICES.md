# Third-Party Notices

This repository contains clean-room runtime, launcher, build tooling, and JIT glue code licensed under the MIT License (see `LICENSE`). It contains **no** copyrighted game binaries or game assets from *Resident Evil 2 / Biohazard RE:2* (© Capcom Co., Ltd.).

Building the Android APK fetches and links the following open-source third-party projects:

## Cranelift (`cranelift-codegen`, `cranelift-frontend`)
- **Project**: Bytecode Alliance / Wasmtime — <https://github.com/bytecodealliance/wasmtime>
- **License**: Apache License 2.0 with LLVM Exception
- **Usage**: On-device x86-64 → ARM64 / x86-64 code generation in the clean-room Lazy JIT (`jit/`).

## `iced-x86`
- **Project**: <https://github.com/icedland/iced>
- **License**: MIT License
- **Usage**: x86-64 instruction decoding in `jit/`.

## DXVK Native 1.9.2b
- **Project**: <https://github.com/Joshua-Ashton/dxvk-native> (upstream <https://github.com/doitsujin/dxvk>)
- **License**: zlib/libpng License
- **Usage**: Direct3D 11 & DXGI translation layer over Vulkan (with Android WSI in `gfx/dxvk/`).


## DXVK-GPLALL 2.6.9 (optional Android backend)
- **Project**: <https://github.com/Digger1955/dxvk-gplall> (Android integration adapted from <https://github.com/XHYN-PH/project-raccoon>).
- **Version**: `GPLALL-master-2.6.9`.
- **License**: DXVK's zlib/libpng license; retain the upstream license and notices shipped with the fetched source. The GPLALL name refers to the GPL/async pipeline compilation feature set, not a replacement for the source license.
- **Usage**: Optional ARM64 Vulkan 1.3 D3D11/DXGI backend, built as `libhp_dxvk_269.so`; the existing DXVK Native 1.9.2 backend remains available as the stable fallback.

## SDL3 (3.2.12)
- **Project**: <https://github.com/libsdl-org/SDL>
- **License**: zlib License
- **Usage**: Android Activity/window lifecycle, touch/mouse/gamepad input, and audio playback (`android/`).

## `libadrenotools`
- **Project**: <https://github.com/bylaws/libadrenotools>
- **License**: BSD-2-Clause License
- **Usage**: Custom Vulkan driver loading on Android (Auto-Turnip on Adreno 6xx and user-imported `.zip`/`.so` drivers).

## Mesa Turnip (Freedreno Vulkan Driver)
- **Project**: Mesa 3D (<https://gitlab.freedesktop.org/mesa/mesa>) / AdrenoToolsDrivers packaging
- **License**: MIT License
- **Usage**: Optional bundled open-source Vulkan driver for Qualcomm Adreno 6xx GPUs (`libvulkan_turnip.so`).

## `stb_vorbis` / `stb`
- **Project**: <https://github.com/nothings/stb>
- **License**: MIT / Public Domain (Unlicense)
- **Usage**: Optional runtime utility headers.

## Game Trademarks & Copyright
*Resident Evil*, *Resident Evil 2*, *Biohazard*, and *RE Engine* are trademarks or registered trademarks of Capcom Co., Ltd. This is an independent, unofficial open-source compatibility project and is not affiliated with or endorsed by Capcom Co., Ltd. You must own a legal PC copy of the game (Steam DX11 non-RT branch) to supply the game files.


## Oboe

Oboe Android audio library, version 1.9.3. Copyright Google LLC. Licensed under the Apache License, Version 2.0. Source: https://github.com/google/oboe.
