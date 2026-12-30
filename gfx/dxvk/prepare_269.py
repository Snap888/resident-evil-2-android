#!/usr/bin/env python3
"""Prepare Digger1955/dxvk-gplall (DXVK 2.6.9 Vulkan 1.3 + GPL + Async + Low Latency)
for Android arm64 DXVK-Native shared library build (libhp_dxvk_269.so).

Usage: prepare_269.py <src third_party/dxvk-gplall> <dst build/dxvk-269>
"""
import hashlib, pathlib, re, shutil, subprocess, sys

src = pathlib.Path(sys.argv[1]).resolve()
dst = pathlib.Path(sys.argv[2]).resolve()

if not (src / "src" / "dxvk").is_dir():
    sys.exit(f"Missing dxvk-gplall source at {src}")

if dst.exists():
    shutil.rmtree(dst)
dst.mkdir(parents=True)

for sub in ("include", "src"):
    shutil.copytree(src / sub, dst / sub, symlinks=True)

def replace(rel, old, new, optional=False):
    p = dst / rel
    t = p.read_text()
    if old not in t:
        if optional:
            return
        sys.exit(f"prepare_269.py: pattern not found in {rel}:\n{old[:200]}")
    p.write_text(t.replace(old, new, 1))

# 1. Generate version.h & buildenv.h
gen = dst / "generated"
gen.mkdir(exist_ok=True)
(gen / "version.h").write_text('#pragma once\n#define DXVK_VERSION "2.6.9-gplall-android"\n')
(gen / "buildenv.h").write_text(
    '#pragma once\n#define DXVK_TARGET "android-arm64"\n'
    '#define DXVK_COMPILER "clang"\n#define DXVK_COMPILER_VERSION "ndk"\n'
)

# 2. Compile built-in GLSL shaders (Vulkan 1.3) to C header arrays
shader_dirs = ("src/dxvk/shaders", "src/dxvk/hud/shaders", "src/d3d11/shaders")
n_sh = 0
for d in shader_dirs:
    sd = dst / d
    if not sd.is_dir():
        continue
    for sh in sorted(sd.iterdir()):
        if sh.suffix not in (".comp", ".frag", ".vert", ".geom"):
            continue
        spv = gen / (sh.stem + ".spv")
        hdr = gen / (sh.stem + ".h")
        subprocess.run(
            ["glslangValidator", "--quiet", "--target-env", "vulkan1.3", str(sh), "-o", str(spv)],
            check=True,
        )
        subprocess.run(
            ["spirv-val", "--target-env", "vulkan1.3", str(spv)],
            check=True,
        )
        subprocess.run(
            ["glslangValidator", "--quiet", "--target-env", "vulkan1.3", "--vn", sh.stem, str(sh), "-o", str(hdr)],
            check=True,
        )
        n_sh += 1

# Optional offline reflection: report only; never rewrite SPIR-V or generated headers.
spirv_cross = shutil.which("spirv-cross")
if spirv_cross:
    import json
    reflection_dir = gen / "spirv_reflection"
    reflection_dir.mkdir(exist_ok=True)
    reflected = 0
    for spv in sorted(gen.glob("*.spv")):
        result = subprocess.run(
            [spirv_cross, str(spv), "--reflect"],
            check=True, capture_output=True, text=True,
        )
        report = {
            "file": spv.name,
            "sha256": hashlib.sha256(spv.read_bytes()).hexdigest(),
            "reflection": json.loads(result.stdout),
        }
        (reflection_dir / (spv.stem + ".json")).write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        reflected += 1
    print(f"[dxvk-269] SPIRV-Cross offline reflection: {reflected} shaders (SPIR-V unchanged)")
else:
    print("[dxvk-269] SPIRV-Cross not installed; offline reflection skipped")
print(f"[dxvk-269] compiled and validated {n_sh} built-in shaders for Vulkan 1.3")

# 3. Custom Vulkan driver hook (libadrenotools Turnip / custom .so) in vulkan_loader.cpp
replace(
    "src/vulkan/vulkan_loader.cpp",
    "  static std::pair<HMODULE, PFN_vkGetInstanceProcAddr> loadVulkanLibrary() {",
    '  static PFN_vkGetInstanceProcAddr g_android_gipa = nullptr;\n'
    '  extern "C" void dxvkAndroidSetInstanceProcAddr(void* entry) {\n'
    '    g_android_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(entry);\n'
    '  }\n\n'
    '  static std::pair<HMODULE, PFN_vkGetInstanceProcAddr> loadVulkanLibrary() {\n'
    '    if (g_android_gipa)\n'
    '      return std::make_pair(nullptr, g_android_gipa);\n',
)

# 4. Forward DXVK Logger::emitMsg to host runtime.log with deduplication
replace(
    "src/util/log/log.cpp",
    "  void Logger::emitMsg(LogLevel level, const std::string& message) {",
    '  extern "C" void hp_dxvk_log(int level, const char* line);\n\n'
    '  void Logger::emitMsg(LogLevel level, const std::string& message) {\n'
    '    if (level >= LogLevel::Warn)\n'
    '      hp_dxvk_log(int(level), message.c_str());\n',
)

# 5. Wire Win32 Semaphore / Event / CloseHandle compatibility to host Win64 runtime handles
replace(
    "src/util/util_win32_compat.h",
    """inline HANDLE CreateSemaphoreA(
        SECURITY_ATTRIBUTES*  lpSemaphoreAttributes,
        LONG                  lInitialCount,
        LONG                  lMaximumCount,
        LPCSTR                lpName) {
/*
  dxvk::Logger::warn("CreateSemaphoreA not implemented.");
*/
  return nullptr;
}""",
    """extern "C" {
  void* hp_dxvk_sem_create(uint32_t initial, uint32_t max);
  void  hp_dxvk_sem_release(void* h);
  void  hp_dxvk_event_set(void* h);
  void  hp_dxvk_handle_close(void* h);
}

inline HANDLE CreateSemaphoreA(
        SECURITY_ATTRIBUTES*  lpSemaphoreAttributes,
        LONG                  lInitialCount,
        LONG                  lMaximumCount,
        LPCSTR                lpName) {
  (void)lpSemaphoreAttributes; (void)lpName;
  return reinterpret_cast<HANDLE>(hp_dxvk_sem_create(
    uint32_t(lInitialCount > 0 ? lInitialCount : 0),
    uint32_t(lMaximumCount > 0 ? lMaximumCount : 1)));
}""",
)
replace(
    "src/util/util_win32_compat.h",
    """inline BOOL ReleaseSemaphore(
        HANDLE hSemaphore,
        LONG   lReleaseCount,
        LONG*  lpPreviousCount) {
/*
  dxvk::Logger::warn("ReleaseSemaphore not implemented.");
*/
  return FALSE;
}

inline BOOL SetEvent(HANDLE hEvent) {
/*
  dxvk::Logger::warn("SetEvent not implemented.");
*/
  return FALSE;
}""",
    """inline BOOL ReleaseSemaphore(
        HANDLE hSemaphore,
        LONG   lReleaseCount,
        LONG*  lpPreviousCount) {
  if (lpPreviousCount) *lpPreviousCount = 0;
  if (!hSemaphore) return FALSE;
  for (LONG i = 0; i < lReleaseCount; i++)
    hp_dxvk_sem_release(hSemaphore);
  return TRUE;
}

inline BOOL SetEvent(HANDLE hEvent) {
  if (!hEvent) return FALSE;
  hp_dxvk_event_set(hEvent);
  return TRUE;
}""",
)
replace(
    "src/util/util_win32_compat.h",
    """inline BOOL CloseHandle(HANDLE hObject) {
/*
  dxvk::Logger::warn("CloseHandle not implemented.");
*/
  return FALSE;
}""",
    """inline BOOL CloseHandle(HANDLE hObject) {
  if (hObject) hp_dxvk_handle_close(hObject);
  return TRUE;
}""",
)

