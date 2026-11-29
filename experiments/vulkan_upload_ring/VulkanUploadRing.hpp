#pragma once

#include "RingRanges.hpp"

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

namespace gfx::upload_ring_experiment {

// 격리된 Vulkan Upload Ring 후보가 사용하는 최소 device 함수 테이블.
struct VulkanRingDispatch {
    PFN_vkCreateBuffer createBuffer{};
    PFN_vkDestroyBuffer destroyBuffer{};
    PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements{};
    PFN_vkAllocateMemory allocateMemory{};
    PFN_vkFreeMemory freeMemory{};
    PFN_vkBindBufferMemory bindBufferMemory{};
    PFN_vkMapMemory mapMemory{};
    PFN_vkUnmapMemory unmapMemory{};
    PFN_vkFlushMappedMemoryRanges flushMappedMemoryRanges{};
    PFN_vkCmdCopyBuffer cmdCopyBuffer{};
    PFN_vkQueueSubmit queueSubmit{};
};

enum class RingOpError {
    invalidSize,
    exceedsCapacity,
    full,
    exhausted,
    retired,
    invalidTicket,
    invalidSubmission,
    vulkanFailure,
};

struct RingStats {
    std::uint64_t capacity{};
    std::uint64_t alignment{};
    std::uint64_t allocatedBytes{};
    std::uint64_t allocateCalls{};
    std::uint64_t freeCalls{};
    std::uint64_t flushCalls{};
    bool hostCoherent{};
};

// P6-OPT-10 RingRanges CPU 정책을 실제 영속 매핑 Vulkan staging 버퍼·오프셋 복사·native fence와 연결한 격리 후보.
class VulkanUploadRing {
public:
    VulkanUploadRing(
        VkDevice device,
        const VkPhysicalDeviceMemoryProperties& memProps,
        const VkPhysicalDeviceLimits& limits,
        const VulkanRingDispatch& vk,
        std::uint64_t capacity,
        std::uint64_t deviceGeneration)
        : device_(device)
        , vk_(vk)
        , deviceGeneration_(deviceGeneration) {
        if (!device_ || !deviceGeneration_ || !capacity) {
            throw std::invalid_argument("Invalid VulkanUploadRing arguments");
        }
        // nonCoherentAtomSize 및 최적 버퍼 복사 오프셋 정렬을 만족하는 2의 거듭제곱 정렬 단위 계산.
        std::uint64_t atom = limits.nonCoherentAtomSize ? limits.nonCoherentAtomSize : 1ull;
        std::uint64_t copyAlign = limits.optimalBufferCopyOffsetAlignment ? limits.optimalBufferCopyOffsetAlignment : 1ull;
        std::uint64_t requiredAlign = std::max<std::uint64_t>({4ull, atom, copyAlign});
        alignment_ = std::bit_ceil(requiredAlign);
        capacity_ = ((capacity + alignment_ - 1ull) / alignment_) * alignment_;

        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = capacity_;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk_.createBuffer(device_, &bci, nullptr, &buffer_) != VK_SUCCESS) {
            throw std::runtime_error("vkCreateBuffer failed for VulkanUploadRing");
        }

        VkMemoryRequirements req{};
        vk_.getBufferMemoryRequirements(device_, buffer_, &req);

