#include "VulkanUploadRing.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace gfx::upload_ring_experiment;

struct Counters {
    std::uint64_t assertions{};
    std::uint64_t rejections{};
    std::uint64_t bytesVerified{};
};

void check(bool cond, const std::string& msg, Counters& c) {
    if (!cond) throw std::runtime_error(msg);
    ++c.assertions;
}

struct VulkanRuntime {
    HMODULE module{};
    PFN_vkGetInstanceProcAddr getInstanceProcAddr{};
    PFN_vkEnumerateInstanceLayerProperties enumerateInstanceLayerProperties{};
    PFN_vkCreateInstance createInstance{};
    PFN_vkDestroyInstance destroyInstance{};
    PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices{};
    PFN_vkGetPhysicalDeviceProperties getPhysicalDeviceProperties{};
    PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties{};
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getPhysicalDeviceQueueFamilyProperties{};
    PFN_vkCreateDevice createDevice{};
    PFN_vkGetDeviceProcAddr getDeviceProcAddr{};
    PFN_vkCreateDebugUtilsMessengerEXT createDebugMessenger{};
    PFN_vkDestroyDebugUtilsMessengerEXT destroyDebugMessenger{};

    VkInstance instance{VK_NULL_HANDLE};
    VkDebugUtilsMessengerEXT messenger{VK_NULL_HANDLE};
    std::atomic<std::uint64_t> validationErrors{0};
    bool validationEnabled{false};

    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT* data,
        void* userData) {
        auto* self = static_cast<VulkanRuntime*>(userData);
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            self->validationErrors.fetch_add(1, std::memory_order_relaxed);
            std::cerr << "[VVL ERROR] " << (data && data->pMessage ? data->pMessage : "(null)") << "\n";
        }
        return VK_FALSE;
    }

    explicit VulkanRuntime(bool enableValidation) : validationEnabled(enableValidation) {
        module = LoadLibraryA("vulkan-1.dll");
        if (!module) throw std::runtime_error("Failed to load vulkan-1.dll");
        getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(module, "vkGetInstanceProcAddr"));
        if (!getInstanceProcAddr) throw std::runtime_error("Missing vkGetInstanceProcAddr");

        auto loadGlobal = [&](const char* name) {
            auto p = getInstanceProcAddr(VK_NULL_HANDLE, name);
            if (!p) throw std::runtime_error(std::string("Missing global Vulkan proc: ") + name);
            return p;
        };
        enumerateInstanceLayerProperties = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
            loadGlobal("vkEnumerateInstanceLayerProperties"));
        createInstance = reinterpret_cast<PFN_vkCreateInstance>(loadGlobal("vkCreateInstance"));

        std::vector<const char*> layers;
        std::vector<const char*> exts;
        if (validationEnabled) {
            std::uint32_t layerCount = 0;
            enumerateInstanceLayerProperties(&layerCount, nullptr);
            std::vector<VkLayerProperties> props(layerCount);
            enumerateInstanceLayerProperties(&layerCount, props.data());
            bool found = false;
            for (const auto& lp : props) {
                if (std::string_view(lp.layerName) == "VK_LAYER_KHRONOS_validation") {
                    found = true;
                    break;
                }
            }
            if (!found) throw std::runtime_error("VK_LAYER_KHRONOS_validation not found");
            layers.push_back("VK_LAYER_KHRONOS_validation");
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "gfx_vulkan_upload_ring_candidate";
        app.apiVersion = VK_API_VERSION_1_1;

        VkValidationFeatureEnableEXT enables[] = {
            VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
        };
        VkValidationFeaturesEXT valFeatures{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
        valFeatures.enabledValidationFeatureCount = 1;
        valFeatures.pEnabledValidationFeatures = enables;

        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        ici.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
        ici.ppEnabledLayerNames = layers.data();
        ici.enabledExtensionCount = static_cast<std::uint32_t>(exts.size());
        ici.ppEnabledExtensionNames = exts.data();
        if (validationEnabled) ici.pNext = &valFeatures;

        if (createInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
            throw std::runtime_error("vkCreateInstance failed");
        }

        auto loadInst = [&](const char* name) {
            auto p = getInstanceProcAddr(instance, name);
            if (!p) throw std::runtime_error(std::string("Missing instance Vulkan proc: ") + name);
            return p;
        };
        destroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(loadInst("vkDestroyInstance"));
        enumeratePhysicalDevices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(loadInst("vkEnumeratePhysicalDevices"));
        getPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(loadInst("vkGetPhysicalDeviceProperties"));
        getPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(loadInst("vkGetPhysicalDeviceMemoryProperties"));
        getPhysicalDeviceQueueFamilyProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(loadInst("vkGetPhysicalDeviceQueueFamilyProperties"));
        createDevice = reinterpret_cast<PFN_vkCreateDevice>(loadInst("vkCreateDevice"));
        getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(loadInst("vkGetDeviceProcAddr"));

        if (validationEnabled) {
            createDebugMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(loadInst("vkCreateDebugUtilsMessengerEXT"));
            destroyDebugMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(loadInst("vkDestroyDebugUtilsMessengerEXT"));
            VkDebugUtilsMessengerCreateInfoEXT mci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            mci.pfnUserCallback = debugCallback;
            mci.pUserData = this;
            if (createDebugMessenger(instance, &mci, nullptr, &messenger) != VK_SUCCESS) {
                throw std::runtime_error("vkCreateDebugUtilsMessengerEXT failed");
            }
        }
    }

    ~VulkanRuntime() {
        if (messenger && destroyDebugMessenger) destroyDebugMessenger(instance, messenger, nullptr);
        if (instance && destroyInstance) destroyInstance(instance, nullptr);
        if (module) FreeLibrary(module);
    }
};