# 6. Register HpAndroidWSI in wsi_platform.h & wsi_platform.cpp (default on Android)
replace(
    "src/wsi/wsi_platform.h",
    "#if defined(DXVK_WSI_WIN32)\n  extern WsiBootstrap Win32WSI;\n#endif",
    "#if defined(DXVK_WSI_HP)\n  extern WsiBootstrap HpAndroidWSI;\n#endif\n"
    "#if defined(DXVK_WSI_WIN32)\n  extern WsiBootstrap Win32WSI;\n#endif",
)
replace(
    "src/wsi/wsi_platform.cpp",
    "#if defined(DXVK_WSI_WIN32)\n    &Win32WSI,\n#endif",
    "#if defined(DXVK_WSI_HP)\n    &HpAndroidWSI,\n#endif\n"
    "#if defined(DXVK_WSI_WIN32)\n    &Win32WSI,\n#endif",
)
replace(
    "src/wsi/wsi_platform.cpp",
    '#if defined(DXVK_WSI_WIN32)\n        hint = "Win32";\n#else\n        throw DxvkError("DXVK_WSI_DRIVER environment variable unset");\n#endif',
    '#if defined(DXVK_WSI_HP)\n        hint = "HP";\n#elif defined(DXVK_WSI_WIN32)\n        hint = "Win32";\n#else\n        throw DxvkError("DXVK_WSI_DRIVER environment variable unset");\n#endif',
)

# 7. Stub wsi_edid.cpp on Android (no libdisplay-info dependency needed)
(dst / "src" / "wsi" / "wsi_edid.cpp").write_text(
    '#include "wsi_edid.h"\n'
    'namespace dxvk::wsi {\n'
    '  std::optional<WsiDisplayMetadata> parseColorimetryInfo(const WsiEdidData&) {\n'
    '    return std::nullopt;\n'
    '  }\n'
    '}\n'
)

# 8. Android ANativeWindow surface-generation tracking in dxvk_presenter.h/.cpp
replace(
    "src/dxvk/dxvk_presenter.h",
    "    VkSurfaceKHR                m_surface     = VK_NULL_HANDLE;",
    "    VkSurfaceKHR                m_surface     = VK_NULL_HANDLE;\n"
    "    uint64_t                    m_surfaceGen  = 0;",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    '#include "dxvk_presenter.h"',
    '#include "dxvk_presenter.h"\n\n'
    'extern "C" uint64_t hp_wsi_surface_gen(void);',
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "    if (m_surface) {\n      vr = createSwapChain();",
    "    if (m_surface && m_surfaceGen != hp_wsi_surface_gen()) {\n"
    "      destroySurface();\n"
    "    }\n"
    "    if (m_surface) {\n      vr = createSwapChain();",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "    if (!m_surface) {\n      vr = createSurface();",
    "    if (!m_surface) {\n      m_surfaceGen = hp_wsi_surface_gen();\n      vr = createSurface();",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "  void Presenter::updateSwapChain() {\n    if (m_dirtySurface || m_dirtySwapchain) {",
    "  void Presenter::updateSwapChain() {\n"
    "    if (m_surface && m_surfaceGen != hp_wsi_surface_gen())\n"
    "      m_dirtySurface = true;\n"
    "    if (m_dirtySurface || m_dirtySwapchain) {",
    optional=True,
)