        // HOST_VISIBLE | HOST_COHERENT 우선 선택, 없으면 HOST_VISIBLE 단독 선택 후 flush 경로 사용.
        std::uint32_t memTypeIndex = UINT32_MAX;
        bool coherent = false;
        for (std::uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((req.memoryTypeBits & (1u << i)) == 0u) continue;
            const auto flags = memProps.memoryTypes[i].propertyFlags;
            if ((flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                memTypeIndex = i;
                coherent = true;
                break;
            }
        }
        if (memTypeIndex == UINT32_MAX) {
            for (std::uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
                if ((req.memoryTypeBits & (1u << i)) == 0u) continue;
                const auto flags = memProps.memoryTypes[i].propertyFlags;
                if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0u) {
                    memTypeIndex = i;
                    coherent = false;
                    break;
                }
            }
        }
        if (memTypeIndex == UINT32_MAX) {
            vk_.destroyBuffer(device_, buffer_, nullptr);
            buffer_ = VK_NULL_HANDLE;
            throw std::runtime_error("No HOST_VISIBLE memory type for VulkanUploadRing");
        }

        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memTypeIndex;
        if (vk_.allocateMemory(device_, &mai, nullptr, &memory_) != VK_SUCCESS) {
            vk_.destroyBuffer(device_, buffer_, nullptr);
            buffer_ = VK_NULL_HANDLE;
            throw std::runtime_error("vkAllocateMemory failed for VulkanUploadRing");
        }
        stats_.allocateCalls = 1;
        stats_.allocatedBytes = req.size;
        stats_.capacity = capacity_;
        stats_.alignment = alignment_;
        stats_.hostCoherent = coherent;

        if (vk_.bindBufferMemory(device_, buffer_, memory_, 0) != VK_SUCCESS) {
            cleanupNative();
            throw std::runtime_error("vkBindBufferMemory failed for VulkanUploadRing");
        }
        if (vk_.mapMemory(device_, memory_, 0, VK_WHOLE_SIZE, 0, &mapped_) != VK_SUCCESS || !mapped_) {
            cleanupNative();
            throw std::runtime_error("vkMapMemory failed for VulkanUploadRing");
        }

        ranges_ = std::make_unique<RingRanges>(capacity_, alignment_, deviceGeneration_);
    }

    ~VulkanUploadRing() {
        retire();
    }

    VulkanUploadRing(const VulkanUploadRing&) = delete;
    VulkanUploadRing& operator=(const VulkanUploadRing&) = delete;

    // 링에서 정렬된 연속 범위를 예약하고 영속 매핑 메모리에 복사(+필요 시 flush)한다.
    [[nodiscard]] std::expected<Range, RingOpError> reserveAndWrite(std::span<const std::byte> data) {
        if (!ranges_ || retired_) return std::unexpected(RingOpError::retired);
        auto reserved = ranges_->reserve(data.size());
        if (!reserved) return std::unexpected(mapReserveError(reserved.error()));
        const Range range = *reserved;
        std::memcpy(static_cast<std::byte*>(mapped_) + range.offset, data.data(), data.size());
        if (!stats_.hostCoherent) {
            VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            mr.memory = memory_;
            mr.offset = range.offset;
            mr.size = range.reservedBytes;
            if (vk_.flushMappedMemoryRanges(device_, 1, &mr) != VK_SUCCESS) {
                (void)ranges_->cancel(range.ticket);
                return std::unexpected(RingOpError::vulkanFailure);
            }
            ++stats_.flushCalls;
        }
        return range;
    }

    // 예약 범위를 seal하고 VkCommandBuffer에 오프셋 복사 명령을 기록한다.
    [[nodiscard]] std::expected<void, RingOpError> recordCopy(
        VkCommandBuffer cmd,
        const Range& range,
        VkBuffer dstBuffer,
        VkDeviceSize dstOffset) {
        if (!ranges_ || retired_) return std::unexpected(RingOpError::retired);
        if (!cmd || !dstBuffer) return std::unexpected(RingOpError::invalidSubmission);
        if (!ranges_->canWrite(range.ticket)) return std::unexpected(RingOpError::invalidTicket);
        if (!ranges_->seal(range.ticket)) return std::unexpected(RingOpError::invalidTicket);
        VkBufferCopy region{};
        region.srcOffset = range.offset;
        region.dstOffset = dstOffset;
        region.size = range.bytes;
        vk_.cmdCopyBuffer(cmd, buffer_, dstBuffer, 1, &region);
        return {};
    }