struct BufferObj {
    VkBuffer buffer{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    VkDeviceSize size{};
    bool coherent{false};
};

struct DeviceContext {
    VkPhysicalDevice physical{VK_NULL_HANDLE};
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memProps{};
    std::uint32_t queueFamily{UINT32_MAX};
    VkDevice device{VK_NULL_HANDLE};
    VkQueue queue{VK_NULL_HANDLE};
    VkCommandPool pool{VK_NULL_HANDLE};

    VulkanRingDispatch ringVk{};
    PFN_vkDestroyDevice destroyDevice{};
    PFN_vkGetDeviceQueue getDeviceQueue{};
    PFN_vkDeviceWaitIdle deviceWaitIdle{};
    PFN_vkCreateCommandPool createCommandPool{};
    PFN_vkDestroyCommandPool destroyCommandPool{};
    PFN_vkAllocateCommandBuffers allocateCommandBuffers{};
    PFN_vkFreeCommandBuffers freeCommandBuffers{};
    PFN_vkResetCommandBuffer resetCommandBuffer{};
    PFN_vkBeginCommandBuffer beginCommandBuffer{};
    PFN_vkEndCommandBuffer endCommandBuffer{};
    PFN_vkCreateFence createFence{};
    PFN_vkDestroyFence destroyFence{};
    PFN_vkWaitForFences waitForFences{};
    PFN_vkResetFences resetFences{};
    PFN_vkInvalidateMappedMemoryRanges invalidateMappedMemoryRanges{};
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier{};

