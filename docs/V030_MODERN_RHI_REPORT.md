# `0.3.0` 마일스톤 보고서: 모던 RHI 핵심 기능 (`P9-SHD-05`)

작성일: 2026-12-03. 정식 `1.0.0` 로드맵의 두 번째 마일스톤(`0.3.0`)으로, 모던 3D/GPU-Driven 렌더링에 필수적인 Push Constants(128B), 확장 StaticSampler(비등방성/비교 샘플러/Mirror/Border), HDR·G-Buffer·정수 포맷 7종, 압축/정수 VertexFormat 7종, GPU-to-GPU 텍스처 복사(`copyTextureToTexture`), 제로 할당 버퍼 읽기(`Buffer::readInto`), GPU 카운트 기반 간접 드로우(`drawIndirectCount` / `drawIndexedIndirectCount`)를 공개 API와 D3D12/Vulkan/Metal 백엔드에 구현하고 Windows 2GPU에서 검증했다.

## 공개 API 확장 (기존 13개 헤더 구성 및 하위 호환 유지)

- [`include/graphics/Bindings.hpp`](../include/graphics/Bindings.hpp)
  - `PushConstantRange` (`stages`, `offset`, `size`, 최대 128바이트·4바이트 정렬·단일 범위 계약) 및 `BindingLayout::pushConstants`
  - `SamplerMipFilter` (`Nearest`, `Linear`), `SamplerAddress::{Mirror, Border}`, `SamplerBorderColor` (`TransparentBlack`, `OpaqueBlack`, `OpaqueWhite`), `SamplerCompareOp` (`None` ~ `Always`)
  - `StaticSampler` 확장: `mipFilter`, `addressW`, `maxAnisotropy` (`1..16`), `mipLodBias`, `minLod`, `maxLod`, `borderColor`, `compareOp` (기존 기본값과 100% 하위 호환)
- [`include/graphics/Types.hpp`](../include/graphics/Types.hpp)
  - 신규 `Format` 7종: `R16Float`, `RG16Float`, `R32Float`, `RG32Float`, `RGBA32Float`, `R11G11B10Float`, `R32UInt`
  - `TextureToTextureCopyRegion` (`srcMipLevel`, `srcArrayLayer`, `srcOffset`, `dstMipLevel`, `dstArrayLayer`, `dstOffset`, `width`, `height`)
- [`include/graphics/Pipeline.hpp`](../include/graphics/Pipeline.hpp)
  - 신규 `VertexFormat` 7종: `Float16x2`, `Float16x4`, `SInt`, `UInt`, `SNorm8x4`, `UNorm16x2`, `UNorm16x4`
- [`include/graphics/Resources.hpp`](../include/graphics/Resources.hpp)
  - `Buffer::readInto(std::size_t offset, std::span<std::byte> destination)` (힙 할당 없는 재사용 readback)
- [`include/graphics/CommandList.hpp`](../include/graphics/CommandList.hpp)
  - `CommandList::copyTextureToTexture(const Texture&, const Texture&, const TextureToTextureCopyRegion&)`
  - `CommandList::setPushConstants(ShaderStage stages, std::uint32_t offset, std::span<const std::byte> data)`
  - `CommandList::drawIndirectCount(const Buffer&, std::uint64_t, const Buffer&, std::uint64_t, std::uint32_t, std::uint32_t)`
  - `CommandList::drawIndexedIndirectCount(const Buffer&, std::uint64_t, const Buffer&, std::uint64_t, std::uint32_t, std::uint32_t)`

## 백엔드 구현 요약

