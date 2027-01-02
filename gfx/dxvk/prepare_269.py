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

def replace_all(rel, old, new, expected=None):
    """Replace every exact call site and fail if upstream source changed."""
    p = dst / rel
    t = p.read_text()
    count = t.count(old)
    if count == 0 or (expected is not None and count != expected):
        sys.exit(f"prepare_269.py: expected {expected if expected is not None else 'at least 1'} matches in {rel}, found {count}:\n{old[:200]}")
    p.write_text(t.replace(old, new))

def once(old, new, label, expected=1):
    """Replace one expected DXVK memory-allocation call site."""
    rel = "src/dxvk/dxvk_memory.cpp"
    p = dst / rel
    t = p.read_text()
    count = t.count(old)
    if count != expected:
        sys.exit(f"prepare_269.py: expected {expected} matches for {label} in {rel}, found {count}:\n{old[:200]}")
    p.write_text(t.replace(old, new, 1))

# ---- Indirect draw batching: allow padded argument records ----------------
# Keep sequences limited to consecutive offsets and the same D3D11 state.
replace("src/d3d11/d3d11_context.h",
        """    static uint32_t GetIndirectCommandStride(const D3D11CmdDrawIndirectData* cmdData, uint32_t offset, uint32_t minStride) {
      if (likely(cmdData->stride))
        return cmdData->offset + cmdData->count * cmdData->stride == offset ? cmdData->stride : 0;

      uint32_t stride = offset - cmdData->offset;
      return stride >= minStride && stride <= 32 ? stride : 0;
    }""",
        """    static uint32_t GetIndirectCommandStride(const D3D11CmdDrawIndirectData* cmdData, uint32_t offset, uint32_t minStride) {
      if (likely(cmdData->stride)) {
        const uint32_t stride = cmdData->stride;
        if (stride < minStride || (stride & 3u))
          return 0;
        const uint64_t nextOffset = uint64_t(cmdData->offset)
          + uint64_t(cmdData->count) * uint64_t(stride);
        return nextOffset == uint64_t(offset) ? stride : 0;
      }

      if (offset <= cmdData->offset)
        return 0;

      const uint32_t stride = offset - cmdData->offset;
      return stride >= minStride && (stride & 3u) == 0u ? stride : 0;
    }""")

# ---- Actual Vulkan multi-draw telemetry ----------------------------------
# Count only the branch that records one vkCmdDrawIndexedIndirect with drawCount > 1.
replace("src/dxvk/dxvk_context.cpp", "#include <algorithm>\n",
        "#include <algorithm>\n#include <atomic>\n#include <cstdlib>\n")
replace("src/dxvk/dxvk_context.cpp",
        """        m_cmd->addStatCtr(DxvkStatCounter::CmdDrawCalls, 1u);

        if (unroll) {
          // Assume this is an automatically merged draw, if the app
          // explicitly uses multidraw then don't count it as merged.""",
        """        static const bool hpMultiDrawTrace = [] { const char* e = std::getenv("HP_DXVK_MULTIDRAW_TRACE"); return e && *e && std::atoi(e) != 0; }();
        if (Indexed && hpMultiDrawTrace && count > 1u) {
          static std::atomic<uint64_t> hpMultiDrawCalls { 0 };
          static std::atomic<uint64_t> hpMultiDrawDraws { 0 };
          const uint64_t calls = hpMultiDrawCalls.fetch_add(1, std::memory_order_relaxed) + 1;
          const uint64_t draws = hpMultiDrawDraws.fetch_add(count, std::memory_order_relaxed) + count;
          if ((calls & 4095u) == 0u)
            Logger::info(str::format("[dxvk-multidraw] indexed_vk_calls=", calls,
              " draws=", draws, " merged_draws=", draws - calls));
        }

        m_cmd->addStatCtr(DxvkStatCounter::CmdDrawCalls, 1u);

        if (unroll) {
          // Assume this is an automatically merged draw, if the app
          // explicitly uses multidraw then don't count it as merged.""")

# Repeated UAV binding optimization deferred: this DXVK fork has no matching
# D3D11ContextState::uav interface; keep upstream hazard/counter handling intact.