    DeviceContext(VulkanRuntime& rt, VkPhysicalDevice phys) : physical(phys) {
        rt.getPhysicalDeviceProperties(phys, &props);
        rt.getPhysicalDeviceMemoryProperties(phys, &memProps);
        std::uint32_t qCount = 0;
        rt.getPhysicalDeviceQueueFamilyProperties(phys, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        rt.getPhysicalDeviceQueueFamilyProperties(phys, &qCount, qProps.data());
        for (std::uint32_t i = 0; i < qCount; ++i) {
            if (qProps[i].queueCount > 0 && (qProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                queueFamily = i;
                break;
            }
        }
        if (queueFamily == UINT32_MAX) throw std::runtime_error("No graphics queue family");

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = queueFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        if (rt.createDevice(phys, &dci, nullptr, &device) != VK_SUCCESS) {
            throw std::runtime_error("vkCreateDevice failed");
        }

        auto load = [&](const char* name) {
            auto p = rt.getDeviceProcAddr(device, name);
            if (!p) throw std::runtime_error(std::string("Missing device proc: ") + name);
            return p;
        };
        ringVk.createBuffer = reinterpret_cast<PFN_vkCreateBuffer>(load("vkCreateBuffer"));
        ringVk.destroyBuffer = reinterpret_cast<PFN_vkDestroyBuffer>(load("vkDestroyBuffer"));
        ringVk.getBufferMemoryRequirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(load("vkGetBufferMemoryRequirements"));
        ringVk.allocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(load("vkAllocateMemory"));
        ringVk.freeMemory = reinterpret_cast<PFN_vkFreeMemory>(load("vkFreeMemory"));
        ringVk.bindBufferMemory = reinterpret_cast<PFN_vkBindBufferMemory>(load("vkBindBufferMemory"));
        ringVk.mapMemory = reinterpret_cast<PFN_vkMapMemory>(load("vkMapMemory"));
        ringVk.unmapMemory = reinterpret_cast<PFN_vkUnmapMemory>(load("vkUnmapMemory"));
        ringVk.flushMappedMemoryRanges = reinterpret_cast<PFN_vkFlushMappedMemoryRanges>(load("vkFlushMappedMemoryRanges"));
        ringVk.cmdCopyBuffer = reinterpret_cast<PFN_vkCmdCopyBuffer>(load("vkCmdCopyBuffer"));
        ringVk.queueSubmit = reinterpret_cast<PFN_vkQueueSubmit>(load("vkQueueSubmit"));

        destroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(load("vkDestroyDevice"));
        getDeviceQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(load("vkGetDeviceQueue"));
        deviceWaitIdle = reinterpret_cast<PFN_vkDeviceWaitIdle>(load("vkDeviceWaitIdle"));
        createCommandPool = reinterpret_cast<PFN_vkCreateCommandPool>(load("vkCreateCommandPool"));
        destroyCommandPool = reinterpret_cast<PFN_vkDestroyCommandPool>(load("vkDestroyCommandPool"));
        allocateCommandBuffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(load("vkAllocateCommandBuffers"));
        freeCommandBuffers = reinterpret_cast<PFN_vkFreeCommandBuffers>(load("vkFreeCommandBuffers"));
        resetCommandBuffer = reinterpret_cast<PFN_vkResetCommandBuffer>(load("vkResetCommandBuffer"));
        beginCommandBuffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(load("vkBeginCommandBuffer"));
        endCommandBuffer = reinterpret_cast<PFN_vkEndCommandBuffer>(load("vkEndCommandBuffer"));
        createFence = reinterpret_cast<PFN_vkCreateFence>(load("vkCreateFence"));
        destroyFence = reinterpret_cast<PFN_vkDestroyFence>(load("vkDestroyFence"));
        waitForFences = reinterpret_cast<PFN_vkWaitForFences>(load("vkWaitForFences"));
        resetFences = reinterpret_cast<PFN_vkResetFences>(load("vkResetFences"));
        invalidateMappedMemoryRanges = reinterpret_cast<PFN_vkInvalidateMappedMemoryRanges>(load("vkInvalidateMappedMemoryRanges"));
        cmdPipelineBarrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(load("vkCmdPipelineBarrier"));

        getDeviceQueue(device, queueFamily, 0, &queue);

        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = queueFamily;
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        if (createCommandPool(device, &pci, nullptr, &pool) != VK_SUCCESS) {
            throw std::runtime_error("vkCreateCommandPool failed");
        }
    }

    ~DeviceContext() {
        if (device) {
            deviceWaitIdle(device);
            if (pool) destroyCommandPool(device, pool, nullptr);
            destroyDevice(device, nullptr);
        }
    }

    std::uint32_t findMemoryType(std::uint32_t typeBits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred, bool& outCoherent) const {
        for (std::uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) == 0u) continue;
            const auto flags = memProps.memoryTypes[i].propertyFlags;
            if ((flags & (required | preferred)) == (required | preferred)) {
                outCoherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0u;
                return i;
            }
        }
        for (std::uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) == 0u) continue;
            const auto flags = memProps.memoryTypes[i].propertyFlags;
            if ((flags & required) == required) {
                outCoherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0u;
                return i;
            }
        }
        throw std::runtime_error("Failed to find matching Vulkan memory type");
    }

    BufferObj createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const {
        BufferObj out{};
        out.size = size;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (ringVk.createBuffer(device, &bci, nullptr, &out.buffer) != VK_SUCCESS) {
            throw std::runtime_error("vkCreateBuffer failed");
        }
        VkMemoryRequirements req{};
        ringVk.getBufferMemoryRequirements(device, out.buffer, &req);
        const std::uint32_t idx = findMemoryType(req.memoryTypeBits, required, preferred, out.coherent);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = idx;
        if (ringVk.allocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) {
            ringVk.destroyBuffer(device, out.buffer, nullptr);
            throw std::runtime_error("vkAllocateMemory failed");
        }
        if (ringVk.bindBufferMemory(device, out.buffer, out.memory, 0) != VK_SUCCESS) {
            ringVk.destroyBuffer(device, out.buffer, nullptr);
            ringVk.freeMemory(device, out.memory, nullptr);
            throw std::runtime_error("vkBindBufferMemory failed");
        }
        return out;
    }

    void destroyBuffer(BufferObj& b) const {
        if (b.buffer) { ringVk.destroyBuffer(device, b.buffer, nullptr); b.buffer = VK_NULL_HANDLE; }
        if (b.memory) { ringVk.freeMemory(device, b.memory, nullptr); b.memory = VK_NULL_HANDLE; }
    }

    void writeBufferMapUnmap(const BufferObj& b, std::span<const std::byte> data) const {
        void* p = nullptr;
        if (ringVk.mapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS || !p) {
            throw std::runtime_error("vkMapMemory failed");
        }
        std::memcpy(p, data.data(), data.size());
        if (!b.coherent) {
            VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            mr.memory = b.memory;
            mr.offset = 0;
            mr.size = VK_WHOLE_SIZE;
            ringVk.flushMappedMemoryRanges(device, 1, &mr);
        }
        ringVk.unmapMemory(device, b.memory);
    }

    std::vector<std::byte> readbackDeviceBuffer(const BufferObj& src, VkCommandBuffer cmd, VkFence fence) const {
        auto rb = createBuffer(src.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        resetFences(device, 1, &fence);
        resetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        beginCommandBuffer(cmd, &bi);
        VkBufferCopy region{0, 0, src.size};
        ringVk.cmdCopyBuffer(cmd, src.buffer, rb.buffer, 1, &region);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        endCommandBuffer(cmd);

        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (ringVk.queueSubmit(queue, 1, &si, fence) != VK_SUCCESS) {
            destroyBuffer(rb);
            throw std::runtime_error("readback submit failed");
        }
        waitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);

        std::vector<std::byte> out(static_cast<std::size_t>(src.size));
        void* p = nullptr;
        ringVk.mapMemory(device, rb.memory, 0, VK_WHOLE_SIZE, 0, &p);
        if (!rb.coherent) {
            VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            mr.memory = rb.memory;
            mr.offset = 0;
            mr.size = VK_WHOLE_SIZE;
            invalidateMappedMemoryRanges(device, 1, &mr);
        }
        std::memcpy(out.data(), p, out.size());
        ringVk.unmapMemory(device, rb.memory);
        destroyBuffer(rb);
        return out;
    }

    VkCommandBuffer allocCmd() const {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        if (allocateCommandBuffers(device, &ai, &cmd) != VK_SUCCESS) throw std::runtime_error("allocCmd failed");
        return cmd;
    }

    VkFence makeFence() const {
        VkFence f = VK_NULL_HANDLE;
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (createFence(device, &fci, nullptr, &f) != VK_SUCCESS) throw std::runtime_error("createFence failed");
        return f;
    }
};

