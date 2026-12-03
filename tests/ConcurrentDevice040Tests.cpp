#include <graphics/Graphics.hpp>
#include "fixtures/SpirvFixtures.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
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

template <std::size_t N>
gfx::ShaderBinary spirv(gfx::ShaderStage stage, const std::array<std::uint32_t, N>& words) {
    gfx::ShaderBinary bin{};
    bin.format = gfx::ShaderFormat::SPIRV;
    bin.stage = stage;
    bin.bytes.resize(N * sizeof(std::uint32_t));
    std::memcpy(bin.bytes.data(), words.data(), bin.bytes.size());
    return bin;
}

void runSuiteOnAdapter(gfx::Backend backend, const gfx::AdapterInfo& adapter, bool validation, bool warp, Totals& totals) {
    // 1. Default contract: worker thread creation must be rejected when allowConcurrentResourceCreation = false.
    {
        gfx::DeviceDesc desc{};
        desc.backend = backend;
        desc.validation = validation;
        desc.softwareAdapter = warp;
        desc.adapter = adapter.id;
        desc.allowConcurrentResourceCreation = false;
        auto dev = take(gfx::createDevice(desc), "createDevice(default)", totals);

        bool bufRejected = false;
        bool texRejected = false;
        std::thread worker([&] {
            auto b = dev->createBuffer({64, gfx::Memory::Device});
            bufRejected = !b && b.error().code == gfx::ErrorCode::InvalidState;
            auto tx = dev->createTexture({8, 8, gfx::Format::RGBA8UNorm, true});
            texRejected = !tx && tx.error().code == gfx::ErrorCode::InvalidState;
        });
        worker.join();
        check(bufRejected, "default Device must reject worker createBuffer", totals);
        check(texRejected, "default Device must reject worker createTexture", totals);
        totals.rejections += 2;
    }

    // 2. Opt-in thread-safe Device: 4 worker threads create resources/pipelines concurrently.
    {
        gfx::DeviceDesc desc{};
        desc.backend = backend;
        desc.validation = validation;
        desc.softwareAdapter = warp;
        desc.adapter = adapter.id;
        desc.allowConcurrentResourceCreation = true;
        auto dev = take(gfx::createDevice(desc), "createDevice(concurrent)", totals);

        gfx::ShaderBinary vs{};
        gfx::ShaderBinary ps{};
        if (backend == gfx::Backend::D3D12) {
            constexpr const char* kVs = R"(
                struct Out { float4 pos : SV_POSITION; };
                Out main(uint id : SV_VertexID) {
                    float2 p[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
                    Out o; o.pos = float4(p[id], 0, 1); return o;
                }
            )";
            constexpr const char* kPs = R"(
                float4 main() : SV_TARGET { return float4(0.0, 1.0, 0.0, 1.0); }
            )";
            vs = take(gfx::compileHlsl(kVs, "main", gfx::ShaderStage::Vertex), "compileHlsl VS", totals);
            ps = take(gfx::compileHlsl(kPs, "main", gfx::ShaderStage::Fragment), "compileHlsl PS", totals);
        } else {
            vs = spirv(gfx::ShaderStage::Vertex, fixtures::fullscreen);
            ps = spirv(gfx::ShaderStage::Fragment, fixtures::green);
        }

        constexpr int kWorkers = 4;
        struct WorkerResult {
            gfx::BufferPtr upload;
            gfx::BufferPtr deviceBuf;
            gfx::BufferPtr readback;
            gfx::TexturePtr rt;
            gfx::PipelinePtr pso;
            std::string error;
        };
        std::array<WorkerResult, kWorkers> results{};
        std::vector<std::thread> threads;
        threads.reserve(kWorkers);

        for (int i = 0; i < kWorkers; ++i) {
            threads.emplace_back([&, i] {
                try {
                    auto u = dev->createBuffer({256, gfx::Memory::Upload});
                    if (!u) { results[i].error = "upload: " + u.error().message; return; }
                    auto d = dev->createBuffer({256, gfx::Memory::Device});
                    if (!d) { results[i].error = "device: " + d.error().message; return; }
                    auto r = dev->createBuffer({256, gfx::Memory::Readback});
                    if (!r) { results[i].error = "readback: " + r.error().message; return; }
                    auto tx = dev->createTexture({16, 16, gfx::Format::RGBA8UNorm, true});
                    if (!tx) { results[i].error = "texture: " + tx.error().message; return; }
                    gfx::GraphicsPipelineDesc pdesc{};
                    pdesc.vertex = vs;
                    pdesc.fragment = ps;
                    pdesc.colorFormat = gfx::Format::RGBA8UNorm;
                    auto p = dev->createGraphicsPipeline(pdesc);
                    if (!p) { results[i].error = "pipeline: " + p.error().message; return; }

                    results[i].upload = std::move(*u);
                    results[i].deviceBuf = std::move(*d);
                    results[i].readback = std::move(*r);
                    results[i].rt = std::move(*tx);
                    results[i].pso = std::move(*p);
                } catch (const std::exception& e) {
                    results[i].error = e.what();
                }
            });
        }
        for (auto& th : threads) th.join();

        for (int i = 0; i < kWorkers; ++i) {
            check(results[i].error.empty(), "worker[" + std::to_string(i) + "] failed: " + results[i].error, totals);
            check(results[i].upload && results[i].deviceBuf && results[i].readback &&
                  results[i].rt && results[i].pso, "worker outputs non-null", totals);
        }

        // Record copies and draws on the creating thread using worker-created resources/pipelines.
        auto cmd = take(dev->createCommandList(), "create cmd", totals);
        for (int i = 0; i < kWorkers; ++i) {
            std::array<std::byte, 256> pattern{};
            std::memset(pattern.data(), 0x30 + i * 17, pattern.size());
            take(results[i].upload->write(0, pattern), "upload write", totals);

            take(cmd->begin(), "begin", totals);
            take(cmd->transition(results[i].deviceBuf, gfx::ResourceState::CopyDestination), "dev -> dst", totals);
            take(cmd->copyBuffer(results[i].upload, results[i].deviceBuf, 256), "copy up->dev", totals);
            take(cmd->transition(results[i].deviceBuf, gfx::ResourceState::CopySource), "dev -> src", totals);
            take(cmd->copyBuffer(results[i].deviceBuf, results[i].readback, 256), "copy dev->rb", totals);

            take(cmd->transition(results[i].rt, gfx::ResourceState::RenderTarget), "rt -> RT", totals);
            gfx::RenderPassDesc rp{};
            gfx::ColorAttachment ca{};
            ca.texture = results[i].rt;
            ca.load = gfx::LoadOp::Clear;
            ca.store = gfx::StoreOp::Store;
            ca.clear = {0.2f * float(i + 1), 0.1f * float(i + 1), 0.5f, 1.0f};
            rp.colors.push_back(ca);
            take(cmd->beginRenderPass(rp), "beginRenderPass", totals);
            take(cmd->setPipeline(results[i].pso), "setPipeline", totals);
            take(cmd->draw(3), "draw(3)", totals);
            take(cmd->endRenderPass(), "endRenderPass", totals);
            take(cmd->end(), "end", totals);

            auto f = take(dev->queue().submit(*cmd), "submit", totals);
            take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "wait", totals);

            std::array<std::byte, 256> got{};
            take(results[i].readback->readInto(0, got), "readInto", totals);
            check(got == pattern, "worker buffer roundtrip byte mismatch", totals);
        }

        // 3. Repeated submit/render-pass stress verifying Vulkan pool & RenderPass cache reuse.
        auto rt = take(dev->createTexture({16, 16, gfx::Format::RGBA8UNorm, true}), "pool test rt", totals);
        const auto fp = rt->footprint();
        auto rb = take(dev->createBuffer({fp.size, gfx::Memory::Readback}), "pool test rb", totals);
        std::vector<std::byte> px(static_cast<std::size_t>(fp.size));

        for (int iter = 0; iter < 32; ++iter) {
            const float rVal = static_cast<float>((iter * 7) % 256) / 255.0f;
            const std::uint8_t expectedR = static_cast<std::uint8_t>((iter * 7) % 256);

            take(cmd->begin(), "pool begin", totals);
            take(cmd->transition(rt, gfx::ResourceState::RenderTarget), "rt -> RT", totals);
            gfx::RenderPassDesc rp{};
            gfx::ColorAttachment ca{};
            ca.texture = rt;
            ca.load = gfx::LoadOp::Clear;
            ca.store = gfx::StoreOp::Store;
            ca.clear = {rVal, 0.5f, 0.25f, 1.0f};
            rp.colors.push_back(ca);
            take(cmd->beginRenderPass(rp), "pool beginRenderPass", totals);
            take(cmd->endRenderPass(), "pool endRenderPass", totals);
            take(cmd->transition(rt, gfx::ResourceState::CopySource), "rt -> CopySrc", totals);
            take(cmd->copyTextureToBuffer(rt, rb), "pool copyTexToBuf", totals);
            take(cmd->end(), "pool end", totals);

            auto f = take(dev->queue().submit(*cmd), "pool submit", totals);
            take(dev->queue().wait(f, std::chrono::milliseconds(5000)), "pool wait", totals);
            take(rb->readInto(0, std::span<std::byte>(px)), "pool readInto", totals);

            const auto gotR = std::to_integer<std::uint8_t>(px[0]);
            const auto gotG = std::to_integer<std::uint8_t>(px[1]);
            const auto gotB = std::to_integer<std::uint8_t>(px[2]);
            const auto gotA = std::to_integer<std::uint8_t>(px[3]);
            check(std::abs(int(gotR) - int(expectedR)) <= 1 &&
                  std::abs(int(gotG) - 128) <= 1 &&
                  std::abs(int(gotB) - 64) <= 1 &&
                  gotA == 255, "pool/cache iteration pixel mismatch", totals);
        }

        if (validation) {
            const auto errs = take(dev->validationErrorCount(), "validationErrorCount", totals);
            std::cout << "  [" << (backend == gfx::Backend::D3D12 ? "D3D12" : "Vulkan")
                      << "/" << adapter.name << "] validationErrorCount=" << errs << "\n";
            check(errs == 0, "validationErrorCount must be 0", totals);
        }
        std::cout << "  [" << (backend == gfx::Backend::D3D12 ? "D3D12" : "Vulkan")
                  << "/" << adapter.name << "] 0.4.0 concurrent device & pooling suite PASS\n";
    }
    ++totals.adapters;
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
            runSuiteOnAdapter(backend, a, validation, warp, totals);
            ++ran;
        }
        if (ran == 0) {
            std::cout << "SKIP: no matching adapter\n";
            return 77;
        }
        std::cout << "PASS gfx_concurrent_device_040_tests: adapters=" << totals.adapters
                  << " assertions=" << totals.assertions
                  << " rejections=" << totals.rejections << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL gfx_concurrent_device_040_tests: " << e.what() << "\n";
        return 1;
    }
}