# ---- Fast path for unchanged compute UAV ranges -------------------------
# The exact same UAV views were validated on the previous bind. No new
# overlap can be introduced; retain counter-reset and maxCount semantics.
replace("src/d3d11/d3d11_context.cpp",
        """    D3D10DeviceLock lock = LockContext();

    if (TestRtvUavHazards(0, nullptr, NumUAVs, ppUnorderedAccessViews))
      return;

    // Unbind previously bound conflicting UAVs""",
        """    D3D10DeviceLock lock = LockContext();

    const uint32_t uavSlotCount = uint32_t(m_state.uav.views.size());
    bool hpSameUavs = StartSlot <= uavSlotCount
      && NumUAVs <= uavSlotCount - StartSlot;
    for (uint32_t i = 0; hpSameUavs && i < NumUAVs; i++) {
      auto uav = static_cast<D3D11UnorderedAccessView*>(ppUnorderedAccessViews[i]);
      if (m_state.uav.views[StartSlot + i] != uav)
        hpSameUavs = false;
    }

    if (hpSameUavs) {
      for (uint32_t i = 0; i < NumUAVs; i++) {
        auto uav = static_cast<D3D11UnorderedAccessView*>(ppUnorderedAccessViews[i]);
        auto ctr = pUAVInitialCounts ? pUAVInitialCounts[i] : ~0u;
        if (ctr != ~0u && uav && uav->HasCounter())
          UpdateUnorderedAccessViewCounter(uav, ctr);
      }

      m_state.uav.maxCount = std::clamp(StartSlot + NumUAVs,
        m_state.uav.maxCount, uavSlotCount);
      return;
    }

    if (TestRtvUavHazards(0, nullptr, NumUAVs, ppUnorderedAccessViews))
      return;

    // Unbind previously bound conflicting UAVs""")

# ---- Avoid an empty pre-flush for a single oversized staging upload ------
# An upload larger than MaxMemoryPerSubmission must still be flushed after it
# is recorded (EmitCs enforces that). Flushing before allocation when there is
# no staging upload in flight only creates an empty submission boundary.
replace("src/d3d11/d3d11_initializer.cpp",
        """        // Flush pending commands to guarantee forward progress
        if (m_memoryRecorded - m_memorySignaled + alignedSize > MaxMemoryPerSubmission)
          ExecuteFlushLocked();""",
        """        // Flush only when older staging uploads are actually pending.
        // If this is the first (possibly oversized) upload, there is nothing
        // to retire yet; EmitCs will flush it after recording the upload.
        const VkDeviceSize pendingMemory = m_memoryRecorded - m_memorySignaled;
        if (pendingMemory && pendingMemory + alignedSize > MaxMemoryPerSubmission)
          ExecuteFlushLocked();""")



# ---- Direct vs staging upload byte telemetry (diagnostic-only) -------------
# Counts initial-data bytes copied into host-visible buffers/textures versus
# bytes copied into temporary staging buffers for device-local uploads.
replace("src/d3d11/d3d11_initializer.cpp",
        "#include <cstring>",
        "#include <cstring>\n#include <atomic>")
replace("src/d3d11/d3d11_initializer.cpp",
        "namespace dxvk {",
        """namespace dxvk {

  static void hpRecordUploadBytes(bool direct, bool texture, uint64_t bytes) {
    static const bool enabled = [] {
      const char* e = std::getenv("HP_DXVK_UPLOAD_TRACE");
      return e && *e && std::atoi(e) != 0;
    }();
    if (!enabled || !bytes)
      return;

    static std::atomic<uint64_t> directBufferBytes { 0 };
    static std::atomic<uint64_t> directTextureBytes { 0 };
    static std::atomic<uint64_t> stagingBufferBytes { 0 };
    static std::atomic<uint64_t> stagingTextureBytes { 0 };
    static std::atomic<uint64_t> nextReport { 64ull * 1024ull * 1024ull };

    auto& counter = direct
      ? (texture ? directTextureBytes : directBufferBytes)
      : (texture ? stagingTextureBytes : stagingBufferBytes);
    counter.fetch_add(bytes, std::memory_order_relaxed);

    const uint64_t directBuffer = directBufferBytes.load(std::memory_order_relaxed);
    const uint64_t directTexture = directTextureBytes.load(std::memory_order_relaxed);
    const uint64_t stagingBuffer = stagingBufferBytes.load(std::memory_order_relaxed);
    const uint64_t stagingTexture = stagingTextureBytes.load(std::memory_order_relaxed);
    const uint64_t total = directBuffer + directTexture + stagingBuffer + stagingTexture;
    uint64_t threshold = nextReport.load(std::memory_order_relaxed);
    if (total >= threshold
        && nextReport.compare_exchange_strong(threshold,
             ((total / (64ull * 1024ull * 1024ull)) + 1ull) * (64ull * 1024ull * 1024ull),
             std::memory_order_relaxed)) {
      Logger::info(str::format("[dxvk-upload] direct_buffer_bytes=", directBuffer,
        " direct_texture_bytes=", directTexture,
        " staging_buffer_bytes=", stagingBuffer,
        " staging_texture_bytes=", stagingTexture,
        " total_bytes=", total));
    }
  }""")
