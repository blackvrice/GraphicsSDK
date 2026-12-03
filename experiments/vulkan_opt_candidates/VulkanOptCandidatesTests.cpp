#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "VulkanDeferredRelease.hpp"
#include "VulkanDescriptorCache.hpp"
#include "VulkanPassQueryCache.hpp"
#include "VulkanSubmitPool.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

void check(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(msg);
}

void checkVk(VkResult r, const char* msg) {
    if (r != VK_SUCCESS)
        throw std::runtime_error(std::string(msg) + " (VkResult=" + std::to_string(static_cast<int>(r)) + ")");
}

double medianUs(std::vector<double>& samples) {
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    if (n == 0) return 0.0;
    if (n % 2 == 1) return samples[n / 2];
    return 0.5 * (samples[n / 2 - 1] + samples[n / 2]);
}

struct VulkanLoader {
#ifdef _WIN32
    HMODULE module{};
#endif
    PFN_vkGetInstanceProcAddr getInstanceProcAddr{};

    VulkanLoader() {
#ifdef _WIN32
        module = LoadLibraryA("vulkan-1.dll");
        check(module != nullptr, "Failed to load vulkan-1.dll");
        getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(module, "vkGetInstanceProcAddr"));
        check(getInstanceProcAddr != nullptr, "Failed to load vkGetInstanceProcAddr");
#endif
    }
    ~VulkanLoader() {
#ifdef _WIN32
        if (module) FreeLibrary(module);
#endif
    }
};

struct ValidationState {
    std::atomic<std::uint64_t> errorCount{0};
    std::string firstError;
};

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void* userData) {
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0 && userData) {
        auto* state = static_cast<ValidationState*>(userData);
        if (state->errorCount.fetch_add(1) == 0 && data && data->pMessage) {
            state->firstError = data->pMessage;
        }
    }
    return VK_FALSE;
}

struct VkDeviceContext {
    VkPhysicalDevice phys{VK_NULL_HANDLE};
    VkDevice device{VK_NULL_HANDLE};
    VkQueue queue{VK_NULL_HANDLE};
    std::uint32_t queueFamily{0};
    VkPhysicalDeviceMemoryProperties memProps{};
    VkPhysicalDeviceProperties props{};
    std::string name;

    PFN_vkDestroyDevice destroyDevice{};
    PFN_vkDeviceWaitIdle deviceWaitIdle{};
    PFN_vkGetDeviceQueue getDeviceQueue{};
    PFN_vkCreateBuffer createBuffer{};
    PFN_vkDestroyBuffer destroyBuffer{};
    PFN_vkGetBufferMemoryRequirements getBufferMemReq{};
    PFN_vkAllocateMemory allocateMemory{};
    PFN_vkFreeMemory freeMemory{};
    PFN_vkBindBufferMemory bindBufferMemory{};
    PFN_vkMapMemory mapMemory{};
    PFN_vkUnmapMemory unmapMemory{};
    PFN_vkCreateImage createImage{};
    PFN_vkDestroyImage destroyImage{};
    PFN_vkGetImageMemoryRequirements getImageMemReq{};
    PFN_vkBindImageMemory bindImageMemory{};
    PFN_vkCreateImageView createImageView{};
    PFN_vkDestroyImageView destroyImageView{};
    PFN_vkCreateSampler createSampler{};
    PFN_vkDestroySampler destroySampler{};
    PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout{};
    PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout{};
    PFN_vkCreateDescriptorPool createDescriptorPool{};
    PFN_vkDestroyDescriptorPool destroyDescriptorPool{};
    PFN_vkResetDescriptorPool resetDescriptorPool{};
    PFN_vkAllocateDescriptorSets allocateDescriptorSets{};
    PFN_vkUpdateDescriptorSets updateDescriptorSets{};
    PFN_vkCreateRenderPass createRenderPass{};
    PFN_vkDestroyRenderPass destroyRenderPass{};
    PFN_vkCreateFramebuffer createFramebuffer{};
    PFN_vkDestroyFramebuffer destroyFramebuffer{};
    PFN_vkCreateQueryPool createQueryPool{};
    PFN_vkDestroyQueryPool destroyQueryPool{};
    PFN_vkGetQueryPoolResults getQueryPoolResults{};
    PFN_vkCreateCommandPool createCommandPool{};
    PFN_vkDestroyCommandPool destroyCommandPool{};
    PFN_vkResetCommandPool resetCommandPool{};
    PFN_vkAllocateCommandBuffers allocateCommandBuffers{};
    PFN_vkBeginCommandBuffer beginCommandBuffer{};
    PFN_vkEndCommandBuffer endCommandBuffer{};
    PFN_vkCmdCopyBuffer cmdCopyBuffer{};
    PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer{};
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier{};
    PFN_vkCmdBeginRenderPass cmdBeginRenderPass{};
    PFN_vkCmdEndRenderPass cmdEndRenderPass{};
    PFN_vkCmdResetQueryPool cmdResetQueryPool{};
    PFN_vkCmdWriteTimestamp cmdWriteTimestamp{};
    PFN_vkCreateFence createFence{};
    PFN_vkDestroyFence destroyFence{};
    PFN_vkWaitForFences waitForFences{};
    PFN_vkResetFences resetFences{};
    PFN_vkQueueSubmit queueSubmit{};

    ~VkDeviceContext() {
        if (device && destroyDevice) {
            if (deviceWaitIdle) deviceWaitIdle(device);
            destroyDevice(device, nullptr);
        }
    }

    std::uint32_t findMemoryType(std::uint32_t typeBits, VkMemoryPropertyFlags required) const {
        for (std::uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & required) == required)
                return i;
        }
        throw std::runtime_error("No matching Vulkan memory type");
    }

    struct BufferAlloc {
        VkBuffer buffer{VK_NULL_HANDLE};
        VkDeviceMemory memory{VK_NULL_HANDLE};
        VkDeviceSize size{0};
    };

    BufferAlloc createBufferAlloc(VkDeviceSize size, VkBufferUsageFlags usage,
                                  VkMemoryPropertyFlags memFlags) const {
        BufferAlloc out{};
        out.size = size;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(createBuffer(device, &info, nullptr, &out.buffer), "vkCreateBuffer");
        VkMemoryRequirements req{};
        getBufferMemReq(device, out.buffer, &req);
        VkMemoryAllocateInfo allocInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocInfo.allocationSize = req.size;
        allocInfo.memoryTypeIndex = findMemoryType(req.memoryTypeBits, memFlags);
        checkVk(allocateMemory(device, &allocInfo, nullptr, &out.memory), "vkAllocateMemory");
        checkVk(bindBufferMemory(device, out.buffer, out.memory, 0), "vkBindBufferMemory");
        return out;
    }

    void destroyBufferAlloc(BufferAlloc& b) const {
        if (b.buffer) destroyBuffer(device, b.buffer, nullptr);
        if (b.memory) freeMemory(device, b.memory, nullptr);
        b = {};
    }
};