    // 미제출(writable/recorded) 범위를 취소하고 선두부터 순차 반환한다.
    [[nodiscard]] bool cancel(Ticket ticket) {
        if (!ranges_ || retired_) return false;
        return ranges_->cancel(ticket);
    }

    // 전체 배치 티켓과 fence를 사전 검증한 뒤 native 제출 성공 시에만 소유권을 fence로 이전한다.
    [[nodiscard]] std::expected<void, RingOpError> submitBatch(
        VkQueue queue,
        VkCommandBuffer cmd,
        VkFence fence,
        std::span<const Ticket> tickets,
        std::uint64_t fenceValue,
        bool injectNativeFailure = false) {
        if (!ranges_ || retired_) return std::unexpected(RingOpError::retired);
        const Fence gfxFence{fenceValue, deviceGeneration_};
        if (!queue || !cmd || !fence || !ranges_->canSubmit(tickets, gfxFence)) {
            return std::unexpected(RingOpError::invalidSubmission);
        }
        if (injectNativeFailure) {
            // native 제출 실패 시 sealed 티켓은 recording 소유로 남아 재시도 또는 cancel이 가능하다.
            return std::unexpected(RingOpError::vulkanFailure);
        }
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (vk_.queueSubmit(queue, 1, &si, fence) != VK_SUCCESS) {
            return std::unexpected(RingOpError::vulkanFailure);
        }
        if (!ranges_->submit(tickets, gfxFence)) {
            return std::unexpected(RingOpError::invalidSubmission);
        }
        return {};
    }

    // 호출자가 native fence 완료를 확인한 뒤 누적 완료 값을 전달해 순차 반환한다.
    [[nodiscard]] bool completeFence(std::uint64_t fenceValue) {
        if (!ranges_ || retired_) return false;
        return ranges_->complete({fenceValue, deviceGeneration_});
    }

    // 호출자가 GPU 사용 종료를 보장한 뒤 native backing과 링 상태를 은퇴·해제한다.
    void retire() {
        if (retired_) return;
        retired_ = true;
        if (ranges_) ranges_->retire();
        cleanupNative();
    }

    [[nodiscard]] bool empty() const { return !ranges_ || ranges_->empty(); }
    [[nodiscard]] bool retired() const { return retired_; }
    [[nodiscard]] const RingStats& stats() const { return stats_; }
    [[nodiscard]] std::uint64_t deviceGeneration() const { return deviceGeneration_; }

private:
    static RingOpError mapReserveError(ReserveError err) {
        switch (err) {
        case ReserveError::invalidSize: return RingOpError::invalidSize;
        case ReserveError::exceedsCapacity: return RingOpError::exceedsCapacity;
        case ReserveError::full: return RingOpError::full;
        case ReserveError::exhausted: return RingOpError::exhausted;
        case ReserveError::retired: return RingOpError::retired;
        }
        return RingOpError::invalidSize;
    }

    void cleanupNative() {
        if (mapped_ && memory_) {
            vk_.unmapMemory(device_, memory_);
            mapped_ = nullptr;
        }
        if (buffer_) {
            vk_.destroyBuffer(device_, buffer_, nullptr);
            buffer_ = VK_NULL_HANDLE;
        }
        if (memory_) {
            vk_.freeMemory(device_, memory_, nullptr);
            memory_ = VK_NULL_HANDLE;
            ++stats_.freeCalls;
        }
    }

    VkDevice device_{VK_NULL_HANDLE};
    VulkanRingDispatch vk_{};
    std::uint64_t deviceGeneration_{};
    std::uint64_t capacity_{};
    std::uint64_t alignment_{};
    VkBuffer buffer_{VK_NULL_HANDLE};
    VkDeviceMemory memory_{VK_NULL_HANDLE};
    void* mapped_{nullptr};
    std::unique_ptr<RingRanges> ranges_;
    RingStats stats_{};
    bool retired_{false};
};

} // namespace gfx::upload_ring_experiment
