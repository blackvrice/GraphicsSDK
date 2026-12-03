#pragma once
#include "Shader.hpp"
#include "Bindings.hpp"
#include "RenderPass.hpp"
#include <memory>

namespace gfx {
enum class VertexFormat { Float, Float2, Float3, Float4, UNorm8x4, Float16x2, Float16x4, SInt, UInt, SNorm8x4, UNorm16x2, UNorm16x4 };
enum class VertexInputRate { Vertex, Instance };
struct VertexBufferLayout {
    std::uint32_t slot{}, stride{};
    VertexInputRate rate{VertexInputRate::Vertex};
    bool operator==(const VertexBufferLayout&) const = default;
};
struct VertexAttribute {
    std::string semantic;
    std::uint32_t semanticIndex{};
    VertexFormat format{VertexFormat::Float3};
    std::uint32_t slot{}, offset{};
    bool operator==(const VertexAttribute&) const = default;
};
// Vulkan/Metal assign location/attribute i to attributes[i]; semantic/index map D3D12.
// Metal stream slot 0..14 maps to native buffer index 16+slot.
struct VertexLayout {
    std::vector<VertexBufferLayout> buffers;
    std::vector<VertexAttribute> attributes;
    bool operator==(const VertexLayout&) const = default;
};
// Portable structural validation; an empty layout preserves SV_VertexID-only shaders.
[[nodiscard]] Result<void> validateVertexLayout(const VertexLayout&);
enum class CullMode { None, Back, Front };
enum class FrontFace { CounterClockwise, Clockwise };
enum class FillMode { Solid, Wireframe };
enum class PrimitiveTopology { TriangleList, TriangleStrip, LineList, LineStrip, PointList };
enum class BlendFactor { Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstAlpha, InvDstAlpha, DstColor, InvDstColor };
enum class BlendOp { Add, Subtract, ReverseSubtract, Min, Max };
struct RasterizerState {
    CullMode cullMode{CullMode::None};
    FrontFace frontFace{FrontFace::CounterClockwise};
    FillMode fillMode{FillMode::Solid};
    float depthBias{0.0f};
    float slopeScaledDepthBias{0.0f};
    bool depthClipEnabled{true};
    bool operator==(const RasterizerState&) const = default;
};
struct ColorBlendAttachment {
    bool enabled{};
    BlendFactor srcColor{BlendFactor::SrcAlpha};
    BlendFactor dstColor{BlendFactor::InvSrcAlpha};
    BlendOp colorOp{BlendOp::Add};
    BlendFactor srcAlpha{BlendFactor::One};
    BlendFactor dstAlpha{BlendFactor::Zero};
    BlendOp alphaOp{BlendOp::Add};
    std::uint8_t writeMask{0xFu};
    bool operator==(const ColorBlendAttachment&) const = default;
};
struct BlendState {
    bool independentBlend{};
    std::vector<ColorBlendAttachment> attachments;
    bool operator==(const BlendState&) const = default;
};
[[nodiscard]] Result<void> validateRasterizerState(const RasterizerState&);
[[nodiscard]] Result<void> validateBlendState(const BlendState&, std::size_t colorTargetCount);
[[nodiscard]] Result<void> validatePrimitiveTopology(PrimitiveTopology);
struct GraphicsPipelineDesc {
    ShaderBinary vertex, fragment;
    Format colorFormat{Format::RGBA8UNorm};
    bool sampledTexture{}, alphaBlend{};
    VertexLayout vertexLayout;
    BindingLayout bindingLayout;
    std::optional<RenderTargetLayout> renderTargets;
    DepthState depthState;
    RasterizerState rasterizer;
    BlendState blendState;
    PrimitiveTopology topology{PrimitiveTopology::TriangleList};
    bool operator==(const GraphicsPipelineDesc&) const = default;
};
struct ComputePipelineDesc {
    ShaderBinary compute;
    BindingLayout bindingLayout;
    // Threadgroup dimensions used by Metal dispatch; D3D12/Vulkan read numthreads/LocalSize from shader.
    std::uint32_t threadgroupSizeX{1}, threadgroupSizeY{1}, threadgroupSizeZ{1};
    bool operator==(const ComputePipelineDesc&) const = default;
};
struct MeshPipelineDesc {
    std::optional<ShaderBinary> task;
    ShaderBinary mesh;
    ShaderBinary fragment;
    Format colorFormat{Format::RGBA8UNorm};
    bool alphaBlend{};
    BindingLayout bindingLayout;
    std::optional<RenderTargetLayout> renderTargets;
    DepthState depthState;
    bool operator==(const MeshPipelineDesc&) const = default;
};
class Pipeline { public: virtual ~Pipeline() = default; };
using PipelinePtr = std::shared_ptr<Pipeline>;
struct CachedGraphicsPipeline { PipelinePtr pipeline; bool hit{}; };
}