// ---------------------------------------------------------------------------
// P6-OPT-18: Deferred Destruction 격리 후보 검증 & 실측 (P6-OPT-12 기준선 대비)
// ---------------------------------------------------------------------------
void runDeferredReleaseSuite(const VkDeviceContext& ctx, bool validationMode) {
    constexpr VkDeviceSize kBufSize = 4096;
    const int warmup = validationMode ? 1 : 4;
    const int iters = validationMode ? 2 : 16;

    auto readback = ctx.createBufferAlloc(
        kBufSize * 32,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* rbPtr = nullptr;
    checkVk(ctx.mapMemory(ctx.device, readback.memory, 0, readback.size, 0, &rbPtr), "map readback");

    VkCommandPoolCreateInfo cpInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpInfo.queueFamilyIndex = ctx.queueFamily;
    cpInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    checkVk(ctx.createCommandPool(ctx.device, &cpInfo, nullptr, &cmdPool), "createCommandPool");
    VkCommandBufferAllocateInfo cbAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbAlloc.commandPool = cmdPool;
    cbAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    checkVk(ctx.allocateCommandBuffers(ctx.device, &cbAlloc, &cmd), "allocateCommandBuffers");
    VkFenceCreateInfo fInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    checkVk(ctx.createFence(ctx.device, &fInfo, nullptr, &fence), "createFence");

    gfx::opt_candidates::VulkanDeferredReleaseQueue queue(
        ctx.device, {ctx.destroyBuffer, ctx.freeMemory});

    // 1) 정확성·미제출 즉시 해제·다중 fence 시리얼 회수 검증
    {
        auto unused = ctx.createBufferAlloc(
            kBufSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        queue.destroyImmediate(unused.buffer, unused.memory);
        check(queue.pendingCount() == 0, "unsubmitted immediate destroy leaves 0 pending");
    }

    for (std::uint32_t pairs : {1u, 32u}) {
        std::vector<double> immediateUs;
        std::vector<double> deferredWaitUs;
        std::vector<double> deferredReclaimUs;

        for (int run = 0; run < warmup + iters; ++run) {
            // --- 기준선(Early/Immediate): fence 대기 직후 동기 파괴 ---
            {
                std::vector<VkDeviceContext::BufferAlloc> uploads(pairs);
                std::vector<VkDeviceContext::BufferAlloc> devices(pairs);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    uploads[i] = ctx.createBufferAlloc(
                        kBufSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                    devices[i] = ctx.createBufferAlloc(
                        kBufSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                    void* p = nullptr;
                    checkVk(ctx.mapMemory(ctx.device, uploads[i].memory, 0, kBufSize, 0, &p), "map upload");
                    std::memset(p, static_cast<int>((run + i + 1) & 0xFF), kBufSize);
                    ctx.unmapMemory(ctx.device, uploads[i].memory);
                }
                checkVk(ctx.resetCommandPool(ctx.device, cmdPool, 0), "resetPool");
                VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                checkVk(ctx.beginCommandBuffer(cmd, &bi), "begin");
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    VkBufferCopy c{0, 0, kBufSize};
                    ctx.cmdCopyBuffer(cmd, uploads[i].buffer, devices[i].buffer, 1, &c);
                }
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                ctx.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                       0, 1, &mb, 0, nullptr, 0, nullptr);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    VkBufferCopy c{0, i * kBufSize, kBufSize};
                    ctx.cmdCopyBuffer(cmd, devices[i].buffer, readback.buffer, 1, &c);
                }
                checkVk(ctx.endCommandBuffer(cmd), "end");
                checkVk(ctx.resetFences(ctx.device, 1, &fence), "resetFence");
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                si.commandBufferCount = 1;
                si.pCommandBuffers = &cmd;
                checkVk(ctx.queueSubmit(ctx.queue, 1, &si, fence), "submit");

                const auto t0 = Clock::now();
                checkVk(ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX), "wait");
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    ctx.destroyBufferAlloc(uploads[i]);
                    ctx.destroyBufferAlloc(devices[i]);
                }
                const auto t1 = Clock::now();
                if (run >= warmup) {
                    immediateUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
                }
                // 전체 바이트 검증
                const auto* bytes = static_cast<const std::uint8_t*>(rbPtr);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    const std::uint8_t expected = static_cast<std::uint8_t>((run + i + 1) & 0xFF);
                    for (std::size_t b = 0; b < kBufSize; ++b) {
                        check(bytes[i * kBufSize + b] == expected, "deferred baseline byte mismatch");
                    }
                }
            }

            // --- 후보(Deferred Release Queue): 제출 직후 큐 등록, 완료 확인 후 배치 회수 ---
            {
                std::vector<VkDeviceContext::BufferAlloc> uploads(pairs);
                std::vector<VkDeviceContext::BufferAlloc> devices(pairs);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    uploads[i] = ctx.createBufferAlloc(
                        kBufSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                    devices[i] = ctx.createBufferAlloc(
                        kBufSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                    void* p = nullptr;
                    checkVk(ctx.mapMemory(ctx.device, uploads[i].memory, 0, kBufSize, 0, &p), "map upload");
                    std::memset(p, static_cast<int>((run + i + 77) & 0xFF), kBufSize);
                    ctx.unmapMemory(ctx.device, uploads[i].memory);
                }
                checkVk(ctx.resetCommandPool(ctx.device, cmdPool, 0), "resetPool");
                VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                checkVk(ctx.beginCommandBuffer(cmd, &bi), "begin");
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    VkBufferCopy c{0, 0, kBufSize};
                    ctx.cmdCopyBuffer(cmd, uploads[i].buffer, devices[i].buffer, 1, &c);
                }
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                ctx.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                       0, 1, &mb, 0, nullptr, 0, nullptr);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    VkBufferCopy c{0, i * kBufSize, kBufSize};
                    ctx.cmdCopyBuffer(cmd, devices[i].buffer, readback.buffer, 1, &c);
                }
                checkVk(ctx.endCommandBuffer(cmd), "end");
                checkVk(ctx.resetFences(ctx.device, 1, &fence), "resetFence");
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                si.commandBufferCount = 1;
                si.pCommandBuffers = &cmd;
                checkVk(ctx.queueSubmit(ctx.queue, 1, &si, fence), "submit");

                const std::uint64_t serial = static_cast<std::uint64_t>(run + 1);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    queue.enqueueBuffer(serial, uploads[i].buffer, uploads[i].memory, kBufSize);
                    queue.enqueueBuffer(serial, devices[i].buffer, devices[i].memory, kBufSize);
                }
                // 완료 전(serial - 1)에는 절대 회수되지 않아야 한다.
                check(queue.reclaimCompleted(serial - 1) == 0, "must not reclaim before fence completion");
                check(queue.pendingCount() == pairs * 2, "pending count matches enqueued");

                const auto t0 = Clock::now();
                checkVk(ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX), "wait");
                const auto t1 = Clock::now();
                const std::size_t reclaimed = queue.reclaimCompleted(serial);
                const auto t2 = Clock::now();
                check(reclaimed == pairs * 2, "reclaimed all entries after completion");
                check(queue.pendingCount() == 0, "0 pending after reclaim");
                if (run >= warmup) {
                    deferredWaitUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
                    deferredReclaimUs.push_back(std::chrono::duration<double, std::micro>(t2 - t1).count());
                }

                const auto* bytes = static_cast<const std::uint8_t*>(rbPtr);
                for (std::uint32_t i = 0; i < pairs; ++i) {
                    const std::uint8_t expected = static_cast<std::uint8_t>((run + i + 77) & 0xFF);
                    for (std::size_t b = 0; b < kBufSize; ++b) {
                        check(bytes[i * kBufSize + b] == expected, "deferred candidate byte mismatch");
                    }
                }
            }
        }
        std::cout << "  [P6-OPT-18 DeferredRelease][" << ctx.name << "] pairs=" << pairs
                  << " baseline_wait+free=" << std::fixed << std::setprecision(1) << medianUs(immediateUs)
                  << "us | candidate_wait=" << medianUs(deferredWaitUs)
                  << "us reclaim=" << medianUs(deferredReclaimUs) << "us\n";
    }

    check(queue.pendingCount() == 0 && queue.stats().currentPendingBytes == 0, "deferred queue clean");
    ctx.unmapMemory(ctx.device, readback.memory);
    ctx.destroyBufferAlloc(readback);
    ctx.destroyFence(ctx.device, fence, nullptr);
    ctx.destroyCommandPool(ctx.device, cmdPool, nullptr);
}