std::vector<std::byte> makePayload(std::size_t bytes, std::uint32_t seed) {
    std::vector<std::byte> out(bytes);
    std::uint32_t x = seed * 2654435761u + 0x9e3779b9u;
    for (std::size_t i = 0; i < bytes; ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        out[i] = static_cast<std::byte>((x + i) & 0xFFu);
    }
    return out;
}

std::size_t cycleSize(std::size_t idx) {
    constexpr std::array<std::size_t, 3> kSizes{256, 1024, 4096};
    return kSizes[idx % kSizes.size()];
}

void runLifetimeAndCorrectnessSuite(DeviceContext& ctx, Counters& c) {
    const std::string gpu = ctx.props.deviceName;
    VkCommandBuffer rbCmd = ctx.allocCmd();
    VkFence rbFence = ctx.makeFence();

    // 1. 다중 in-flight 배치 (4개 동시 in-flight) + 서로 다른 오프셋 전체 바이트 대조.
    {
        constexpr std::uint64_t kGen = 1001;
        VulkanUploadRing ring(ctx.device, ctx.memProps, ctx.props.limits, ctx.ringVk, 64 * 1024, kGen);
        check(ring.stats().allocateCalls == 1 && ring.stats().freeCalls == 0, "Single backing allocation", c);

        constexpr std::size_t kBatches = 4;
        constexpr std::size_t kItemsPerBatch = 4;
        std::array<VkCommandBuffer, kBatches> cmds{};
        std::array<VkFence, kBatches> fences{};
        std::vector<BufferObj> dsts;
        std::vector<std::vector<std::byte>> expected;

        for (std::size_t b = 0; b < kBatches; ++b) {
            cmds[b] = ctx.allocCmd();
            fences[b] = ctx.makeFence();
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            ctx.beginCommandBuffer(cmds[b], &bi);

            std::vector<Ticket> tickets;
            for (std::size_t i = 0; i < kItemsPerBatch; ++i) {
                const std::size_t sz = cycleSize(b * kItemsPerBatch + i);
                auto data = makePayload(sz, static_cast<std::uint32_t>(100 + b * 17 + i));
                auto dst = ctx.createBuffer(sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
                auto range = ring.reserveAndWrite(data);
                check(range.has_value(), "Multi in-flight reserveAndWrite", c);
                auto rec = ring.recordCopy(cmds[b], *range, dst.buffer, 0);
                check(rec.has_value(), "Multi in-flight recordCopy", c);
                tickets.push_back(range->ticket);
                dsts.push_back(dst);
                expected.push_back(std::move(data));
            }
            ctx.endCommandBuffer(cmds[b]);
            auto sub = ring.submitBatch(ctx.queue, cmds[b], fences[b], tickets, b + 1);
            check(sub.has_value(), "Multi in-flight submitBatch", c);
        }

        // 4개 배치가 모두 제출된 뒤 순차 완료 확인 및 전체 바이트 검증.
        for (std::size_t b = 0; b < kBatches; ++b) {
            ctx.waitForFences(ctx.device, 1, &fences[b], VK_TRUE, UINT64_MAX);
            check(ring.completeFence(b + 1), "completeFence multi in-flight", c);
            ctx.destroyFence(ctx.device, fences[b], nullptr);
            ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &cmds[b]);
        }
        check(ring.empty(), "Ring empty after all 4 in-flight batches completed", c);

        for (std::size_t i = 0; i < dsts.size(); ++i) {
            auto got = ctx.readbackDeviceBuffer(dsts[i], rbCmd, rbFence);
            check(got == expected[i], "Multi in-flight readback byte mismatch", c);
            c.bytesVerified += got.size();
            ctx.destroyBuffer(dsts[i]);
        }
        ring.retire();
        check(ring.stats().allocateCalls == ring.stats().freeCalls, "Ring backing freed on retire", c);
    }

    // 2. 작은 링 용량(8 KiB) Wrap-around, 포화(full), 미제출 보유/취소, 제출 실패 후 재시도, 세대/오류 경계.
    {
        constexpr std::uint64_t kGen = 2002;
        VulkanUploadRing ring(ctx.device, ctx.memProps, ctx.props.limits, ctx.ringVk, 8 * 1024, kGen);
        const std::uint64_t cap = ring.stats().capacity;
        const std::uint64_t half = cap / 2;

        // 0바이트 및 용량 초과 거부.
        auto zeroRes = ring.reserveAndWrite({});
        check(!zeroRes && zeroRes.error() == RingOpError::invalidSize, "Reject 0-byte reserve", c);
        ++c.rejections;
        std::vector<std::byte> tooBig(static_cast<std::size_t>(cap + 64), std::byte{0x5A});
        auto overRes = ring.reserveAndWrite(tooBig);
        check(!overRes && overRes.error() == RingOpError::exceedsCapacity, "Reject >capacity reserve", c);
        ++c.rejections;

        // 앞 절반(A)과 뒤 절반(B) 예약 -> 포화 유도.
        auto payA = makePayload(static_cast<std::size_t>(half), 301);
        auto payB = makePayload(static_cast<std::size_t>(half), 302);
        auto payC = makePayload(static_cast<std::size_t>(half), 303);
        auto dstA = ctx.createBuffer(payA.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        auto dstB = ctx.createBuffer(payB.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        auto dstC = ctx.createBuffer(payC.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);

        auto rA = ring.reserveAndWrite(payA); check(rA.has_value(), "Reserve A", c);
        auto rB = ring.reserveAndWrite(payB); check(rB.has_value(), "Reserve B", c);
        auto fullRes = ring.reserveAndWrite(payC);
        check(!fullRes && fullRes.error() == RingOpError::full, "Reject reserve when ring full", c);
        ++c.rejections;

        // B는 기록·제출·완료하지만, 앞선 A가 미제출 상태로 살아있으므로 링은 아직 포화 상태 유지!
        VkCommandBuffer cmdB = ctx.allocCmd();
        VkFence fenceB = ctx.makeFence();
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ctx.beginCommandBuffer(cmdB, &bi);
        check(ring.recordCopy(cmdB, *rB, dstB.buffer, 0).has_value(), "Record B", c);
        // 중복 recordCopy(이미 seal됨) 거부 확인.
        auto dupRec = ring.recordCopy(cmdB, *rB, dstB.buffer, 0);
        check(!dupRec && dupRec.error() == RingOpError::invalidTicket, "Reject duplicate seal/recordCopy", c);
        ++c.rejections;
        ctx.endCommandBuffer(cmdB);

        // 제출 실패 시뮬레이션 -> sealed 티켓이 남아 재시도 성공해야 함.
        const std::array tB{rB->ticket};
        auto failSub = ring.submitBatch(ctx.queue, cmdB, fenceB, tB, 1, /*injectNativeFailure=*/true);
        check(!failSub && failSub.error() == RingOpError::vulkanFailure, "Simulated submit failure", c);
        ++c.rejections;
        auto retrySub = ring.submitBatch(ctx.queue, cmdB, fenceB, tB, 1, /*injectNativeFailure=*/false);
        check(retrySub.has_value(), "Retry after simulated submit failure", c);
        ctx.waitForFences(ctx.device, 1, &fenceB, VK_TRUE, UINT64_MAX);
        check(ring.completeFence(1), "Complete B while A is unsubmitted", c);

        // A가 아직 미제출 보유 중이므로 B가 끝났어도 회수되지 않아 full 유지.
        auto blockedRes = ring.reserveAndWrite(payC);
        check(!blockedRes && blockedRes.error() == RingOpError::full, "Unsubmitted head blocks reclaim", c);
        ++c.rejections;

        // A를 cancel하면 A와 이미 완료된 B가 한꺼번에 회수되고 wrap/reset 후 C 예약 가능!
        check(ring.cancel(rA->ticket), "Cancel unsubmitted head A", c);
        check(ring.empty(), "Head cancel + completed B reclaim to empty", c);

        // Wrap-around 검증: A 다시 예약(0) -> C 예약(half) -> A 제출·완료 -> D 예약 시 offset 0으로 wrap!
        auto rA2 = ring.reserveAndWrite(payA); check(rA2.has_value() && rA2->offset == 0, "Reserve A2 at 0", c);
        auto rC = ring.reserveAndWrite(payC); check(rC.has_value() && rC->offset >= half, "Reserve C at upper half", c);
        VkCommandBuffer cmdA2 = ctx.allocCmd();
        VkFence fenceA2 = ctx.makeFence();
        ctx.beginCommandBuffer(cmdA2, &bi);
        check(ring.recordCopy(cmdA2, *rA2, dstA.buffer, 0).has_value(), "Record A2", c);
        ctx.endCommandBuffer(cmdA2);
        const std::array tA2{rA2->ticket};
        check(ring.submitBatch(ctx.queue, cmdA2, fenceA2, tA2, 2).has_value(), "Submit A2", c);
        ctx.waitForFences(ctx.device, 1, &fenceA2, VK_TRUE, UINT64_MAX);
        check(ring.completeFence(2), "Complete A2 to free front half", c);

        auto payD = makePayload(static_cast<std::size_t>(half), 304);
        auto rD = ring.reserveAndWrite(payD);
        check(rD.has_value() && rD->offset == 0, "Wrap-around placed D at offset 0", c);

        // C와 D를 한 배치로 제출하고 완료 검증.
        VkCommandBuffer cmdCD = ctx.allocCmd();
        VkFence fenceCD = ctx.makeFence();
        ctx.beginCommandBuffer(cmdCD, &bi);
        check(ring.recordCopy(cmdCD, *rC, dstC.buffer, 0).has_value(), "Record C", c);
        check(ring.recordCopy(cmdCD, *rD, dstA.buffer, 0).has_value(), "Record D (overwrite dstA)", c);
        ctx.endCommandBuffer(cmdCD);
        const std::array tCD{rC->ticket, rD->ticket};
        check(ring.submitBatch(ctx.queue, cmdCD, fenceCD, tCD, 3).has_value(), "Submit C+D", c);
        ctx.waitForFences(ctx.device, 1, &fenceCD, VK_TRUE, UINT64_MAX);
        check(ring.completeFence(3) && ring.empty(), "Complete C+D and drain ring", c);

        // 전체 바이트 검증 (dstB==payB, dstC==payC, dstA==payD).
        auto gotB = ctx.readbackDeviceBuffer(dstB, rbCmd, rbFence);
        auto gotC = ctx.readbackDeviceBuffer(dstC, rbCmd, rbFence);
        auto gotD = ctx.readbackDeviceBuffer(dstA, rbCmd, rbFence);
        check(gotB == payB && gotC == payC && gotD == payD, "Wrap/retry/cancel readback match", c);
        c.bytesVerified += gotB.size() + gotC.size() + gotD.size();

        // 은퇴(retire) 이후 모든 동작 거부 확인.
        ring.retire();
        auto postRetire = ring.reserveAndWrite(payA);
        check(!postRetire && postRetire.error() == RingOpError::retired, "Reject reserve after retire", c);
        ++c.rejections;
        check(!ring.completeFence(4), "Reject completeFence after retire", c);
        ++c.rejections;
        check(ring.stats().allocateCalls == 1 && ring.stats().freeCalls == 1, "Exact 1 alloc / 1 free", c);

        ctx.destroyFence(ctx.device, fenceB, nullptr);
        ctx.destroyFence(ctx.device, fenceA2, nullptr);
        ctx.destroyFence(ctx.device, fenceCD, nullptr);
        ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &cmdB);
        ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &cmdA2);
        ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &cmdCD);
        ctx.destroyBuffer(dstA);
        ctx.destroyBuffer(dstB);
        ctx.destroyBuffer(dstC);
    }

    // 3. P6-OPT-07 기준선 동일 프로필(배치 1/16/64, 256/1024/4096B 순환) 정확성 검증.
    {
        VulkanUploadRing ring(ctx.device, ctx.memProps, ctx.props.limits, ctx.ringVk, 512 * 1024, 3003);
        VkCommandBuffer cmd = ctx.allocCmd();
        VkFence fence = ctx.makeFence();
        std::uint64_t fenceVal = 0;

        for (std::size_t batchSize : {std::size_t{1}, std::size_t{16}, std::size_t{64}}) {
            std::vector<BufferObj> dsts(batchSize);
            for (std::size_t i = 0; i < batchSize; ++i) {
                dsts[i] = ctx.createBuffer(cycleSize(i),
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
            }
            for (std::uint32_t iter = 0; iter < 5; ++iter) {
                std::vector<std::vector<std::byte>> payloads(batchSize);
                std::vector<Ticket> tickets;
                tickets.reserve(batchSize);

                ctx.resetFences(ctx.device, 1, &fence);
                ctx.resetCommandBuffer(cmd, 0);
                VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                ctx.beginCommandBuffer(cmd, &bi);
                for (std::size_t i = 0; i < batchSize; ++i) {
                    payloads[i] = makePayload(cycleSize(i), static_cast<std::uint32_t>(1000 + batchSize * 31 + iter * 97 + i));
                    auto r = ring.reserveAndWrite(payloads[i]);
                    check(r.has_value(), "Baseline profile reserveAndWrite", c);
                    check(ring.recordCopy(cmd, *r, dsts[i].buffer, 0).has_value(), "Baseline profile recordCopy", c);
                    tickets.push_back(r->ticket);
                }
                ctx.endCommandBuffer(cmd);
                ++fenceVal;
                check(ring.submitBatch(ctx.queue, cmd, fence, tickets, fenceVal).has_value(), "Baseline profile submit", c);
                ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX);
                check(ring.completeFence(fenceVal) && ring.empty(), "Baseline profile completeFence", c);

                for (std::size_t i = 0; i < batchSize; ++i) {
                    auto got = ctx.readbackDeviceBuffer(dsts[i], rbCmd, rbFence);
                    check(got == payloads[i], "Baseline profile readback mismatch", c);
                    c.bytesVerified += got.size();
                }
            }
            for (auto& d : dsts) ctx.destroyBuffer(d);
        }
        ring.retire();
        check(ring.stats().allocateCalls == 1 && ring.stats().freeCalls == 1, "Baseline ring alloc/free", c);
        ctx.destroyFence(ctx.device, fence, nullptr);
        ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &cmd);
    }

    ctx.destroyFence(ctx.device, rbFence, nullptr);
    ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &rbCmd);
    std::cout << "  [" << gpu << "] lifetime & full-readback suite PASS\n";
}

