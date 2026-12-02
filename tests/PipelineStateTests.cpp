#include <graphics/Graphics.hpp>
#include "fixtures/SpirvFixtures.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Totals {
    std::uint64_t adapters{};
    std::uint64_t assertions{};
    std::uint64_t rejections{};
};

void check(bool cond, const std::string& msg, Totals& t) {
    if (!cond) throw std::runtime_error(msg);
    ++t.assertions;
}

template <class T>
T take(gfx::Result<T> r, const std::string& what, Totals& t) {
    if (!r) {
        throw std::runtime_error(what + ": " + r.error().message +
            " (code=" + std::to_string(static_cast<int>(r.error().code)) +
            ", native=" + std::to_string(r.error().nativeCode) + ")");
    }
    ++t.assertions;
    return std::move(r.value());
}

void take(gfx::Result<void> r, const std::string& what, Totals& t) {
    if (!r) {
        throw std::runtime_error(what + ": " + r.error().message +
            " (code=" + std::to_string(static_cast<int>(r.error().code)) +
            ", native=" + std::to_string(r.error().nativeCode) + ")");
    }
    ++t.assertions;
}

template <class T>
void expectError(const gfx::Result<T>& r, gfx::ErrorCode expected, const std::string& what, Totals& t) {
    if (r) throw std::runtime_error(what + ": expected error but succeeded");
    if (r.error().code != expected) {
        throw std::runtime_error(what + ": expected error code " +
            std::to_string(static_cast<int>(expected)) + " got " +
            std::to_string(static_cast<int>(r.error().code)) + " (" + r.error().message + ")");
    }
    ++t.rejections;
}

template <std::size_t N>
gfx::ShaderBinary spirv(gfx::ShaderStage stage, const std::array<std::uint32_t, N>& words) {
    gfx::ShaderBinary bin{};
    bin.format = gfx::ShaderFormat::SPIRV;
    bin.stage = stage;
    bin.bytes.resize(N * sizeof(std::uint32_t));
    std::memcpy(bin.bytes.data(), words.data(), bin.bytes.size());
    return bin;
}

struct ShaderSet {
    gfx::ShaderBinary vsFullscreen;
    gfx::ShaderBinary psRed;
    gfx::ShaderBinary psGreen;
    gfx::ShaderBinary psMrt2;
};

ShaderSet makeShaders(gfx::Backend backend, Totals& t) {
    ShaderSet s{};
    if (backend == gfx::Backend::D3D12) {
        constexpr std::string_view vsSrc = R"(
float4 VS(uint vid : SV_VertexID) : SV_Position {
    float2 pos[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    return float4(pos[vid % 3], 0.5, 1.0);
}
)";
        constexpr std::string_view psRedSrc = "float4 PS() : SV_Target { return float4(1.0, 0.0, 0.0, 1.0); }";
        constexpr std::string_view psGreenSrc = "float4 PS() : SV_Target { return float4(0.0, 1.0, 0.0, 1.0); }";
        constexpr std::string_view psMrt2Src = R"(
struct Out { float4 c0 : SV_Target0; float4 c1 : SV_Target1; };
Out PS() { Out o; o.c0 = float4(1.0, 0.0, 0.0, 1.0); o.c1 = float4(0.0, 1.0, 0.0, 1.0); return o; }
)";
        s.vsFullscreen = take(gfx::compileHlsl(vsSrc, "VS", gfx::ShaderStage::Vertex), "compile VS", t);
        s.psRed = take(gfx::compileHlsl(psRedSrc, "PS", gfx::ShaderStage::Fragment), "compile PS red", t);
        s.psGreen = take(gfx::compileHlsl(psGreenSrc, "PS", gfx::ShaderStage::Fragment), "compile PS green", t);
        s.psMrt2 = take(gfx::compileHlsl(psMrt2Src, "PS", gfx::ShaderStage::Fragment), "compile PS mrt2", t);
    } else {
        s.vsFullscreen = spirv(gfx::ShaderStage::Vertex, fixtures::fullscreen);
        s.psRed = spirv(gfx::ShaderStage::Fragment, fixtures::red);
        s.psGreen = spirv(gfx::ShaderStage::Fragment, fixtures::green);
        s.psMrt2 = spirv(gfx::ShaderStage::Fragment, fixtures::mrt2);
    }
    return s;
}

