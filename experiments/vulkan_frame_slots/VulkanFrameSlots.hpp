#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <stdexcept>
#include <string>
#include <vector>

namespace gfx::frame_slots_experiment {

struct VulkanSlotDispatch {
    PFN_vkCreateCommandPool createCommandPool{};
    PFN_vkDestroyCommandPool destroyCommandPool{};
    PFN_vkResetCommandPool resetCommandPool{};
    PFN_vkAllocateCommandBuffers allocateCommandBuffers{};
    PFN_vkFreeCommandBuffers freeCommandBuffers{};
    PFN_vkBeginCommandBuffer beginCommandBuffer{};
    PFN_vkEndCommandBuffer endCommandBuffer{};
    PFN_vkCreateFence createFence{};
    PFN_vkDestroyFence destroyFence{};
    PFN_vkWaitForFences waitForFences{};
    PFN_vkResetFences resetFences{};
    PFN_vkCreateImage createImage{};
    PFN_vkDestroyImage destroyImage{};
    PFN_vkGetImageMemoryRequirements getImageMemoryRequirements{};
    PFN_vkBindImageMemory bindImageMemory{};
    PFN_vkCreateBuffer createBuffer{};
    PFN_vkDestroyBuffer destroyBuffer{};
    PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements{};
    PFN_vkBindBufferMemory bindBufferMemory{};
    PFN_vkAllocateMemory allocateMemory{};
    PFN_vkFreeMemory freeMemory{};
    PFN_vkMapMemory mapMemory{};
    PFN_vkUnmapMemory unmapMemory{};
    PFN_vkInvalidateMappedMemoryRanges invalidateMappedMemoryRanges{};
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier{};
    PFN_vkCmdClearColorImage cmdClearColorImage{};
    PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer{};
    PFN_vkQueueSubmit queueSubmit{};
};

enum class SlotError {
    invalidArgument,
    retired,
    slotInFlight,
    slotNotSubmitted,
    vulkanFailure,
};

struct FrameSlotStats {
    std::uint32_t slotCount{};
    std::uint64_t poolResets{};
    std::uint64_t fenceWaits{};
    std::uint64_t framesSubmitted{};
    std::uint64_t framesRetired{};
    std::uint32_t maxOutstanding{};
    std::uint32_t currentOutstanding{};
    std::uint64_t nativeAllocCalls{};
    std::uint64_t nativeFreeCalls{};
    std::uint64_t totalDeviceBytes{};
};

struct FrameExpectation {
    std::uint64_t frameIndex{};
    std::array<std::uint8_t, 4> rgba{};
};

// P6-OPT-11 기준선과 동일한 257x129 RGBA8 오프스크린 clear+readback을
// 슬롯별 전용 VkCommandPool + VkFence + 영속 매핑 readback 버퍼로 재사용하는 격리 후보.
class VulkanFrameSlotRing {
public:
    VulkanFrameSlotRing(
        VkDevice device,
        const VkPhysicalDeviceMemoryProperties& memProps,
        std::uint32_t queueFamily,
        const VulkanSlotDispatch& vk,
        std::uint32_t slotCount,
        std::uint32_t width,
        std::uint32_t height)
        : device_(device)
        , vk_(vk)
        , width_(width)
        , height_(height) {
        if (!device_ || !slotCount || slotCount > 16u || !width_ || !height_) {
            throw std::invalid_argument("Invalid VulkanFrameSlotRing configuration");
        }
        stats_.slotCount = slotCount;
        slots_.resize(slotCount);
        const VkDeviceSize readbackBytes = static_cast<VkDeviceSize>(width_) * height_ * 4ull;

        try {
            for (auto& s : slots_) {
                VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pci.queueFamilyIndex = queueFamily;
                pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                if (vk_.createCommandPool(device_, &pci, nullptr, &s.pool) != VK_SUCCESS) {
                    throw std::runtime_error("vkCreateCommandPool failed");
                }
                VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                ai.commandPool = s.pool;
                ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                ai.commandBufferCount = 1;
                if (vk_.allocateCommandBuffers(device_, &ai, &s.cmd) != VK_SUCCESS) {
                    throw std::runtime_error("vkAllocateCommandBuffers failed");
                }
                VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                if (vk_.createFence(device_, &fci, nullptr, &s.fence) != VK_SUCCESS) {
                    throw std::runtime_error("vkCreateFence failed");
                }

                // 오프스크린 RGBA8 타깃 이미지.
                VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                ici.imageType = VK_IMAGE_TYPE_2D;
                ici.format = VK_FORMAT_R8G8B8A8_UNORM;
                ici.extent = {width_, height_, 1u};
                ici.mipLevels = 1;
                ici.arrayLayers = 1;
                ici.samples = VK_SAMPLE_COUNT_1_BIT;
                ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                if (vk_.createImage(device_, &ici, nullptr, &s.image) != VK_SUCCESS) {
                    throw std::runtime_error("vkCreateImage failed");
                }
                VkMemoryRequirements imgReq{};
                vk_.getImageMemoryRequirements(device_, s.image, &imgReq);
                bool dummyCoherent = false;
                const std::uint32_t imgMemType = findMemType(memProps, imgReq.memoryTypeBits,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, dummyCoherent);
                VkMemoryAllocateInfo imgAlloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                imgAlloc.allocationSize = imgReq.size;
                imgAlloc.memoryTypeIndex = imgMemType;
                if (vk_.allocateMemory(device_, &imgAlloc, nullptr, &s.imageMem) != VK_SUCCESS) {
                    throw std::runtime_error("vkAllocateMemory(image) failed");
                }
                ++stats_.nativeAllocCalls;
                stats_.totalDeviceBytes += imgReq.size;
                if (vk_.bindImageMemory(device_, s.image, s.imageMem, 0) != VK_SUCCESS) {
                    throw std::runtime_error("vkBindImageMemory failed");
                }

                // 영속 매핑 readback 버퍼.
                VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                bci.size = readbackBytes;
                bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                if (vk_.createBuffer(device_, &bci, nullptr, &s.readback) != VK_SUCCESS) {
                    throw std::runtime_error("vkCreateBuffer(readback) failed");
                }
                VkMemoryRequirements bufReq{};
                vk_.getBufferMemoryRequirements(device_, s.readback, &bufReq);
                const std::uint32_t bufMemType = findMemType(memProps, bufReq.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                    s.readbackCoherent);
                VkMemoryAllocateInfo bufAlloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                bufAlloc.allocationSize = bufReq.size;
                bufAlloc.memoryTypeIndex = bufMemType;
                if (vk_.allocateMemory(device_, &bufAlloc, nullptr, &s.readbackMem) != VK_SUCCESS) {
                    throw std::runtime_error("vkAllocateMemory(readback) failed");
                }
                ++stats_.nativeAllocCalls;
                stats_.totalDeviceBytes += bufReq.size;
                if (vk_.bindBufferMemory(device_, s.readback, s.readbackMem, 0) != VK_SUCCESS) {
                    throw std::runtime_error("vkBindBufferMemory failed");
                }
                if (vk_.mapMemory(device_, s.readbackMem, 0, VK_WHOLE_SIZE, 0, &s.mapped) != VK_SUCCESS || !s.mapped) {
                    throw std::runtime_error("vkMapMemory(readback) failed");
                }
                s.readbackBytes = readbackBytes;
            }
        } catch (...) {
            retire();
            throw;
        }
    }

