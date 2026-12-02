# `0.2.0` 마일스톤 보고서: 실전 3D 파이프라인 상태 완성 (`P9-SHD-03`)

작성일: 2026-12-02. 정식 `1.0.0` 로드맵의 첫 번째 마일스톤(`0.2.0`)으로, 범용 3D 렌더링·섀도우 맵·MRT·스텐실 마스킹에 필수적인 고정 파이프라인 상태와 Depth-Stencil 포맷, RenderPass Load/Store 연산을 공개 API와 D3D12/Vulkan/Metal 백엔드에 구현하고 Windows 2GPU에서 검증했다.

## 공개 API 확장 (기존 13개 헤더 구성 및 하위 호환 유지)

- [`include/graphics/Pipeline.hpp`](../include/graphics/Pipeline.hpp)
  - `RasterizerState`: `CullMode` (`None`, `Back`, `Front`), `FrontFace` (`CounterClockwise`, `Clockwise`), `FillMode` (`Solid`, `Wireframe`), `depthBias`, `slopeScaledDepthBias`, `depthClipEnabled`
  - `BlendState` & `ColorBlendAttachment`: `BlendFactor`, `BlendOp`, `writeMask`, MRT별 독립 블렌딩(`independentBlend`) — `attachments`가 비어 있으면 기존 `alphaBlend` 하위 호환 유지
  - `PrimitiveTopology`: `TriangleList`, `TriangleStrip`, `LineList`, `LineStrip`, `PointList`
  - 검증 함수: `validateRasterizerState`, `validateBlendState`, `validatePrimitiveTopology`
- [`include/graphics/RenderPass.hpp`](../include/graphics/RenderPass.hpp) & [`include/graphics/Types.hpp`](../include/graphics/Types.hpp)
  - `StencilOp`, `StencilFaceState`, `StencilState` (`DepthState::stencil`)
  - Depth-Stencil 포맷 3종 추가: `Format::D24UNormS8UInt`, `Format::D32FloatS8UInt`, `Format::D16UNorm` + 헬퍼 `isDepthStencilFormat`, `hasStencilFormat`
  - `LoadOp::DontCare`, `StoreOp::{Store, DontCare}`, `DepthAttachment::{store, stencilLoad, stencilStore, clearStencil}`
- [`include/graphics/CommandList.hpp`](../include/graphics/CommandList.hpp)
  - `CommandList::setStencilReference(std::uint32_t reference)` (렌더 패스 시작 시 0으로 초기화)

## 백엔드 구현 요약

- **D3D12** ([`src/backends/d3d12/D3D12.cpp`](../src/backends/d3d12/D3D12.cpp)): `D3D12_RASTERIZER_DESC`, `IndependentBlendEnable` 및 MRT별 `RenderTarget[0..7]`, `D3D12_DEPTH_STENCIL_DESC` front/back stencil op, `PrimitiveTopologyType`/`IASetPrimitiveTopology`, `OMSetStencilRef`, `ClearDepthStencilView` depth+stencil 분기, `D24_UNORM_S8_UINT`/`D32_FLOAT_S8X24_UINT`/`D16_UNORM` DSV 생성 및 `psoKey` 해시 반영.
- **Vulkan** ([`src/backends/vulkan/Vulkan.cpp`](../src/backends/vulkan/Vulkan.cpp)): `fillModeNonSolid`·`independentBlend`·`depthClamp` feature 활성화 및 미지원 시 명시적 `Unsupported` 거부, negative viewport height 기준 `FrontFace` 정합 매핑, MRT별 `VkPipelineColorBlendAttachmentState`, `VK_DYNAMIC_STATE_STENCIL_REFERENCE` + `vkCmdSetStencilReference`, `VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT` 처리, `LoadOp::DontCare`/`StoreOp` 및 stencil load/store 반영.
- **Metal** ([`src/backends/metal/Metal.cpp`](../src/backends/metal/Metal.cpp)): 신규 Depth-Stencil 포맷 3종 `MTLPixelFormat` 매핑 및 `isDepthStencilFormat` 반영 (실기 검증은 `P9-SHD-04`로 분리).

## 실제 검증 결과 (Windows x64 · MSVC 19.44 · Release)

대상 물리 GPU: **NVIDIA GeForce GTX 1660 SUPER**, **Intel(R) UHD Graphics 770**, **Microsoft Basic Render Driver (WARP)**.

| 테스트 | 백엔드 / 환경 | 결과 | 세부 지표 |
| --- | --- | --- | --- |
| `pipeline_state_d3d12` | D3D12 2GPU | PASS | `adapters=2`, `assertions=391`, `rejections=9` |
| `pipeline_state_d3d12_validation` | D3D12 2GPU + GBV | PASS | `validationErrorCount=0`, `assertions=395` |
| `pipeline_state_warp` | D3D12 WARP | PASS | `adapters=1`, `assertions=204`, `rejections=8` |
| `pipeline_state_vulkan` | Vulkan 2GPU | PASS | `adapters=2`, `assertions=383`, `rejections=9` |
| `pipeline_state_vulkan_validation` | Vulkan 2GPU + 고정 VVL 1.3.290 | PASS | `validationErrorCount=0`, `assertions=387` |
| `render_pass_*` (4종) | CPU / D3D12 GPU / GBV / WARP | PASS | 4/4 통과 (`116,340 assertions, 61 full images`) |

검증 항목: `CullMode::Back/Front` × `FrontFace::CCW/CW` 4조합의 D3D12/Vulkan 픽셀 완전 일치, MRT 2타깃 독립 블렌딩(RT0 Additive + RT1 `writeMask=G`), `D24UNormS8UInt` 스텐실 마스킹(`Replace` + `Equal` + `setStencilReference`), `PrimitiveTopology::TriangleStrip` + `LoadOp::DontCare` + `FillMode::Wireframe` + `D16UNorm` 생성.