std::vector<std::byte> readbackRgba8(gfx::Device& dev, const gfx::TexturePtr& tex, Totals& t) {
    const auto fp = tex->footprint();
    auto rb = take(dev.createBuffer({fp.size, gfx::Memory::Readback}), "create readback", t);
    auto cmd = take(dev.createCommandList(), "create readback cmd", t);
    take(cmd->begin(), "begin readback", t);
    take(cmd->transition(tex, gfx::ResourceState::CopySource), "tex -> CopySrc", t);
    take(cmd->copyTextureToBuffer(tex, rb), "copyTextureToBuffer", t);
    take(cmd->end(), "end readback", t);
    auto f = take(dev.queue().submit(*cmd), "submit readback", t);
    take(dev.queue().wait(f, std::chrono::milliseconds(5000)), "wait readback", t);
    return take(rb->read(0, fp.size), "readback bytes", t);
}

void verifyPixel(
    const std::vector<std::byte>& bytes,
    const gfx::TextureFootprint& fp,
    std::uint32_t x,
    std::uint32_t y,
    std::array<std::uint8_t, 4> expected,
    const std::string& label,
    Totals& t) {
    const std::size_t off = static_cast<std::size_t>(y) * fp.rowPitch + static_cast<std::size_t>(x) * 4u;
    const std::array<std::uint8_t, 4> got{
        std::to_integer<std::uint8_t>(bytes[off + 0]),
        std::to_integer<std::uint8_t>(bytes[off + 1]),
        std::to_integer<std::uint8_t>(bytes[off + 2]),
        std::to_integer<std::uint8_t>(bytes[off + 3]),
    };
    for (int i = 0; i < 4; ++i) {
        if (std::abs(static_cast<int>(got[i]) - static_cast<int>(expected[i])) > 1) {
            throw std::runtime_error(label + " pixel(" + std::to_string(x) + "," + std::to_string(y) +
                ") mismatch: expected=(" + std::to_string(expected[0]) + "," + std::to_string(expected[1]) + "," +
                std::to_string(expected[2]) + "," + std::to_string(expected[3]) + ") got=(" +
                std::to_string(got[0]) + "," + std::to_string(got[1]) + "," +
                std::to_string(got[2]) + "," + std::to_string(got[3]) + ")");
        }
    }
    ++t.assertions;
}

void runCpuContracts(Totals& t) {
    // RasterizerState validation.
    take(gfx::validateRasterizerState({}), "default RasterizerState", t);
    gfx::RasterizerState badRast{};
    badRast.depthBias = std::numeric_limits<float>::quiet_NaN();
    expectError(gfx::validateRasterizerState(badRast), gfx::ErrorCode::InvalidArgument, "NaN depthBias", t);
    badRast = {};
    badRast.cullMode = static_cast<gfx::CullMode>(99);
    expectError(gfx::validateRasterizerState(badRast), gfx::ErrorCode::InvalidArgument, "invalid CullMode", t);

    // BlendState validation.
    take(gfx::validateBlendState({}, 2), "empty BlendState", t);
    gfx::BlendState badBlend{};
    badBlend.independentBlend = true;
    expectError(gfx::validateBlendState(badBlend, 2), gfx::ErrorCode::InvalidArgument, "independentBlend without attachments", t);
    badBlend.attachments.resize(1);
    expectError(gfx::validateBlendState(badBlend, 2), gfx::ErrorCode::InvalidArgument, "independentBlend count mismatch", t);
    badBlend.attachments.resize(2);
    take(gfx::validateBlendState(badBlend, 2), "valid independentBlend", t);
    badBlend.attachments[0].writeMask = 0x10u;
    expectError(gfx::validateBlendState(badBlend, 2), gfx::ErrorCode::InvalidArgument, "writeMask > 0xF", t);

    // PrimitiveTopology validation.
    for (auto topo : {gfx::PrimitiveTopology::TriangleList, gfx::PrimitiveTopology::TriangleStrip,
                      gfx::PrimitiveTopology::LineList, gfx::PrimitiveTopology::LineStrip,
                      gfx::PrimitiveTopology::PointList}) {
        take(gfx::validatePrimitiveTopology(topo), "valid topology", t);
    }
    expectError(gfx::validatePrimitiveTopology(static_cast<gfx::PrimitiveTopology>(99)),
        gfx::ErrorCode::InvalidArgument, "invalid topology", t);

    // Depth-Stencil format helpers and StencilState validation.
    check(gfx::isDepthStencilFormat(gfx::Format::D32Float), "D32Float is depth", t);
    check(gfx::isDepthStencilFormat(gfx::Format::D24UNormS8UInt), "D24UNormS8UInt is depth-stencil", t);
    check(gfx::isDepthStencilFormat(gfx::Format::D32FloatS8UInt), "D32FloatS8UInt is depth-stencil", t);
    check(gfx::isDepthStencilFormat(gfx::Format::D16UNorm), "D16UNorm is depth", t);
    check(!gfx::hasStencilFormat(gfx::Format::D32Float) && !gfx::hasStencilFormat(gfx::Format::D16UNorm), "D32/D16 no stencil", t);
    check(gfx::hasStencilFormat(gfx::Format::D24UNormS8UInt) && gfx::hasStencilFormat(gfx::Format::D32FloatS8UInt), "D24S8/D32S8 have stencil", t);

    gfx::DepthState dsStencil{};
    dsStencil.stencil.enabled = true;
    expectError(gfx::validateRenderTargets({{gfx::Format::RGBA8UNorm}, gfx::Format::D32Float}, dsStencil),
        gfx::ErrorCode::InvalidArgument, "stencil on D32Float rejected", t);
    take(gfx::validateRenderTargets({{gfx::Format::RGBA8UNorm}, gfx::Format::D24UNormS8UInt}, dsStencil),
        "stencil on D24UNormS8UInt accepted", t);
    take(gfx::validateRenderTargets({{gfx::Format::RGBA8UNorm}, gfx::Format::D32FloatS8UInt}, dsStencil),
        "stencil on D32FloatS8UInt accepted", t);
}