    ~VulkanFrameSlotRing() {
        retire();
    }

    VulkanFrameSlotRing(const VulkanFrameSlotRing&) = delete;
    VulkanFrameSlotRing& operator=(const VulkanFrameSlotRing&) = delete;

    // 슬롯이 현재 in-flight 상태이면 대기 후 fence/pool을 리셋하고 이전 프레임의 readback 결과를 검증 반환한다.
    [[nodiscard]] std::expected<bool, SlotError> waitAndRetireSlot(
        std::uint32_t slotIndex,
        bool verifyPixels,
        std::uint64_t& outBytesVerified) {
        if (retired_) return std::unexpected(SlotError::retired);
        if (slotIndex >= slots_.size()) return std::unexpected(SlotError::invalidArgument);
        auto& s = slots_[slotIndex];
        if (!s.inFlight) return std::unexpected(SlotError::slotNotSubmitted);

        if (vk_.waitForFences(device_, 1, &s.fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
            return std::unexpected(SlotError::vulkanFailure);
        }
        ++stats_.fenceWaits;

        bool matched = true;
        if (verifyPixels) {
            if (!s.readbackCoherent) {
                VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
                mr.memory = s.readbackMem;
                mr.offset = 0;
                mr.size = VK_WHOLE_SIZE;
                if (vk_.invalidateMappedMemoryRanges(device_, 1, &mr) != VK_SUCCESS) {
                    return std::unexpected(SlotError::vulkanFailure);
                }
            }
            const auto* bytes = static_cast<const std::uint8_t*>(s.mapped);
            const std::uint32_t expectedWord =
                static_cast<std::uint32_t>(s.expected.rgba[0]) |
                (static_cast<std::uint32_t>(s.expected.rgba[1]) << 8u) |
                (static_cast<std::uint32_t>(s.expected.rgba[2]) << 16u) |
                (static_cast<std::uint32_t>(s.expected.rgba[3]) << 24u);
            const std::size_t pixelCount = static_cast<std::size_t>(width_) * height_;
            const auto* words = reinterpret_cast<const std::uint32_t*>(bytes);
            for (std::size_t i = 0; i < pixelCount; ++i) {
                if (words[i] != expectedWord) {
                    matched = false;
                    break;
                }
            }
            outBytesVerified += static_cast<std::uint64_t>(pixelCount) * 4ull;
        }

        if (vk_.resetFences(device_, 1, &s.fence) != VK_SUCCESS) {
            return std::unexpected(SlotError::vulkanFailure);
        }
        if (vk_.resetCommandPool(device_, s.pool, 0) != VK_SUCCESS) {
            return std::unexpected(SlotError::vulkanFailure);
        }
        ++stats_.poolResets;
        s.inFlight = false;
        --stats_.currentOutstanding;
        ++stats_.framesRetired;
        return matched;
    }

    // 비어 있는 슬롯에 clear+readback 명령을 기록한다. (in-flight 슬롯 재기록은 명시적 거부)
    [[nodiscard]] std::expected<void, SlotError> recordFrame(
        std::uint32_t slotIndex,
        FrameExpectation expected) {
        if (retired_) return std::unexpected(SlotError::retired);
        if (slotIndex >= slots_.size()) return std::unexpected(SlotError::invalidArgument);
        auto& s = slots_[slotIndex];
        if (s.inFlight) return std::unexpected(SlotError::slotInFlight);

        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk_.beginCommandBuffer(s.cmd, &bi) != VK_SUCCESS) {
            return std::unexpected(SlotError::vulkanFailure);
        }

        VkImageSubresourceRange range{};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.baseMipLevel = 0;
        range.levelCount = 1;
        range.baseArrayLayer = 0;
        range.layerCount = 1;

        VkImageMemoryBarrier toClear{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toClear.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toClear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toClear.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toClear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toClear.image = s.image;
        toClear.subresourceRange = range;
        toClear.srcAccessMask = 0;
        toClear.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vk_.cmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toClear);

        VkClearColorValue clearColor{};
        clearColor.float32[0] = static_cast<float>(expected.rgba[0]) / 255.0f;
        clearColor.float32[1] = static_cast<float>(expected.rgba[1]) / 255.0f;
        clearColor.float32[2] = static_cast<float>(expected.rgba[2]) / 255.0f;
        clearColor.float32[3] = static_cast<float>(expected.rgba[3]) / 255.0f;
        vk_.cmdClearColorImage(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clearColor, 1, &range);

        VkImageMemoryBarrier toCopy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toCopy.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toCopy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toCopy.image = s.image;
        toCopy.subresourceRange = range;
        toCopy.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vk_.cmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toCopy);

