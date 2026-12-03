#include <graphics/Graphics.hpp>
#include "VulkanBindingSupport.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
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

void runCpuContracts(Totals& t) {
    // 1. Public version macros check (0.5.0 freeze draft).
    check(GFX_VERSION_MAJOR == 0 && GFX_VERSION_MINOR == 5 && GFX_VERSION_PATCH == 0,
          "GFX_VERSION_* macros must match 0.5.0", t);
    check(std::string_view(GFX_API_FREEZE_STAGE) == "0.5.0-freeze-draft",
          "GFX_API_FREEZE_STAGE mismatch", t);

    // 2. dynamicOffset layout validation contracts.
    gfx::BindingLayout validCbv{};
    validCbv.entries.push_back({gfx::BindingType::ConstantBuffer, 0, 1, 1, gfx::ShaderVisibility::Fragment, true});
    take(gfx::validateBindingLayout(validCbv), "valid dynamicOffset CBV (space 1)", t);

    gfx::BindingLayout validUav{};
    validUav.entries.push_back({gfx::BindingType::StorageBuffer, 0, 1, 0, gfx::ShaderVisibility::Compute, true});
    take(gfx::validateBindingLayout(validUav), "valid dynamicOffset StorageBuffer", t);

    // Reject dynamicOffset on Texture2D.
    gfx::BindingLayout badTex{};
    badTex.entries.push_back({gfx::BindingType::Texture2D, 0, 1, 0, gfx::ShaderVisibility::Fragment, true});
    expectError(gfx::validateBindingLayout(badTex), gfx::ErrorCode::InvalidArgument,
                "reject dynamicOffset on Texture2D", t);

    // Reject dynamicOffset when count > 1.
    gfx::BindingLayout badArray{};
    badArray.entries.push_back({gfx::BindingType::ConstantBuffer, 0, 2, 0, gfx::ShaderVisibility::Fragment, true});
    expectError(gfx::validateBindingLayout(badArray), gfx::ErrorCode::InvalidArgument,
                "reject dynamicOffset on array count > 1", t);
}

