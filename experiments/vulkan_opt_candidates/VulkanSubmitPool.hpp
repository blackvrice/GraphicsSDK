#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace gfx::opt_candidates {

struct SubmitPoolFunctions {
    PFN_vkCreateCommandPool createCommandPool{};
    PFN_vkDestroyCommandPool destroyCommandPool{};
    PFN_vkResetCommandPool resetCommandPool{};
    PFN_vkAllocateCommandBuffers allocateCommandBuffers{};
    PFN_vkCreateFence createFence{};
    PFN_vkDestroyFence destroyFence{};
    PFN_vkResetFences resetFences{};
};

struct SubmitPoolStats {
    std::uint64_t createCommandPoolCalls{};
    std::uint64_t resetCommandPoolCalls{};
    std::uint64_t destroyCommandPoolCalls{};
    std::uint64_t allocateCommandBufferCalls{};
    std::uint64_t createFenceCalls{};
    std::uint64_t resetFenceCalls{};
    std::uint64_t destroyFenceCalls{};
};

struct PooledCommandSlot {
    VkCommandPool pool{VK_NULL_HANDLE};
    VkCommandBuffer cmd{VK_NULL_HANDLE};
    VkFence fence{VK_NULL_HANDLE};
};

// P6-OPT-21 격리 후보: VkCommandPool + VkCommandBuffer + VkFence 재사용 풀.
// 매 제출마다 커맨드 풀·펜스를 생성/파괴하는 대신 완료 후 reset으로 재사용한다.
class VulkanSubmitPool {
public:
    VulkanSubmitPool(VkDevice device, std::uint32_t queueFamily, SubmitPoolFunctions fn)
        : device_(device), queueFamily_(queueFamily), fn_(fn) {}

    ~VulkanSubmitPool() { retire(); }

    VulkanSubmitPool(const VulkanSubmitPool&) = delete;
    VulkanSubmitPool& operator=(const VulkanSubmitPool&) = delete;

    PooledCommandSlot acquire() {
        if (!freeSlots_.empty()) {
            PooledCommandSlot slot = freeSlots_.back();
            freeSlots_.pop_back();
            fn_.resetCommandPool(device_, slot.pool, 0);
            ++stats_.resetCommandPoolCalls;
            fn_.resetFences(device_, 1, &slot.fence);
            ++stats_.resetFenceCalls;
            return slot;
        }

        PooledCommandSlot slot{};
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.queueFamilyIndex = queueFamily_;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        if (fn_.createCommandPool(device_, &poolInfo, nullptr, &slot.pool) != VK_SUCCESS)
            return {};
        ++stats_.createCommandPoolCalls;

        VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocInfo.commandPool = slot.pool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        if (fn_.allocateCommandBuffers(device_, &allocInfo, &slot.cmd) != VK_SUCCESS) {
            fn_.destroyCommandPool(device_, slot.pool, nullptr);
            ++stats_.destroyCommandPoolCalls;
            return {};
        }
        ++stats_.allocateCommandBufferCalls;

        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (fn_.createFence(device_, &fenceInfo, nullptr, &slot.fence) != VK_SUCCESS) {
            fn_.destroyCommandPool(device_, slot.pool, nullptr);
            ++stats_.destroyCommandPoolCalls;
            return {};
        }
        ++stats_.createFenceCalls;
        return slot;
    }

    // GPU 완료 확인 후 호출해 풀로 반환한다.
    void recycle(PooledCommandSlot slot) {
        if (slot.pool != VK_NULL_HANDLE) freeSlots_.push_back(slot);
    }

    void retire() {
        for (const auto& slot : freeSlots_) {
            if (slot.fence) {
                fn_.destroyFence(device_, slot.fence, nullptr);
                ++stats_.destroyFenceCalls;
            }
            if (slot.pool) {
                fn_.destroyCommandPool(device_, slot.pool, nullptr);
                ++stats_.destroyCommandPoolCalls;
            }
        }
        freeSlots_.clear();
    }

    [[nodiscard]] const SubmitPoolStats& stats() const { return stats_; }

private:
    VkDevice device_{VK_NULL_HANDLE};
    std::uint32_t queueFamily_{0};
    SubmitPoolFunctions fn_{};
    std::vector<PooledCommandSlot> freeSlots_;
    SubmitPoolStats stats_{};
};

} // namespace gfx::opt_candidates
