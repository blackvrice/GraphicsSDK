# GraphicsSDK 공개 API 계약 및 `1.0` Freeze 초안 (`0.5.0-freeze-draft`)

작성일: 2026-12-03. 이 문서는 정식 `1.0.0` 출시 전 마지막 공개 API 확정 단계(`0.5.0`)에서 `include/graphics/` 13개 공개 헤더의 안정성 경계, 에러·스레드·바인딩·수명 계약 및 CMake 소비 계약을 고정한다.

## 1. 공개 헤더 구조 (13개 헤더 · 표준 C++23 전용)

`include/graphics/`의 모든 공개 헤더는 표준 C++23 타입만 노출하며, OS·D3D12·Vulkan·Metal 네이티브 헤더나 타입을 절대 포함하지 않는다.

| 헤더 | 역할 | Freeze 상태 |
| --- | --- | --- |
| [`Graphics.hpp`](../include/graphics/Graphics.hpp) | 통합 진입 헤더 | Frozen Draft |
| [`Backend.hpp`](../include/graphics/Backend.hpp) | `GFX_VERSION_MAJOR/MINOR/PATCH`, `GFX_API_FREEZE_STAGE`, `backendCompiled`, `enumerateAdapters`, `buildFingerprint` | Frozen Draft |
| [`Types.hpp`](../include/graphics/Types.hpp) | `Format`(HDR/G-Buffer/Depth-Stencil/BC/ETC2/ASTC/Planar), `ResourceState`, `DeviceDesc`, `DeviceCaps`, `FormatSupport`, `MemoryBudget`, `TextureToTextureCopyRegion` | Frozen Draft |
| [`Error.hpp`](../include/graphics/Error.hpp) | `ErrorCode`, `Error`, `Result<T>` (`std::expected<T, Error>`) | Frozen Draft |
| [`Resources.hpp`](../include/graphics/Resources.hpp) | `Buffer` (`write`/`read`/`readInto`), `Texture`, `TextureView`, `MemoryHeap`, `TimelineFence` | Frozen Draft |
| [`Bindings.hpp`](../include/graphics/Bindings.hpp) | `BindingLayout`, `BindingLayoutEntry` (`space`, `dynamicOffset`), `StaticSampler` (Aniso/Compare/LOD), `PushConstantRange` (최대 128B), `ResourceBindings` | Frozen Draft |
| [`Shader.hpp`](../include/graphics/Shader.hpp) | `ShaderBinary`, `ShaderFormat` (`DXBC`/`DXIL`/`SPIRV`/`MSL`), `compileHlsl`, `compileHlslDxil`, `reflectSpirv` | Frozen Draft |
| [`Pipeline.hpp`](../include/graphics/Pipeline.hpp) | `VertexFormat`, `RasterizerState`, `BlendState`(MRT 독립 블렌딩), `PrimitiveTopology`, `GraphicsPipelineDesc`, `ComputePipelineDesc`, `Pipeline` | Frozen Draft |
| [`RenderPass.hpp`](../include/graphics/RenderPass.hpp) | `LoadOp`, `StoreOp`, `StencilState`, `DepthState`, `ColorAttachment`, `DepthAttachment`, `RenderPassDesc` | Frozen Draft |
| [`CommandList.hpp`](../include/graphics/CommandList.hpp) | `CommandList` (`setPushConstants`, `setDynamicOffsets`, `setStencilReference`, `copyTextureToTexture`, `drawIndirectCount`, `dispatch`, `uavBarrier`, Timestamp Scopes) | Frozen Draft |
| [`CommandQueue.hpp`](../include/graphics/CommandQueue.hpp) | `CommandQueue` (`submit`, `wait`, `idle`, `submitWithTimeline`), `CommandPool` (`reset`, `bindRecordingThread`) | Frozen Draft |
| [`SwapChain.hpp`](../include/graphics/SwapChain.hpp) | `SurfaceDesc`, `SwapChainDesc`, `SwapChain` (`acquire`, `present`, `resize`, `setDirtyRects`) | Frozen Draft |
| [`Device.hpp`](../include/graphics/Device.hpp) | `Device`, `TransientResourcePool`, `RenderGraph`, `ShaderVariantCache`, `createDevice` | Frozen Draft |

## 2. 에러 계약 (`Result<T>` & `ErrorCode`)

- 모든 실패 가능한 SDK 연산은 `gfx::Result<T>`로 결과를 반환한다. 실패를 성공·0·빈 벡터로 은닉하지 않는다.
- 미지원 기능·포맷·확장은 반드시 `ErrorCode::Unsupported`로 명시적 거부한다.
- 거부된 명령은 직전까지 수락된 기록·바인딩·뷰포트·오프셋 상태를 오염시키지 않는다(원자적 거부).
- 장치 손실(`ErrorCode::DeviceLost`) 시 기존 세대의 모든 핸들은 비활성화되며 `Device::recover()`로만 새 세대를 생성할 수 있다.

## 3. 스레드 모델 계약

1. **기본 계약 (`allowConcurrentResourceCreation == false`)**: 모든 `Device`, `CommandQueue`, `CommandList`, `SwapChain` 호출은 장치를 생성한 스레드(creating thread)에서 수행해야 하며, 타 스레드 호출은 `ErrorCode::InvalidState`로 거부된다.
2. **병렬 명령 기록 (`CommandPool::bindRecordingThread()`)**: 생성 스레드에서 `Device::createCommandPool()`로 생성한 풀을 워커 스레드에 바인딩해 다중 스레드에서 동시에 `CommandList`를 기록하고, 메인 스레드에서 일괄 `submit`할 수 있다.
3. **Opt-in 동시 리소스·파이프라인 생성 (`DeviceDesc::allowConcurrentResourceCreation = true`)**: 워커 스레드에서 `createBuffer`, `createTexture`, `createGraphicsPipeline`, `createComputePipeline`을 안전하게 동시 호출할 수 있다.

## 4. 바인딩·동적 오프셋·Push Constants 계약

- **Push Constants**: `PushConstantRange::size`는 4바이트 배수이며 최대 128바이트. `CommandList::setPushConstants`로 디스크립터 할당 없이 즉시 갱신한다.
- **Dynamic Buffer Offsets**: `BindingLayoutEntry::dynamicOffset = true`는 `ConstantBuffer` / `StorageBuffer` (`count == 1`)에서 허용된다. `bindResources()` / `bindComputeResources()` 이후 `CommandList::setDynamicOffsets()`로 256바이트 정렬 동적 오프셋을 디스크립터 재할당 없이 즉시 갱신한다(D3D12 Root CBV/UAV, Vulkan `VK_DESCRIPTOR_TYPE_*_DYNAMIC`).
- **StaticSampler**: `maxAnisotropy` (`1..16`), `SamplerMipFilter`, `SamplerAddress::{Clamp, Repeat, Mirror, Border}`, `SamplerCompareOp`를 지원한다.

## 5. CMake 소비 및 버전 호환성 정책

- 외부 소비자는 `find_package(GraphicsSDK REQUIRED)` 후 `target_link_libraries(app PRIVATE GraphicsSDK::Core)`로 링크한다.
- `0.5.0-freeze-draft` 이후부터 `1.0.0`까지는 **하위 호환을 깨뜨리는 공개 API 변경(Breaking Change)을 금지**하고, 기능 추가는 기본값을 가진 확장 필드 또는 기본 구현이 있는 가상 메서드로만 허용한다.
- 정식 `1.0.0` 승격 시 `CMakeLists.txt` `VERSION`과 `gfx::version`을 `1.0.0`으로 일괄 승격한다.