void runD3D12DynamicOffsetSuite(const gfx::AdapterInfo& adapter, bool validation, bool warp, Totals& t) {
    gfx::DeviceDesc desc{};
    desc.backend = gfx::Backend::D3D12;
    desc.validation = validation;
    desc.softwareAdapter = warp;
    desc.adapter = adapter.id;
    desc.allowConcurrentResourceCreation = true;
    auto dev = take(gfx::createDevice(desc), "createDevice(D3D12)", t);

    constexpr const char* kVs = R"(
        struct Out { float4 pos : SV_POSITION; };
        Out main(uint id : SV_VertexID) {
            float2 p[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
            Out o; o.pos = float4(p[id], 0, 1); return o;
        }
    )";
    constexpr const char* kPs = R"(
        cbuffer ObjColor : register(b0, space1) { float4 color; };
        float4 main() : SV_TARGET { return color; }
    )";
    auto vs = take(gfx::compileHlsl(kVs, "main", gfx::ShaderStage::Vertex), "compile VS", t);
    auto ps = take(gfx::compileHlsl(kPs, "main", gfx::ShaderStage::Fragment), "compile PS", t);

    gfx::GraphicsPipelineDesc pdesc{};
    pdesc.vertex = vs;
    pdesc.fragment = ps;
    pdesc.colorFormat = gfx::Format::RGBA8UNorm;
    pdesc.bindingLayout.entries.push_back({
        gfx::BindingType::ConstantBuffer, 0, 1, 1, gfx::ShaderVisibility::Fragment, true
    });

    // Create pipeline and dynamic CBV on a worker thread (0.4.0 + 0.5.0 integration).
    gfx::PipelinePtr pso;
    gfx::BufferPtr dynCb;
    gfx::TexturePtr rt;
    std::string workerErr;
    std::thread worker([&] {
        auto p = dev->createGraphicsPipeline(pdesc);
        if (!p) { workerErr = p.error().message; return; }
        auto b = dev->createBuffer({1024, gfx::Memory::Upload});
        if (!b) { workerErr = b.error().message; return; }
        auto tx = dev->createTexture({16, 16, gfx::Format::RGBA8UNorm, true});
        if (!tx) { workerErr = tx.error().message; return; }
        pso = std::move(*p);
        dynCb = std::move(*b);
        rt = std::move(*tx);
    });
    worker.join();
    check(workerErr.empty(), "worker creation failed: " + workerErr, t);

    // Fill 4 distinct colors at 256-byte aligned slots (0, 256, 512, 768).
    std::vector<std::byte> cbData(1024, std::byte{0});
    const std::array<std::array<float, 4>, 4> colors{{
        {1.0f, 0.0f, 0.0f, 1.0f}, // slot 0: Red   (top-left)
        {0.0f, 1.0f, 0.0f, 1.0f}, // slot 1: Green (top-right)
        {0.0f, 0.0f, 1.0f, 1.0f}, // slot 2: Blue  (bottom-left)
        {1.0f, 1.0f, 0.0f, 1.0f}  // slot 3: Yellow(bottom-right)
    }};
    for (std::size_t i = 0; i < 4; ++i) {
        std::memcpy(cbData.data() + i * 256u, colors[i].data(), sizeof(float) * 4);
    }
    take(dynCb->write(0, cbData), "write 4 CBV slots", t);

    const auto fp = rt->footprint();
    auto rb = take(dev->createBuffer({fp.size, gfx::Memory::Readback}), "create readback", t);
    auto cmd = take(dev->createCommandList(), "create cmd", t);

    take(cmd->begin(), "begin", t);
    take(cmd->transition(dynCb, gfx::ResourceState::ConstantBuffer), "cb -> CBV", t);
    take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "rt -> RT", t);

    gfx::RenderPassDesc rp{};
    gfx::ColorAttachment ca{};
    ca.texture = rt;
    ca.load = gfx::LoadOp::Clear;
    ca.store = gfx::StoreOp::Store;
    ca.clear = {0, 0, 0, 1};
    rp.colors.push_back(ca);
    take(cmd->beginRenderPass(rp), "beginRenderPass", t);
    take(cmd->setPipeline(pso), "setPipeline", t);

    // Reject setDynamicOffsets before bindResources.
    const std::array<std::uint32_t, 1> off0{0u};
    expectError(cmd->setDynamicOffsets(off0), gfx::ErrorCode::InvalidState, "dynamic offset before bindResources", t);

    // Bind ONCE with base offset 0, size 256.
    gfx::ResourceBindings rbSet{};
    rbSet.constants.push_back({0, 0, dynCb, 0, 256});
    take(cmd->bindResources(rbSet), "bindResources once", t);

    // Rejection atomicity checks: misaligned, out-of-bounds, wrong count.
    const std::array<std::uint32_t, 1> badAlign{128u};
    expectError(cmd->setDynamicOffsets(badAlign), gfx::ErrorCode::InvalidArgument, "misaligned dynamic offset", t);
    const std::array<std::uint32_t, 1> badRange{1024u};
    expectError(cmd->setDynamicOffsets(badRange), gfx::ErrorCode::InvalidArgument, "out-of-bounds dynamic offset", t);
    const std::array<std::uint32_t, 2> badCount{0u, 256u};
    expectError(cmd->setDynamicOffsets(badCount), gfx::ErrorCode::InvalidArgument, "wrong count dynamic offset", t);

    // Draw 4 quadrants using ONLY setDynamicOffsets (0 descriptor reallocations!).
    const std::array<gfx::Viewport, 4> vps{{
        {0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 1.0f},
        {8.0f, 0.0f, 8.0f, 8.0f, 0.0f, 1.0f},
        {0.0f, 8.0f, 8.0f, 8.0f, 0.0f, 1.0f},
        {8.0f, 8.0f, 8.0f, 8.0f, 0.0f, 1.0f}
    }};
    for (std::uint32_t i = 0; i < 4; ++i) {
        const std::array<std::uint32_t, 1> dyn{i * 256u};
        take(cmd->setDynamicOffsets(dyn), "setDynamicOffsets[" + std::to_string(i) + "]", t);
        take(cmd->setViewport(vps[i]), "setViewport", t);
        take(cmd->draw(3), "draw quadrant", t);
    }

    take(cmd->endRenderPass(), "endRenderPass", t);
    take(cmd->transition(rt, gfx::ResourceState::CopySource), "rt -> CopySrc", t);
    take(cmd->copyTextureToBuffer(rt, rb), "copyTexToBuf", t);
    take(cmd->end(), "end", t);

    auto f = take(dev->queue().submit(*cmd), "submit", t);
    take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait", t);

    std::vector<std::byte> px(static_cast<std::size_t>(fp.size));
    take(rb->readInto(0, std::span<std::byte>(px)), "readInto", t);

    auto checkQuad = [&](std::uint32_t x, std::uint32_t y, std::array<std::uint8_t, 4> exp, const char* name) {
        const std::size_t off = static_cast<std::size_t>(y) * fp.rowPitch + static_cast<std::size_t>(x) * 4u;
        for (int c = 0; c < 4; ++c) {
            const auto got = std::to_integer<std::uint8_t>(px[off + c]);
            check(std::abs(int(got) - int(exp[c])) <= 1, std::string(name) + " pixel mismatch", t);
        }
    };
    checkQuad(2, 2, {255, 0, 0, 255}, "Q0 Red");
    checkQuad(12, 2, {0, 255, 0, 255}, "Q1 Green");
    checkQuad(2, 12, {0, 0, 255, 255}, "Q2 Blue");
    checkQuad(12, 12, {255, 255, 0, 255}, "Q3 Yellow");

    if (validation) {
        const auto errs = take(dev->validationErrorCount(), "validationErrorCount", t);
        std::cout << "  [D3D12/" << adapter.name << "] validationErrorCount=" << errs << "\n";
        check(errs == 0, "D3D12 validationErrorCount must be 0", t);
    }
    std::cout << "  [D3D12/" << adapter.name << "] 0.5.0 dynamic offset & freeze suite PASS\n";
    ++t.adapters;
}