# 9. Android: ignore VK_SUBOPTIMAL_KHR (landscape preTransform mismatch) and cap swapchain image bloat
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """    if (m_acquireStatus != VK_SUCCESS && m_swapchain)
      Logger::info(str::format("Presenter: Got ", m_acquireStatus, ", recreating swapchain"));

    // If the swap chain is out of date, recreate it and retry. It
    // is possible that we do not get a new swap chain here, e.g.
    // because the window is minimized.
    if (m_acquireStatus != VK_SUCCESS || !m_swapchain) {""",
    """    if (m_acquireStatus != VK_SUCCESS && m_acquireStatus != VK_SUBOPTIMAL_KHR && m_swapchain) {
      Logger::info(str::format("[wsi-swapchain] acquire requested recreation result=", m_acquireStatus,
        " dirtySurface=", m_dirtySurface, " dirtySwapchain=", m_dirtySwapchain));
      Logger::info(str::format("Presenter: Got ", m_acquireStatus, ", recreating swapchain"));
    }

    // On Android landscape surfaces, VK_SUBOPTIMAL_KHR is returned every frame due to
    // IDENTITY preTransform vs compositor rotation. Only recreate on actual errors.
    if ((m_acquireStatus != VK_SUCCESS && m_acquireStatus != VK_SUBOPTIMAL_KHR) || !m_swapchain) {""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """    if (status == VK_SUCCESS) {
      PresenterSync& nextSync = m_semaphores.at(m_frameIndex);""",
    """    if (status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR) {
      PresenterSync& nextSync = m_semaphores.at(m_frameIndex);""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """    if (status != VK_SUCCESS) {
      Logger::info(str::format("Presenter: Got ", status, ", recreating swapchain"));

      m_dirtySwapchain = true;
    }""",
    """    if (status != VK_SUCCESS && status != VK_SUBOPTIMAL_KHR) {
      Logger::info(str::format("[wsi-swapchain] QueuePresent requests recreation result=", status,
        " dirtySurface=", m_dirtySurface, " dirtySwapchain(before)=", m_dirtySwapchain));
      Logger::info(str::format("Presenter: Got ", status, ", recreating swapchain"));
      m_dirtySwapchain = true;
    }""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "    uint32_t count = options.minSwapchainLatency ? minImageCount : (minImageCount + 1);",
    "    uint32_t count = (options.minSwapchainLatency || minImageCount >= 3u) ? minImageCount : (minImageCount + 1);",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "    swapInfo.minImageCount          = pickImageCount(minImageCount, maxImageCount);",
    """    swapInfo.minImageCount          = pickImageCount(minImageCount, maxImageCount);
    Logger::info(str::format("Presenter: Surface image limits min=", minImageCount,
        " max=", maxImageCount, " selected=", swapInfo.minImageCount));""",
)

# 9b. Explicit swapchain recreation diagnostics, gated by HP_WSI_TRACE.
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "  void Presenter::updateSwapChain() {",
    "  void Presenter::updateSwapChain() {\n"
    "    if ((m_dirtySurface || m_dirtySwapchain) && hpWsiTraceEnabled())\n"
    "      Logger::info(str::format(\"[wsi-swapchain] recreate begin dirtySurface=\", m_dirtySurface, "
    "\" dirtySwapchain=\", m_dirtySwapchain, \" surfaceGen=\", hp_wsi_surface_gen()));",
    optional=True,
)

# 9c. Android surface transform: keep IDENTITY because DXVK's swapchain
# coordinates are already landscape. Adreno 740 reports ROTATE_90 (0x2);
# applying that transform again rotates the rendered frame into portrait.
# Match the assignment independent of upstream whitespace or its current RHS.
presenter = dst / "src/dxvk/dxvk_presenter.cpp"
presenter_text = presenter.read_text()
transform_pattern = re.compile(r'(?m)^([ \t]*)swapInfo\.preTransform\s*=\s*[^;]+;')
def set_android_pretransform(match):
    indent = match.group(1)
    return (
        indent + "swapInfo.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;\n"
        + indent + 'Logger::info(str::format("[wsi-transform] current=",\n'
        + indent + '  caps.surfaceCapabilities.currentTransform, " supported=",\n'
        + indent + '  caps.surfaceCapabilities.supportedTransforms, " selected=IDENTITY (DXVK landscape coordinates)"));'
    )
presenter_text, transform_count = transform_pattern.subn(set_android_pretransform, presenter_text, count=1)
if transform_count != 1:
    sys.exit("prepare_269.py: could not locate swapInfo.preTransform assignment in src/dxvk/dxvk_presenter.cpp")
presenter.write_text(presenter_text)

# Explain why GPL is unavailable instead of forcing a feature whose interpolation
# requirements the driver may not satisfy.
replace(
    "src/dxvk/dxvk_device.cpp",
    '#include "dxvk_device.h"',
    '#include "dxvk_device.h"\n#include <atomic>',
)
replace(
    "src/dxvk/dxvk_device.cpp",
    """  bool DxvkDevice::canUseGraphicsPipelineLibrary() const {
    // Without graphicsPipelineLibraryIndependentInterpolationDecoration, we
    // cannot use this effectively in many games since no client API provides
    // interpoation qualifiers in vertex shaders.
    return m_features.extGraphicsPipelineLibrary.graphicsPipelineLibrary
        && m_properties.extGraphicsPipelineLibrary.graphicsPipelineLibraryIndependentInterpolationDecoration
        && m_options.enableGraphicsPipelineLibrary != Tristate::False;
  }""",
    """  bool DxvkDevice::canUseGraphicsPipelineLibrary() const {
    // Without graphicsPipelineLibraryIndependentInterpolationDecoration, we
    // cannot use this effectively in many games since no client API provides
    // interpoation qualifiers in vertex shaders.
    const bool feature = m_features.extGraphicsPipelineLibrary.graphicsPipelineLibrary;
    const bool independent = m_properties.extGraphicsPipelineLibrary.graphicsPipelineLibraryIndependentInterpolationDecoration;
    const bool enabled = m_options.enableGraphicsPipelineLibrary != Tristate::False;
    static std::atomic<bool> reported { false };
    if (!reported.exchange(true, std::memory_order_relaxed))
      Logger::info(str::format("[gpl-capability] feature=", feature,
        " independentInterpolation=", independent, " configEnabled=", enabled,
        " option=", int(m_options.enableGraphicsPipelineLibrary)));
    return feature && independent && enabled;
  }""",
)

# 10. Android/ARM64: portable prefetch shim, 32 MiB chunk cap, AND thread-safety lock in import*Resource()
replace(
    "src/dxvk/dxvk_memory.cpp",
    "#include <xmmintrin.h>",
    "#if defined(__x86_64__) || defined(__i386__)\n#include <xmmintrin.h>\n#else\n#define _MM_HINT_T0 3\nstatic inline void _mm_prefetch(const char* p, int) { __builtin_prefetch(p, 0, 3); }\n#endif",
)
replace(
    "src/dxvk/dxvk_memory.cpp",
    "VkDeviceSize chunkSize = MaxChunkSize;",
    "VkDeviceSize chunkSize = 32u << 20;",
    optional=True,
)
replace(
    "src/dxvk/dxvk_memory.cpp",
    """  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::importBufferResource(
    const VkBufferCreateInfo&         createInfo,
    const DxvkAllocationInfo&         allocationInfo,
    const DxvkBufferImportInfo&       importInfo) {
    Rc<DxvkResourceAllocation> allocation = m_allocationPool.create(this, nullptr);""",
    """  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::importBufferResource(
    const VkBufferCreateInfo&         createInfo,
    const DxvkAllocationInfo&         allocationInfo,
    const DxvkBufferImportInfo&       importInfo) {
    std::unique_lock lock(m_mutex);
    Rc<DxvkResourceAllocation> allocation = m_allocationPool.create(this, nullptr);""",
)
replace(
    "src/dxvk/dxvk_memory.cpp",
    """  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::importImageResource(
    const VkImageCreateInfo&          createInfo,
    const DxvkAllocationInfo&         allocationInfo,
          VkImage                     imageHandle) {
    Rc<DxvkResourceAllocation> allocation = m_allocationPool.create(this, nullptr);""",
    """  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::importImageResource(
    const VkImageCreateInfo&          createInfo,
    const DxvkAllocationInfo&         allocationInfo,
          VkImage                     imageHandle) {
    std::unique_lock lock(m_mutex);
    Rc<DxvkResourceAllocation> allocation = m_allocationPool.create(this, nullptr);""",
)


# 10b. Non-blocking GPU timestamp query ring for DXVK graphics command lists.
# The upstream GPLALL header uses a templated Rc declaration (for example
# Rc<DxvkCommandList> m_cmd;), so match the member name rather than its type.
def replace_regex(rel, pattern, replacement, flags=0):
    p = dst / rel
    t = p.read_text()
    updated, count = re.subn(pattern, replacement, t, count=1, flags=flags)
    if count != 1:
        sys.exit(f"prepare_269.py: regex did not match exactly once in {rel}: {pattern}")
    p.write_text(updated)

replace_regex(
    "src/dxvk/dxvk_context.h",
    r"(?m)^([ \t]*)([^\n;]*\bm_cmd\s*;)[ \t]*$",
    r"\1\2\n\1VkQueryPool m_hpGpuTimestampPool = VK_NULL_HANDLE;\n"
    r"\1uint32_t m_hpGpuTimestampCursor = 0u;\n"
    r"\1int32_t m_hpGpuTimestampActiveSlot = -1;\n"
    r"\1bool m_hpGpuTimestampPending[16] = { };\n"
    r"\1uint32_t m_hpGpuTimestampValidBits = 0u;",
)
replace(
    "src/dxvk/dxvk_context.cpp",
    '#include "dxvk_context.h"',
    '#include "dxvk_context.h"\n#include "../util/log/log.h"\n#include <atomic>\n#include <cstdlib>',
)
replace(
    "src/dxvk/dxvk_context.cpp",
    "namespace dxvk {",
    """namespace dxvk {
  static void hpReportGpuTimestamp(double ms) {
    struct Stats {
      std::atomic<uint32_t> count { 0u };
      std::atomic<uint64_t> totalNs { 0u };
      std::atomic<uint64_t> maxNs { 0u };
    };
    static Stats stats;
    uint64_t ns = uint64_t(ms * 1000000.0);
    stats.totalNs.fetch_add(ns, std::memory_order_relaxed);
    uint64_t oldMax = stats.maxNs.load(std::memory_order_relaxed);
    while (oldMax < ns && !stats.maxNs.compare_exchange_weak(oldMax, ns, std::memory_order_relaxed)) { }
    if (stats.count.fetch_add(1u, std::memory_order_relaxed) + 1u >= 150u) {
      uint32_t count = stats.count.exchange(0u, std::memory_order_relaxed);
      uint64_t total = stats.totalNs.exchange(0u, std::memory_order_relaxed);
      uint64_t maximum = stats.maxNs.exchange(0u, std::memory_order_relaxed);
      if (count) Logger::info(str::format("[gpu-timestamp] samples=", count,
        " execution_ms avg=", double(total) / double(count) / 1000000.0,
        " max=", double(maximum) / 1000000.0));
    }
  }
  static bool hpGpuTimestampEnabled() {
    static const bool enabled = [] {
      const char* value = std::getenv("HP_GPU_TIMESTAMPS");
      return value && value[0] && value[0] != '0';
    }();
    return enabled;
  }""",
)
replace(
    "src/dxvk/dxvk_context.cpp",
    "m_implicitResolves(device) {",
    """m_implicitResolves(device) {
  if (hpGpuTimestampEnabled()) {
    m_hpGpuTimestampValidBits = m_device->adapter()->getTimestampValidBits();
    const auto& limits = m_device->properties().core.properties.limits;
    if (limits.timestampComputeAndGraphics && m_hpGpuTimestampValidBits) {
      VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
      info.queryType = VK_QUERY_TYPE_TIMESTAMP;
      info.queryCount = 32u;
      VkResult vr = m_device->vkd()->vkCreateQueryPool(
        m_device->vkd()->device(), &info, nullptr, &m_hpGpuTimestampPool);
      if (vr != VK_SUCCESS) {
        m_hpGpuTimestampPool = VK_NULL_HANDLE;
        Logger::warn(str::format("[gpu-timestamp] query pool creation failed: ", vr));
      } else {
        Logger::info(str::format("[gpu-timestamp] enabled validBits=",
          m_hpGpuTimestampValidBits, " period_ns=", limits.timestampPeriod));
      }
    } else {
      Logger::info(str::format("[gpu-timestamp] unsupported timestampComputeAndGraphics=",
        limits.timestampComputeAndGraphics, " queueTimestampValidBits=", m_hpGpuTimestampValidBits));
    }
  }""",
)
replace_regex(
    "src/dxvk/dxvk_context.cpp",
    r"(DxvkContext::~DxvkContext\(\)\s*\{)",
    r"""\1
  if (m_hpGpuTimestampPool != VK_NULL_HANDLE) {
    m_device->waitForIdle();
    m_device->vkd()->vkDestroyQueryPool(m_device->vkd()->device(), m_hpGpuTimestampPool, nullptr);
    m_hpGpuTimestampPool = VK_NULL_HANDLE;
  }""",
)
replace_regex(
    "src/dxvk/dxvk_context.cpp",
    r"(void DxvkContext::beginRecording\([^\n]*\) \{[\s\S]*?m_cmd->init\(\);)",
    r"""\1
  m_hpGpuTimestampActiveSlot = -1;
  if (m_hpGpuTimestampPool != VK_NULL_HANDLE) {
    auto vk = m_device->vkd();
    for (uint32_t slot = 0; slot < 16u; slot++) {
      if (!m_hpGpuTimestampPending[slot]) continue;
      uint64_t values[4] = { 0u, 0u, 0u, 0u };
      VkResult vr = vk->vkGetQueryPoolResults(vk->device(), m_hpGpuTimestampPool,
        slot * 2u, 2u, sizeof(values), values, sizeof(uint64_t) * 2u,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
      if (vr == VK_SUCCESS && values[1] && values[3]) {
        uint64_t mask = m_hpGpuTimestampValidBits >= 64u ? ~uint64_t(0)
          : ((uint64_t(1) << m_hpGpuTimestampValidBits) - 1u);
        uint64_t ticks = (values[2] - values[0]) & mask;
        hpReportGpuTimestamp(double(ticks) *
          double(m_device->properties().core.properties.limits.timestampPeriod) / 1000000.0);
        m_hpGpuTimestampPending[slot] = false;
      }
    }
    for (uint32_t n = 0; n < 16u; n++) {
      uint32_t slot = (m_hpGpuTimestampCursor + n) % 16u;
      if (m_hpGpuTimestampPending[slot]) continue;
      m_hpGpuTimestampCursor = (slot + 1u) % 16u;
      m_hpGpuTimestampActiveSlot = int32_t(slot);
      uint32_t query = slot * 2u;
      m_cmd->cmdResetQueryPool(DxvkCmdBuffer::ExecBuffer, m_hpGpuTimestampPool, query, 2u);
      m_cmd->cmdWriteTimestamp(DxvkCmdBuffer::ExecBuffer,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_hpGpuTimestampPool, query);
      m_hpGpuTimestampPending[slot] = true;
      break;
    }
  }""",
)
replace(
    "src/dxvk/dxvk_context.cpp",
    """    this->endCurrentCommands();
    this->relocateQueuedResources();""",
    """    this->endCurrentCommands();
    if (m_hpGpuTimestampActiveSlot >= 0 && m_hpGpuTimestampPool != VK_NULL_HANDLE) {
      uint32_t query = uint32_t(m_hpGpuTimestampActiveSlot) * 2u + 1u;
      m_cmd->cmdWriteTimestamp(DxvkCmdBuffer::ExecBuffer,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_hpGpuTimestampPool, query);
      m_hpGpuTimestampActiveSlot = -1;
    }
    this->relocateQueuedResources();""",
)

# 11. Single shared library: avoid duplicate Logger::s_instance between d3d11_main and dxgi_main
replace(
    "src/dxgi/dxgi_main.cpp",
    '  Logger Logger::s_instance("dxgi.log");\n',
    '  // logger instance: see d3d11_main.cpp (single library)\n',
)

# 12. Quiet harmless stubbed EDID metadata warning
replace(
    "src/dxgi/dxgi_output.cpp",
    'Logger::err("DXGI: Failed to parse display metadata + colorimetry info, using blank.");',
    'Logger::info("DXGI: Using default display metadata on Android WSI.");',
)

# 13. Persistent on-disk VkPipelineCache for DXVK 2.6.9 (saves compiled GPU binaries across restarts)
replace(
    "src/dxvk/dxvk_device.h",
    """    void waitForIdle();
    
  private:""",
    """    void waitForIdle();

    VkPipelineCache hpPipelineCache() const { return m_hpPipeCache; }
    void saveHpPipelineCache();
    VkResult createHpGraphicsPipelines(uint32_t count, const VkGraphicsPipelineCreateInfo* infos, VkPipeline* pipelines) const;
    VkResult createHpComputePipelines(uint32_t count, const VkComputePipelineCreateInfo* infos, VkPipeline* pipelines) const;
    
  private:""",
)
replace(
    "src/dxvk/dxvk_device.h",
    """    Rc<vk::DeviceFn>            m_vkd;
    D3DKMT_HANDLE               m_kmtLocal = 0;""",
    """    Rc<vk::DeviceFn>            m_vkd;
    VkPipelineCache             m_hpPipeCache = VK_NULL_HANDLE;
    D3DKMT_HANDLE               m_kmtLocal = 0;
    static VkPipelineCache initHpPipelineCache(const Rc<vk::DeviceFn>& vkd);""",
)
replace(
    "src/dxvk/dxvk_device.cpp",
    '#include "framepacer/dxvk_framepacer.h"\n',
    """#include "framepacer/dxvk_framepacer.h"
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <vector>

extern "C" const char* hp_userdir(void);
static dxvk::DxvkDevice* g_hpPipeCacheDev = nullptr;
static dxvk::mutex g_hpPipeCacheMu;
static dxvk::mutex g_hpPipeCacheAccessMu;
extern "C" void hp_dxvk_save_pipeline_cache(void) {
  std::lock_guard<dxvk::mutex> lk(g_hpPipeCacheMu);
  if (g_hpPipeCacheDev) g_hpPipeCacheDev->saveHpPipelineCache();
}
""",
)
replace(
    "src/dxvk/dxvk_device.cpp",
    """    m_vkd               (vkd),
    m_debugFlags        (instance->debugFlags()),""",
    """    m_vkd               (vkd),
    m_hpPipeCache       (initHpPipelineCache(vkd)),
    m_debugFlags        (instance->debugFlags()),""",
)
replace(
    "src/dxvk/dxvk_device.cpp",
    """      else
        m_kmtLocal = create.hDevice;
    }

  }""",
    """      else
        m_kmtLocal = create.hDevice;
    }
    {
      std::lock_guard<dxvk::mutex> lk(g_hpPipeCacheMu);
      g_hpPipeCacheDev = this;
    }
  }

  static std::string hpPipeCachePath() {
    const char* dir = std::getenv("DXVK_STATE_CACHE_PATH_269");
    if (!dir || !*dir) dir = std::getenv("DXVK_STATE_CACHE_PATH");
    if (dir && *dir) return std::string(dir) + "/vk_pipeline.cache";
    const char* u = hp_userdir();
    if (u && *u) return std::string(u) + "/dxvk269_cache/vk_pipeline.cache";
    return std::string();
  }

  VkPipelineCache DxvkDevice::initHpPipelineCache(const Rc<vk::DeviceFn>& vkd) {
    std::vector<char> blob;
    std::string p = hpPipeCachePath();
    if (p.empty()) {
      Logger::warn("DXVK-269: pipeline cache path unavailable; using memory-only cache");
    } else {
      FILE* f = std::fopen(p.c_str(), "rb");
      if (f) {
        if (std::fseek(f, 0, SEEK_END) == 0) {
          long sz = std::ftell(f);
          if (sz > 0 && sz < (128l << 20)) {
            std::rewind(f);
            blob.resize(size_t(sz));
            if (std::fread(blob.data(), 1, blob.size(), f) != blob.size()) {
              blob.clear();
              Logger::warn("DXVK-269: pipeline cache file read failed");
            } else {
              Logger::info(str::format("DXVK-269: pipeline cache file read bytes=", blob.size(), " path=", p));
            }
          } else if (sz > 0) {
            Logger::warn(str::format("DXVK-269: pipeline cache file exceeds size limit bytes=", sz));
          }
        } else {
          Logger::warn("DXVK-269: pipeline cache seek failed");
        }
        std::fclose(f);
      } else {
        Logger::info(str::format("DXVK-269: no persisted VkPipelineCache at ", p));
      }
    }
    VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    ci.initialDataSize = blob.size();
    ci.pInitialData = blob.empty() ? nullptr : blob.data();
    VkPipelineCache cache = VK_NULL_HANDLE;
    if (vkd->vkCreatePipelineCache(vkd->device(), &ci, nullptr, &cache) == VK_SUCCESS) {
      if (blob.empty())
        Logger::info(str::format("DXVK-269: created empty VkPipelineCache path=", p));
      else
        Logger::info(str::format("DXVK-269: VkPipelineCache loaded bytes=", blob.size(), " (", blob.size() / 1024, " KiB) path=", p));
      return cache;
    }
    // A driver update or a truncated cache can invalidate the serialized data.
    // Retry with an empty cache instead of disabling pipeline caching for this run.
    if (!blob.empty()) {
      Logger::warn("DXVK-269: stored VkPipelineCache is incompatible or corrupted; rebuilding empty cache");
      blob.clear();
      ci.initialDataSize = 0;
      ci.pInitialData = nullptr;
      if (vkd->vkCreatePipelineCache(vkd->device(), &ci, nullptr, &cache) == VK_SUCCESS)
        return cache;
    }
    Logger::warn("DXVK-269: unable to create VkPipelineCache; continuing without persistent pipeline cache");
    return VK_NULL_HANDLE;
  }

  void DxvkDevice::saveHpPipelineCache() {
    std::lock_guard<dxvk::mutex> accessLock(g_hpPipeCacheAccessMu);
    if (!m_hpPipeCache) return;
    std::string p = hpPipeCachePath();
    if (p.empty()) return;
    size_t sz = 0;
    VkResult queryResult = m_vkd->vkGetPipelineCacheData(m_vkd->device(), m_hpPipeCache, &sz, nullptr);
    if (queryResult != VK_SUCCESS || sz == 0) {
      Logger::info(str::format("DXVK-269: VkPipelineCache size query result=", int(queryResult), " bytes=", sz));
      return;
    }
    std::vector<char> blob(sz);
    VkResult dataResult = m_vkd->vkGetPipelineCacheData(m_vkd->device(), m_hpPipeCache, &sz, blob.data());
    if (dataResult != VK_SUCCESS || sz == 0) {
      Logger::warn(str::format("DXVK-269: VkPipelineCache data read failed result=", int(dataResult), " bytes=", sz, "; previous cache kept"));
      return;
    }
    std::string tmp = p + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
      Logger::warn(str::format("DXVK-269: cannot open pipeline-cache temp file: ", tmp));
      return;
    }
    bool ok = (std::fwrite(blob.data(), 1, sz, f) == sz)
           && (std::fflush(f) == 0) && (::fsync(::fileno(f)) == 0);
    if (std::fclose(f) != 0) ok = false;
    if (ok && std::rename(tmp.c_str(), p.c_str()) == 0) {
      Logger::info(str::format("DXVK-269: VkPipelineCache saved bytes=", sz, " (", sz / 1024, " KiB) path=", p));
    } else {
      std::remove(tmp.c_str());
      Logger::warn("DXVK-269: pipeline-cache write/rename failed; previous cache kept");
    }
  }

  // Vulkan internally synchronizes concurrent vkCreate*Pipelines access to a
  // normal VkPipelineCache. Do not serialize DXVK worker threads here: the
  // external mutex is reserved for serializing cache snapshot/write operations.
  VkResult DxvkDevice::createHpGraphicsPipelines(uint32_t count,
      const VkGraphicsPipelineCreateInfo* infos, VkPipeline* pipelines) const {
    return m_vkd->vkCreateGraphicsPipelines(
      m_vkd->device(), m_hpPipeCache, count, infos, nullptr, pipelines);
  }

  VkResult DxvkDevice::createHpComputePipelines(uint32_t count,
      const VkComputePipelineCreateInfo* infos, VkPipeline* pipelines) const {
    return m_vkd->vkCreateComputePipelines(
      m_vkd->device(), m_hpPipeCache, count, infos, nullptr, pipelines);
  }""",
)
replace(
    "src/dxvk/dxvk_device.cpp",
    """    // Stop workers explicitly in order to prevent
    // access to structures that are being destroyed.
    m_objects.pipelineManager().stopWorkerThreads();
  }""",
    """    // Stop workers explicitly in order to prevent
    // access to structures that are being destroyed.
    m_objects.pipelineManager().stopWorkerThreads();

    {
      std::lock_guard<dxvk::mutex> lk(g_hpPipeCacheMu);
      if (g_hpPipeCacheDev == this) g_hpPipeCacheDev = nullptr;
    }
    saveHpPipelineCache();
    if (m_hpPipeCache) {
      m_vkd->vkDestroyPipelineCache(m_vkd->device(), m_hpPipeCache, nullptr);
      m_hpPipeCache = VK_NULL_HANDLE;
    }
  }""",
)
replace(
    "src/dxvk/dxvk_graphics.cpp",
    "vk->vkCreateGraphicsPipelines(vk->device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);",
    "m_device->createHpGraphicsPipelines(1, &info, &pipeline);",
)
replace(
    "src/dxvk/dxvk_shader.cpp",
    "vk->vkCreateGraphicsPipelines(vk->device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);",
    "m_device->createHpGraphicsPipelines(1, &info, &pipeline);",
)
replace(
    "src/dxvk/dxvk_shader.cpp",
    "vk->vkCreateComputePipelines(vk->device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);",
    "m_device->createHpComputePipelines(1, &info, &pipeline);",
)
replace(
    "src/dxvk/dxvk_compute.cpp",
    """    VkResult vr = vk->vkCreateComputePipelines(vk->device(),
          VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);""",
    """    VkResult vr = m_device->createHpComputePipelines(1, &info, &pipeline);""",
)


# 14. Optional WSI blocking diagnostics (Acquire / fence reuse / QueuePresent).
# Disabled by default; HP_WSI_TRACE=1 enables sampled 150-call aggregates.
replace(
    "src/dxvk/dxvk_presenter.cpp",
    '''#include <algorithm>

#include "dxvk_device.h"''',
    '''#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "dxvk_device.h"''',
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "namespace dxvk {",
    """namespace dxvk {

  static bool hpWsiTraceEnabled() {
    static const bool enabled = [] {
      const char* e = std::getenv("HP_WSI_TRACE");
      return e && *e && e[0] != '0';
    }();
    return enabled;
  }

  static std::atomic<uint32_t> hpWsiAcquiredPending { 0u };

  template<typename F>
  static VkResult hpTraceWsiCall(const char* stage, F&& call) {
    if (!hpWsiTraceEnabled())
      return call();

    const uint32_t pendingAtCall = stage[0] == 'p'
      ? hpWsiAcquiredPending.load(std::memory_order_relaxed) : 0u;
    const auto start = std::chrono::steady_clock::now();
    VkResult result = call();
    const uint64_t elapsed = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now() - start).count());

    uint32_t pending = hpWsiAcquiredPending.load(std::memory_order_relaxed);
    if (stage[0] == 'a' && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
      pending = hpWsiAcquiredPending.fetch_add(1u, std::memory_order_relaxed) + 1u;
    else if (stage[0] == 'p') {
      uint32_t old = hpWsiAcquiredPending.load(std::memory_order_relaxed);
      while (old && !hpWsiAcquiredPending.compare_exchange_weak(
          old, old - 1u, std::memory_order_relaxed)) { }
      pending = old ? old : 0u;
    }

    struct Bucket {
      std::atomic<uint32_t> count { 0 };
      std::atomic<uint32_t> success { 0 };
      std::atomic<uint32_t> suboptimal { 0 };
      std::atomic<uint32_t> other { 0 };
      std::atomic<uint64_t> totalNs { 0 };
      std::atomic<uint64_t> maxNs { 0 };
      std::atomic<uint64_t> pendingTotal { 0 };
      std::atomic<uint32_t> pendingMax { 0 };
      std::atomic<uint32_t> lt1ms { 0 };
      std::atomic<uint32_t> ms1to4 { 0 };
      std::atomic<uint32_t> ms4to8 { 0 };
      std::atomic<uint32_t> ms8to16 { 0 };
      std::atomic<uint32_t> ms16to33 { 0 };
      std::atomic<uint32_t> ge33ms { 0 };
    };
    static Bucket acquire, fence, present;
    static std::atomic<uint64_t> presentSequence { 0 };
    static std::atomic<uint32_t> slowLogCount { 0 };
    Bucket& bucket = stage[0] == 'a' ? acquire : stage[0] == 'f' ? fence : present;
    const uint32_t pendingBefore = stage[0] == 'p' ? pendingAtCall : pending;
    if (elapsed < 1000000ull) bucket.lt1ms.fetch_add(1, std::memory_order_relaxed);
    else if (elapsed < 4000000ull) bucket.ms1to4.fetch_add(1, std::memory_order_relaxed);
    else if (elapsed < 8000000ull) bucket.ms4to8.fetch_add(1, std::memory_order_relaxed);
    else if (elapsed < 16000000ull) bucket.ms8to16.fetch_add(1, std::memory_order_relaxed);
    else if (elapsed < 33000000ull) bucket.ms16to33.fetch_add(1, std::memory_order_relaxed);
    else bucket.ge33ms.fetch_add(1, std::memory_order_relaxed);
    const uint64_t sequence = stage[0] == 'p'
      ? presentSequence.fetch_add(1, std::memory_order_relaxed) + 1u : 0u;
    /* FIFO Present commonly takes several milliseconds; only log genuinely slow
     * Present calls so diagnostics do not add synchronous I/O to normal frames. */
    if ((stage[0] == 'p' && elapsed >= 16000000ull) ||
        (stage[0] != 'p' && elapsed >= 2000000ull)) {
      uint32_t logged = slowLogCount.fetch_add(1, std::memory_order_relaxed);
      if (logged < 96u)
        Logger::info(str::format("[wsi-slow] stage=", stage, " seq=", sequence,
          " elapsed_ms=", double(elapsed) / 1000000.0,
          " pending_before=", pendingBefore, " pending_after=", pending,
          " result=", result));
    }
    bucket.pendingTotal.fetch_add(pending, std::memory_order_relaxed);
    uint32_t oldPendingMax = bucket.pendingMax.load(std::memory_order_relaxed);
    while (oldPendingMax < pending && !bucket.pendingMax.compare_exchange_weak(
        oldPendingMax, pending, std::memory_order_relaxed)) { }
    bucket.totalNs.fetch_add(elapsed, std::memory_order_relaxed);
    if (result == VK_SUCCESS)
      bucket.success.fetch_add(1, std::memory_order_relaxed);
    else if (result == VK_SUBOPTIMAL_KHR)
      bucket.suboptimal.fetch_add(1, std::memory_order_relaxed);
    else
      bucket.other.fetch_add(1, std::memory_order_relaxed);
    uint64_t oldMax = bucket.maxNs.load(std::memory_order_relaxed);
    while (oldMax < elapsed && !bucket.maxNs.compare_exchange_weak(
        oldMax, elapsed, std::memory_order_relaxed)) { }
    uint32_t count = bucket.count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
      static std::atomic<uint32_t> unexpected { 0 };
      uint32_t n = unexpected.fetch_add(1, std::memory_order_relaxed);
      if (n < 24)
        Logger::warn(str::format("[wsi-result] stage=", stage, " unexpected VkResult=", result));
    }
    if (count % 150u == 0) {
      uint64_t total = bucket.totalNs.exchange(0, std::memory_order_relaxed);
      uint64_t maximum = bucket.maxNs.exchange(0, std::memory_order_relaxed);
      uint64_t pendingTotal = bucket.pendingTotal.exchange(0, std::memory_order_relaxed);
      uint32_t pendingMax = bucket.pendingMax.exchange(0, std::memory_order_relaxed);
      uint32_t ok = bucket.success.exchange(0, std::memory_order_relaxed);
      uint32_t sub = bucket.suboptimal.exchange(0, std::memory_order_relaxed);
      uint32_t other = bucket.other.exchange(0, std::memory_order_relaxed);
      Logger::info(str::format("[wsi-result] stage=", stage, " calls=150 success=", ok,
        " suboptimal=", sub, " other=", other, " last=", result));
      const uint32_t b0 = bucket.lt1ms.exchange(0, std::memory_order_relaxed);
      const uint32_t b1 = bucket.ms1to4.exchange(0, std::memory_order_relaxed);
      const uint32_t b2 = bucket.ms4to8.exchange(0, std::memory_order_relaxed);
      const uint32_t b3 = bucket.ms8to16.exchange(0, std::memory_order_relaxed);
      const uint32_t b4 = bucket.ms16to33.exchange(0, std::memory_order_relaxed);
      const uint32_t b5 = bucket.ge33ms.exchange(0, std::memory_order_relaxed);
      const uint32_t hist[6] = { b0, b1, b2, b3, b4, b5 };
      auto percentileBucket = [&] (uint32_t percentile) {
        const uint32_t target = (150u * percentile + 99u) / 100u;
        uint32_t cumulative = 0;
        for (uint32_t i = 0; i < 6u; i++) {
          cumulative += hist[i];
          if (cumulative >= target) return i;
        }
        return 6u;
      };
      Logger::info(str::format("[wsi-trace] ", stage, " 150 calls avg=",
        double(total) / 150000000.0, "ms max=", double(maximum) / 1000000.0, "ms",
        " p50_bucket=", percentileBucket(50), " p95_bucket=", percentileBucket(95),
        " bucketLegend=0:<1ms,1:1-4ms,2:4-8ms,3:8-16ms,4:16-33ms,5:>=33ms",
        " buckets_us(<1000,1000-4000,4000-8000,8000-16000,16000-33000,>=33000)=",
        b0, ",", b1, ",", b2, ",", b3, ",", b4, ",", b5,
        " acquired_not_presented_avg=", double(pendingTotal) / 150.0,
        " acquired_not_presented_max=", pendingMax,
        " (CPU-side acquire-to-present depth; not GPU in-flight count)"));
    }
    return result;
  }""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """      m_acquireStatus = m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
        m_swapchain, std::numeric_limits<uint64_t>::max(),
        sync.acquire, VK_NULL_HANDLE, &m_imageIndex);""",
    """      m_acquireStatus = hpTraceWsiCall("acquire", [&] {
        return m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
          m_swapchain, std::numeric_limits<uint64_t>::max(),
          sync.acquire, VK_NULL_HANDLE, &m_imageIndex);
      });""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """      m_acquireStatus = m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
        m_swapchain, std::numeric_limits<uint64_t>::max(),
        sync.acquire, VK_NULL_HANDLE, &m_imageIndex);""",
    """      m_acquireStatus = hpTraceWsiCall("acquire", [&] {
        return m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
          m_swapchain, std::numeric_limits<uint64_t>::max(),
          sync.acquire, VK_NULL_HANDLE, &m_imageIndex);
      });""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """        m_acquireStatus = m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
          m_swapchain, std::numeric_limits<uint64_t>::max(),
          nextSync.acquire, VK_NULL_HANDLE, &m_imageIndex);""",
    """        m_acquireStatus = hpTraceWsiCall("acquire", [&] {
          return m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
            m_swapchain, std::numeric_limits<uint64_t>::max(),
            nextSync.acquire, VK_NULL_HANDLE, &m_imageIndex);
        });""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """    VkResult status = m_vkd->vkQueuePresentKHR(
      m_device->queues().graphics.queueHandle, &info);""",
    """    VkResult status = hpTraceWsiCall("present", [&] {
      return m_vkd->vkQueuePresentKHR(
        m_device->queues().graphics.queueHandle, &info);
    });""",
)
replace(
    "src/dxvk/dxvk_presenter.cpp",
    """    VkResult vr = m_vkd->vkWaitForFences(m_vkd->device(),
      1, &sync.fence, VK_TRUE, ~0ull);""",
    """    VkResult vr = hpTraceWsiCall("fence", [&] {
      return m_vkd->vkWaitForFences(m_vkd->device(),
        1, &sync.fence, VK_TRUE, ~0ull);
    });""",
)

# 15. Explicit MAILBOX/FIFO A/B selector. Never changes the default mode.
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "    Tristate tearFree = m_device->config().tearFree;",
    """    const char* forcedMode = std::getenv("HP_DXVK_PRESENT_MODE");