        VkBufferImageCopy copy{};
        copy.bufferOffset = 0;
        copy.bufferRowLength = 0;
        copy.bufferImageHeight = 0;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset = {0, 0, 0};
        copy.imageExtent = {width_, height_, 1u};
        vk_.cmdCopyImageToBuffer(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.readback, 1, &copy);

        VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vk_.cmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &toHost, 0, nullptr, 0, nullptr);

        if (vk_.endCommandBuffer(s.cmd) != VK_SUCCESS) {
            return std::unexpected(SlotError::vulkanFailure);
        }
        s.expected = expected;
        s.recorded = true;
        return {};
    }

    // 기록된 슬롯을 제출한다.
    [[nodiscard]] std::expected<void, SlotError> submitSlot(std::uint32_t slotIndex, VkQueue queue) {
        if (retired_) return std::unexpected(SlotError::retired);
        if (slotIndex >= slots_.size() || !queue) return std::unexpected(SlotError::invalidArgument);
        auto& s = slots_[slotIndex];
        if (s.inFlight || !s.recorded) return std::unexpected(SlotError::slotInFlight);

        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &s.cmd;
        if (vk_.queueSubmit(queue, 1, &si, s.fence) != VK_SUCCESS) {
            return std::unexpected(SlotError::vulkanFailure);
        }
        s.recorded = false;
        s.inFlight = true;
        ++stats_.framesSubmitted;
        ++stats_.currentOutstanding;
        stats_.maxOutstanding = std::max(stats_.maxOutstanding, stats_.currentOutstanding);
        return {};
    }

    [[nodiscard]] bool isSlotInFlight(std::uint32_t slotIndex) const {
        return slotIndex < slots_.size() && slots_[slotIndex].inFlight;
    }

    // 모든 슬롯을 은퇴·해제한다. (호출자는 사전에 GPU 완료를 보장해야 함)
    void retire() {
        if (retired_) return;
        retired_ = true;
        for (auto& s : slots_) {
            if (s.mapped && s.readbackMem) { vk_.unmapMemory(device_, s.readbackMem); s.mapped = nullptr; }
            if (s.readback) { vk_.destroyBuffer(device_, s.readback, nullptr); s.readback = VK_NULL_HANDLE; }
            if (s.readbackMem) { vk_.freeMemory(device_, s.readbackMem, nullptr); s.readbackMem = VK_NULL_HANDLE; ++stats_.nativeFreeCalls; }
            if (s.image) { vk_.destroyImage(device_, s.image, nullptr); s.image = VK_NULL_HANDLE; }
            if (s.imageMem) { vk_.freeMemory(device_, s.imageMem, nullptr); s.imageMem = VK_NULL_HANDLE; ++stats_.nativeFreeCalls; }
            if (s.fence) { vk_.destroyFence(device_, s.fence, nullptr); s.fence = VK_NULL_HANDLE; }
            if (s.pool) { vk_.destroyCommandPool(device_, s.pool, nullptr); s.pool = VK_NULL_HANDLE; s.cmd = VK_NULL_HANDLE; }
            s.inFlight = false;
            s.recorded = false;
        }
        stats_.currentOutstanding = 0;
    }

    [[nodiscard]] const FrameSlotStats& stats() const { return stats_; }

