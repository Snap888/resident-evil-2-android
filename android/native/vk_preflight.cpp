// One-shot Vulkan driver preflight, inspired by the uploaded RE3 port's GPU checker.
// Diagnostic only: it never changes renderer settings or rejects a driver for missing optional features.
#include <vulkan/vulkan.h>
#include <android/log.h>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <pthread.h>
#include <unistd.h>

static void vklog(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    __android_log_write(ANDROID_LOG_INFO, "RE2Recomp", msg);
}


static long proc_kib(const char *path, const char *key) {
    FILE *fp = std::fopen(path, "r");
    if (!fp) return -1;
    char line[256];
    long value = -1;
    while (std::fgets(line, sizeof(line), fp)) {
        if (std::strncmp(line, key, std::strlen(key)) == 0) {
            const char *colon = std::strchr(line, ':');
            long parsed = -1;
            if (colon && std::sscanf(colon + 1, "%ld", &parsed) == 1)
                value = parsed;
            break;
        }
    }
    std::fclose(fp);
    return value;
}

static void memory_snapshot(unsigned intervalMs) {
    const long rss = proc_kib("/proc/self/status", "VmRSS");
    const long vmSwap = proc_kib("/proc/self/status", "VmSwap");
    const long threads = proc_kib("/proc/self/status", "Threads");
    const long pss = proc_kib("/proc/self/smaps_rollup", "Pss");
    const long anon = proc_kib("/proc/self/smaps_rollup", "Pss_Anon");
    const long file = proc_kib("/proc/self/smaps_rollup", "Pss_File");
    const long shmem = proc_kib("/proc/self/smaps_rollup", "Pss_Shmem");
    const long swap = proc_kib("/proc/self/smaps_rollup", "Swap");
    const long available = proc_kib("/proc/meminfo", "MemAvailable");
    __android_log_print(ANDROID_LOG_INFO, "RE2Recomp",
        "[mem-watch] interval=%ums rss=%ldMB vmSwap=%ldMB pss=%ldMB pssAnon=%ldMB pssFile=%ldMB pssShmem=%ldMB smapsSwap=%ldMB threads=%ld memAvailable=%ldMB",
        intervalMs, rss < 0 ? -1 : rss / 1024, vmSwap < 0 ? -1 : vmSwap / 1024,
        pss < 0 ? -1 : pss / 1024, anon < 0 ? -1 : anon / 1024,
        file < 0 ? -1 : file / 1024, shmem < 0 ? -1 : shmem / 1024,
        swap < 0 ? -1 : swap / 1024, threads, available < 0 ? -1 : available / 1024);
}

static void *memory_watch_thread(void *opaque) {
    const unsigned intervalMs = (unsigned)(uintptr_t)opaque;
    for (;;) {
        memory_snapshot(intervalMs);
        usleep(intervalMs * 1000u);
    }
    return nullptr;
}

extern "C" void re2StartMemoryWatch(void) {
    const char *raw = std::getenv("RE2_MEM_WATCH_MS");
    if (!raw || !*raw) return;
    long requested = std::strtol(raw, nullptr, 10);
    if (requested < 1000 || requested > 60000) {
        vklog("[mem-watch] invalid RE2_MEM_WATCH_MS=%s (valid range 1000..60000)", raw);
        return;
    }
    pthread_t thread{};
    int rc = pthread_create(&thread, nullptr, memory_watch_thread,
                            reinterpret_cast<void *>((uintptr_t)requested));
    if (rc == 0) {
        pthread_detach(thread);
        vklog("[mem-watch] enabled interval=%ldms (RSS/PSS/swap/threads/MemAvailable)", requested);
    } else {
        vklog("[mem-watch] pthread_create failed rc=%d", rc);
    }
}

#define LOAD_I(name) auto name = reinterpret_cast<PFN_##name>(gipa(VK_NULL_HANDLE, #name))
#define LOAD_D(name) auto name = reinterpret_cast<PFN_##name>(gdpa(dev, #name))

