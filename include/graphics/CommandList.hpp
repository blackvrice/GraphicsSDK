#pragma once
#include "Pipeline.hpp"
#include "Resources.hpp"

namespace gfx {
class CommandList {
public:
    virtual ~CommandList() = default;
    [[nodiscard]] virtual QueueType queueType() const = 0;
    [[nodiscard]] virtual Result<void> begin() = 0;
    [[nodiscard]] virtual Result<void> end() = 0;
    // Validation rejection of transitions/copies preserves recorded state and
    // captures no new resource references or observed versions.
    [[nodiscard]] virtual Result<void> transition(const BufferPtr&, ResourceState) = 0;
    [[nodiscard]] virtual Result<void> transition(const TexturePtr&, ResourceState) = 0;
    [[nodiscard]] virtual Result<void> copyBuffer(const BufferPtr& source, const BufferPtr& destination, std::uint64_t bytes) = 0;
    // Offset-aware sub-range buffer copy. Source and destination must be distinct buffers
    // with non-empty in-bounds ranges. Validation rejection preserves recorded state and
    // captures no new resource references or observed versions.
    [[nodiscard]] virtual Result<void> copyBufferRegion(
        const BufferPtr& source, std::uint64_t sourceOffset,
        const BufferPtr& destination, std::uint64_t destinationOffset,
        std::uint64_t bytes) = 0;
    [[nodiscard]] virtual Result<void> copyBufferToTexture(const BufferPtr&, const TexturePtr&) = 0;
    [[nodiscard]] virtual Result<void> copyTextureToBuffer(const TexturePtr&, const BufferPtr&) = 0;
    // Partial 2D buffer<->texture region copies. bufferOffset must be 512-byte aligned and
    // bufferRowPitch (if non-zero) 256-byte aligned. Color formats support arbitrary sub-regions;
    // D32Float rejects partial sub-regions with Unsupported. Validation rejection is atomic.
    [[nodiscard]] virtual Result<void> copyBufferToTextureRegion(
        const BufferPtr& source, const TexturePtr& destination, const TextureCopyRegion& region) = 0;
    [[nodiscard]] virtual Result<void> copyTextureToBufferRegion(
        const TexturePtr& source, const BufferPtr& destination, const TextureCopyRegion& region) = 0;
    // GPU-to-GPU texture subresource region copy outside an active render pass.
    [[nodiscard]] virtual Result<void> copyTextureToTexture(
        const TexturePtr& source, const TexturePtr& destination, const TextureToTextureCopyRegion& region) {
        (void)source; (void)destination; (void)region;
        return std::unexpected(Error{ErrorCode::Unsupported, "copyTextureToTexture is unsupported on this backend"});
    }
    // Resolves a multisampled color texture (sampleCount > 1) into a single-sampled color texture
    // of matching extent and format. Runs outside an active render pass and requires ResolveSource /
    // ResolveDestination states. Depth resolve is Unsupported. Validation rejection is atomic.
    [[nodiscard]] virtual Result<void> resolveTexture(const TexturePtr& source, const TexturePtr& destination) = 0;
    [[nodiscard]] virtual Result<void> beginRenderPass(const TexturePtr&, Color clear) = 0;
    [[nodiscard]] virtual Result<void> beginRenderPass(const RenderPassDesc&) = 0;
    [[nodiscard]] virtual Result<void> endRenderPass() = 0;
    [[nodiscard]] virtual Result<void> setPipeline(const PipelinePtr&) = 0;
    // A sampled pipeline declares a single fragment texture t0, space0, sampler s0.
    [[nodiscard]] virtual Result<void> bindTexture(const TexturePtr&) = 0;
    [[nodiscard]] virtual Result<void> bindTextureView(const TextureViewPtr&) = 0;
    // Complete immutable snapshot for the current pipeline. Failure preserves the previous set.
    [[nodiscard]] virtual Result<void> bindResources(const ResourceBindings&) = 0;
    // Updates push/root constants (4-byte aligned offset and size, within active pipeline's PushConstantRange).
    [[nodiscard]] virtual Result<void> setPushConstants(std::uint32_t offsetBytes, std::span<const std::byte> data) {
        (void)offsetBytes; (void)data;
        return std::unexpected(Error{ErrorCode::Unsupported, "setPushConstants is unsupported on this backend"});
    }
    // Updates dynamic byte offsets (each a multiple of 256) for entries with BindingLayoutEntry::dynamicOffset == true
    // in ascending BindingLayout::entries order, without reallocating descriptor sets.
    [[nodiscard]] virtual Result<void> setDynamicOffsets(std::span<const std::uint32_t> offsets) {
        (void)offsets;
        return std::unexpected(Error{ErrorCode::Unsupported, "setDynamicOffsets is unsupported on this backend"});
    }
    // size=0 means the remaining bytes. Layout stride must match at draw time.
    [[nodiscard]] virtual Result<void> bindVertexBuffer(std::uint32_t slot, const BufferPtr&, std::uint32_t stride, std::uint64_t offset=0, std::uint64_t size=0) = 0;
    [[nodiscard]] virtual Result<void> bindIndexBuffer(const BufferPtr&, IndexFormat, std::uint64_t offset=0, std::uint64_t size=0) = 0;
    // Sets the active render-pass viewport. Reset to full attachment extent on beginRenderPass.
    // Invalid viewports fail without modifying the previously active viewport.
    [[nodiscard]] virtual Result<void> setViewport(const Viewport& viewport) = 0;
    [[nodiscard]] virtual Result<void> setScissor(std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height) = 0;
    // Sets the dynamic stencil reference value used during an active render pass (reset to 0 on beginRenderPass).
    [[nodiscard]] virtual Result<void> setStencilReference(std::uint32_t reference) {
        (void)reference;
        return std::unexpected(Error{ErrorCode::Unsupported, "setStencilReference is unsupported on this backend"});
    }
    [[nodiscard]] virtual Result<void> draw(std::uint32_t vertices, std::uint32_t instances=1, std::uint32_t firstVertex=0, std::uint32_t firstInstance=0) = 0;
    // Caller guarantees that index values + baseVertex address valid vertex data.
    [[nodiscard]] virtual Result<void> drawIndexed(std::uint32_t indices, std::uint32_t instances=1, std::uint32_t firstIndex=0, std::int32_t baseVertex=0, std::uint32_t firstInstance=0) = 0;
    // Indirect and Multi-Draw Indirect (drawCount > 1 requires DeviceCaps::multiDrawIndirect).
    // argsBuffer must be in ResourceState::IndirectArgument with 4-byte aligned offset and stride.
    [[nodiscard]] virtual Result<void> drawIndirect(
        const BufferPtr& argsBuffer, std::uint64_t argsOffset = 0,
        std::uint32_t drawCount = 1, std::uint32_t stride = sizeof(DrawIndirectCommand)) = 0;
    [[nodiscard]] virtual Result<void> drawIndexedIndirect(
        const BufferPtr& argsBuffer, std::uint64_t argsOffset = 0,
        std::uint32_t drawCount = 1, std::uint32_t stride = sizeof(DrawIndexedIndirectCommand)) = 0;
    // GPU-driven count-buffer indirect draw (drawCount read from countBuffer[countOffset], clamped by maxDrawCount).
    [[nodiscard]] virtual Result<void> drawIndirectCount(
        const BufferPtr& argsBuffer, std::uint64_t argsOffset,
        const BufferPtr& countBuffer, std::uint64_t countOffset,
        std::uint32_t maxDrawCount, std::uint32_t stride = sizeof(DrawIndirectCommand)) {
        (void)argsBuffer; (void)argsOffset; (void)countBuffer; (void)countOffset; (void)maxDrawCount; (void)stride;
        return std::unexpected(Error{ErrorCode::Unsupported, "drawIndirectCount is unsupported on this backend"});
    }
    [[nodiscard]] virtual Result<void> drawIndexedIndirectCount(
        const BufferPtr& argsBuffer, std::uint64_t argsOffset,
        const BufferPtr& countBuffer, std::uint64_t countOffset,
        std::uint32_t maxDrawCount, std::uint32_t stride = sizeof(DrawIndexedIndirectCommand)) {
        (void)argsBuffer; (void)argsOffset; (void)countBuffer; (void)countOffset; (void)maxDrawCount; (void)stride;
        return std::unexpected(Error{ErrorCode::Unsupported, "drawIndexedIndirectCount is unsupported on this backend"});
    }
    // Compute commands run outside an active render pass.
    [[nodiscard]] virtual Result<void> setComputePipeline(const PipelinePtr&) = 0;
    [[nodiscard]] virtual Result<void> bindComputeResources(const ResourceBindings&) = 0;
    [[nodiscard]] virtual Result<void> dispatch(std::uint32_t groupCountX, std::uint32_t groupCountY=1, std::uint32_t groupCountZ=1) = 0;
    [[nodiscard]] virtual Result<void> dispatchIndirect(const BufferPtr& argsBuffer, std::uint64_t argsOffset = 0) = 0;
    // Explicit UAV barrier ordering prior UAV writes before subsequent UAV reads/writes.
    [[nodiscard]] virtual Result<void> uavBarrier(const BufferPtr&) = 0;
    [[nodiscard]] virtual Result<void> uavBarrier(const TexturePtr&) = 0;
    // Explicit aliasing barrier ordering prior access to 'before' (may be null) before activating
    // an aliased placed resource 'after' sharing overlapping MemoryHeap storage.
    // On Vulkan, resets 'after' image layout tracking so the next transition discards prior layout.
    [[nodiscard]] virtual Result<void> aliasingBarrier(const BufferPtr& before, const BufferPtr& after) = 0;
    [[nodiscard]] virtual Result<void> aliasingBarrier(const TexturePtr& before, const TexturePtr& after) = 0;
    [[nodiscard]] virtual Result<void> writeTimestamp(std::uint32_t index) = 0;
    [[nodiscard]] virtual Result<void> resolveTimestamps() = 0;
    [[nodiscard]] virtual Result<double> elapsedGpuMilliseconds() = 0;
    // Multi-scope GPU hardware timestamps (up to kMaxTimestampScopesPerCommandList nested/sequential scopes).
    // Preserves legacy writeTimestamp(0/1) slots independently. Copy queues and Metal return Unsupported.
    [[nodiscard]] virtual Result<void> beginTimestampScope(std::string_view name) = 0;
    [[nodiscard]] virtual Result<void> endTimestampScope() = 0;
    [[nodiscard]] virtual Result<void> resolveTimestampScopes() = 0;
    [[nodiscard]] virtual Result<std::vector<TimestampScopeResult>> timestampScopes() = 0;
    [[nodiscard]] virtual Result<void> debugMarker(std::string_view text) = 0;
};
class CommandPool {
public:
    virtual ~CommandPool() = default;
    CommandPool(const CommandPool&) = delete;
    CommandPool& operator=(const CommandPool&) = delete;
    [[nodiscard]] virtual QueueType queueType() const = 0;
    // Creating thread only. Allocates a reusable CommandList backed by this pool.
    // Fails with InvalidState while any command list from this pool is currently recording.
    // Within a pool epoch, at most one command list from the same pool may record at a time,
    // and each pooled command list may be recorded once before reset().
    [[nodiscard]] virtual Result<std::unique_ptr<CommandList>> createCommandList() = 0;
    // Creating thread only. Fails with InvalidState while any command list from this pool
    // is recording or while any submission recorded from this pool is still in flight.
    // On success, resets the native command allocator/pool, releases retained per-recording
    // references, discards unsubmitted recordings, and makes all live pooled lists reusable.
    [[nodiscard]] virtual Result<void> reset() = 0;
    // Transfers recording thread affinity of this pool to the calling thread so pooled
    // CommandLists from distinct CommandPools can record concurrently on worker threads.
    // Fails with InvalidState while any command list from this pool is recording or in flight.
    // Device operations, createCommandList(), reset(), and queue submission remain creating-thread-only.
    [[nodiscard]] virtual Result<void> bindRecordingThread() = 0;
protected:
    CommandPool() = default;
};
}