- **Foundation 검증** ([`src/foundation/Bindings.cpp`](../src/foundation/Bindings.cpp), [`src/foundation/VertexInput.cpp`](../src/foundation/VertexInput.cpp), [`src/foundation/RenderPass.cpp`](../src/foundation/RenderPass.cpp)): `PushConstantRange` 크기/정렬/단계 검증, `StaticSampler` 비등방성·LOD·비교 연산 검증, 신규 `Format` 7종 블록 크기 및 `VertexFormat` 7종 바이트 크기/정렬 검증.
- **D3D12** ([`src/backends/d3d12/D3D12.cpp`](../src/backends/d3d12/D3D12.cpp)): 7종 `DXGI_FORMAT` 및 `VertexFormat` 매핑, `makeD3D12StaticSampler`(anisotropic/comparison/border/LOD), Graphics/Compute `D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS` 및 reflection 정합, `R32UInt` 픽셀 출력 `D3D_REGISTER_COMPONENT_UINT32` 지원, `setPushConstants`(`SetGraphicsRoot32BitConstants`/`SetComputeRoot32BitConstants`), `DXBuffer::readInto`, `copyTextureToTexture`(`CopyTextureRegion`), `drawIndirectCount` / `drawIndexedIndirectCount`(`ExecuteIndirect` count buffer).
- **Vulkan** ([`src/backends/vulkan/Vulkan.cpp`](../src/backends/vulkan/Vulkan.cpp)): 7종 `VkFormat` 및 `VertexFormat` 매핑, `samplerAnisotropy` device feature 및 `VK_KHR_draw_indirect_count` 확장 활성화, `makeVkSamplerInfo`(anisotropy/compare/border/LOD), Graphics/Compute `VkPushConstantRange` 및 `vkCmdPushConstants`, `VulkanBuffer::readInto`, `copyTextureToTexture`(`vkCmdCopyImage` + 레이아웃/배리어 전이), `drawIndirectCount` / `drawIndexedIndirectCount`(`vkCmdDrawIndirectCountKHR` / `vkCmdDrawIndexedIndirectCountKHR`).
- **Metal** ([`src/backends/metal/Metal.cpp`](../src/backends/metal/Metal.cpp), [`src/backends/metal/MetalGraphics.hpp`](../src/backends/metal/MetalGraphics.hpp)): 신규 `Format` 7종(`MTLPixelFormat*`) 및 `VertexFormat` 7종(`MTLVertexFormat*`/`MTLDataType*`) 매핑 반영 (macOS 실기·CI 런타임 검증은 `P9-SHD-06`으로 분리).

## 실제 검증 결과 (Windows x64 · MSVC 19.44 · Release)

대상 물리 GPU: **NVIDIA GeForce GTX 1660 SUPER**, **Intel(R) UHD Graphics 770**, **Microsoft Basic Render Driver (WARP)**.

| 테스트 | 백엔드 / 환경 | 결과 | 세부 지표 |
| --- | --- | --- | --- |
| `modern_rhi_030_d3d12` | D3D12 2GPU | PASS | `adapters=2`, `assertions=277`, `rejections=7` |
| `modern_rhi_030_d3d12_validation` | D3D12 2GPU + GBV | PASS | `validationErrorCount=0`, `assertions=281`, `rejections=7` |
| `modern_rhi_030_warp` | D3D12 WARP | PASS | `adapters=1`, `assertions=141`, `rejections=7` |
| `modern_rhi_030_vulkan` | Vulkan 2GPU | PASS | `adapters=2`, `assertions=271`, `rejections=7` |
| `modern_rhi_030_vulkan_validation` | Vulkan 2GPU + 고정 VVL 1.3.290 | PASS | `validationErrorCount=0`, `assertions=275`, `rejections=7` |
| `windows-release` 전체 회귀 CTest (`memory_reclamation_{gpu,validation}` 제외) | CPU / D3D12 2GPU / GBV / WARP | PASS | **129/129 (100%) 통과** (`113.85s`) |

검증 항목:
- Graphics & Compute Push Constants (16B~128B 업데이트, 부분 오프셋 갱신, 잘못된 오프셋/정렬/초과 크기 거부 7종)
- 확장 `StaticSampler` (`maxAnisotropy=8`, `SamplerMipFilter::Linear`, `SamplerAddress::Mirror/Border`, `SamplerCompareOp::LessEqual`)
- HDR/G-Buffer/정수 포맷 7종(`R16Float`, `RG16Float`, `R32Float`, `RG32Float`, `RGBA32Float`, `R11G11B10Float`, `R32UInt`) 생성·렌더링·readback 검증
- 신규 `VertexFormat` 7종(`Float16x2/4`, `SInt`, `UInt`, `SNorm8x4`, `UNorm16x2/4`) 패킹 정점 렌더링 검증
- `copyTextureToTexture` 부분 영역 복사 및 `Buffer::readInto` 제로 할당 readback 픽셀·바이트 일치
- `drawIndirectCount` / `drawIndexedIndirectCount` GPU 카운트 버퍼 기반 드로우 및 D3D12/Vulkan 결과 일치
