# RE3 Android shader-cache warmup and bundles

## What is cached

The runtime maintains three independent persistent stores under the app's user data:

- `shader_cache/<device-driver-key>/mesa/`: Mesa/Turnip disk shader cache.
- `shader_cache/<device-driver-key>/dxvk_1.9.2/`: DXVK 1.9.2 state/pipeline cache.
- `shader_cache/<device-driver-key>/dxvk_2.6.9/`: DXVK 2.6.9 state/GPL pipeline cache.

The launcher can export these directories as a ZIP bundle or import a bundle previously
created on a compatible device. The bundle contains a manifest with the cache namespace,
file sizes, and SHA-256 checksums. Import is rejected unless the current device/driver cache
key matches the bundle key; extraction is staged, verified, and installed by directory rename.
No cache is merged across different GPU/driver identities. Keep DXVK 1.9.2 and 2.6.9 files
separate; the bundle preserves both layouts.

## Warmup and precompilation limits

Mesa's disk cache is populated by the actual Mesa driver when the game creates and compiles
graphics pipelines. There is no safe generic offline compiler that can turn a game executable
or its PAK files into a valid Adreno/Turnip Mesa cache. The cache bundle therefore packages
real runtime-generated data; it does not synthesize missing shader variants.

1. Launch RE3 with the Vulkan driver and DXVK backend you intend to use.
2. Reach gameplay and visit representative scenes: indoor/outdoor environments, combat,
   particles, lighting/shadows, water/reflections, and menus.
3. Exit normally so DXVK can save its pipeline cache.
4. Export the shader-cache bundle from the launcher.
5. Import it on a device with the exact same cache identity. Restart before launching.

Warmup remains incremental: unvisited scenes can still compile pipelines later. A driver,
Android GPU-driver build, or hardware change selects a different cache namespace.

## Game PAK resource cache

The optional **External PAK disk cache** copies original `.pak` archives byte-for-byte from
a SAF-selected folder, USB drive, or SD card into app-private storage. It runs on a background
worker after the executable loads by default, or synchronously before gameplay when the
launcher’s **Wait for external PAK cache before gameplay** option is enabled. It respects the
existing 32 GiB cap and 512 MiB free-space
reserve, validates source metadata, and redirects newly opened PAK files only after a complete
copy is published. Files that do not fit continue to load from the original location.

This is not loose-file extraction: the game still reads its normal PAK format and performs its
own resource decompression. It avoids slow external-storage reads after a PAK has been copied,
but does not remove the game's decompression cost or guarantee higher peak FPS. Keep the option
OFF if internal storage is limited. Imported app-storage games retain the existing automatic
PAK-cache behavior.

## Diagnostics

Search the RE3 log for:

- `RE3ShaderCache`: cache key, namespace reuse, and launch-session count.
- `DXVK-269: pipeline cache file read` / `VkPipelineCache saved`.
- `pak-disk-cache`: copy progress, ready entries, and partial no-space decisions.
- `pak-prefetch`: low-priority readahead activity.

A larger cache does not inherently increase peak FPS. Its benefit is reduced shader/pipeline
compilation work and fewer repeated reads from slow storage after the relevant data is warm.