replace("src/d3d11/d3d11_initializer.cpp",
        """      std::memcpy(stagingSlice.mapPtr(0), pInitialData->pSysMem, stagingSlice.length());

      EmitCs(stagingSize, [""",
        """      std::memcpy(stagingSlice.mapPtr(0), pInitialData->pSysMem, stagingSlice.length());
      hpRecordUploadBytes(false, false, stagingSize);

      EmitCs(stagingSize, [""")
replace("src/d3d11/d3d11_initializer.cpp",
        """    if (pInitialData && pInitialData->pSysMem)
      std::memcpy(pBuffer->GetMapPtr(), pInitialData->pSysMem, pBuffer->Desc()->ByteWidth);
    else""",
        """    if (pInitialData && pInitialData->pSysMem) {
      std::memcpy(pBuffer->GetMapPtr(), pInitialData->pSysMem, pBuffer->Desc()->ByteWidth);
      hpRecordUploadBytes(true, false, pBuffer->Desc()->ByteWidth);
    } else""")
replace("src/d3d11/d3d11_initializer.cpp",
        """        auto stagingSize = stagingSlice.length();

        EmitCs(stagingSize, [""",
        """        auto stagingSize = stagingSlice.length();
        hpRecordUploadBytes(false, true, stagingSize);

        EmitCs(stagingSize, [""")
replace("src/d3d11/d3d11_initializer.cpp",
        """    auto formatInfo = image->formatInfo();

    for (uint32_t layer = 0; layer < pTexture->Desc()->ArraySize; layer++) {""",
        """    auto formatInfo = image->formatInfo();
    uint64_t hpDirectTextureBytes = 0;

    for (uint32_t layer = 0; layer < pTexture->Desc()->ArraySize; layer++) {""")
replace("src/d3d11/d3d11_initializer.cpp",
        """              auto size = blockCount.width * formatInfo->elementSize;

              auto dst = pTexture->GetMapPtr""",
        """              auto size = blockCount.width * formatInfo->elementSize;
              hpDirectTextureBytes += uint64_t(size);

              auto dst = pTexture->GetMapPtr""")
replace("src/d3d11/d3d11_initializer.cpp",
        """    // Initialize the image on the GPU
    EmitCs(0u, [""",
        """    hpRecordUploadBytes(true, true, hpDirectTextureBytes);

    // Initialize the image on the GPU
    EmitCs(0u, [""")

# ---- Staging allocator phase profiler (diagnostic-only) -------------------
# Measure queue serialization, pre-flush, GPU retirement and Vulkan allocation.
# Exact anchors match the pinned Digger1955/dxvk-all revision e9a8af02.
replace("src/d3d11/d3d11_initializer.cpp",
        "#include \"d3d11_initializer.h\"",
        "#include \"d3d11_initializer.h\"\n#include <chrono>\n#include <cstdlib>")
replace("src/d3d11/d3d11_initializer.cpp",
        """    VkDeviceSize alignedSize = dxvk::align(Size, StagingBufferAlignment);
    VkDeviceSize maxPending = std::max<VkDeviceSize>(alignedSize, MaxMemoryInFlight);""",
        """    VkDeviceSize alignedSize = dxvk::align(Size, StagingBufferAlignment);
    VkDeviceSize maxPending = std::max<VkDeviceSize>(alignedSize, MaxMemoryInFlight);
    static const bool hpStagingTrace = [] {
      const char* e = std::getenv("HP_DXVK_STAGING_TRACE");
      return e && *e && std::atoi(e) != 0;
    }();
    using HpClock = std::chrono::steady_clock;
    const auto hpTotalStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};
    uint64_t hpMutexWaitNs = 0, hpTicketWaitNs = 0, hpPreFlushNs = 0;
    uint64_t hpGpuWaitNs = 0, hpRelockWaitNs = 0;""")
replace("src/d3d11/d3d11_initializer.cpp",
        """    { std::unique_lock lock(m_mutex);""",
        """    {
      const auto hpMutexStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};
      std::unique_lock lock(m_mutex);
      if (hpStagingTrace)
        hpMutexWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          HpClock::now() - hpMutexStart).count());""")
