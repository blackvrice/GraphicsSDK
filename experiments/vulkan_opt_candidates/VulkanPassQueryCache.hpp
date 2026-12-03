#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gfx::opt_candidates {

struct PassQueryCacheFunctions {
    PFN_vkCreateRenderPass createRenderPass{};
    PFN_vkDestroyRenderPass destroyRenderPass{};
    PFN_vkCreateFramebuffer createFramebuffer{};
    PFN_vkDestroyFramebuffer destroyFramebuffer{};
    PFN_vkCreateQueryPool createQueryPool{};
    PFN_vkDestroyQueryPool destroyQueryPool{};
};

struct PassQueryCacheStats {
    std::uint64_t createRenderPassCalls{};
    std::uint64_t destroyRenderPassCalls{};
    std::uint64_t renderPassHits{};
    std::uint64_t createFramebufferCalls{};
    std::uint64_t destroyFramebufferCalls{};
    std::uint64_t framebufferHits{};
    std::uint64_t createQueryPoolCalls{};
    std::uint64_t destroyQueryPoolCalls{};
    std::uint64_t queryPoolReuses{};
};

struct RenderPassCacheKey {
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkAttachmentLoadOp loadOp{VK_ATTACHMENT_LOAD_OP_CLEAR};
    VkAttachmentStoreOp storeOp{VK_ATTACHMENT_STORE_OP_STORE};
    VkImageLayout initialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout finalLayout{VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    bool operator==(const RenderPassCacheKey&) const = default;
};

struct RenderPassCacheKeyHash {
    std::size_t operator()(const RenderPassCacheKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.format);
        h = (h * 1315423911ULL) ^ static_cast<std::size_t>(k.loadOp);
        h = (h * 1315423911ULL) ^ static_cast<std::size_t>(k.storeOp);
        h = (h * 1315423911ULL) ^ static_cast<std::size_t>(k.initialLayout);
        h = (h * 1315423911ULL) ^ static_cast<std::size_t>(k.finalLayout);
        return h;
    }
};

struct FramebufferCacheKey {
    VkRenderPass renderPass{VK_NULL_HANDLE};
    VkImageView attachment{VK_NULL_HANDLE};
    std::uint32_t width{};
    std::uint32_t height{};
    bool operator==(const FramebufferCacheKey&) const = default;
};

struct FramebufferCacheKeyHash {
    std::size_t operator()(const FramebufferCacheKey& k) const noexcept {
        std::size_t h = reinterpret_cast<std::uintptr_t>(k.renderPass);
        h ^= reinterpret_cast<std::uintptr_t>(k.attachment) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= (static_cast<std::size_t>(k.width) << 16) ^ static_cast<std::size_t>(k.height);
        return h;
    }
};

// P6-OPT-20 격리 후보: RenderPass/Framebuffer 키 캐시 + Timestamp 전용 지연 QueryPool 재사용.
// 퇴역 시 반드시 Framebuffer를 RenderPass보다 먼저 파괴한다.
class VulkanPassQueryCache {
public:
    VulkanPassQueryCache(VkDevice device, PassQueryCacheFunctions fn)
        : device_(device), fn_(fn) {}

    ~VulkanPassQueryCache() { retire(); }

    VulkanPassQueryCache(const VulkanPassQueryCache&) = delete;
    VulkanPassQueryCache& operator=(const VulkanPassQueryCache&) = delete;

    VkRenderPass getOrCreateRenderPass(const RenderPassCacheKey& key) {
        if (const auto it = renderPasses_.find(key); it != renderPasses_.end()) {
            ++stats_.renderPassHits;
            return it->second;
        }
        VkAttachmentDescription colorAttachment{};
        colorAttachment.format = key.format;
        colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        colorAttachment.loadOp = key.loadOp;
        colorAttachment.storeOp = key.storeOp;
        colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.initialLayout = key.initialLayout;
        colorAttachment.finalLayout = key.finalLayout;

        VkAttachmentReference colorRef{};
        colorRef.attachment = 0;
        colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;

        VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        info.attachmentCount = 1;
        info.pAttachments = &colorAttachment;
        info.subpassCount = 1;
        info.pSubpasses = &subpass;

        VkRenderPass rp = VK_NULL_HANDLE;
        if (fn_.createRenderPass(device_, &info, nullptr, &rp) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        ++stats_.createRenderPassCalls;
        renderPasses_.emplace(key, rp);
        return rp;
    }

    VkFramebuffer getOrCreateFramebuffer(const FramebufferCacheKey& key) {
        if (const auto it = framebuffers_.find(key); it != framebuffers_.end()) {
            ++stats_.framebufferHits;
            return it->second;
        }
        VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        info.renderPass = key.renderPass;
        info.attachmentCount = 1;
        info.pAttachments = &key.attachment;
        info.width = key.width;
        info.height = key.height;
        info.layers = 1;

        VkFramebuffer fb = VK_NULL_HANDLE;
        if (fn_.createFramebuffer(device_, &info, nullptr, &fb) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        ++stats_.createFramebufferCalls;
        framebuffers_.emplace(key, fb);
        return fb;
    }

    // Timestamp 프로필에서만 호출된다(Plain 경로는 query pool 할당 0회).
    VkQueryPool acquireTimestampQueryPool(std::uint32_t queryCount = 2) {
        if (!freeQueryPools_.empty()) {
            VkQueryPool qp = freeQueryPools_.back();
            freeQueryPools_.pop_back();
            ++stats_.queryPoolReuses;
            return qp;
        }
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = queryCount;
        VkQueryPool qp = VK_NULL_HANDLE;
        if (fn_.createQueryPool(device_, &info, nullptr, &qp) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        ++stats_.createQueryPoolCalls;
        return qp;
    }

    void recycleTimestampQueryPool(VkQueryPool qp) {
        if (qp != VK_NULL_HANDLE) freeQueryPools_.push_back(qp);
    }

    void retire() {
        // VVL 계약: Framebuffer는 연결된 RenderPass보다 먼저 파괴해야 한다.
        for (auto& [k, fb] : framebuffers_) {
            fn_.destroyFramebuffer(device_, fb, nullptr);
            ++stats_.destroyFramebufferCalls;
        }
        framebuffers_.clear();
        for (auto& [k, rp] : renderPasses_) {
            fn_.destroyRenderPass(device_, rp, nullptr);
            ++stats_.destroyRenderPassCalls;
        }
        renderPasses_.clear();
        for (VkQueryPool qp : freeQueryPools_) {
            fn_.destroyQueryPool(device_, qp, nullptr);
            ++stats_.destroyQueryPoolCalls;
        }
        freeQueryPools_.clear();
    }

    [[nodiscard]] const PassQueryCacheStats& stats() const { return stats_; }

private:
    VkDevice device_{VK_NULL_HANDLE};
    PassQueryCacheFunctions fn_{};
    std::unordered_map<RenderPassCacheKey, VkRenderPass, RenderPassCacheKeyHash> renderPasses_;
    std::unordered_map<FramebufferCacheKey, VkFramebuffer, FramebufferCacheKeyHash> framebuffers_;
    std::vector<VkQueryPool> freeQueryPools_;
    PassQueryCacheStats stats_{};
};

} // namespace gfx::opt_candidates
