#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gfx::opt_candidates {

struct DescriptorCacheFunctions {
    PFN_vkCreateDescriptorPool createDescriptorPool{};
    PFN_vkDestroyDescriptorPool destroyDescriptorPool{};
    PFN_vkResetDescriptorPool resetDescriptorPool{};
    PFN_vkAllocateDescriptorSets allocateDescriptorSets{};
    PFN_vkUpdateDescriptorSets updateDescriptorSets{};
};

struct DescriptorCacheStats {
    std::uint64_t createPoolCalls{};
    std::uint64_t resetPoolCalls{};
    std::uint64_t destroyPoolCalls{};
    std::uint64_t allocateSetCalls{};
    std::uint64_t updateSetCalls{};
    std::uint64_t cacheHits{};
    std::uint64_t limitRejections{};
};

struct SampledImageBindingKey {
    VkDescriptorSetLayout layout{VK_NULL_HANDLE};
    VkImageView imageView{VK_NULL_HANDLE};
    VkSampler sampler{VK_NULL_HANDLE};
    bool operator==(const SampledImageBindingKey&) const = default;
};

struct SampledImageBindingKeyHash {
    std::size_t operator()(const SampledImageBindingKey& k) const noexcept {
        std::size_t h = reinterpret_cast<std::uintptr_t>(k.layout);
        h ^= reinterpret_cast<std::uintptr_t>(k.imageView) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= reinterpret_cast<std::uintptr_t>(k.sampler) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};

// P6-OPT-19 격리 후보: 청크 기반 VkDescriptorPool 재사용 + 프레임 내 불변 set 캐시.
// 동일한 (layout, imageView, sampler) 조합은 재할당/갱신 없이 캐시된 set을 반환하며,
// 프레임 완료 후 resetFrame()으로 풀을 파괴하지 않고 vkResetDescriptorPool로 재사용한다.
class VulkanDescriptorCache {
public:
    VulkanDescriptorCache(VkDevice device, DescriptorCacheFunctions fn,
                          std::uint32_t maxSetsPerFrame = 256)
        : device_(device), fn_(fn), maxSetsPerFrame_(maxSetsPerFrame) {}

    ~VulkanDescriptorCache() { retire(); }

    VulkanDescriptorCache(const VulkanDescriptorCache&) = delete;
    VulkanDescriptorCache& operator=(const VulkanDescriptorCache&) = delete;

    // 프레임 내 바인딩 요청. maxSetsPerFrame_ 초과 시 VK_NULL_HANDLE을 반환하고 직전 상태를 보존한다.
    VkDescriptorSet acquireSampledImage(VkDescriptorSetLayout layout, VkImageView imageView,
                                        VkSampler sampler) {
        if (frameBindCount_ >= maxSetsPerFrame_) {
            ++stats_.limitRejections;
            return VK_NULL_HANDLE;
        }
        const SampledImageBindingKey key{layout, imageView, sampler};
        if (const auto it = frameCache_.find(key); it != frameCache_.end()) {
            ++stats_.cacheHits;
            ++frameBindCount_;
            return it->second;
        }
        if (pool_ == VK_NULL_HANDLE) {
            VkDescriptorPoolSize poolSize{};
            poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            poolSize.descriptorCount = maxSetsPerFrame_;
            VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            poolInfo.maxSets = maxSetsPerFrame_;
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;
            if (fn_.createDescriptorPool(device_, &poolInfo, nullptr, &pool_) != VK_SUCCESS)
                return VK_NULL_HANDLE;
            ++stats_.createPoolCalls;
        }

        VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocInfo.descriptorPool = pool_;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (fn_.allocateDescriptorSets(device_, &allocInfo, &set) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        ++stats_.allocateSetCalls;

        VkDescriptorImageInfo imgInfo{};
        imgInfo.sampler = sampler;
        imgInfo.imageView = imageView;
        imgInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &imgInfo;
        fn_.updateDescriptorSets(device_, 1, &write, 0, nullptr);
        ++stats_.updateSetCalls;

        frameCache_.emplace(key, set);
        ++frameBindCount_;
        return set;
    }

    // GPU 완료(fence wait) 후 호출하여 풀을 파괴하지 않고 리셋한다.
    void resetFrame() {
        frameCache_.clear();
        frameBindCount_ = 0;
        if (pool_ != VK_NULL_HANDLE) {
            fn_.resetDescriptorPool(device_, pool_, 0);
            ++stats_.resetPoolCalls;
        }
    }

    void retire() {
        frameCache_.clear();
        frameBindCount_ = 0;
        if (pool_ != VK_NULL_HANDLE) {
            fn_.destroyDescriptorPool(device_, pool_, nullptr);
            pool_ = VK_NULL_HANDLE;
            ++stats_.destroyPoolCalls;
        }
    }

    [[nodiscard]] const DescriptorCacheStats& stats() const { return stats_; }
    [[nodiscard]] std::uint32_t activePools() const { return pool_ != VK_NULL_HANDLE ? 1u : 0u; }

private:
    VkDevice device_{VK_NULL_HANDLE};
    DescriptorCacheFunctions fn_{};
    std::uint32_t maxSetsPerFrame_{256};
    std::uint32_t frameBindCount_{0};
    VkDescriptorPool pool_{VK_NULL_HANDLE};
    std::unordered_map<SampledImageBindingKey, VkDescriptorSet, SampledImageBindingKeyHash> frameCache_;
    DescriptorCacheStats stats_{};
};

} // namespace gfx::opt_candidates