extern "C" void re2RunVulkanPreflight(void *rawGipa) {
    if (!rawGipa) { vklog("[vk-preflight] no vkGetInstanceProcAddr; skipped"); return; }
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(rawGipa);
    LOAD_I(vkCreateInstance);
    if (!vkCreateInstance) { vklog("[vk-preflight] vkCreateInstance missing"); return; }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "RE2 Vulkan Preflight";
    app.applicationVersion = 1;
    app.pEngineName = "RE2Recomp";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    VkResult vr = vkCreateInstance(&ici, nullptr, &instance);
    if (vr != VK_SUCCESS || !instance) {
        vklog("[vk-preflight] vkCreateInstance failed VkResult=%d", (int)vr);
        return;
    }

    auto gi = [&](const char *n) { return gipa(instance, n); };
    auto enumPhys = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gi("vkEnumeratePhysicalDevices"));
    auto getProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gi("vkGetPhysicalDeviceProperties"));
    auto getQueues = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gi("vkGetPhysicalDeviceQueueFamilyProperties"));
    auto getMem = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gi("vkGetPhysicalDeviceMemoryProperties"));
    auto enumExt = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gi("vkEnumerateDeviceExtensionProperties"));
    auto destroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(gi("vkDestroyInstance"));
    auto createDevice = reinterpret_cast<PFN_vkCreateDevice>(gi("vkCreateDevice"));
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gi("vkGetDeviceProcAddr"));
    if (!enumPhys || !getProps || !getQueues || !getMem || !destroyInstance || !createDevice || !gdpa) {
        vklog("[vk-preflight] required instance entry points missing (enumerate=%d props=%d queues=%d memory=%d createDevice=%d gdpa=%d)",
              !!enumPhys, !!getProps, !!getQueues, !!getMem, !!createDevice, !!gdpa);
        if (destroyInstance) destroyInstance(instance, nullptr);
        return;
    }

    uint32_t count = 0;
    vr = enumPhys(instance, &count, nullptr);
    if (vr != VK_SUCCESS || count == 0) {
        vklog("[vk-preflight] no physical devices (VkResult=%d count=%u)", (int)vr, count);
        destroyInstance(instance, nullptr);
        return;
    }
    std::vector<VkPhysicalDevice> physical(count);
    vr = enumPhys(instance, &count, physical.data());
    if (vr != VK_SUCCESS || count == 0) {
        vklog("[vk-preflight] physical-device enumeration failed VkResult=%d", (int)vr);
        destroyInstance(instance, nullptr);
        return;
    }

    for (uint32_t pi = 0; pi < count; ++pi) {
        VkPhysicalDevice phys = physical[pi];
        VkPhysicalDeviceProperties props{};
        getProps(phys, &props);
        uint32_t extCount = 0;
        if (enumExt) enumExt(phys, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        if (enumExt && extCount) enumExt(phys, nullptr, &extCount, exts.data());
        auto hasExt = [&](const char *name) {
            for (const auto &e : exts) if (!std::strcmp(e.extensionName, name)) return true;
            return false;
        };

        /* The reference loader's DXVK 3.2.1 gate is Vulkan 1.3 + maintenance5
         * + descriptor_buffer. Check the descriptorBuffer feature bit as well
         * as the extension name; this is only a capability candidate, not a
         * claim that the 3.2.1 backend is integrated into this RE3 build. */
        bool descriptorBufferFeature = false;
        bool descriptorBufferFeatureKnown = false;
#ifdef VK_EXT_descriptor_buffer
        if (hasExt("VK_EXT_descriptor_buffer")) {
            auto getFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                gi("vkGetPhysicalDeviceFeatures2"));
            if (getFeatures2) {
                VkPhysicalDeviceDescriptorBufferFeaturesEXT db{};
                db.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT;
                VkPhysicalDeviceFeatures2 f2{};
                f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                f2.pNext = &db;
                getFeatures2(phys, &f2);
                descriptorBufferFeature = db.descriptorBuffer == VK_TRUE;
                descriptorBufferFeatureKnown = true;
            }
        }
#endif
        const bool dxvk321Candidate = props.apiVersion >= VK_API_VERSION_1_3
            && hasExt("VK_KHR_maintenance5")
            && hasExt("VK_EXT_descriptor_buffer")
            && descriptorBufferFeature;

        uint32_t qCount = 0;
        getQueues(phys, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> queues(qCount);
        if (qCount) getQueues(phys, &qCount, queues.data());
        uint32_t chosenQ = UINT32_MAX;
        for (uint32_t q = 0; q < qCount; ++q) {
            if (queues[q].queueCount && (queues[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) {
                chosenQ = q; break;
            }
        }

        VkPhysicalDeviceMemoryProperties mem{};
        getMem(phys, &mem);
        uint32_t hostVisible = 0, hostCoherent = 0, deviceLocal = 0;
        for (uint32_t m = 0; m < mem.memoryTypeCount; ++m) {
            VkMemoryPropertyFlags f = mem.memoryTypes[m].propertyFlags;
            if (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ++hostVisible;
            if ((f & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ++hostCoherent;
            if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ++deviceLocal;
        }

        vklog("[vk-preflight] device[%u/%u] name='%s' vendor=%04x device=%04x api=%u.%u.%u driver=%u.%u.%u queues=%u graphicsComputeQueue=%s memoryTypes=%u hostVisible=%u hostCoherent=%u deviceLocal=%u",
              pi + 1, count, props.deviceName, props.vendorID, props.deviceID,
              VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion),
              VK_VERSION_MAJOR(props.driverVersion), VK_VERSION_MINOR(props.driverVersion), VK_VERSION_PATCH(props.driverVersion),
              qCount, chosenQ == UINT32_MAX ? "no" : "yes", mem.memoryTypeCount,
              hostVisible, hostCoherent, deviceLocal);
        vklog("[vk-preflight] extensions: timelineSemaphore=%s descriptorIndexing=%s robustness2=%s graphicsPipelineLibrary=%s dynamicRendering=%s memoryBudget=%s maintenance5=%s descriptorBuffer=%s descriptorBufferFeature=%s dxvk321Candidate=%s",
              hasExt(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME) ? "yes" : "no",
              hasExt(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME) ? "yes" : "no",
              hasExt(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) ? "yes" : "no",
              hasExt(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) ? "yes" : "no",
              hasExt(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) ? "yes" : "no",
              hasExt(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) ? "yes" : "no",
              hasExt("VK_KHR_maintenance5") ? "yes" : "no",
              hasExt("VK_EXT_descriptor_buffer") ? "yes" : "no",
              descriptorBufferFeatureKnown ? (descriptorBufferFeature ? "yes" : "no") : "unknown",
              dxvk321Candidate ? "candidate" : "no");

        /* The reference checker isolates its submit probe in a child process.
         * Do not issue GPU work in the game process by default: broken drivers
         * can stall in vkQueueSubmit before a fence timeout is observable. */
        const char *submitEnv = std::getenv("RE2_VK_PREFLIGHT_SUBMIT");
        if (!submitEnv || !*submitEnv || std::strcmp(submitEnv, "1") != 0) {
            vklog("[vk-preflight] queue-submit/readback smoke test skipped (set RE2_VK_PREFLIGHT_SUBMIT=1 for explicit diagnostics)");
            continue;
        }

        if (chosenQ == UINT32_MAX) {
            vklog("[vk-preflight] device[%u] no graphics/compute queue; submit test skipped", pi);
            continue;
        }
        float priority = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = chosenQ;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        VkDevice dev = VK_NULL_HANDLE;
        vr = createDevice(phys, &dci, nullptr, &dev);
        if (vr != VK_SUCCESS || !dev) {
            vklog("[vk-preflight] device[%u] vkCreateDevice failed VkResult=%d; submit test skipped", pi, (int)vr);
            continue;
        }
        auto getQueue = LOAD_D(vkGetDeviceQueue);
        auto createBuffer = LOAD_D(vkCreateBuffer);
        auto destroyBuffer = LOAD_D(vkDestroyBuffer);
        auto getBufReq = LOAD_D(vkGetBufferMemoryRequirements);
        auto allocMem = LOAD_D(vkAllocateMemory);
        auto freeMem = LOAD_D(vkFreeMemory);
        auto bindBuf = LOAD_D(vkBindBufferMemory);
        auto mapMem = LOAD_D(vkMapMemory);
        auto unmapMem = LOAD_D(vkUnmapMemory);
        auto invalidate = LOAD_D(vkInvalidateMappedMemoryRanges);
        auto createPool = LOAD_D(vkCreateCommandPool);
        auto destroyPool = LOAD_D(vkDestroyCommandPool);
        auto allocCmd = LOAD_D(vkAllocateCommandBuffers);
        auto beginCmd = LOAD_D(vkBeginCommandBuffer);
        auto fillBuf = LOAD_D(vkCmdFillBuffer);
        auto barrier = LOAD_D(vkCmdPipelineBarrier);
        auto endCmd = LOAD_D(vkEndCommandBuffer);
        auto createFence = LOAD_D(vkCreateFence);
        auto destroyFence = LOAD_D(vkDestroyFence);
        auto submit = LOAD_D(vkQueueSubmit);
        auto waitFence = LOAD_D(vkWaitForFences);
        auto deviceWait = LOAD_D(vkDeviceWaitIdle);
        auto destroyDevice = LOAD_D(vkDestroyDevice);
        if (!getQueue || !createBuffer || !destroyBuffer || !getBufReq || !allocMem || !freeMem ||
            !bindBuf || !mapMem || !unmapMem || !createPool || !destroyPool || !allocCmd ||
            !beginCmd || !fillBuf || !barrier || !endCmd || !createFence || !destroyFence ||
            !submit || !waitFence || !destroyDevice) {
            vklog("[vk-preflight] device[%u] required device entry points missing; submit test skipped", pi);
            if (deviceWait) deviceWait(dev);
            destroyDevice(dev, nullptr);
            continue;
        }

        VkQueue queue = VK_NULL_HANDLE;
        getQueue(dev, chosenQ, 0, &queue);
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = 64;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buffer = VK_NULL_HANDLE;
        vr = createBuffer(dev, &bci, nullptr, &buffer);
        VkDeviceMemory allocation = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        void *mapped = nullptr;
        bool testOk = false;
        uint32_t selectedMemoryIndex = UINT32_MAX;
        const char *stage = "create-buffer";
        if (vr == VK_SUCCESS && buffer) {
            VkMemoryRequirements req{};
            getBufReq(dev, buffer, &req);
            uint32_t memoryIndex = UINT32_MAX;
            for (uint32_t m = 0; m < mem.memoryTypeCount; ++m) {
                if ((req.memoryTypeBits & (1u << m)) &&
                    (mem.memoryTypes[m].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
                    memoryIndex = m;
                    if (mem.memoryTypes[m].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) break;
                }
            }
            if (memoryIndex != UINT32_MAX) {
                selectedMemoryIndex = memoryIndex;
                VkMemoryAllocateInfo mai{};
                mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                mai.allocationSize = req.size;
                mai.memoryTypeIndex = memoryIndex;
                stage = "allocate-memory";
                vr = allocMem(dev, &mai, nullptr, &allocation);
                if (vr == VK_SUCCESS) {
                    stage = "bind-memory";
                    vr = bindBuf(dev, buffer, allocation, 0);
                }
                if (vr == VK_SUCCESS) {
                    stage = "map-memory";
                    vr = mapMem(dev, allocation, 0, VK_WHOLE_SIZE, 0, &mapped);
                }
                if (vr == VK_SUCCESS && mapped) {
                    stage = "create-command-pool";
                    VkCommandPoolCreateInfo pci{};
                    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                    pci.queueFamilyIndex = chosenQ;
                    vr = createPool(dev, &pci, nullptr, &pool);
                }
                if (vr == VK_SUCCESS && pool) {
                    stage = "allocate-command-buffer";
                    VkCommandBufferAllocateInfo cai{};
                    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                    cai.commandPool = pool;
                    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                    cai.commandBufferCount = 1;
                    VkCommandBuffer cmd = VK_NULL_HANDLE;
                    vr = allocCmd(dev, &cai, &cmd);
                    if (vr == VK_SUCCESS) {
                        stage = "begin-command-buffer";
                        VkCommandBufferBeginInfo cbi{};
                        cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                        cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                        vr = beginCmd(cmd, &cbi);
                        if (vr == VK_SUCCESS) {
                            stage = "record-fill";
                            fillBuf(cmd, buffer, 0, 64, 0xA17E5EEDu);
                            VkBufferMemoryBarrier b{};
                            b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                            b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            b.buffer = buffer;
                            b.offset = 0;
                            b.size = 64;
                            barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                    0, 0, nullptr, 1, &b, 0, nullptr);
                            stage = "end-command-buffer";
                            vr = endCmd(cmd);
                        }
                        if (vr == VK_SUCCESS) {
                            stage = "create-fence";
                            VkFenceCreateInfo fci{};
                            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                            vr = createFence(dev, &fci, nullptr, &fence);
                        }
                        if (vr == VK_SUCCESS) {
                            stage = "queue-submit";
                            VkSubmitInfo si{};
                            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                            si.commandBufferCount = 1;
                            si.pCommandBuffers = &cmd;
                            vr = submit(queue, 1, &si, fence);
                        }
                        if (vr == VK_SUCCESS) {
                            stage = "fence-wait";
                            vr = waitFence(dev, 1, &fence, VK_TRUE, 5ull * 1000ull * 1000ull * 1000ull);
                        }
                        if (vr == VK_SUCCESS) {
                            stage = "invalidate-memory";
                            VkMemoryPropertyFlags mf = mem.memoryTypes[memoryIndex].propertyFlags;
                            if (!(mf & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                                if (!invalidate) vr = VK_ERROR_EXTENSION_NOT_PRESENT;
                                else {
                                    VkMappedMemoryRange range{};
                                    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
                                    range.memory = allocation;
                                    range.offset = 0;
                                    range.size = VK_WHOLE_SIZE;
                                    vr = invalidate(dev, 1, &range);
                                }
                            }
                        }
                        if (vr == VK_SUCCESS) {
                            stage = "readback-verify";
                            const uint32_t *words = static_cast<const uint32_t *>(mapped);
                            testOk = true;
                            for (unsigned i = 0; i < 16; ++i)
                                if (words[i] != 0xA17E5EEDu) { testOk = false; break; }
                            if (!testOk) vr = VK_ERROR_UNKNOWN;
                        }
                    }
                }
            } else {
                stage = "no-host-visible-memory";
                vr = VK_ERROR_MEMORY_MAP_FAILED;
            }
        }
        if (deviceWait) deviceWait(dev);
        if (mapped) unmapMem(dev, allocation);
        if (fence) destroyFence(dev, fence, nullptr);
        if (pool) destroyPool(dev, pool, nullptr);
        /* Destroy the bound buffer before releasing its VkDeviceMemory. */
        if (buffer) destroyBuffer(dev, buffer, nullptr);
        if (allocation) freeMem(dev, allocation, nullptr);
        vklog("[vk-preflight] device[%u] queue-submit/readback=%s stage=%s VkResult=%d memoryType=%u",
              pi, testOk ? "PASS" : "NOT-PASSED", stage, (int)vr,
              selectedMemoryIndex);
        destroyDevice(dev, nullptr);
    }
    destroyInstance(instance, nullptr);
    vklog("[vk-preflight] complete (diagnostic only; optional capabilities do not gate launch)");
}