private:
    struct Slot {
        VkCommandPool pool{VK_NULL_HANDLE};
        VkCommandBuffer cmd{VK_NULL_HANDLE};
        VkFence fence{VK_NULL_HANDLE};
        VkImage image{VK_NULL_HANDLE};
        VkDeviceMemory imageMem{VK_NULL_HANDLE};
        VkBuffer readback{VK_NULL_HANDLE};
        VkDeviceMemory readbackMem{VK_NULL_HANDLE};
        void* mapped{nullptr};
        VkDeviceSize readbackBytes{};
        bool readbackCoherent{false};
        bool recorded{false};
        bool inFlight{false};
        FrameExpectation expected{};
    };

    static std::uint32_t findMemType(
        const VkPhysicalDeviceMemoryProperties& memProps,
        std::uint32_t typeBits,
        VkMemoryPropertyFlags required,
        VkMemoryPropertyFlags preferred,
        bool& outCoherent) {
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
            if ((flags & (required | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (required | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                outCoherent = true;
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
        throw std::runtime_error("No matching Vulkan memory type for VulkanFrameSlotRing");
    }

    VkDevice device_{VK_NULL_HANDLE};
    VulkanSlotDispatch vk_{};
    std::uint32_t width_{};
    std::uint32_t height_{};
    std::vector<Slot> slots_;
    FrameSlotStats stats_{};
    bool retired_{false};
};

} // namespace gfx::frame_slots_experiment
