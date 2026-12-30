# RE3 Android shader-cache warmup

## What is cached

The runtime maintains three independent persistent stores under the app's user data:

- `shader_cache/<device-driver-key>/mesa/`: Mesa/Turnip disk shader cache.
- `shader_cache/<device-driver-key>/dxvk_1.9.2/`: DXVK 1.9.2 state/pipeline cache.
- `shader_cache/<device-driver-key>/dxvk_2.6.9/`: DXVK 2.6.9 state/GPL pipeline cache.

The device/driver key includes Android build fingerprint, hardware/SOC identity, API level,
selected Vulkan driver, and imported driver library identity (path, size and modification time), plus the app build version to avoid reusing cache after a bundled driver/runtime update.
Changing the driver creates a separate cache namespace; it does not delete the previous
driver's cache. DXVK versions never share their state-cache directory.

## How warmup works

Mesa's disk cache is populated by the actual Mesa driver when the game creates and compiles
graphics pipelines. There is no safe generic offline compiler that can turn a game executable
or its PAK files into a valid Adreno/Turnip Mesa cache: the cache format and compiled output
are driver-, GPU-, and version-specific. This implementation therefore performs real runtime
warmup, not synthetic precompilation.

1. Launch RE3 with the Vulkan driver and DXVK backend you intend to use.
2. Let the game reach gameplay; do not force-stop it during initial shader compilation.
3. Visit representative scenes that exercise different materials and effects: outdoor and
   indoor environments, combat, particles, lighting/shadows, water/reflections, and menus.
4. Exit the game normally. DXVK's pipeline cache save hook runs during shutdown; Mesa manages
   its disk cache as pipelines are compiled.
5. Launch again with the same driver. The cache manager reports the namespace and warmup
   session count in logcat. Familiar scenes should need fewer shader compilations and exhibit
   fewer shader-compilation stalls. The app deliberately does not scan cache directories to
   calculate their size during startup or gameplay.

Warmup is incremental: scenes not visited before can still compile new pipelines later.
A driver, Android GPU-driver build, or hardware change naturally selects another cache
namespace. The cache is persistent app data, not Android's evictable `getCacheDir()`.

## Diagnostics

Search the RE3 log for:

- `RE3ShaderCache`: cache key, whether the namespace is new or reused, and launch-session count.
- `[shader-cache] DXVK 2.6.9 pipeline cache`: selected 2.6.9 cache directory.
- `MESA_SHADER_CACHE_DIR`: Mesa cache directory (native startup environment).

The runtime deliberately does not enumerate cache files at startup or during gameplay; scanning large caches could itself cause storage I/O and frame-time spikes. A larger cache does not inherently increase peak FPS. Its benefit is reduced shader/pipeline
compilation work and fewer frame-time spikes after the relevant scenes have been warmed.
