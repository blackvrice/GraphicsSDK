#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <deque>

namespace gfx::opt_candidates {

struct DeferredReleaseFunctions {
    PFN_vkDestroyBuffer destroyBuffer{};
    PFN_vkFreeMemory freeMemory{};
};

struct DeferredReleaseStats {
    std::uint64_t enqueuedCount{};
    std::uint64_t reclaimedCount{};
    std::uint64_t destroyBufferCalls{};
    std::uint64_t freeMemoryCalls{};
    std::uint64_t currentPendingBytes{};
    std::uint64_t peakPendingBytes{};
};

// P6-OPT-18 격리 후보: 단조 fence 시리얼 기반 지연 파괴 큐.
// fence 완료 전에는 native 파괴를 보류하고, 완료 확인 시 배치로 회수한다.
class VulkanDeferredReleaseQueue {
public:
    VulkanDeferredReleaseQueue(VkDevice device, DeferredReleaseFunctions fn)
        : device_(device), fn_(fn) {}

    ~VulkanDeferredReleaseQueue() { retire(); }

    VulkanDeferredReleaseQueue(const VulkanDeferredReleaseQueue&) = delete;
    VulkanDeferredReleaseQueue& operator=(const VulkanDeferredReleaseQueue&) = delete;

    void enqueueBuffer(std::uint64_t fenceSerial, VkBuffer buffer, VkDeviceMemory memory,
                       std::uint64_t bytes) {
        if (!buffer && !memory) return;
        entries_.push_back({fenceSerial, buffer, memory, bytes});
        ++stats_.enqueuedCount;
        stats_.currentPendingBytes += bytes;
        stats_.peakPendingBytes = (std::max)(stats_.peakPendingBytes, stats_.currentPendingBytes);
    }

    // 미제출 취소 등 즉시 회수가 안전함이 보장된 경우 사용한다.
    void destroyImmediate(VkBuffer buffer, VkDeviceMemory memory) {
        if (buffer) {
            fn_.destroyBuffer(device_, buffer, nullptr);
            ++stats_.destroyBufferCalls;
        }
        if (memory) {
            fn_.freeMemory(device_, memory, nullptr);
            ++stats_.freeMemoryCalls;
        }
    }

    // completedSerial 이하의 항목만 native 파괴한다.
    std::size_t reclaimCompleted(std::uint64_t completedSerial) {
        std::size_t reclaimed = 0;
        while (!entries_.empty() && entries_.front().fenceSerial <= completedSerial) {
            const auto entry = entries_.front();
            entries_.pop_front();
            destroyEntry(entry);
            ++reclaimed;
        }
        return reclaimed;
    }

    // 장치 유휴(vkDeviceWaitIdle) 후 모든 잔여 자원을 안전하게 회수한다.
    std::size_t retire() {
        std::size_t reclaimed = 0;
        while (!entries_.empty()) {
            const auto entry = entries_.front();
            entries_.pop_front();
            destroyEntry(entry);
            ++reclaimed;
        }
        return reclaimed;
    }

    [[nodiscard]] std::size_t pendingCount() const { return entries_.size(); }
    [[nodiscard]] const DeferredReleaseStats& stats() const { return stats_; }

private:
    struct Entry {
        std::uint64_t fenceSerial{};
        VkBuffer buffer{VK_NULL_HANDLE};
        VkDeviceMemory memory{VK_NULL_HANDLE};
        std::uint64_t bytes{};
    };

    void destroyEntry(const Entry& entry) {
        if (entry.buffer) {
            fn_.destroyBuffer(device_, entry.buffer, nullptr);
            ++stats_.destroyBufferCalls;
        }
        if (entry.memory) {
            fn_.freeMemory(device_, entry.memory, nullptr);
            ++stats_.freeMemoryCalls;
        }
        stats_.currentPendingBytes -= entry.bytes;
        ++stats_.reclaimedCount;
    }

    VkDevice device_{VK_NULL_HANDLE};
    DeferredReleaseFunctions fn_{};
    std::deque<Entry> entries_;
    DeferredReleaseStats stats_{};
};

} // namespace gfx::opt_candidates