void runVulkanDynamicOffsetSuite(const gfx::AdapterInfo& adapter, bool validation, Totals& t) {
    gfx::DeviceDesc desc{};
    desc.backend = gfx::Backend::Vulkan;
    desc.validation = validation;
    desc.adapter = adapter.id;
    desc.allowConcurrentResourceCreation = true;
    auto dev = take(gfx::createDevice(desc), "createDevice(Vulkan)", t);

    // Reuse verified SPIR-V binding fixture with entry[2] (Vertex CBV) marked dynamicOffset = true.
    auto pdesc = bindingTest::pipeline(true, false, gfx::Format::RGBA8UNorm);
    pdesc.bindingLayout.entries[2].dynamicOffset = true;

    auto pso = take(dev->createGraphicsPipeline(pdesc), "createGraphicsPipeline(Vulkan dynamicOffset)", t);
    auto cmd = take(dev->createCommandList(), "create cmd", t);

    // Create two 4x4 RGBA8 textures: left 2 columns = Red (255,0,0), right 2 columns = Green (0,255,0).
    auto makeSplitTex = [&]() {
        auto tex = take(dev->createTexture({4, 4, gfx::Format::RGBA8UNorm, false}), "create sampled tex", t);
        const auto fp = tex->footprint();
        std::vector<std::byte> data(static_cast<std::size_t>(fp.size), std::byte{0});
        for (std::uint32_t y = 0; y < 4; ++y) {
            for (std::uint32_t x = 0; x < 4; ++x) {
                const std::size_t o = static_cast<std::size_t>(y) * fp.rowPitch + x * 4u;
                data[o + 0] = std::byte{x < 2 ? 255u : 0u};
                data[o + 1] = std::byte{x >= 2 ? 255u : 0u};
                data[o + 2] = std::byte{0};
                data[o + 3] = std::byte{255};
            }
        }
        auto up = take(dev->createBuffer({fp.size, gfx::Memory::Upload}), "tex upload", t);
        take(up->write(0, data), "write tex", t);
        take(cmd->transition(tex, gfx::ResourceState::CopyDestination), "tex -> dst", t);
        take(cmd->copyBufferToTexture(up, tex), "copyBufToTex", t);
        take(cmd->transition(tex, gfx::ResourceState::ShaderRead), "tex -> SRV", t);
        return tex;
    };

    auto rt = take(dev->createTexture({16, 16, gfx::Format::RGBA8UNorm, true}), "create RT", t);
    const auto fp = rt->footprint();
    auto rb = take(dev->createBuffer({fp.size, gfx::Memory::Readback}), "create readback", t);

    auto w0 = take(dev->createBuffer({512, gfx::Memory::Upload}), "create w0", t);
    auto w1 = take(dev->createBuffer({512, gfx::Memory::Upload}), "create w1", t);
    std::vector<std::byte> wBytes(512, std::byte{0});
    const float wVals[8]{0.5f, 0.5f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    std::memcpy(wBytes.data(), wVals, sizeof(wVals));
    take(w0->write(0, wBytes), "write w0", t);
    take(w1->write(0, wBytes), "write w1", t);

    // Dynamic UV transform buffer (1024B):
    // slot 0 (offset 0):   scale=(0,0), bias=(0.125,0.5) -> samples Red texels (x=0)
    // slot 1 (offset 256): scale=(0,0), bias=(0.875,0.5) -> samples Green texels (x=3)
    auto tr = take(dev->createBuffer({1024, gfx::Memory::Upload}), "create dyn transform CBV", t);
    std::vector<std::byte> trBytes(1024, std::byte{0});
    const float slot0[4]{0.0f, 0.0f, 0.125f, 0.5f};
    const float slot1[4]{0.0f, 0.0f, 0.875f, 0.5f};
    std::memcpy(trBytes.data() + 0u, slot0, sizeof(slot0));
    std::memcpy(trBytes.data() + 256u, slot1, sizeof(slot1));
    take(tr->write(0, trBytes), "write dyn transform CBV", t);

    take(cmd->begin(), "begin", t);
    auto texA = makeSplitTex();
    auto texB = makeSplitTex();
    take(cmd->transition(w0, gfx::ResourceState::ConstantBuffer), "w0 -> CBV", t);
    take(cmd->transition(w1, gfx::ResourceState::ConstantBuffer), "w1 -> CBV", t);
    take(cmd->transition(tr, gfx::ResourceState::ConstantBuffer), "tr -> CBV", t);
    take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "rt -> RT", t);

    gfx::RenderPassDesc rp{};
    gfx::ColorAttachment ca{};
    ca.texture = rt;
    ca.load = gfx::LoadOp::Clear;
    ca.store = gfx::StoreOp::Store;
    ca.clear = {0.0f, 0.0f, 1.0f, 1.0f}; // Clear Blue
    rp.colors.push_back(ca);
    take(cmd->beginRenderPass(rp), "beginRenderPass", t);
    take(cmd->setPipeline(pso), "setPipeline", t);

    gfx::ResourceBindings rbSet{};
    rbSet.textures.push_back({0, 0, texA});
    rbSet.textures.push_back({0, 1, texB});
    rbSet.constants.push_back({1, 0, w0, 0, 256});
    rbSet.constants.push_back({1, 1, w1, 0, 256});
    rbSet.constants.push_back({2, 0, tr, 0, 256}); // Dynamic CBV base=0, size=256
    take(cmd->bindResources(rbSet), "bindResources once", t);

    // Rejection checks.
    const std::array<std::uint32_t, 1> badAlign{128u};
    expectError(cmd->setDynamicOffsets(badAlign), gfx::ErrorCode::InvalidArgument, "Vulkan misaligned dynamic offset", t);
    const std::array<std::uint32_t, 1> badRange{1024u};
    expectError(cmd->setDynamicOffsets(badRange), gfx::ErrorCode::InvalidArgument, "Vulkan out-of-bounds dynamic offset", t);

    // Left half: dynamic offset 0 -> off-screen triangle -> stays Clear Blue (0,0,255).
    const std::array<std::uint32_t, 1> off0{0u};
    take(cmd->setDynamicOffsets(off0), "setDynamicOffsets(0)", t);
    take(cmd->setViewport({0.0f, 0.0f, 8.0f, 16.0f, 0.0f, 1.0f}), "left VP", t);
    take(cmd->draw(3), "draw left (off-screen)", t);

    // Right half: dynamic offset 256 -> covers center -> drawn with sampled colors (non-blue!).
    const std::array<std::uint32_t, 1> off1{256u};
    take(cmd->setDynamicOffsets(off1), "setDynamicOffsets(256)", t);
    take(cmd->setViewport({8.0f, 0.0f, 8.0f, 16.0f, 0.0f, 1.0f}), "right VP", t);
    take(cmd->draw(3), "draw right (on-screen)", t);

    take(cmd->endRenderPass(), "endRenderPass", t);
    take(cmd->transition(rt, gfx::ResourceState::CopySource), "rt -> CopySrc", t);
    take(cmd->copyTextureToBuffer(rt, rb), "copyTexToBuf", t);
    take(cmd->end(), "end", t);

    auto f = take(dev->queue().submit(*cmd), "submit", t);
    take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait", t);

    std::vector<std::byte> px(static_cast<std::size_t>(fp.size));
    take(rb->readInto(0, std::span<std::byte>(px)), "readInto", t);

    // Left half center (4,8) must be Red-dominant (sampled via dynamic offset 0).
    const std::size_t leftOff = 8u * fp.rowPitch + 4u * 4u;
    const auto lR = std::to_integer<std::uint8_t>(px[leftOff + 0]);
    const auto lG = std::to_integer<std::uint8_t>(px[leftOff + 1]);
    check(lR > 200 && lG < 20, "left half must sample Red via dynamic offset 0", t);

    // Right half center (12,8) must be Green-dominant (sampled via dynamic offset 256).
    const std::size_t rightOff = 8u * fp.rowPitch + 12u * 4u;
    const auto rR = std::to_integer<std::uint8_t>(px[rightOff + 0]);
    const auto rG = std::to_integer<std::uint8_t>(px[rightOff + 1]);
    check(rG > 200 && rR < 20, "right half must sample Green via dynamic offset 256", t);

    if (validation) {
        const auto errs = take(dev->validationErrorCount(), "validationErrorCount", t);
        std::cout << "  [Vulkan/" << adapter.name << "] validationErrorCount=" << errs << "\n";
        check(errs == 0, "Vulkan validationErrorCount must be 0", t);
    }
    std::cout << "  [Vulkan/" << adapter.name << "] 0.5.0 dynamic offset & freeze suite PASS\n";
    ++t.adapters;
}

} // namespace