struct BenchResult {
    double createMs{};
    double writeMs{};
    double recordMs{};
    double submitMs{};
    double waitMs{};
    double releaseMs{};
    double totalMs{};
    std::uint64_t allocCalls{};
};

double medianMs(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return (n % 2 == 1) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

BenchResult measurePolicy(DeviceContext& ctx, std::string_view policy, std::size_t batchSize) {
    constexpr int kWarmup = 5;
    constexpr int kSamples = 30;
    using Clock = std::chrono::steady_clock;
    auto ms = [](auto dt) { return std::chrono::duration<double, std::milli>(dt).count(); };

    std::vector<BufferObj> dsts(batchSize);
    std::vector<std::vector<std::byte>> payloads(batchSize);
    for (std::size_t i = 0; i < batchSize; ++i) {
        const std::size_t sz = cycleSize(i);
        dsts[i] = ctx.createBuffer(sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        payloads[i] = makePayload(sz, static_cast<std::uint32_t>(5000 + i));
    }

    VkCommandBuffer cmd = ctx.allocCmd();
    VkFence fence = ctx.makeFence();

    std::vector<BufferObj> reuseStaging;
    std::unique_ptr<VulkanUploadRing> ring;
    std::uint64_t allocCalls = 0;
    if (policy == "Reuse") {
        reuseStaging.resize(batchSize);
        for (std::size_t i = 0; i < batchSize; ++i) {
            reuseStaging[i] = ctx.createBuffer(cycleSize(i), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        }
        allocCalls = batchSize;
    } else if (policy == "UploadRing") {
        ring = std::make_unique<VulkanUploadRing>(ctx.device, ctx.memProps, ctx.props.limits, ctx.ringVk, 512 * 1024, 9001);
        allocCalls = ring->stats().allocateCalls;
    }

    std::vector<double> cCreate, cWrite, cRecord, cSubmit, cWait, cRelease, cTotal;
    std::uint64_t fenceVal = 0;

    for (int iter = 0; iter < kWarmup + kSamples; ++iter) {
        double tCreate = 0, tWrite = 0, tRecord = 0, tSubmit = 0, tWait = 0, tRelease = 0;
        ctx.resetFences(ctx.device, 1, &fence);
        ctx.resetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        if (policy == "Transient") {
            std::vector<BufferObj> temp(batchSize);
            auto t0 = Clock::now();
            for (std::size_t i = 0; i < batchSize; ++i) {
                temp[i] = ctx.createBuffer(cycleSize(i), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            }
            if (iter >= kWarmup) allocCalls += batchSize;
            auto t1 = Clock::now();
            for (std::size_t i = 0; i < batchSize; ++i) ctx.writeBufferMapUnmap(temp[i], payloads[i]);
            auto t2 = Clock::now();
            ctx.beginCommandBuffer(cmd, &bi);
            for (std::size_t i = 0; i < batchSize; ++i) {
                VkBufferCopy region{0, 0, payloads[i].size()};
                ctx.ringVk.cmdCopyBuffer(cmd, temp[i].buffer, dsts[i].buffer, 1, &region);
            }
            ctx.endCommandBuffer(cmd);
            auto t3 = Clock::now();
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            ctx.ringVk.queueSubmit(ctx.queue, 1, &si, fence);
            auto t4 = Clock::now();
            ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX);
            auto t5 = Clock::now();
            for (auto& b : temp) ctx.destroyBuffer(b);
            auto t6 = Clock::now();
            tCreate = ms(t1 - t0); tWrite = ms(t2 - t1); tRecord = ms(t3 - t2);
            tSubmit = ms(t4 - t3); tWait = ms(t5 - t4); tRelease = ms(t6 - t5);
        } else if (policy == "Reuse") {
            auto t0 = Clock::now();
            for (std::size_t i = 0; i < batchSize; ++i) ctx.writeBufferMapUnmap(reuseStaging[i], payloads[i]);
            auto t1 = Clock::now();
            ctx.beginCommandBuffer(cmd, &bi);
            for (std::size_t i = 0; i < batchSize; ++i) {
                VkBufferCopy region{0, 0, payloads[i].size()};
                ctx.ringVk.cmdCopyBuffer(cmd, reuseStaging[i].buffer, dsts[i].buffer, 1, &region);
            }
            ctx.endCommandBuffer(cmd);
            auto t2 = Clock::now();
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            ctx.ringVk.queueSubmit(ctx.queue, 1, &si, fence);
            auto t3 = Clock::now();
            ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX);
            auto t4 = Clock::now();
            tWrite = ms(t1 - t0); tRecord = ms(t2 - t1); tSubmit = ms(t3 - t2); tWait = ms(t4 - t3);
        } else {
            std::vector<Range> ranges;
            std::vector<Ticket> tickets;
            ranges.reserve(batchSize);
            tickets.reserve(batchSize);

            auto t0 = Clock::now();
            for (std::size_t i = 0; i < batchSize; ++i) {
                auto r = ring->reserveAndWrite(payloads[i]);
                if (!r) throw std::runtime_error("Benchmark UploadRing reserveAndWrite failed");
                ranges.push_back(*r);
                tickets.push_back(r->ticket);
            }
            auto t1 = Clock::now();
            ctx.beginCommandBuffer(cmd, &bi);
            for (std::size_t i = 0; i < batchSize; ++i) {
                if (!ring->recordCopy(cmd, ranges[i], dsts[i].buffer, 0)) {
                    throw std::runtime_error("Benchmark UploadRing recordCopy failed");
                }
            }
            ctx.endCommandBuffer(cmd);
            auto t2 = Clock::now();
            ++fenceVal;
            if (!ring->submitBatch(ctx.queue, cmd, fence, tickets, fenceVal)) {
                throw std::runtime_error("Benchmark UploadRing submitBatch failed");
            }
            auto t3 = Clock::now();
            ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX);
            auto t4 = Clock::now();
            if (!ring->completeFence(fenceVal)) {
                throw std::runtime_error("Benchmark UploadRing completeFence failed");
            }
            auto t5 = Clock::now();
            tWrite = ms(t1 - t0); tRecord = ms(t2 - t1); tSubmit = ms(t3 - t2);
            tWait = ms(t4 - t3); tRelease = ms(t5 - t4);
        }

        if (iter >= kWarmup) {
            cCreate.push_back(tCreate);
            cWrite.push_back(tWrite);
            cRecord.push_back(tRecord);
            cSubmit.push_back(tSubmit);
            cWait.push_back(tWait);
            cRelease.push_back(tRelease);
            cTotal.push_back(tCreate + tWrite + tRecord + tSubmit + tWait + tRelease);
        }
    }

    if (ring) ring->retire();
    for (auto& b : reuseStaging) ctx.destroyBuffer(b);
    for (auto& d : dsts) ctx.destroyBuffer(d);
    ctx.destroyFence(ctx.device, fence, nullptr);
    ctx.freeCommandBuffers(ctx.device, ctx.pool, 1, &cmd);

    return BenchResult{
        medianMs(cCreate), medianMs(cWrite), medianMs(cRecord),
        medianMs(cSubmit), medianMs(cWait), medianMs(cRelease),
        medianMs(cTotal), allocCalls
    };
}

} // namespace

