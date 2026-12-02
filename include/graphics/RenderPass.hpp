#pragma once
#include "Resources.hpp"
#include <optional>
#include <vector>

namespace gfx {
enum class CompareOp { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class StencilOp { Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap };
struct StencilFaceState {
    StencilOp failOp{StencilOp::Keep};
    StencilOp depthFailOp{StencilOp::Keep};
    StencilOp passOp{StencilOp::Keep};
    CompareOp compare{CompareOp::Always};
    bool operator==(const StencilFaceState&) const = default;
};
struct StencilState {
    bool enabled{};
    std::uint8_t readMask{0xFFu};
    std::uint8_t writeMask{0xFFu};
    StencilFaceState front;
    StencilFaceState back;
    bool operator==(const StencilState&) const = default;
};
struct DepthState {
    bool testEnabled{}, writeEnabled{};
    CompareOp compare{CompareOp::Less};
    StencilState stencil;
    bool operator==(const DepthState&) const = default;
};
struct RenderTargetLayout {
    std::vector<Format> colors{Format::RGBA8UNorm};
    std::optional<Format> depth;
    std::uint32_t sampleCount{1};
    bool operator==(const RenderTargetLayout&) const = default;
};
enum class LoadOp { Clear, Load, DontCare };
enum class StoreOp { Store, DontCare };
// Specify either texture or view (with RenderTarget usage), never both.
struct ColorAttachment {
    TexturePtr texture;
    LoadOp load{LoadOp::Clear};
    Color clear;
    TextureViewPtr view;
    StoreOp store{StoreOp::Store};
};
// Specify either texture or view (with DepthStencil usage), never both.
struct DepthAttachment {
    TexturePtr texture;
    LoadOp load{LoadOp::Clear};
    float clear{1};
    bool readOnly{};
    TextureViewPtr view;
    StoreOp store{StoreOp::Store};
    LoadOp stencilLoad{LoadOp::Clear};
    StoreOp stencilStore{StoreOp::Store};
    std::uint8_t clearStencil{0};
};
// Load requires previously initialized contents. DontCare discards prior contents on load or post-pass contents on store.
struct RenderPassDesc { std::vector<ColorAttachment> colors; DepthAttachment depth; };
[[nodiscard]] bool isDepthStencilFormat(Format format) noexcept;
[[nodiscard]] bool hasStencilFormat(Format format) noexcept;
[[nodiscard]] bool isMultiPlanarFormat(Format format) noexcept;
[[nodiscard]] std::uint32_t formatPlaneCount(Format format) noexcept;
[[nodiscard]] Result<Format> formatPlaneFormat(Format format, std::uint32_t planeSlice);
[[nodiscard]] Result<FormatBlockInfo> queryFormatBlockInfo(Format format);
[[nodiscard]] Result<void> validateTextureDescription(TextureDesc);
[[nodiscard]] Result<TextureViewDesc> validateTextureView(TextureDesc, TextureViewDesc);
[[nodiscard]] Result<TextureFootprint> computeTextureRegionFootprint(
    Format format, std::uint32_t width, std::uint32_t height, std::uint32_t rowPitch = 0);
[[nodiscard]] Result<TextureFootprint> computeTexturePlaneFootprint(
    Format format, std::uint32_t width, std::uint32_t height, std::uint32_t planeSlice, std::uint32_t rowPitch = 0);
[[nodiscard]] Result<void> validateRenderTargets(const RenderTargetLayout&, DepthState = {});
[[nodiscard]] Result<void> validateRenderPass(const RenderPassDesc&);
[[nodiscard]] Result<void> validateViewport(const Viewport&, std::uint32_t targetWidth, std::uint32_t targetHeight);
}