int main(int argc, char** argv) {
    gfx::Backend backend = gfx::Backend::D3D12;
    bool validation = false;
    bool warp = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--vulkan") backend = gfx::Backend::Vulkan;
        else if (arg == "--d3d12") backend = gfx::Backend::D3D12;
        else if (arg == "--validation") validation = true;
        else if (arg == "--warp") warp = true;
    }

    Totals totals{};
    try {
        runCpuContracts(totals);
        if (!gfx::backendCompiled(backend)) {
            std::cout << "SKIP: backend not compiled\n";
            return 77;
        }
        auto adapters = take(gfx::enumerateAdapters(backend), "enumerateAdapters", totals);
        int ran = 0;
        for (const auto& a : adapters) {
            if (warp) {
                if (!a.softwareAdapter) continue;
            } else {
                if (a.softwareAdapter) continue;
            }
            if (backend == gfx::Backend::D3D12) {
                runD3D12DynamicOffsetSuite(a, validation, warp, totals);
            } else {
                runVulkanDynamicOffsetSuite(a, validation, totals);
            }
            ++ran;
        }
        if (ran == 0) {
            std::cout << "SKIP: no matching adapter\n";
            return 77;
        }
        std::cout << "PASS gfx_api_freeze_050_tests: adapters=" << totals.adapters
                  << " assertions=" << totals.assertions
                  << " rejections=" << totals.rejections << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL gfx_api_freeze_050_tests: " << e.what() << "\n";
        return 1;
    }
}