replace("src/d3d11/d3d11_initializer.cpp",
        """      uint64_t ticket = ++m_ticketNext;

      m_ticketCond.wait(lock, [&] () {
        return m_ticketDone + 1u == ticket;
      });""",
        """      uint64_t ticket = ++m_ticketNext;
      const auto hpTicketStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};

      m_ticketCond.wait(lock, [&] () {
        return m_ticketDone + 1u == ticket;
      });
      if (hpStagingTrace)
        hpTicketWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          HpClock::now() - hpTicketStart).count());""")
replace("src/d3d11/d3d11_initializer.cpp",
        """        const VkDeviceSize pendingMemory = m_memoryRecorded - m_memorySignaled;
        if (pendingMemory && pendingMemory + alignedSize > MaxMemoryPerSubmission)
          ExecuteFlushLocked();""",
        """        const VkDeviceSize pendingMemory = m_memoryRecorded - m_memorySignaled;
        if (pendingMemory && pendingMemory + alignedSize > MaxMemoryPerSubmission) {
          const auto hpFlushStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};
          ExecuteFlushLocked();
          if (hpStagingTrace)
            hpPreFlushNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
              HpClock::now() - hpFlushStart).count());
        }""")
replace("src/d3d11/d3d11_initializer.cpp",
        """        lock.unlock();
        m_memorySignal->wait(targetValue);
        lock.lock();""",
        """        lock.unlock();
        const auto hpGpuWaitStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};
        m_memorySignal->wait(targetValue);
        if (hpStagingTrace)
          hpGpuWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            HpClock::now() - hpGpuWaitStart).count());
        const auto hpRelockStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};
        lock.lock();
        if (hpStagingTrace)
          hpRelockWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            HpClock::now() - hpRelockStart).count());""")
replace("src/d3d11/d3d11_initializer.cpp",
        """    info.debugName = "Staging buffer";

    return DxvkBufferSlice(m_device->createBuffer(info,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));""",
        """    info.debugName = "Staging buffer";

    const auto hpAllocStart = hpStagingTrace ? HpClock::now() : HpClock::time_point{};
    auto hpBuffer = m_device->createBuffer(info,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (hpStagingTrace) {
      const uint64_t hpAllocNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        HpClock::now() - hpAllocStart).count());
      const uint64_t hpTotalNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        HpClock::now() - hpTotalStart).count());
      if (hpTotalNs >= 1000000ull)
        Logger::info(str::format("[staging-alloc] size=", Size,
          " mutex_wait_ms=", double(hpMutexWaitNs) / 1.0e6,
          " ticket_wait_ms=", double(hpTicketWaitNs) / 1.0e6,
          " preflush_ms=", double(hpPreFlushNs) / 1.0e6,
          " gpu_retire_wait_ms=", double(hpGpuWaitNs) / 1.0e6,
          " relock_wait_ms=", double(hpRelockWaitNs) / 1.0e6,
          " vk_buffer_alloc_ms=", double(hpAllocNs) / 1.0e6,
          " total_ms=", double(hpTotalNs) / 1.0e6));
    }
    return DxvkBufferSlice(std::move(hpBuffer));""")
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
            ["glslangValidator", "--quiet", "--target-env", "vulkan1.3", "--vn", sh.stem, str(sh), "-o", str(hdr)],
            check=True,
        )
        n_sh += 1
print(f"[dxvk-269] compiled {n_sh} built-in shaders for Vulkan 1.3")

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
    '#include "dxvk_presenter.h"\n'
    '#include <cstdlib>\n'
    '#include <cstring>\n\n'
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

# 9. Android: avoid rebuilding a valid swapchain on repeated transform-related VK_SUBOPTIMAL_KHR; cap image count.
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

    // Android surface capabilities report a non-IDENTITY currentTransform while DXVK
    // currently requests IDENTITY. The presentation engine may therefore transform the
    // image and report VK_SUBOPTIMAL_KHR on every present. Keep using the valid swapchain
    // rather than rebuilding it every frame; this does not remove compositor transform cost.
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
replace(
    "src/dxvk/dxvk_presenter.cpp",
    "    swapInfo.presentMode            = m_presentMode;",
    """    swapInfo.presentMode            = m_presentMode;
    Logger::info(str::format("[wsi-swapchain-config] extent=", swapInfo.imageExtent.width, "x", swapInfo.imageExtent.height,
        " format=", swapInfo.imageFormat, " colorSpace=", swapInfo.imageColorSpace,
        " presentMode=", swapInfo.presentMode, " preTransform=", swapInfo.preTransform,
        " compositeAlpha=", swapInfo.compositeAlpha, " usage=", swapInfo.imageUsage,
        " imageCount=", swapInfo.minImageCount));""",
)