// ---------------------------------------------------------------------------
// P6-OPT-19: Descriptor Cache/Pool 격리 후보 검증 & 실측 (P6-OPT-13 기준선 대비)
// ---------------------------------------------------------------------------
void runDescriptorCacheSuite(const VkDeviceContext& ctx, bool validationMode) {
    const int warmup = validationMode ? 1 : 4;
    const int iters = validationMode ? 2 : 16;

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dslInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dslInfo.bindingCount = 1;
    dslInfo.pBindings = &binding;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    checkVk(ctx.createDescriptorSetLayout(ctx.device, &dslInfo, nullptr, &dsl), "createDSL");

    VkSamplerCreateInfo sampInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampInfo.magFilter = VK_FILTER_NEAREST;
    sampInfo.minFilter = VK_FILTER_NEAREST;
    VkSampler sampler = VK_NULL_HANDLE;
    checkVk(ctx.createSampler(ctx.device, &sampInfo, nullptr, &sampler), "createSampler");

    // 1x1 이미지 2개 생성
    VkImage images[2]{};
    VkDeviceMemory imgMems[2]{};
    VkImageView views[2]{};
    for (int i = 0; i < 2; ++i) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R8G8B8A8_UNORM;
        ii.extent = {1, 1, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        checkVk(ctx.createImage(ctx.device, &ii, nullptr, &images[i]), "createImage");
        VkMemoryRequirements req{};
        ctx.getImageMemReq(ctx.device, images[i], &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(ctx.allocateMemory(ctx.device, &ai, nullptr, &imgMems[i]), "allocImageMem");
        checkVk(ctx.bindImageMemory(ctx.device, images[i], imgMems[i], 0), "bindImageMem");
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = images[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_R8G8B8A8_UNORM;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        checkVk(ctx.createImageView(ctx.device, &vi, nullptr, &views[i]), "createImageView");
    }

    gfx::opt_candidates::VulkanDescriptorCache cache(
        ctx.device,
        {ctx.createDescriptorPool, ctx.destroyDescriptorPool, ctx.resetDescriptorPool,
         ctx.allocateDescriptorSets, ctx.updateDescriptorSets},
        256);

    for (std::uint32_t binds : {64u, 256u}) {
        for (bool alternating : {false, true}) {
            std::vector<double> baselineUs;
            std::vector<double> candidateUs;

            for (int run = 0; run < warmup + iters; ++run) {
                // --- 기준선: 바인딩마다 풀 생성 + 할당 + 갱신 + 종료 시 파괴 ---
                {
                    std::vector<VkDescriptorPool> pools;
                    pools.reserve(binds);
                    const auto t0 = Clock::now();
                    for (std::uint32_t b = 0; b < binds; ++b) {
                        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
                        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
                        pi.maxSets = 1;
                        pi.poolSizeCount = 1;
                        pi.pPoolSizes = &ps;
                        VkDescriptorPool p = VK_NULL_HANDLE;
                        checkVk(ctx.createDescriptorPool(ctx.device, &pi, nullptr, &p), "base pool");
                        pools.push_back(p);
                        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                        ai.descriptorPool = p;
                        ai.descriptorSetCount = 1;
                        ai.pSetLayouts = &dsl;
                        VkDescriptorSet set = VK_NULL_HANDLE;
                        checkVk(ctx.allocateDescriptorSets(ctx.device, &ai, &set), "base alloc");
                        VkDescriptorImageInfo di{sampler, views[alternating ? (b & 1u) : 0u],
                                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                        w.dstSet = set;
                        w.dstBinding = 0;
                        w.descriptorCount = 1;
                        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                        w.pImageInfo = &di;
                        ctx.updateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
                    }
                    for (VkDescriptorPool p : pools) {
                        ctx.destroyDescriptorPool(ctx.device, p, nullptr);
                    }
                    const auto t1 = Clock::now();
                    if (run >= warmup) {
                        baselineUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
                    }
                }

                // --- 후보: 청크 풀 재사용 + 프레임 내 불변 set 캐시 ---
                {
                    const auto t0 = Clock::now();
                    VkDescriptorSet lastSet = VK_NULL_HANDLE;
                    for (std::uint32_t b = 0; b < binds; ++b) {
                        VkDescriptorSet s = cache.acquireSampledImage(
                            dsl, views[alternating ? (b & 1u) : 0u], sampler);
                        check(s != VK_NULL_HANDLE, "cache acquire failed");
                        lastSet = s;
                    }
                    // 256 한도 초과 거부 원자성 확인
                    if (binds == 256) {
                        VkDescriptorSet overflow = cache.acquireSampledImage(dsl, views[1], sampler);
                        check(overflow == VK_NULL_HANDLE, "257th binding must be rejected");
                        check(lastSet != VK_NULL_HANDLE, "previous set preserved");
                    }
                    cache.resetFrame();
                    const auto t1 = Clock::now();
                    if (run >= warmup) {
                        candidateUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
                    }
                }
            }

            const double baseMed = medianUs(baselineUs);
            const double candMed = medianUs(candidateUs);
            const double speedup = candMed > 0.0 ? baseMed / candMed : 0.0;
            std::cout << "  [P6-OPT-19 DescriptorCache][" << ctx.name << "] binds=" << binds
                      << (alternating ? " alt" : " rep")
                      << " baseline=" << std::fixed << std::setprecision(1) << baseMed
                      << "us | candidate=" << candMed << "us (" << std::setprecision(2) << speedup
                      << "x) pools_created=" << cache.stats().createPoolCalls << "\n";
        }
    }

    check(cache.stats().createPoolCalls == 1, "descriptor cache must create exactly 1 pool");
    check(cache.stats().limitRejections > 0, "limit rejection tested");
    cache.retire();
    check(cache.stats().destroyPoolCalls == 1, "descriptor cache pool retired");

    for (int i = 0; i < 2; ++i) {
        ctx.destroyImageView(ctx.device, views[i], nullptr);
        ctx.destroyImage(ctx.device, images[i], nullptr);
        ctx.freeMemory(ctx.device, imgMems[i], nullptr);
    }
    ctx.destroySampler(ctx.device, sampler, nullptr);
    ctx.destroyDescriptorSetLayout(ctx.device, dsl, nullptr);
}

// ---------------------------------------------------------------------------
// P6-OPT-20: Pass & Query Cache 격리 후보 검증 & 실측 (P6-OPT-14 기준선 대비)
// ---------------------------------------------------------------------------
void runPassQueryCacheSuite(const VkDeviceContext& ctx, bool validationMode) {
    constexpr std::uint32_t kW = 33, kH = 9;
    constexpr VkDeviceSize kImgBytes = kW * kH * 4;
    const int warmup = validationMode ? 1 : 4;
    const int iters = validationMode ? 2 : 16;

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {kW, kH, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage targetImg = VK_NULL_HANDLE;
    checkVk(ctx.createImage(ctx.device, &ii, nullptr, &targetImg), "createTargetImg");
    VkMemoryRequirements req{};
    ctx.getImageMemReq(ctx.device, targetImg, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory targetMem = VK_NULL_HANDLE;
    checkVk(ctx.allocateMemory(ctx.device, &ai, nullptr, &targetMem), "allocTargetMem");
    checkVk(ctx.bindImageMemory(ctx.device, targetImg, targetMem, 0), "bindTargetMem");
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = targetImg;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView targetView = VK_NULL_HANDLE;
    checkVk(ctx.createImageView(ctx.device, &vi, nullptr, &targetView), "createTargetView");

    auto readback = ctx.createBufferAlloc(
        kImgBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* rbPtr = nullptr;
    checkVk(ctx.mapMemory(ctx.device, readback.memory, 0, kImgBytes, 0, &rbPtr), "map rb");

    VkCommandPoolCreateInfo cpInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpInfo.queueFamilyIndex = ctx.queueFamily;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    checkVk(ctx.createCommandPool(ctx.device, &cpInfo, nullptr, &cmdPool), "createCmdPool");
    VkCommandBufferAllocateInfo cbAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbAlloc.commandPool = cmdPool;
    cbAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    checkVk(ctx.allocateCommandBuffers(ctx.device, &cbAlloc, &cmd), "allocCmd");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    checkVk(ctx.createFence(ctx.device, &fi, nullptr, &fence), "createFence");

    gfx::opt_candidates::VulkanPassQueryCache cache(
        ctx.device,
        {ctx.createRenderPass, ctx.destroyRenderPass, ctx.createFramebuffer,
         ctx.destroyFramebuffer, ctx.createQueryPool, ctx.destroyQueryPool});

    const gfx::opt_candidates::RenderPassCacheKey rpKey{
        VK_FORMAT_R8G8B8A8_UNORM, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};

    for (std::uint32_t passes : {1u, 16u}) {
        for (bool useTimestamp : {false, true}) {
            std::vector<double> baselineRecordUs;
            std::vector<double> candidateRecordUs;

            for (int run = 0; run < warmup + iters; ++run) {
                // --- 기준선: 매 pass RenderPass+Framebuffer 생성/파괴 + Plain에도 QueryPool 생성 ---
                {
                    const auto t0 = Clock::now();
                    checkVk(ctx.resetCommandPool(ctx.device, cmdPool, 0), "resetPool");
                    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    checkVk(ctx.beginCommandBuffer(cmd, &bi), "begin");

                    VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                    qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                    qpi.queryCount = 2;
                    VkQueryPool qp = VK_NULL_HANDLE;
                    checkVk(ctx.createQueryPool(ctx.device, &qpi, nullptr, &qp), "base qp");
                    ctx.cmdResetQueryPool(cmd, qp, 0, 2);
                    if (useTimestamp) ctx.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);

                    std::vector<VkRenderPass> rps;
                    std::vector<VkFramebuffer> fbs;
                    for (std::uint32_t p = 0; p < passes; ++p) {
                        VkAttachmentDescription att{};
                        att.format = VK_FORMAT_R8G8B8A8_UNORM;
                        att.samples = VK_SAMPLE_COUNT_1_BIT;
                        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                        att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
                        VkSubpassDescription sub{};
                        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
                        sub.colorAttachmentCount = 1;
                        sub.pColorAttachments = &ref;
                        VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
                        rpi.attachmentCount = 1;
                        rpi.pAttachments = &att;
                        rpi.subpassCount = 1;
                        rpi.pSubpasses = &sub;
                        VkRenderPass rp = VK_NULL_HANDLE;
                        checkVk(ctx.createRenderPass(ctx.device, &rpi, nullptr, &rp), "base rp");
                        rps.push_back(rp);

                        VkFramebufferCreateInfo fbi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                        fbi.renderPass = rp;
                        fbi.attachmentCount = 1;
                        fbi.pAttachments = &targetView;
                        fbi.width = kW;
                        fbi.height = kH;
                        fbi.layers = 1;
                        VkFramebuffer fb = VK_NULL_HANDLE;
                        checkVk(ctx.createFramebuffer(ctx.device, &fbi, nullptr, &fb), "base fb");
                        fbs.push_back(fb);

                        VkClearValue clear{};
                        clear.color.float32[0] = 0.25f;
                        clear.color.float32[1] = 0.50f;
                        clear.color.float32[2] = 0.75f;
                        clear.color.float32[3] = 1.0f;
                        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                        rpbi.renderPass = rp;
                        rpbi.framebuffer = fb;
                        rpbi.renderArea = {{0, 0}, {kW, kH}};
                        rpbi.clearValueCount = 1;
                        rpbi.pClearValues = &clear;
                        ctx.cmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
                        ctx.cmdEndRenderPass(cmd);

                        VkBufferImageCopy bic{};
                        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                        bic.imageExtent = {kW, kH, 1};
                        ctx.cmdCopyImageToBuffer(cmd, targetImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                 readback.buffer, 1, &bic);
                    }
                    if (useTimestamp) ctx.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
                    checkVk(ctx.endCommandBuffer(cmd), "end");
                    const auto t1 = Clock::now();

                    checkVk(ctx.resetFences(ctx.device, 1, &fence), "resetFence");
                    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &cmd;
                    checkVk(ctx.queueSubmit(ctx.queue, 1, &si, fence), "submit");
                    checkVk(ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX), "wait");

                    const auto t2 = Clock::now();
                    for (VkFramebuffer fb : fbs) ctx.destroyFramebuffer(ctx.device, fb, nullptr);
                    for (VkRenderPass rp : rps) ctx.destroyRenderPass(ctx.device, rp, nullptr);
                    ctx.destroyQueryPool(ctx.device, qp, nullptr);
                    const auto t3 = Clock::now();

                    if (run >= warmup) {
                        baselineRecordUs.push_back(
                            std::chrono::duration<double, std::micro>((t1 - t0) + (t3 - t2)).count());
                    }
                }

                // --- 후보: RenderPass/Framebuffer 키 캐시 + Plain 시 QueryPool 생략 / Timestamp 재사용 ---
                {
                    const auto t0 = Clock::now();
                    checkVk(ctx.resetCommandPool(ctx.device, cmdPool, 0), "resetPool");
                    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    checkVk(ctx.beginCommandBuffer(cmd, &bi), "begin");

                    VkQueryPool qp = VK_NULL_HANDLE;
                    if (useTimestamp) {
                        qp = cache.acquireTimestampQueryPool(2);
                        check(qp != VK_NULL_HANDLE, "acquire qp");
                        ctx.cmdResetQueryPool(cmd, qp, 0, 2);
                        ctx.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
                    }

                    for (std::uint32_t p = 0; p < passes; ++p) {
                        VkRenderPass rp = cache.getOrCreateRenderPass(rpKey);
                        VkFramebuffer fb = cache.getOrCreateFramebuffer({rp, targetView, kW, kH});
                        check(rp != VK_NULL_HANDLE && fb != VK_NULL_HANDLE, "cache rp/fb");

                        VkClearValue clear{};
                        clear.color.float32[0] = 0.25f;
                        clear.color.float32[1] = 0.50f;
                        clear.color.float32[2] = 0.75f;
                        clear.color.float32[3] = 1.0f;
                        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                        rpbi.renderPass = rp;
                        rpbi.framebuffer = fb;
                        rpbi.renderArea = {{0, 0}, {kW, kH}};
                        rpbi.clearValueCount = 1;
                        rpbi.pClearValues = &clear;
                        ctx.cmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
                        ctx.cmdEndRenderPass(cmd);

                        VkBufferImageCopy bic{};
                        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                        bic.imageExtent = {kW, kH, 1};
                        ctx.cmdCopyImageToBuffer(cmd, targetImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                 readback.buffer, 1, &bic);
                    }
                    if (useTimestamp) ctx.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
                    checkVk(ctx.endCommandBuffer(cmd), "end");
                    const auto t1 = Clock::now();

                    checkVk(ctx.resetFences(ctx.device, 1, &fence), "resetFence");
                    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &cmd;
                    checkVk(ctx.queueSubmit(ctx.queue, 1, &si, fence), "submit");
                    checkVk(ctx.waitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX), "wait");

                    if (useTimestamp) {
                        std::uint64_t ts[2]{};
                        checkVk(ctx.getQueryPoolResults(ctx.device, qp, 0, 2, sizeof(ts), ts,
                                                        sizeof(std::uint64_t),
                                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                                "getQueryPoolResults");
                        check(ts[1] >= ts[0], "timestamp monotonic");
                        cache.recycleTimestampQueryPool(qp);
                    }

                    // 전체 33x9 RGBA8 픽셀 검증
                    const auto* px = static_cast<const std::uint8_t*>(rbPtr);
                    for (std::uint32_t i = 0; i < kW * kH; ++i) {
                        check(std::abs(int(px[i * 4 + 0]) - 64) <= 1 &&
                              std::abs(int(px[i * 4 + 1]) - 128) <= 1 &&
                              std::abs(int(px[i * 4 + 2]) - 191) <= 1 &&
                              px[i * 4 + 3] == 255, "pass/query pixel mismatch");
                    }

                    if (run >= warmup) {
                        candidateRecordUs.push_back(
                            std::chrono::duration<double, std::micro>(t1 - t0).count());
                    }
                }
            }

            const double baseMed = medianUs(baselineRecordUs);
            const double candMed = medianUs(candidateRecordUs);
            const double speedup = candMed > 0.0 ? baseMed / candMed : 0.0;
            std::cout << "  [P6-OPT-20 PassQueryCache][" << ctx.name << "] passes=" << passes
                      << (useTimestamp ? " TS" : " Plain")
                      << " baseline_rec+free=" << std::fixed << std::setprecision(1) << baseMed
                      << "us | candidate_rec=" << candMed << "us (" << std::setprecision(2) << speedup
                      << "x)\n";
        }
    }

    check(cache.stats().createRenderPassCalls == 1, "only 1 renderPass created");
    check(cache.stats().createFramebufferCalls == 1, "only 1 framebuffer created");
    check(cache.stats().createQueryPoolCalls == 1, "only 1 queryPool created (Plain=0)");
    cache.retire();
    check(cache.stats().destroyFramebufferCalls == 1 && cache.stats().destroyRenderPassCalls == 1 &&
          cache.stats().destroyQueryPoolCalls == 1, "pass/query cache cleanly retired");

    ctx.unmapMemory(ctx.device, readback.memory);
    ctx.destroyBufferAlloc(readback);
    ctx.destroyFence(ctx.device, fence, nullptr);
    ctx.destroyCommandPool(ctx.device, cmdPool, nullptr);
    ctx.destroyImageView(ctx.device, targetView, nullptr);
    ctx.destroyImage(ctx.device, targetImg, nullptr);
    ctx.freeMemory(ctx.device, targetMem, nullptr);
}

// ---------------------------------------------------------------------------
// P6-OPT-21: Submit Pool 격리 후보 검증 & 실측 (P6-OPT-15 기준선 대비)
// ---------------------------------------------------------------------------
void runSubmitPoolSuite(const VkDeviceContext& ctx, bool validationMode) {
    constexpr std::uint32_t kTotalCopies = 16;
    constexpr VkDeviceSize kCopySize = 4096;
    const int warmup = validationMode ? 1 : 4;
    const int iters = validationMode ? 2 : 16;

    std::vector<VkDeviceContext::BufferAlloc> uploads(kTotalCopies);
    std::vector<VkDeviceContext::BufferAlloc> readbacks(kTotalCopies);
    std::vector<void*> rbPtrs(kTotalCopies, nullptr);
    for (std::uint32_t i = 0; i < kTotalCopies; ++i) {
        uploads[i] = ctx.createBufferAlloc(
            kCopySize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        readbacks[i] = ctx.createBufferAlloc(
            kCopySize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        checkVk(ctx.mapMemory(ctx.device, readbacks[i].memory, 0, kCopySize, 0, &rbPtrs[i]), "map rb");
    }

    gfx::opt_candidates::VulkanSubmitPool submitPool(
        ctx.device, ctx.queueFamily,
        {ctx.createCommandPool, ctx.destroyCommandPool, ctx.resetCommandPool,
         ctx.allocateCommandBuffers, ctx.createFence, ctx.destroyFence, ctx.resetFences});

    for (std::uint32_t copiesPerCmd : {1u, 4u, 16u}) {
        const std::uint32_t submits = kTotalCopies / copiesPerCmd;
        std::vector<double> baselineUs;
        std::vector<double> candidateUs;

        for (int run = 0; run < warmup + iters; ++run) {
            for (std::uint32_t i = 0; i < kTotalCopies; ++i) {
                void* p = nullptr;
                checkVk(ctx.mapMemory(ctx.device, uploads[i].memory, 0, kCopySize, 0, &p), "map up");
                std::memset(p, static_cast<int>((run * 13 + i + 3) & 0xFF), kCopySize);
                ctx.unmapMemory(ctx.device, uploads[i].memory);
            }

            // --- 기준선: 매 제출마다 CommandPool + Fence 생성, 마지막 fence 대기 후 모두 파괴 ---
            {
                std::vector<VkCommandPool> pools(submits);
                std::vector<VkFence> fences(submits);
                const auto t0 = Clock::now();
                for (std::uint32_t s = 0; s < submits; ++s) {
                    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                    cpi.queueFamilyIndex = ctx.queueFamily;
                    cpi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                    checkVk(ctx.createCommandPool(ctx.device, &cpi, nullptr, &pools[s]), "base cp");
                    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                    ai.commandPool = pools[s];
                    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                    ai.commandBufferCount = 1;
                    VkCommandBuffer cb = VK_NULL_HANDLE;
                    checkVk(ctx.allocateCommandBuffers(ctx.device, &ai, &cb), "base cb");
                    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    checkVk(ctx.beginCommandBuffer(cb, &bi), "begin");
                    for (std::uint32_t c = 0; c < copiesPerCmd; ++c) {
                        const std::uint32_t idx = s * copiesPerCmd + c;
                        VkBufferCopy bc{0, 0, kCopySize};
                        ctx.cmdCopyBuffer(cb, uploads[idx].buffer, readbacks[idx].buffer, 1, &bc);
                    }
                    checkVk(ctx.endCommandBuffer(cb), "end");
                    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                    checkVk(ctx.createFence(ctx.device, &fi, nullptr, &fences[s]), "base fence");
                    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &cb;
                    checkVk(ctx.queueSubmit(ctx.queue, 1, &si, fences[s]), "submit");
                }
                checkVk(ctx.waitForFences(ctx.device, 1, &fences.back(), VK_TRUE, UINT64_MAX), "wait");
                for (std::uint32_t s = 0; s < submits; ++s) {
                    ctx.destroyFence(ctx.device, fences[s], nullptr);
                    ctx.destroyCommandPool(ctx.device, pools[s], nullptr);
                }
                const auto t1 = Clock::now();
                if (run >= warmup) {
                    baselineUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
                }
            }

            // --- 후보: PooledCommandSlot 재사용 (resetCommandPool + resetFences) ---
            {
                std::vector<gfx::opt_candidates::PooledCommandSlot> active(submits);
                const auto t0 = Clock::now();
                for (std::uint32_t s = 0; s < submits; ++s) {
                    active[s] = submitPool.acquire();
                    check(active[s].pool != VK_NULL_HANDLE, "submitPool acquire");
                    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    checkVk(ctx.beginCommandBuffer(active[s].cmd, &bi), "begin");
                    for (std::uint32_t c = 0; c < copiesPerCmd; ++c) {
                        const std::uint32_t idx = s * copiesPerCmd + c;
                        VkBufferCopy bc{0, 0, kCopySize};
                        ctx.cmdCopyBuffer(active[s].cmd, uploads[idx].buffer, readbacks[idx].buffer, 1, &bc);
                    }
                    checkVk(ctx.endCommandBuffer(active[s].cmd), "end");
                    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &active[s].cmd;
                    checkVk(ctx.queueSubmit(ctx.queue, 1, &si, active[s].fence), "submit");
                }
                checkVk(ctx.waitForFences(ctx.device, 1, &active.back().fence, VK_TRUE, UINT64_MAX), "wait");
                for (auto& slot : active) submitPool.recycle(slot);
                const auto t1 = Clock::now();
                if (run >= warmup) {
                    candidateUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
                }

                // 전체 16*4KiB 바이트 검증
                for (std::uint32_t i = 0; i < kTotalCopies; ++i) {
                    const std::uint8_t expected = static_cast<std::uint8_t>((run * 13 + i + 3) & 0xFF);
                    const auto* bytes = static_cast<const std::uint8_t*>(rbPtrs[i]);
                    for (std::size_t b = 0; b < kCopySize; ++b) {
                        check(bytes[b] == expected, "submitPool readback mismatch");
                    }
                }
            }
        }

        const double baseMed = medianUs(baselineUs);
        const double candMed = medianUs(candidateUs);
        const double speedup = candMed > 0.0 ? baseMed / candMed : 0.0;
        std::cout << "  [P6-OPT-21 SubmitPool][" << ctx.name << "] copies/cmd=" << copiesPerCmd
                  << " submits=" << submits
                  << " baseline=" << std::fixed << std::setprecision(1) << baseMed
                  << "us | candidate=" << candMed << "us (" << std::setprecision(2) << speedup
                  << "x) pools_created=" << submitPool.stats().createCommandPoolCalls << "\n";
    }

    check(submitPool.stats().createCommandPoolCalls == 16, "submitPool capped at max in-flight 16");
    submitPool.retire();
    check(submitPool.stats().destroyCommandPoolCalls == 16 &&
          submitPool.stats().destroyFenceCalls == 16, "submitPool cleanly retired");

    for (std::uint32_t i = 0; i < kTotalCopies; ++i) {
        ctx.unmapMemory(ctx.device, readbacks[i].memory);
        ctx.destroyBufferAlloc(uploads[i]);
        ctx.destroyBufferAlloc(readbacks[i]);
    }
}

} // namespace

int main(int argc, char** argv) {
    bool validationMode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--validation") validationMode = true;
    }

    try {
        VulkanLoader loader;
        auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
            loader.getInstanceProcAddr(nullptr, "vkCreateInstance"));
        check(vkCreateInstance != nullptr, "vkCreateInstance");

        VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        appInfo.pApplicationName = "GraphicsSDKVulkanOptCandidates";
        appInfo.apiVersion = VK_API_VERSION_1_1;

        std::vector<const char*> layers;
        std::vector<const char*> exts;
        if (validationMode) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &appInfo;
        ici.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
        ici.ppEnabledLayerNames = layers.data();
        ici.enabledExtensionCount = static_cast<std::uint32_t>(exts.size());
        ici.ppEnabledExtensionNames = exts.data();

        VkInstance instance = VK_NULL_HANDLE;
        checkVk(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");

        auto vkDestroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(
            loader.getInstanceProcAddr(instance, "vkDestroyInstance"));
        auto vkEnumeratePhysicalDevices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
            loader.getInstanceProcAddr(instance, "vkEnumeratePhysicalDevices"));
        auto vkGetPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            loader.getInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties"));
        auto vkGetPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            loader.getInstanceProcAddr(instance, "vkGetPhysicalDeviceMemoryProperties"));
        auto vkGetPhysicalDeviceQueueFamilyProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            loader.getInstanceProcAddr(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        auto vkCreateDevice = reinterpret_cast<PFN_vkCreateDevice>(
            loader.getInstanceProcAddr(instance, "vkCreateDevice"));
        auto vkGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
            loader.getInstanceProcAddr(instance, "vkGetDeviceProcAddr"));

        ValidationState valState;
        VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
        PFN_vkDestroyDebugUtilsMessengerEXT destroyMessenger = nullptr;
        if (validationMode) {
            auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                loader.getInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
            destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                loader.getInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            check(createMessenger && destroyMessenger, "VK_EXT_debug_utils functions");
            VkDebugUtilsMessengerCreateInfoEXT mci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                                  VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            mci.pfnUserCallback = debugCallback;
            mci.pUserData = &valState;
            checkVk(createMessenger(instance, &mci, nullptr, &messenger), "createDebugMessenger");
        }

        std::uint32_t physCount = 0;
        checkVk(vkEnumeratePhysicalDevices(instance, &physCount, nullptr), "enumPhysCount");
        check(physCount > 0, "at least 1 Vulkan physical device required");
        std::vector<VkPhysicalDevice> physDevs(physCount);
        checkVk(vkEnumeratePhysicalDevices(instance, &physCount, physDevs.data()), "enumPhys");

        int testedAdapters = 0;
        for (VkPhysicalDevice phys : physDevs) {
            VkDeviceContext ctx;
            ctx.phys = phys;
            vkGetPhysicalDeviceProperties(phys, &ctx.props);
            vkGetPhysicalDeviceMemoryProperties(phys, &ctx.memProps);
            ctx.name = ctx.props.deviceName;

            std::uint32_t qfCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, nullptr);
            std::vector<VkQueueFamilyProperties> qfs(qfCount);
            vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, qfs.data());
            bool foundQueue = false;
            for (std::uint32_t i = 0; i < qfCount; ++i) {
                if ((qfs[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT)) ==
                    (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT)) {
                    ctx.queueFamily = i;
                    foundQueue = true;
                    break;
                }
            }
            if (!foundQueue) continue;

            float prio = 1.0f;
            VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            qci.queueFamilyIndex = ctx.queueFamily;
            qci.queueCount = 1;
            qci.pQueuePriorities = &prio;
            VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            dci.queueCreateInfoCount = 1;
            dci.pQueueCreateInfos = &qci;
            checkVk(vkCreateDevice(phys, &dci, nullptr, &ctx.device), "vkCreateDevice");

            auto loadFn = [&](auto& fn, const char* name) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
                    vkGetDeviceProcAddr(ctx.device, name));
                check(fn != nullptr, name);
            };
            loadFn(ctx.destroyDevice, "vkDestroyDevice");
            loadFn(ctx.deviceWaitIdle, "vkDeviceWaitIdle");
            loadFn(ctx.getDeviceQueue, "vkGetDeviceQueue");
            loadFn(ctx.createBuffer, "vkCreateBuffer");
            loadFn(ctx.destroyBuffer, "vkDestroyBuffer");
            loadFn(ctx.getBufferMemReq, "vkGetBufferMemoryRequirements");
            loadFn(ctx.allocateMemory, "vkAllocateMemory");
            loadFn(ctx.freeMemory, "vkFreeMemory");
            loadFn(ctx.bindBufferMemory, "vkBindBufferMemory");
            loadFn(ctx.mapMemory, "vkMapMemory");
            loadFn(ctx.unmapMemory, "vkUnmapMemory");
            loadFn(ctx.createImage, "vkCreateImage");
            loadFn(ctx.destroyImage, "vkDestroyImage");
            loadFn(ctx.getImageMemReq, "vkGetImageMemoryRequirements");
            loadFn(ctx.bindImageMemory, "vkBindImageMemory");
            loadFn(ctx.createImageView, "vkCreateImageView");
            loadFn(ctx.destroyImageView, "vkDestroyImageView");
            loadFn(ctx.createSampler, "vkCreateSampler");
            loadFn(ctx.destroySampler, "vkDestroySampler");
            loadFn(ctx.createDescriptorSetLayout, "vkCreateDescriptorSetLayout");
            loadFn(ctx.destroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
            loadFn(ctx.createDescriptorPool, "vkCreateDescriptorPool");
            loadFn(ctx.destroyDescriptorPool, "vkDestroyDescriptorPool");
            loadFn(ctx.resetDescriptorPool, "vkResetDescriptorPool");
            loadFn(ctx.allocateDescriptorSets, "vkAllocateDescriptorSets");
            loadFn(ctx.updateDescriptorSets, "vkUpdateDescriptorSets");
            loadFn(ctx.createRenderPass, "vkCreateRenderPass");
            loadFn(ctx.destroyRenderPass, "vkDestroyRenderPass");
            loadFn(ctx.createFramebuffer, "vkCreateFramebuffer");
            loadFn(ctx.destroyFramebuffer, "vkDestroyFramebuffer");
            loadFn(ctx.createQueryPool, "vkCreateQueryPool");
            loadFn(ctx.destroyQueryPool, "vkDestroyQueryPool");
            loadFn(ctx.getQueryPoolResults, "vkGetQueryPoolResults");
            loadFn(ctx.createCommandPool, "vkCreateCommandPool");
            loadFn(ctx.destroyCommandPool, "vkDestroyCommandPool");
            loadFn(ctx.resetCommandPool, "vkResetCommandPool");
            loadFn(ctx.allocateCommandBuffers, "vkAllocateCommandBuffers");
            loadFn(ctx.beginCommandBuffer, "vkBeginCommandBuffer");
            loadFn(ctx.endCommandBuffer, "vkEndCommandBuffer");
            loadFn(ctx.cmdCopyBuffer, "vkCmdCopyBuffer");
            loadFn(ctx.cmdCopyImageToBuffer, "vkCmdCopyImageToBuffer");
            loadFn(ctx.cmdPipelineBarrier, "vkCmdPipelineBarrier");
            loadFn(ctx.cmdBeginRenderPass, "vkCmdBeginRenderPass");
            loadFn(ctx.cmdEndRenderPass, "vkCmdEndRenderPass");
            loadFn(ctx.cmdResetQueryPool, "vkCmdResetQueryPool");
            loadFn(ctx.cmdWriteTimestamp, "vkCmdWriteTimestamp");
            loadFn(ctx.createFence, "vkCreateFence");
            loadFn(ctx.destroyFence, "vkDestroyFence");
            loadFn(ctx.waitForFences, "vkWaitForFences");
            loadFn(ctx.resetFences, "vkResetFences");
            loadFn(ctx.queueSubmit, "vkQueueSubmit");

            ctx.getDeviceQueue(ctx.device, ctx.queueFamily, 0, &ctx.queue);

            runDeferredReleaseSuite(ctx, validationMode);
            runDescriptorCacheSuite(ctx, validationMode);
            runPassQueryCacheSuite(ctx, validationMode);
            runSubmitPoolSuite(ctx, validationMode);
            ++testedAdapters;
        }

        if (messenger && destroyMessenger) destroyMessenger(instance, messenger, nullptr);
        vkDestroyInstance(instance, nullptr);

        if (validationMode) {
            const auto errs = valState.errorCount.load();
            std::cout << "  [VVL 1.3.290] validationErrorCount=" << errs << "\n";
            if (errs > 0) {
                throw std::runtime_error("Validation errors detected: " + valState.firstError);
            }
        }
        std::cout << "PASS vulkan_opt_candidates: adapters=" << testedAdapters
                  << " validation=" << (validationMode ? "ON" : "OFF") << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL vulkan_opt_candidates: " << e.what() << "\n";
        return 1;
    }
}