#ifdef __ANDROID__
    // FIFO is the Android default: the host bridge already paces frames, while
    // MAILBOX lets DXVK submit replacement frames continuously and can starve
    // SurfaceFlinger / the Android UI under sustained GPU load.
    if (!forcedMode || !forcedMode[0])
      forcedMode = "fifo";
#endif
    if (forcedMode && forcedMode[0] == 'm') {
      for (uint32_t i = 0; i < numSupported; i++)
        if (pSupported[i] == VK_PRESENT_MODE_MAILBOX_KHR)
          return VK_PRESENT_MODE_MAILBOX_KHR;
    }
    if (forcedMode && forcedMode[0] == 'f') {
      for (uint32_t i = 0; i < numSupported; i++)
        if (pSupported[i] == VK_PRESENT_MODE_FIFO_KHR)
          return VK_PRESENT_MODE_FIFO_KHR;
    }

    Tristate tearFree = m_device->config().tearFree;""",
)


# 16. Profile CPU-side DXVK queue submission and queue-capacity backpressure.
# This distinguishes a driver-side vkQueueSubmit stall from GPU execution time.
replace_regex(
    "src/dxvk/dxvk_queue.cpp",
    r"(#include [^\n]+\n)",
    r"\1" + "\n#include <atomic>\n#include <chrono>\n#include <cstdlib>\n",
)
replace(
    "src/dxvk/dxvk_queue.cpp",
    "namespace dxvk {",
    """namespace dxvk {
  static bool hpQueueTraceEnabled() {
    static const bool enabled = [] {
      const char* e = std::getenv("HP_WSI_TRACE");
      return e && *e && e[0] != '0';
    }();
    return enabled;
  }

  static void hpReportQueueTiming(const char* stage, uint64_t elapsedNs) {
    if (!hpQueueTraceEnabled()) return;
    struct Stats {
      std::atomic<uint32_t> count { 0u };
      std::atomic<uint64_t> totalNs { 0u };
      std::atomic<uint64_t> maxNs { 0u };
      std::atomic<uint32_t> ge1ms { 0u };
      std::atomic<uint32_t> ge4ms { 0u };
      std::atomic<uint32_t> ge16ms { 0u };
    };
    static Stats submitStats, backpressureStats;
    Stats& stats = stage[0] == 'v' ? submitStats : backpressureStats;
    stats.totalNs.fetch_add(elapsedNs, std::memory_order_relaxed);
    uint64_t oldMax = stats.maxNs.load(std::memory_order_relaxed);
    while (oldMax < elapsedNs && !stats.maxNs.compare_exchange_weak(
        oldMax, elapsedNs, std::memory_order_relaxed)) { }
    if (elapsedNs >= 1000000ull) stats.ge1ms.fetch_add(1u, std::memory_order_relaxed);
    if (elapsedNs >= 4000000ull) stats.ge4ms.fetch_add(1u, std::memory_order_relaxed);
    if (elapsedNs >= 16000000ull) stats.ge16ms.fetch_add(1u, std::memory_order_relaxed);
    if (stats.count.fetch_add(1u, std::memory_order_relaxed) + 1u >= 150u) {
      uint32_t count = stats.count.exchange(0u, std::memory_order_relaxed);
      uint64_t total = stats.totalNs.exchange(0u, std::memory_order_relaxed);
      uint64_t maximum = stats.maxNs.exchange(0u, std::memory_order_relaxed);
      uint32_t ge1 = stats.ge1ms.exchange(0u, std::memory_order_relaxed);
      uint32_t ge4 = stats.ge4ms.exchange(0u, std::memory_order_relaxed);
      uint32_t ge16 = stats.ge16ms.exchange(0u, std::memory_order_relaxed);
      if (count)
        Logger::info(str::format("[queue-timing] stage=", stage, " calls=", count,
          " avg_ms=", double(total) / double(count) / 1000000.0,
          " max_ms=", double(maximum) / 1000000.0,
          " ge1ms=", ge1, " ge4ms=", ge4, " ge16ms=", ge16));
    }
  }""",
)
replace(
    "src/dxvk/dxvk_queue.cpp",
    """    m_finishCond.wait(lock, [this] {
      return m_submitQueue.size() + m_finishQueue.size() <= MaxNumQueuedCommandBuffers;
    });""",
    """    auto hpQueueWaitStart = std::chrono::steady_clock::now();
    m_finishCond.wait(lock, [this] {
      return m_submitQueue.size() + m_finishQueue.size() <= MaxNumQueuedCommandBuffers;
    });
    hpReportQueueTiming("queue-backpressure", uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - hpQueueWaitStart).count()));""",
)
replace(
    "src/dxvk/dxvk_queue.cpp",
    """          entry.result = entry.submit.cmdList->submit(
            m_semaphores, m_timelines, trackedSubmitId);
          entry.timelines = m_timelines;""",
    """          auto hpVkSubmitStart = std::chrono::steady_clock::now();
          entry.result = entry.submit.cmdList->submit(
            m_semaphores, m_timelines, trackedSubmitId);
          hpReportQueueTiming("vk-queue-submit", uint64_t(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - hpVkSubmitStart).count()));
          entry.timelines = m_timelines;""",
)


# Record SHA256 of prepare_269.py for incremental builds
sha = hashlib.sha256(pathlib.Path(__file__).read_bytes()).hexdigest()
(dst / "PREPARE_269_SHA256").write_text(sha + "\n")
print(f"[dxvk-269] prepared {dst} cleanly (sha={sha[:12]})")