#!/usr/bin/env python3
"""Guard the Java -> native DXVK diagnostic environment contract.

DXVK 1.9.2 and 2.6.9 intentionally use different environment-variable
prefixes. This check prevents launcher toggles from silently becoming no-ops.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
JAVA = (ROOT / "android/app/src/main/java/ch/plum/re2recomp/Re2Activity.java").read_text()
DXVK269 = (ROOT / "gfx/dxvk/prepare_269.py").read_text()
DXVK192 = (ROOT / "gfx/dxvk/prepare.py").read_text()
RUNTIME = (ROOT / "runtime/src/k32_file.c").read_text()
ANDROID = (ROOT / "android/native/android_main.c").read_text()

checks = {
    "DXVK 2.6.9 present mode is consumed": 'std::getenv("HP_DXVK_PRESENT_MODE")' in DXVK269,
    "DXVK 2.6.9 WSI trace is consumed": 'std::getenv("HP_WSI_TRACE")' in DXVK269,
    "DXVK 2.6.9 GPU timestamps are consumed": 'std::getenv("HP_GPU_TIMESTAMPS")' in DXVK269,
    "Launcher forwards 2.6.9 present mode": 'nativeSetenv("HP_DXVK_PRESENT_MODE", effectivePresentMode)' in JAVA,
    "Launcher forwards 2.6.9 WSI trace": 'nativeSetenv("HP_WSI_TRACE", wsiTrace ? "1" : "0")' in JAVA,
    "Launcher forwards 2.6.9 GPU timestamps": 'nativeSetenv("HP_GPU_TIMESTAMPS", gpuProfile ? "1" : "0")' in JAVA,
    "GPU timestamps remain opt-in for 2.6.9 only": 'gpuProfile = "2.6.9".equals(dxvkBackend) && gpuProfile;' in JAVA,
    "DXVK 1.9.2 present mode remains wired": 'RE2_DXVK_PRESENT_MODE' in DXVK192
        and 'nativeSetenv("RE2_DXVK_PRESENT_MODE", effectivePresentMode)' in JAVA,
    "DXVK 1.9.2 refreshes heap budget from Vulkan when pressured": "getMemoryHeapInfo()" in DXVK192
        and "driverHeap.memoryBudget" in DXVK192 and "driverHeap.memoryAllocated" in DXVK192,
    "DXVK 1.9.2 keeps a bounded reserve": "64ull << 20" in DXVK192 and "256ull << 20" in DXVK192,
    "DXVK 1.9.2 keeps its conservative 80 percent fallback": "(8 * m_memProps.memoryHeaps[i].size) / 10" in DXVK192,
    "PAK disk redirect counters are emitted": "redirect-stats lookups=" in RUNTIME,
    "Shader cache profile is derived from W64_GFX_PRESET": "re2_shader_cache_profile" in ANDROID and 'getenv("W64_GFX_PRESET")' in ANDROID,
    "DXVK 1.9.2 cache is profile-isolated": '"%s/shader_cache/%s"' in ANDROID and '"%s/dxvk192"' in ANDROID,
    "DXVK 2.6.9 cache is profile-isolated": '"%s/shader_cache/%s/dxvk269"' in ANDROID,
    "DXVK 2.6.9 receives its dedicated persistent-cache path": 'setenv("DXVK_STATE_CACHE_PATH_269", cache269, 1)' in ANDROID,
    "Mesa/Turnip cache is profile-isolated": '"%s/mesa"' in ANDROID and 'MESA_SHADER_CACHE_DIR' in ANDROID,
    "PAK cache is not tied to graphics preset": "w64_pak_disk_cache_prepare();" in ANDROID,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if failed:
    sys.exit("DXVK environment contract audit failed: " + ", ".join(failed))
print(f"DXVK environment contract audit passed ({len(checks)} checks)")