# 9a. Android surface transform is patched below with whitespace-tolerant matching.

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

# 10. Android/ARM64: portable prefetch shim, 32 MiB chunk cap, AND thread-safety lock in import*Resource()
replace(
    "src/dxvk/dxvk_memory.cpp",
    "#include <xmmintrin.h>",
    "#if defined(__x86_64__) || defined(__i386__)\n#include <xmmintrin.h>\n#else\n#define _MM_HINT_T0 3\nstatic inline void _mm_prefetch(const char* p, int) { __builtin_prefetch(p, 0, 3); }\n#endif",
)
# Chunk indexing is derived from ChunkPageBits in dxvk_allocator.h.
# Change the exponent so address-to-chunk mapping remains internally consistent.
replace(
    "src/dxvk/dxvk_allocator.h",
    "constexpr static uint32_t ChunkPageBits = 12u;",
    "constexpr static uint32_t ChunkPageBits = 9u;",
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


# ---- Vulkan buffer allocator phase profiler (diagnostic-only) -------------
# Split slow staging-buffer creation into global-pool allocation, VkBuffer
# creation, memory requirements, memory allocation and bind phases.
replace("src/dxvk/dxvk_memory.cpp",
        "#include <algorithm>",
        "#include <algorithm>\n#include <chrono>\n#include <cstdlib>")
replace("src/dxvk/dxvk_memory.cpp",
        "namespace dxvk {",
        """namespace dxvk {

  static bool hpVkAllocTraceEnabled() {
    static const bool enabled = [] {
      const char* e = std::getenv("HP_DXVK_STAGING_TRACE");
      return e && *e && std::atoi(e) != 0;
    }();
    return enabled;
  }

  using HpVkAllocClock = std::chrono::steady_clock;""")
replace("src/dxvk/dxvk_memory.cpp",
        """  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::createBufferResource(
    const VkBufferCreateInfo&         createInfo,
    const DxvkAllocationInfo&         allocationInfo,
          DxvkLocalAllocationCache*   allocationCache) {
    Rc<DxvkResourceAllocation> allocation;""",
        """  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::createBufferResource(
    const VkBufferCreateInfo&         createInfo,
    const DxvkAllocationInfo&         allocationInfo,
          DxvkLocalAllocationCache*   allocationCache) {
    const bool hpTrace = hpVkAllocTraceEnabled();
    const auto hpStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
    uint64_t hpGlobalAllocNs = 0, hpCreateBufferNs = 0, hpRequirementsNs = 0;
    uint64_t hpMemoryAllocNs = 0, hpBindNs = 0;
    auto hpLog = [&] {
      if (!hpTrace) return;
      const uint64_t totalNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        HpVkAllocClock::now() - hpStart).count());
      if (totalNs < 1000000ull) return;
      Logger::info(str::format("[vk-buffer-alloc] size=", createInfo.size,
        " properties=0x", std::hex, allocationInfo.properties, std::dec,
        " global_pool_ms=", double(hpGlobalAllocNs) / 1.0e6,
        " vk_create_buffer_ms=", double(hpCreateBufferNs) / 1.0e6,
        " requirements_ms=", double(hpRequirementsNs) / 1.0e6,
        " memory_alloc_ms=", double(hpMemoryAllocNs) / 1.0e6,
        " bind_ms=", double(hpBindNs) / 1.0e6,
        " total_ms=", double(totalNs) / 1.0e6));
    };
    Rc<DxvkResourceAllocation> allocation;""")
once("""          allocation = allocateMemory(memoryRequirements, allocationInfo);

          if (likely(allocation && allocation->m_buffer))
            return allocation;""",
"""          const auto hpPoolStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
          allocation = allocateMemory(memoryRequirements, allocationInfo);
          if (hpTrace)
            hpGlobalAllocNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
              HpVkAllocClock::now() - hpPoolStart).count());

          if (likely(allocation && allocation->m_buffer)) {
            hpLog();
            return allocation;
          }""", "global alloc primary")
once("""            allocation = allocateMemory(memoryRequirements, fallbackInfo);

            if (likely(allocation && allocation->m_buffer))
              return allocation;""",
"""            const auto hpPoolStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
            allocation = allocateMemory(memoryRequirements, fallbackInfo);
            if (hpTrace)
              hpGlobalAllocNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                HpVkAllocClock::now() - hpPoolStart).count());

            if (likely(allocation && allocation->m_buffer)) {
              hpLog();
              return allocation;
            }""", "global alloc fallback")
once("""            return nullptr;
          }
""",
"""            hpLog();
            return nullptr;
          }
""", "null allocation return")
once("""    VkBuffer buffer = VK_NULL_HANDLE;
    VkResult vr = vk->vkCreateBuffer(vk->device(),
      &createInfo, nullptr, &buffer);""",
"""    VkBuffer buffer = VK_NULL_HANDLE;
    const auto hpCreateStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
    VkResult vr = vk->vkCreateBuffer(vk->device(),
      &createInfo, nullptr, &buffer);
    if (hpTrace)
      hpCreateBufferNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        HpVkAllocClock::now() - hpCreateStart).count());""", "vk create buffer")
once("""      VkMemoryRequirements2 requirements = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
      vk->vkGetBufferMemoryRequirements2(vk->device(), &requirementInfo, &requirements);""",
"""      VkMemoryRequirements2 requirements = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
      const auto hpReqStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
      vk->vkGetBufferMemoryRequirements2(vk->device(), &requirementInfo, &requirements);
      if (hpTrace)
        hpRequirementsNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          HpVkAllocClock::now() - hpReqStart).count());""", "memory requirements")
once("""      if (!allocation || !(requirements.memoryRequirements.memoryTypeBits & (1u << allocation->m_type->index))
       || (allocation->m_size < requirements.memoryRequirements.size)
       || (allocation->m_address & requirements.memoryRequirements.alignment))
        allocation = allocateMemory(requirements.memoryRequirements, allocationInfo);""",
"""      if (!allocation || !(requirements.memoryRequirements.memoryTypeBits & (1u << allocation->m_type->index))
       || (allocation->m_size < requirements.memoryRequirements.size)
       || (allocation->m_address & requirements.memoryRequirements.alignment)) {
        const auto hpMemoryStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
        allocation = allocateMemory(requirements.memoryRequirements, allocationInfo);
        if (hpTrace)
          hpMemoryAllocNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            HpVkAllocClock::now() - hpMemoryStart).count());
      }""", "dedicated memory allocation")
once("""        allocation = allocateMemory(requirements.memoryRequirements, fallbackInfo);""",
"""        const auto hpMemoryStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
        allocation = allocateMemory(requirements.memoryRequirements, fallbackInfo);
        if (hpTrace)
          hpMemoryAllocNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            HpVkAllocClock::now() - hpMemoryStart).count());""", "dedicated fallback allocation", expected=2)
once("""      vr = vk->vkBindBufferMemory(vk->device(), allocation->m_buffer,
        allocation->m_memory, allocation->m_address & DxvkPageAllocator::ChunkAddressMask);""",
"""      const auto hpBindStart = hpTrace ? HpVkAllocClock::now() : HpVkAllocClock::time_point{};
      vr = vk->vkBindBufferMemory(vk->device(), allocation->m_buffer,
        allocation->m_memory, allocation->m_address & DxvkPageAllocator::ChunkAddressMask);
      if (hpTrace)
        hpBindNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          HpVkAllocClock::now() - hpBindStart).count());""", "bind buffer memory")
once("""    return allocation;
  }


  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::createImageResource(""",
"""    hpLog();
    return allocation;
  }


  Rc<DxvkResourceAllocation> DxvkMemoryAllocator::createImageResource(""", "success log");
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

# 9a. Android surface-transform A/B. Use whitespace-tolerant matching and fail
# the build if the upstream presenter no longer exposes the expected assignment.
replace_regex(
    "src/dxvk/dxvk_presenter.cpp",
    r"(?m)^(\s*)swapInfo\.preTransform\s*=\s*VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;[ \t]*$",
    r"""\1swapInfo.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
#ifdef __ANDROID__
    /* Keep identity until DXVK also rotates its viewport/projection and
     * swaps the swapchain extent for 90/270 degree transforms. Merely
     * selecting currentTransform here makes the presentation engine treat
     * unrotated DXVK output as pre-rotated (portrait on landscape panels). */
    Logger::info(str::format("[wsi-transform] current=",
      caps.surfaceCapabilities.currentTransform,
      " supported=", caps.surfaceCapabilities.supportedTransforms,
      " selected=", swapInfo.preTransform, " policy=identity-compositor-rotation"));
#endif""",
)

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
    static std::atomic<uint32_t> ge8ms { 0u }, ge16ms { 0u }, ge33ms { 0u }, ge50ms { 0u };
    static Stats stats;
    uint64_t ns = uint64_t(ms * 1000000.0);
    stats.totalNs.fetch_add(ns, std::memory_order_relaxed);
    uint64_t oldMax = stats.maxNs.load(std::memory_order_relaxed);
    while (oldMax < ns && !stats.maxNs.compare_exchange_weak(oldMax, ns, std::memory_order_relaxed)) { }
    if (ns >= 8000000ull) ge8ms.fetch_add(1u, std::memory_order_relaxed);
    if (ns >= 16000000ull) ge16ms.fetch_add(1u, std::memory_order_relaxed);
    if (ns >= 33000000ull) ge33ms.fetch_add(1u, std::memory_order_relaxed);
    if (ns >= 50000000ull) ge50ms.fetch_add(1u, std::memory_order_relaxed);
    if (stats.count.fetch_add(1u, std::memory_order_relaxed) + 1u >= 150u) {
      uint32_t count = stats.count.exchange(0u, std::memory_order_relaxed);
      uint64_t total = stats.totalNs.exchange(0u, std::memory_order_relaxed);
      uint64_t maximum = stats.maxNs.exchange(0u, std::memory_order_relaxed);
      uint32_t over8 = ge8ms.exchange(0u, std::memory_order_relaxed);
      uint32_t over16 = ge16ms.exchange(0u, std::memory_order_relaxed);
      uint32_t over33 = ge33ms.exchange(0u, std::memory_order_relaxed);
      uint32_t over50 = ge50ms.exchange(0u, std::memory_order_relaxed);
      if (count) Logger::info(str::format("[gpu-timestamp] samples=", count,
        " execution_ms avg=", double(total) / double(count) / 1000000.0,
        " max=", double(maximum) / 1000000.0,
        " ge8ms=", over8, " ge16ms=", over16, " ge33ms=", over33, " ge50ms=", over50));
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
    if (dir && *dir) return std::string(dir) + "/vk_pipeline.cache";
    const char* u = hp_userdir();
    if (u && *u) return std::string(u) + "/dxvk269_cache/vk_pipeline.cache";
    return std::string();
  }

  VkPipelineCache DxvkDevice::initHpPipelineCache(const Rc<vk::DeviceFn>& vkd) {
    std::vector<char> blob;
    std::string p = hpPipeCachePath();
    if (!p.empty()) {
      FILE* f = std::fopen(p.c_str(), "rb");
      if (f) {
        if (std::fseek(f, 0, SEEK_END) == 0) {
          long sz = std::ftell(f);
          if (sz > 0 && sz < (128l << 20)) {
            std::rewind(f);
            blob.resize(size_t(sz));
            if (std::fread(blob.data(), 1, blob.size(), f) != blob.size()) blob.clear();
          }
        }
        std::fclose(f);
      }
    }
    VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    ci.initialDataSize = blob.size();
    ci.pInitialData = blob.empty() ? nullptr : blob.data();
    VkPipelineCache cache = VK_NULL_HANDLE;
    if (vkd->vkCreatePipelineCache(vkd->device(), &ci, nullptr, &cache) == VK_SUCCESS) {
      Logger::info(str::format("DXVK-269: VkPipelineCache loaded (", blob.size() / 1024, " KiB)"));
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
    if (!m_hpPipeCache) return;
    std::string p = hpPipeCachePath();
    if (p.empty()) return;
    size_t sz = 0;
    if (m_vkd->vkGetPipelineCacheData(m_vkd->device(), m_hpPipeCache, &sz, nullptr) != VK_SUCCESS || sz == 0)
      return;
    std::vector<char> blob(sz);
    if (m_vkd->vkGetPipelineCacheData(m_vkd->device(), m_hpPipeCache, &sz, blob.data()) != VK_SUCCESS || sz == 0)
      return;
    std::string tmp = p + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = (std::fwrite(blob.data(), 1, sz, f) == sz)
           && (std::fflush(f) == 0) && (::fsync(::fileno(f)) == 0);
    if (std::fclose(f) != 0) ok = false;
    if (ok) {
      if (std::rename(tmp.c_str(), p.c_str()) != 0) std::remove(tmp.c_str());
    } else std::remove(tmp.c_str());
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
replace_all(
    "src/dxvk/dxvk_graphics.cpp",
    "vk->vkCreateGraphicsPipelines(vk->device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);",
    "vk->vkCreateGraphicsPipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);",
    expected=2,
)
replace_all(
    "src/dxvk/dxvk_shader.cpp",
    "vk->vkCreateGraphicsPipelines(vk->device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);",
    "vk->vkCreateGraphicsPipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);",
    expected=2,
)
replace_all(
    "src/dxvk/dxvk_shader.cpp",
    "vk->vkCreateComputePipelines(vk->device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);",
    "vk->vkCreateComputePipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);",
    expected=1,
)
replace(
    "src/dxvk/dxvk_compute.cpp",
    """    VkResult vr = vk->vkCreateComputePipelines(vk->device(),
          VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);""",
    """    VkResult vr = vk->vkCreateComputePipelines(vk->device(),
          m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);""",
)


# 14. HP pipeline compile timing for DXVK 2.6.9.
# Instrument the actual vkCreate*Pipelines calls after the app pipeline-cache hook.
for _pf in ("src/dxvk/dxvk_graphics.cpp", "src/dxvk/dxvk_compute.cpp"):
    replace(_pf, "#include <iomanip>", "#include <iomanip>\n#include <chrono>", optional=True)
    replace(
        _pf,
        "namespace dxvk {",
        'extern "C" __attribute__((weak)) void hp_stutter_add_pipe(int is_compute, uint64_t us);\n\nnamespace dxvk {',
    )

replace(
    "src/dxvk/dxvk_graphics.cpp",
    """    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult vr = vk->vkCreateGraphicsPipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);""",
    """    VkPipeline pipeline = VK_NULL_HANDLE;
    auto hpPipeT0 = std::chrono::steady_clock::now();
    VkResult vr = vk->vkCreateGraphicsPipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);
    if (hp_stutter_add_pipe) { auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - hpPipeT0).count(); hp_stutter_add_pipe(0, uint64_t(us > 0 ? us : 0)); }""",
)
replace(
    "src/dxvk/dxvk_graphics.cpp",
    """    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult vr = vk->vkCreateGraphicsPipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);""",
    """    VkPipeline pipeline = VK_NULL_HANDLE;
    auto hpPipeT0 = std::chrono::steady_clock::now();
    VkResult vr = vk->vkCreateGraphicsPipelines(vk->device(), m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);
    if (hp_stutter_add_pipe) { auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - hpPipeT0).count(); hp_stutter_add_pipe(0, uint64_t(us > 0 ? us : 0)); }""",
    optional=True,
)
replace(
    "src/dxvk/dxvk_compute.cpp",
    """    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult vr = vk->vkCreateComputePipelines(vk->device(),
          m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);""",
    """    VkPipeline pipeline = VK_NULL_HANDLE;
    auto hpPipeT0 = std::chrono::steady_clock::now();
    VkResult vr = vk->vkCreateComputePipelines(vk->device(),
          m_device->hpPipelineCache(), 1, &info, nullptr, &pipeline);
    if (hp_stutter_add_pipe) { auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - hpPipeT0).count(); hp_stutter_add_pipe(1, uint64_t(us > 0 ? us : 0)); }""",
)

# 15. Optional WSI blocking diagnostics (Acquire / fence reuse / QueuePresent).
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
    if ((stage[0] == 'p' && elapsed >= 4000000ull) ||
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
      Logger::info(str::format("[wsi-trace] ", stage, " 150 calls avg=",
        double(total) / 150000000.0, "ms max=", double(maximum) / 1000000.0, "ms",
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


# Keep the command-buffer queue at its declared hard maximum (not max + 1).
replace(
    "src/dxvk/dxvk_queue.cpp",
    "return m_submitQueue.size() + m_finishQueue.size() <= MaxNumQueuedCommandBuffers;",
    "return m_submitQueue.size() + m_finishQueue.size() < MaxNumQueuedCommandBuffers;",
)

# Fail closed if any known pipeline creation path escaped the persistent cache.
for _rel in ("src/dxvk/dxvk_graphics.cpp", "src/dxvk/dxvk_shader.cpp", "src/dxvk/dxvk_compute.cpp"):
    _text = (dst / _rel).read_text()
    if "vkCreateGraphicsPipelines(vk->device(), VK_NULL_HANDLE" in _text or "vkCreateComputePipelines(vk->device(), VK_NULL_HANDLE" in _text:
        sys.exit(f"prepare_269.py: uncached pipeline creation remains in {_rel}")

# Record SHA256 of prepare_269.py for incremental builds
sha = hashlib.sha256(pathlib.Path(__file__).read_bytes()).hexdigest()
(dst / "PREPARE_269_SHA256").write_text(sha + "\n")
print(f"[dxvk-269] prepared {dst} cleanly (sha={sha[:12]})")