int main(int argc, char** argv) {
    bool validation = false;
    bool benchmark = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--validation") validation = true;
        else if (arg == "--benchmark") benchmark = true;
    }

    try {
        VulkanRuntime rt(validation);
        std::uint32_t devCount = 0;
        rt.enumeratePhysicalDevices(rt.instance, &devCount, nullptr);
        std::vector<VkPhysicalDevice> physDevices(devCount);
        rt.enumeratePhysicalDevices(rt.instance, &devCount, physDevices.data());

        Counters counters{};
        std::uint32_t hardwareTested = 0;

        for (VkPhysicalDevice phys : physDevices) {
            VkPhysicalDeviceProperties props{};
            rt.getPhysicalDeviceProperties(phys, &props);
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;

            DeviceContext ctx(rt, phys);
            if (benchmark) {
                std::cout << "=== Benchmark GPU: " << props.deviceName << " ===\n";
                std::cout << std::fixed << std::setprecision(4);
                for (std::size_t batch : {std::size_t{1}, std::size_t{16}, std::size_t{64}}) {
                    for (std::string_view pol : {"Transient", "Reuse", "UploadRing"}) {
                        const auto r = measurePolicy(ctx, pol, batch);
                        std::cout << "  batch=" << std::setw(2) << batch
                                  << " policy=" << std::setw(10) << pol
                                  << " total_ms=" << r.totalMs
                                  << " (create=" << r.createMs
                                  << " write=" << r.writeMs
                                  << " record=" << r.recordMs
                                  << " submit=" << r.submitMs
                                  << " wait=" << r.waitMs
                                  << " release=" << r.releaseMs
                                  << ") alloc_calls=" << r.allocCalls << "\n";
                    }
                }
            } else {
                runLifetimeAndCorrectnessSuite(ctx, counters);
            }
            ++hardwareTested;
        }

        if (hardwareTested == 0) {
            std::cerr << "FAIL: No physical Vulkan GPU found\n";
            return 1;
        }
        if (validation) {
            const auto errs = rt.validationErrors.load(std::memory_order_relaxed);
            if (errs != 0) {
                std::cerr << "FAIL: validationErrors=" << errs << "\n";
                return 1;
            }
            std::cout << "PASS validationErrorCount=0\n";
        }
        if (!benchmark) {
            std::cout << "PASS vulkan_upload_ring_candidate: gpus=" << hardwareTested
                      << " assertions=" << counters.assertions
                      << " rejections=" << counters.rejections
                      << " bytesVerified=" << counters.bytesVerified << "\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
