#include <graphics/Graphics.hpp>
#include "fixtures/SpirvFixtures.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <span>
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

void readbackRgba8Into(gfx::Device& dev, const gfx::TexturePtr& tex, std::vector<std::byte>& out, Totals& t) {
    const auto fp = tex->footprint();
    out.resize(static_cast<std::size_t>(fp.size));
    auto rb = take(dev.createBuffer({fp.size, gfx::Memory::Readback}), "create readback", t);
    auto cmd = take(dev.createCommandList(), "create readback cmd", t);
    take(cmd->begin(), "begin readback", t);
    take(cmd->transition(tex, gfx::ResourceState::CopySource), "tex -> CopySrc", t);
    take(cmd->copyTextureToBuffer(tex, rb), "copyTextureToBuffer", t);
    take(cmd->end(), "end readback", t);
    auto f = take(dev.queue().submit(*cmd), "submit readback", t);
    take(dev.queue().wait(f, std::chrono::milliseconds(5000)), "wait readback", t);
    // Use zero-allocation readInto() API.
    take(rb->readInto(0, std::span<std::byte>(out)), "Buffer::readInto", t);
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
    // 1. PushConstantRange validation.
    gfx::BindingLayout bl{};
    bl.pushConstants = {16u, 0u, 0u, gfx::ShaderVisibility::Fragment};
    take(gfx::validateBindingLayout(bl), "valid 16B pushConstants", t);
    bl.pushConstants.size = 128u;
    take(gfx::validateBindingLayout(bl), "valid 128B pushConstants", t);
    bl.pushConstants.size = 132u;
    expectError(gfx::validateBindingLayout(bl), gfx::ErrorCode::InvalidArgument, ">128B pushConstants", t);
    bl.pushConstants.size = 6u;
    expectError(gfx::validateBindingLayout(bl), gfx::ErrorCode::InvalidArgument, "non-4B aligned pushConstants", t);
    bl.pushConstants = {16u, 0u, 0u, gfx::ShaderVisibility::All};
    bl.entries = {{gfx::BindingType::ConstantBuffer, 0u, 1u, 0u, gfx::ShaderVisibility::Fragment}};
    expectError(gfx::validateBindingLayout(bl), gfx::ErrorCode::InvalidArgument, "pushConstants slot overlap with CBV", t);

    // 2. Extended StaticSampler validation.
    gfx::BindingLayout sl{};
    gfx::StaticSampler s{};
    s.slot = 0;
    s.filter = gfx::SamplerFilter::Linear;
    s.mipFilter = gfx::SamplerMipFilter::Linear;
    s.address = gfx::SamplerAddress::Mirror;
    s.maxAnisotropy = 8u;
    s.compareOp = gfx::SamplerCompareOp::LessEqual;
    s.borderColor = gfx::SamplerBorderColor::OpaqueWhite;
    s.minLod = 0.0f;
    s.maxLod = 10.0f;
    sl.samplers = {s};
    take(gfx::validateBindingLayout(sl), "valid extended StaticSampler", t);
    sl.samplers[0].maxAnisotropy = 17u;
    expectError(gfx::validateBindingLayout(sl), gfx::ErrorCode::InvalidArgument, "maxAnisotropy > 16", t);
    sl.samplers[0].maxAnisotropy = 1u;
    sl.samplers[0].minLod = 5.0f;
    sl.samplers[0].maxLod = 2.0f;
    expectError(gfx::validateBindingLayout(sl), gfx::ErrorCode::InvalidArgument, "minLod > maxLod", t);

    // 3. New HDR/GBuffer formats block info.
    check(take(gfx::queryFormatBlockInfo(gfx::Format::R16Float), "R16Float", t).bytesPerBlock == 2u, "R16Float 2B", t);
    check(take(gfx::queryFormatBlockInfo(gfx::Format::RG16Float), "RG16Float", t).bytesPerBlock == 4u, "RG16Float 4B", t);
    check(take(gfx::queryFormatBlockInfo(gfx::Format::R32Float), "R32Float", t).bytesPerBlock == 4u, "R32Float 4B", t);
    check(take(gfx::queryFormatBlockInfo(gfx::Format::RG32Float), "RG32Float", t).bytesPerBlock == 8u, "RG32Float 8B", t);
    check(take(gfx::queryFormatBlockInfo(gfx::Format::RGBA32Float), "RGBA32Float", t).bytesPerBlock == 16u, "RGBA32Float 16B", t);
    check(take(gfx::queryFormatBlockInfo(gfx::Format::R11G11B10Float), "R11G11B10Float", t).bytesPerBlock == 4u, "R11G11B10Float 4B", t);
    check(take(gfx::queryFormatBlockInfo(gfx::Format::R32UInt), "R32UInt", t).bytesPerBlock == 4u, "R32UInt 4B", t);

    // 4. New VertexFormats validation.
    gfx::VertexLayout vl{};
    vl.buffers = {{0u, 36u, gfx::VertexInputRate::Vertex}};
    vl.attributes = {
        {"TEXCOORD", 0u, gfx::VertexFormat::Float16x2, 0u, 0u},
        {"TEXCOORD", 1u, gfx::VertexFormat::Float16x4, 0u, 4u},
        {"TEXCOORD", 2u, gfx::VertexFormat::SInt, 0u, 12u},
        {"TEXCOORD", 3u, gfx::VertexFormat::UInt, 0u, 16u},
        {"TEXCOORD", 4u, gfx::VertexFormat::SNorm8x4, 0u, 20u},
        {"TEXCOORD", 5u, gfx::VertexFormat::UNorm16x2, 0u, 24u},
        {"TEXCOORD", 6u, gfx::VertexFormat::UNorm16x4, 0u, 28u},
    };
    take(gfx::validateVertexLayout(vl), "valid extended VertexFormats", t);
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
    constexpr std::uint32_t kW = 32, kH = 32;

    gfx::ShaderBinary vsFull{}, psRed{};
    if (backend == gfx::Backend::D3D12) {
        constexpr std::string_view vsSrc = R"(
float4 VS(uint vid : SV_VertexID) : SV_Position {
    float2 pos[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    return float4(pos[vid % 3], 0.5, 1.0);
}
)";
        vsFull = take(gfx::compileHlsl(vsSrc, "VS", gfx::ShaderStage::Vertex), "compile VS", t);
        psRed = take(gfx::compileHlsl("float4 PS() : SV_Target { return float4(1.0, 0.0, 0.0, 1.0); }", "PS", gfx::ShaderStage::Fragment), "compile PS red", t);
    } else {
        vsFull = spirv(gfx::ShaderStage::Vertex, fixtures::fullscreen);
        psRed = spirv(gfx::ShaderStage::Fragment, fixtures::red);
    }

    // 1. Push Constants (16B) + error boundary.
    {
        gfx::GraphicsPipelineDesc pd{};
        pd.vertex = vsFull;
        if (backend == gfx::Backend::D3D12) {
            constexpr std::string_view psPcSrc = R"(
cbuffer PushData : register(b0) { float4 tint; };
float4 PS() : SV_Target { return tint; }
)";
            pd.fragment = take(gfx::compileHlsl(psPcSrc, "PS", gfx::ShaderStage::Fragment), "compile PS push", t);
        } else {
            pd.fragment = psRed;
        }
        pd.bindingLayout.pushConstants = {16u, 0u, 0u, gfx::ShaderVisibility::Fragment};
        auto pso = take(dev->createGraphicsPipeline(pd), "create pushConstants PSO", t);
        auto rt = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create PC RT", t);
        auto cmd = take(dev->createCommandList(), "PC cmd", t);
        take(cmd->begin(), "begin PC", t);
        take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "RT -> RT", t);
        take(cmd->beginRenderPass(rt, {0.0f, 0.0f, 0.0f, 1.0f}), "beginPass PC", t);
        take(cmd->setPipeline(pso), "setPipeline PC", t);
        const std::array<float, 4> greenColor{0.0f, 1.0f, 0.0f, 1.0f};
        const auto pcSpan = std::as_bytes(std::span<const float, 4>(greenColor));
        // Out-of-bounds push constant must fail.
        expectError(cmd->setPushConstants(4u, pcSpan), gfx::ErrorCode::InvalidArgument, "pushConstants out of bounds", t);
        take(cmd->setPushConstants(0u, pcSpan), "setPushConstants(green)", t);
        take(cmd->draw(3), "draw PC", t);
        take(cmd->endRenderPass(), "endPass PC", t);
        take(cmd->end(), "end PC", t);
        auto f = take(dev->queue().submit(*cmd), "submit PC", t);
        take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait PC", t);

        std::vector<std::byte> bytes;
        readbackRgba8Into(*dev, rt, bytes, t);
        const std::array<std::uint8_t, 4> exp = backend == gfx::Backend::D3D12
            ? std::array<std::uint8_t, 4>{0, 255, 0, 255}
            : std::array<std::uint8_t, 4>{255, 0, 0, 255};
        verifyPixel(bytes, rt->footprint(), kW / 2, kH / 2, exp, tag + "/PushConstants", t);
    }

    // 2. Extended StaticSampler (Anisotropy 8x + Mirror + Border + CompareOp::LessEqual).
    {
        gfx::GraphicsPipelineDesc pd{};
        pd.vertex = vsFull;
        pd.fragment = psRed;
        gfx::StaticSampler s0{};
        s0.slot = 0;
        s0.filter = gfx::SamplerFilter::Linear;
        s0.mipFilter = gfx::SamplerMipFilter::Linear;
        s0.address = gfx::SamplerAddress::Mirror;
        s0.maxAnisotropy = 8u;
        gfx::StaticSampler s1{};
        s1.slot = 1;
        s1.filter = gfx::SamplerFilter::Linear;
        s1.address = gfx::SamplerAddress::Border;
        s1.borderColor = gfx::SamplerBorderColor::OpaqueWhite;
        s1.compareOp = gfx::SamplerCompareOp::LessEqual;
        pd.bindingLayout.samplers = {s0, s1};
        auto pso = take(dev->createGraphicsPipeline(pd), "create extended StaticSampler PSO", t);
        check(pso != nullptr, "extended StaticSampler PSO live", t);
    }

    // 3. copyTextureToTexture (GPU-to-GPU sub-region copy) + Buffer::readInto + new HDR/GBuffer formats.
    {
        auto src = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create copy src", t);
        auto dst = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "create copy dst", t);
        auto cmd = take(dev->createCommandList(), "copyT2T cmd", t);
        take(cmd->begin(), "begin copyT2T", t);
        take(cmd->transition(src, gfx::ResourceState::RenderTarget), "src -> RT", t);
        take(cmd->transition(dst, gfx::ResourceState::RenderTarget), "dst -> RT", t);
        take(cmd->beginRenderPass(src, {1.0f, 0.0f, 0.0f, 1.0f}), "clear src red", t);
        take(cmd->endRenderPass(), "end clear src", t);
        take(cmd->beginRenderPass(dst, {0.0f, 0.0f, 0.0f, 1.0f}), "clear dst black", t);
        take(cmd->endRenderPass(), "end clear dst", t);
        take(cmd->transition(src, gfx::ResourceState::CopySource), "src -> CopySrc", t);
        take(cmd->transition(dst, gfx::ResourceState::CopyDestination), "dst -> CopyDst", t);
        gfx::TextureToTextureCopyRegion region{};
        region.srcX = 0; region.srcY = 0;
        region.dstX = 8; region.dstY = 8;
        region.width = 16; region.height = 16; region.depth = 1;
        take(cmd->copyTextureToTexture(src, dst, region), "copyTextureToTexture 16x16", t);
        take(cmd->end(), "end copyT2T", t);
        auto f = take(dev->queue().submit(*cmd), "submit copyT2T", t);
        take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait copyT2T", t);

        std::vector<std::byte> bytes;
        readbackRgba8Into(*dev, dst, bytes, t);
        verifyPixel(bytes, dst->footprint(), 12, 12, {255, 0, 0, 255}, tag + "/CopyT2T-Inside", t);
        verifyPixel(bytes, dst->footprint(), 2, 2, {0, 0, 0, 255}, tag + "/CopyT2T-Outside", t);

        // Verify all 7 new HDR/GBuffer formats query & create cleanly where supported.
        for (gfx::Format fmt : {gfx::Format::R16Float, gfx::Format::RG16Float, gfx::Format::R32Float,
                                gfx::Format::RG32Float, gfx::Format::RGBA32Float,
                                gfx::Format::R11G11B10Float, gfx::Format::R32UInt}) {
            const auto sup = take(dev->queryFormatSupport(fmt), "queryFormatSupport new fmt", t);
            if (sup.texture2D) {
                auto tex = take(dev->createTexture({16, 16, fmt, sup.renderTarget}), "create new fmt texture", t);
                check(tex->description().format == fmt, "new format preserved", t);
            }
        }
    }

    // 4. drawIndirectCount (GPU count buffer = 1 draws red; count = 0 draws nothing).
    {
        gfx::GraphicsPipelineDesc pd{};
        pd.vertex = vsFull;
        pd.fragment = psRed;
        auto pso = take(dev->createGraphicsPipeline(pd), "create indirectCount PSO", t);

        auto argsUpload = take(dev->createBuffer({sizeof(gfx::DrawIndirectCommand) * 2, gfx::Memory::Upload}), "args upload", t);
        const std::array<gfx::DrawIndirectCommand, 2> cmds{{
            {3u, 1u, 0u, 0u},
            {3u, 1u, 0u, 0u},
        }};
        take(argsUpload->write(0, std::as_bytes(std::span(cmds))), "write args", t);

        auto cntOneUpload = take(dev->createBuffer({16, gfx::Memory::Upload}), "cnt1 upload", t);
        const std::uint32_t one = 1u;
        take(cntOneUpload->write(0, std::as_bytes(std::span(&one, 1))), "write count=1", t);

        auto cntZeroUpload = take(dev->createBuffer({16, gfx::Memory::Upload}), "cnt0 upload", t);
        const std::uint32_t zero = 0u;
        take(cntZeroUpload->write(0, std::as_bytes(std::span(&zero, 1))), "write count=0", t);

        auto runCountCase = [&](const gfx::BufferPtr& cntBuf, bool expectRed, const std::string& label) {
            auto rt = take(dev->createTexture({kW, kH, gfx::Format::RGBA8UNorm, true}), "indirectCount RT", t);
            auto cmd = take(dev->createCommandList(), "indirectCount cmd", t);
            take(cmd->begin(), "begin indirectCount", t);
            take(cmd->transition(argsUpload, gfx::ResourceState::IndirectArgument), "args -> Indirect", t);
            take(cmd->transition(cntBuf, gfx::ResourceState::IndirectArgument), "cnt -> Indirect", t);
            take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "rt -> RT", t);
            take(cmd->beginRenderPass(rt, {0.0f, 0.0f, 0.0f, 1.0f}), "beginPass indirectCount", t);
            take(cmd->setPipeline(pso), "setPipeline indirectCount", t);
            auto dr = cmd->drawIndirectCount(argsUpload, 0, cntBuf, 0, 2u, sizeof(gfx::DrawIndirectCommand));
            if (!dr && dr.error().code == gfx::ErrorCode::Unsupported) {
                take(cmd->endRenderPass(), "endPass unsupported", t);
                take(cmd->end(), "end unsupported", t);
                return;
            }
            take(std::move(dr), "drawIndirectCount", t);
            take(cmd->endRenderPass(), "endPass indirectCount", t);
            take(cmd->end(), "end indirectCount", t);
            auto f = take(dev->queue().submit(*cmd), "submit indirectCount", t);
            take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait indirectCount", t);
            std::vector<std::byte> bytes;
            readbackRgba8Into(*dev, rt, bytes, t);
            const std::array<std::uint8_t, 4> exp = expectRed
                ? std::array<std::uint8_t, 4>{255, 0, 0, 255}
                : std::array<std::uint8_t, 4>{0, 0, 0, 255};
            verifyPixel(bytes, rt->footprint(), kW / 2, kH / 2, exp, label, t);
        };
        runCountCase(cntOneUpload, true, tag + "/DrawIndirectCount-1");
        runCountCase(cntZeroUpload, false, tag + "/DrawIndirectCount-0");
    }

    if (validation) {
        const auto valErr = take(dev->validationErrorCount(), "validationErrorCount", t);
        check(valErr == 0, tag + " validationErrorCount must be 0", t);
        std::cout << "  [" << tag << "] validationErrorCount=0\n";
    }
    std::cout << "  [" << tag << "] 0.3.0 modern RHI suite PASS\n";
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
        std::cout << "PASS gfx_modern_rhi_030_tests: adapters=" << totals.adapters
                  << " assertions=" << totals.assertions
                  << " rejections=" << totals.rejections << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
