# RE3 Android shader-cache warmup and bundles

## Cache layers and compatibility

The runtime keeps independent stores under `shader_cache/<device-driver-key>/`:

- `mesa/`: Mesa/Turnip driver-owned disk shader cache.
- `dxvk_1.9.2/`: DXVK 1.9.2 state and Vulkan pipeline cache.
- `dxvk_2.6.9/`: DXVK 2.6.9 state and Vulkan pipeline cache.

The namespace is tied to device, Android build, driver mode/name/library. DXVK
backend caches remain separate. Graphics quality presets are isolated by the
runtime's profile namespace. Never merge caches from different identities or
presets: Mesa and Vulkan cache objects are implementation-specific.

The launcher exports/imports cache bundles with a manifest, per-file sizes and
SHA-256 checksums. Import is staged and verified before installation. A bundle
is only accepted for the exact cache key; it is not a universal cache.

## Hybrid warmup: what can be prepared before launch

There are three distinct stages; do not confuse them:

1. **Build-time shader preparation.** DXVK's built-in GLSL shaders are compiled
   to SPIR-V and validated during the DXVK build. Optional SPIRV-Cross
   reflection is metadata-only. These are DXVK's own utility shaders, not the
   game's complete D3D11 shader/pipeline set.
2. **Offline inventory.** `tools/shader_warmup_catalog.py` inventories existing
   SPIR-V files, checks their header/size and writes a deterministic JSON
   report. It does not compile game shaders, create Vulkan pipelines, or forge
   a `vk_pipeline.cache`. Run:
   ```sh
   python3 tools/shader_warmup_catalog.py build/dxvk-269/generated build/dxvk-192/generated --output out/shader-warmup-catalog.json
   ```
   Missing roots are ignored; malformed SPIR-V is reported and makes the tool
   return non-zero.
3. **Android on-device cache builder and preloader.** Before DXVK creates its
   Vulkan device, `ShaderCachePrewarmer` inventories the active device/driver
   cache namespace, prioritizes the active backend's `vk_pipeline.cache` and
   DXVK state cache, then reads up to 96 MiB of existing cache payloads to prime
   Android's filesystem page cache. It writes `warmup_catalog.properties`
   (relative paths, sizes, SHA-256, backend and cache key). This step is
   read-only for driver-owned cache files and is bounded so a large Mesa cache
   cannot cause unbounded startup I/O. The catalog is included in verified
   cache bundles.
4. **Device runtime warmup.** Actual Mesa/Turnip shader binaries and Vulkan
   pipeline entries are produced only when the matching driver creates the
   corresponding pipelines. Launch the game with the intended driver, DXVK
   backend and graphics preset; visit representative scenes (interior,
   exterior, combat, particles, lighting/shadows, water/reflections and menus),
   then exit normally to let DXVK persist its cache. Repeat after changing
   preset/backend/driver because each namespace is intentionally independent.

The Android preloader primes existing cache bytes; it does not create missing
Vulkan pipelines. There is no safe generic way to turn a game executable or PAK
archive into a valid Adreno/Turnip cache offline. Vulkan pipeline cache data is opaque and
device/driver-specific. A fabricated or cross-device blob can be rejected or
cause instability. Offline SPIR-V analysis must remain read-only and outside
the game's render path.

## Practical preparation workflow

- On PC/CI: build DXVK, validate embedded SPIR-V, and generate the inventory
  report. Transfer only reports or source artifacts unless the target device
  identity is exactly known.
- On Android: the app automatically inventories and preloads compatible cache
  files before DXVK startup. Then run each desired graphics preset/backend once
  through the representative scene set. Keep the device on the same driver build.
- Exit cleanly, export the cache bundle, and keep one bundle per exact
  device/driver/preset/backend combination.
- Before importing, close the game. Import the bundle through the launcher;
  checksum and compatibility checks must pass. Restart the game after import.
- On subsequent sessions, revisit scenes that were not covered. Runtime
  compilation remains the fallback and progressively extends the cache.

## Game PAK resource cache

The optional External PAK disk cache copies original `.pak` archives byte-for-byte
from a SAF-selected folder, USB drive, or SD card into app-private storage. It
does not extract resources or precompile shaders. It can reduce slow external
storage reads, not game decompression cost or guaranteed peak frame time.
Keep the existing storage cap and free-space reserve; files that do not fit
must continue to load from their original location.

## Diagnostics and success criteria

Check logs for:

- `RE3ShaderCache`: cache key, namespace reuse and launch-session count.
- `RE3CachePrewarm`: files catalogued, bytes read, skipped files and elapsed time.
- `DXVK-269: pipeline cache file read` and `VkPipelineCache saved`.
- DXVK state-cache load/save and byte counts.
- Mesa cache directory growth between first and repeated runs.
- First-run versus second-run compile/stutter measurements in the same scenes.

A cache file existing is not proof of a hit. Compare repeated runs under the
same scene, preset, backend and driver. Vulkan does not expose a reliable
per-pipeline hit/miss counter in this integration. Report cold/warm frame-time
percentiles and compile events separately; do not claim peak-FPS gains from
cache size alone.