void runGpuSuite(gfx::Backend backend, const gfx::AdapterInfo& adapter, bool validation, bool warp, Totals& t) {
    gfx::DeviceDesc desc{};
    desc.backend = backend;
    desc.adapter = adapter.id;
    desc.softwareAdapter = warp || adapter.softwareAdapter;
    desc.validation = validation;

    auto devRes = gfx::createDevice(desc);
    if (!devRes) {
        if (devRes.error().code == gfx::ErrorCode::Unsupported) return;
        throw std::runtime_error("createDevice failed: " + devRes.error().message);
    }
    auto dev = std::move(*devRes);
    const std::string tag = std::string(backend == gfx::Backend::D3D12 ? "D3D12" : "Vulkan") + "/" + adapter.name;
    const auto shaders = makeShaders(backend, t);
    constexpr std::uint32_t kW = 32, kH = 32;

    // 1. RasterizerState: CullMode::Back/Front + FrontFace::CCW/CW parity across D3D12 & Vulkan.
    {
        struct CullCase { gfx::CullMode cull; gfx::FrontFace ff; bool visible; const char* name; };
        constexpr std::array<CullCase, 4> cases{{
            {gfx::CullMode::Back, gfx::FrontFace::CounterClockwise, true, "Back+CCW(visible)"},
            {gfx::CullMode::Back, gfx::FrontFace::Clockwise, false, "Back+CW(culled)"},
            {gfx::CullMode::Front, gfx::FrontFace::CounterClockwise, false, "Front+CCW(culled)"},
            {gfx::CullMode::Front, gfx::FrontFace::Clockwise, true, "Front+CW(visible)"},
        }};
        for (const auto& c : cases) {
            gfx::GraphicsPipelineDesc pd{};
            pd.vertex = shaders.vsFullscreen;
            pd.fragment = shaders.psRed;
            pd.rasterizer.cullMode = c.cull;
            pd.rasterizer.frontFace = c.ff;
            auto pso = take(dev->createGraphicsPipeline(pd), std::string("create cull PSO ") + c.name, t);
            auto rt = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create cull RT", t);
            auto cmd = take(dev->createCommandList(), "cull cmd", t);
            take(cmd->begin(), "begin cull", t);
            take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "RT state", t);
            take(cmd->beginRenderPass(rt, {0.0f, 0.0f, 0.0f, 1.0f}), "beginPass cull", t);
            take(cmd->setPipeline(pso), "setPipeline cull", t);
            take(cmd->draw(3), "draw cull", t);
            take(cmd->endRenderPass(), "endPass cull", t);
            take(cmd->end(), "end cull", t);
            auto f = take(dev->queue().submit(*cmd), "submit cull", t);
            take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait cull", t);
            const auto bytes = readbackRgba8(*dev, rt, t);
            const std::array<std::uint8_t, 4> exp = c.visible
                ? std::array<std::uint8_t, 4>{255, 0, 0, 255}
                : std::array<std::uint8_t, 4>{0, 0, 0, 255};
            verifyPixel(bytes, rt->footprint(), kW / 2, kH / 2, exp, tag + "/" + c.name, t);
        }
    }

    // 2. BlendState: MRT independentBlend (RT0 Additive One+One, RT1 writeMask=G only).
    {
        gfx::GraphicsPipelineDesc pd{};
        pd.vertex = shaders.vsFullscreen;
        pd.fragment = shaders.psMrt2;
        pd.renderTargets = gfx::RenderTargetLayout{{gfx::Format::RGBA8UNorm, gfx::Format::RGBA8UNorm}, std::nullopt};
        pd.blendState.independentBlend = true;
        gfx::ColorBlendAttachment b0{};
        b0.enabled = true;
        b0.srcColor = gfx::BlendFactor::One;
        b0.dstColor = gfx::BlendFactor::One;
        b0.colorOp = gfx::BlendOp::Add;
        b0.srcAlpha = gfx::BlendFactor::One;
        b0.dstAlpha = gfx::BlendFactor::Zero;
        b0.alphaOp = gfx::BlendOp::Add;
        b0.writeMask = 0xFu;
        gfx::ColorBlendAttachment b1{};
        b1.enabled = false;
        b1.writeMask = 0x2u; // Green channel only.
        pd.blendState.attachments = {b0, b1};

        auto pso = take(dev->createGraphicsPipeline(pd), "create MRT independentBlend PSO", t);
        auto rt0 = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create MRT rt0", t);
        auto rt1 = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create MRT rt1", t);
        auto cmd = take(dev->createCommandList(), "mrt cmd", t);
        take(cmd->begin(), "begin mrt", t);
        take(cmd->transition(rt0, gfx::ResourceState::RenderTarget), "rt0 -> RT", t);
        take(cmd->transition(rt1, gfx::ResourceState::RenderTarget), "rt1 -> RT", t);
        gfx::RenderPassDesc rp{};
        rp.colors = {
            {rt0, gfx::LoadOp::Clear, {0.0f, 0.0f, 1.0f, 1.0f}, nullptr, gfx::StoreOp::Store},
            {rt1, gfx::LoadOp::Clear, {64.0f / 255.0f, 64.0f / 255.0f, 128.0f / 255.0f, 1.0f}, nullptr, gfx::StoreOp::Store},
        };
        take(cmd->beginRenderPass(rp), "beginPass mrt", t);
        take(cmd->setPipeline(pso), "setPipeline mrt", t);
        take(cmd->draw(3), "draw mrt", t);
        take(cmd->endRenderPass(), "endPass mrt", t);
        take(cmd->end(), "end mrt", t);
        auto f = take(dev->queue().submit(*cmd), "submit mrt", t);
        take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait mrt", t);

        const auto b0Bytes = readbackRgba8(*dev, rt0, t);
        const auto b1Bytes = readbackRgba8(*dev, rt1, t);
        verifyPixel(b0Bytes, rt0->footprint(), kW / 2, kH / 2, {255, 0, 255, 255}, tag + "/MRT-RT0-Additive", t);
        verifyPixel(b1Bytes, rt1->footprint(), kW / 2, kH / 2, {64, 255, 128, 255}, tag + "/MRT-RT1-WriteMaskG", t);
    }

    // 3. StencilState + D24UNormS8UInt + setStencilReference + LoadOp::DontCare.
    {
        const auto d24Sup = take(dev->queryFormatSupport(gfx::Format::D24UNormS8UInt), "queryFormatSupport D24S8", t);
        const gfx::Format dsFmt = d24Sup.depthStencil ? gfx::Format::D24UNormS8UInt : gfx::Format::D32FloatS8UInt;
        const auto dsSup = take(dev->queryFormatSupport(dsFmt), "queryFormatSupport DS", t);
        check(dsSup.depthStencil, "Adapter must support at least one depth-stencil format", t);

        gfx::GraphicsPipelineDesc writePsoDesc{};
        writePsoDesc.vertex = shaders.vsFullscreen;
        writePsoDesc.fragment = shaders.psRed;
        writePsoDesc.renderTargets = gfx::RenderTargetLayout{{gfx::Format::RGBA8UNorm}, dsFmt};
        writePsoDesc.blendState.attachments = {{false, gfx::BlendFactor::One, gfx::BlendFactor::Zero, gfx::BlendOp::Add,
            gfx::BlendFactor::One, gfx::BlendFactor::Zero, gfx::BlendOp::Add, 0x0u}}; // Color write disabled.
        writePsoDesc.depthState.stencil.enabled = true;
        writePsoDesc.depthState.stencil.front.compare = gfx::CompareOp::Always;
        writePsoDesc.depthState.stencil.front.passOp = gfx::StencilOp::Replace;
        writePsoDesc.depthState.stencil.back = writePsoDesc.depthState.stencil.front;
        auto writePso = take(dev->createGraphicsPipeline(writePsoDesc), "create stencil write PSO", t);

        gfx::GraphicsPipelineDesc testPsoDesc{};
        testPsoDesc.vertex = shaders.vsFullscreen;
        testPsoDesc.fragment = shaders.psGreen;
        testPsoDesc.renderTargets = gfx::RenderTargetLayout{{gfx::Format::RGBA8UNorm}, dsFmt};
        testPsoDesc.depthState.stencil.enabled = true;
        testPsoDesc.depthState.stencil.writeMask = 0x0u;
        testPsoDesc.depthState.stencil.front.compare = gfx::CompareOp::Equal;
        testPsoDesc.depthState.stencil.back = testPsoDesc.depthState.stencil.front;
        auto testPso = take(dev->createGraphicsPipeline(testPsoDesc), "create stencil test PSO", t);

        auto rt = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create stencil RT", t);
        auto ds = take(dev->createTexture({kW, kH, dsFmt, false, true}), "create stencil DS", t);
        auto cmd = take(dev->createCommandList(), "stencil cmd", t);
        take(cmd->begin(), "begin stencil", t);
        take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "rt -> RT", t);
        take(cmd->transition(ds, gfx::ResourceState::DepthWrite), "ds -> DepthWrite", t);
        // setStencilReference outside render pass must fail.
        expectError(cmd->setStencilReference(1), gfx::ErrorCode::InvalidState, "setStencilReference outside pass", t);

        gfx::RenderPassDesc rp{};
        rp.colors = {{rt, gfx::LoadOp::Clear, {0.0f, 0.0f, 0.0f, 1.0f}, nullptr, gfx::StoreOp::Store}};
        rp.depth = {ds, gfx::LoadOp::Clear, 1.0f, false, nullptr, gfx::StoreOp::DontCare, gfx::LoadOp::Clear, gfx::StoreOp::DontCare, 0u};
        take(cmd->beginRenderPass(rp), "beginPass stencil", t);
        // Write stencil=1 into left half only.
        take(cmd->setScissor(0, 0, kW / 2, kH), "scissor left half", t);
        take(cmd->setPipeline(writePso), "setPipeline stencil write", t);
        take(cmd->setStencilReference(1), "setStencilReference(1)", t);
        take(cmd->draw(3), "draw stencil mask", t);
        // Draw full-screen green where stencil == 1.
        take(cmd->setScissor(0, 0, kW, kH), "scissor full", t);
        take(cmd->setPipeline(testPso), "setPipeline stencil test", t);
        take(cmd->setStencilReference(1), "setStencilReference(1) test", t);
        take(cmd->draw(3), "draw stencil masked green", t);
        take(cmd->endRenderPass(), "endPass stencil", t);
        take(cmd->end(), "end stencil", t);
        auto f = take(dev->queue().submit(*cmd), "submit stencil", t);
        take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait stencil", t);

        const auto bytes = readbackRgba8(*dev, rt, t);
        verifyPixel(bytes, rt->footprint(), kW / 4, kH / 2, {0, 255, 0, 255}, tag + "/Stencil-LeftPass", t);
        verifyPixel(bytes, rt->footprint(), (3 * kW) / 4, kH / 2, {0, 0, 0, 255}, tag + "/Stencil-RightMasked", t);
    }

    // 4. PrimitiveTopology::TriangleStrip + FillMode::Wireframe + LoadOp::DontCare + D16UNorm.
    {
        gfx::GraphicsPipelineDesc stripDesc{};
        stripDesc.vertex = shaders.vsFullscreen;
        stripDesc.fragment = shaders.psGreen;
        stripDesc.topology = gfx::PrimitiveTopology::TriangleStrip;
        stripDesc.rasterizer.fillMode = gfx::FillMode::Solid;
        auto stripPso = take(dev->createGraphicsPipeline(stripDesc), "create TriangleStrip PSO", t);

        auto rt = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create DontCare RT", t);
        auto cmd = take(dev->createCommandList(), "dontcare cmd", t);
        take(cmd->begin(), "begin dontcare", t);
        take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "rt -> RT", t);
        // LoadOp::DontCare on uninitialized texture must succeed.
        gfx::RenderPassDesc rp{};
        rp.colors = {{rt, gfx::LoadOp::DontCare, {}, nullptr, gfx::StoreOp::Store}};
        take(cmd->beginRenderPass(rp), "beginPass LoadOp::DontCare", t);
        take(cmd->setPipeline(stripPso), "setPipeline TriangleStrip", t);
        take(cmd->draw(3), "draw TriangleStrip", t);
        take(cmd->endRenderPass(), "endPass dontcare", t);
        take(cmd->end(), "end dontcare", t);
        auto f = take(dev->queue().submit(*cmd), "submit dontcare", t);
        take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait dontcare", t);
        const auto bytes = readbackRgba8(*dev, rt, t);
        verifyPixel(bytes, rt->footprint(), kW / 2, kH / 2, {0, 255, 0, 255}, tag + "/DontCare+TriangleStrip", t);

        // Wireframe PSO smoke.
        gfx::GraphicsPipelineDesc wireDesc{};
        wireDesc.vertex = shaders.vsFullscreen;
        wireDesc.fragment = shaders.psRed;
        wireDesc.rasterizer.fillMode = gfx::FillMode::Wireframe;
        wireDesc.rasterizer.depthBias = 1.0f;
        wireDesc.rasterizer.slopeScaledDepthBias = 1.0f;
        auto wireRes = dev->createGraphicsPipeline(wireDesc);
        if (wireRes) {
            ++t.assertions;
        } else {
            check(wireRes.error().code == gfx::ErrorCode::Unsupported, "Wireframe failure must be Unsupported", t);
        }

        // D16UNorm depth texture creation smoke.
        const auto d16Sup = take(dev->queryFormatSupport(gfx::Format::D16UNorm), "queryFormatSupport D16UNorm", t);
        if (d16Sup.depthStencil) {
            auto d16 = take(dev->createTexture({kW, kH, gfx::Format::D16UNorm, false, true}), "create D16UNorm texture", t);
            check(d16->description().format == gfx::Format::D16UNorm, "D16UNorm format preserved", t);
        }
    }

    if (validation) {
        const auto valErr = take(dev->validationErrorCount(), "validationErrorCount", t);
        check(valErr == 0, tag + " validationErrorCount must be 0", t);
        std::cout << "  [" << tag << "] validationErrorCount=0\n";
    }
    std::cout << "  [" << tag << "] 0.2.0 pipeline state suite PASS\n";
    ++t.adapters;
}

} // namespace

int main(int argc, char** argv) {
    bool useD3D12 = false;
    bool validation = false;
    bool warp = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--d3d12") useD3D12 = true;
        else if (arg == "--vulkan") useD3D12 = false;
        else if (arg == "--validation") validation = true;
        else if (arg == "--warp") { warp = true; useD3D12 = true; }
    }

    try {
        Totals totals{};
        runCpuContracts(totals);
        const gfx::Backend backend = useD3D12 ? gfx::Backend::D3D12 : gfx::Backend::Vulkan;
        auto adapters = take(gfx::enumerateAdapters(backend), "enumerateAdapters", totals);
        for (const auto& a : adapters) {
            if (warp ? !a.softwareAdapter : a.softwareAdapter) continue;
            runGpuSuite(backend, a, validation, warp, totals);
        }
        if (totals.adapters == 0) {
            std::cout << "SKIP: no matching adapter\n";
            return 77;
        }
        std::cout << "PASS gfx_pipeline_state_tests: adapters=" << totals.adapters
                  << " assertions=" << totals.assertions
                  << " rejections=" << totals.rejections << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
