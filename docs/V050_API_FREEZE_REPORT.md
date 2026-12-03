# `0.5.0` 마일스톤 보고서: Dynamic Buffer Offset & `1.0` API Freeze 초안 (`P9-SHD-07`)

작성일: 2026-12-03. 정식 `1.0.0` 로드맵의 마지막 Breaking-Change 허용 마일스톤(`0.5.0`)으로, 디스크립터 재할당 없는 **Dynamic Constant/Storage Buffer Offset**(`BindingLayoutEntry::dynamicOffset` + `CommandList::setDynamicOffsets`)을 공개 API와 D3D12/Vulkan 백엔드에 구현하고, `1.0` API Freeze 초안 문서([`docs/PUBLIC_API.md`](PUBLIC_API.md))와 공개 버전 매크로(`GFX_VERSION_MAJOR/MINOR/PATCH`, `GFX_API_FREEZE_STAGE`)를 확정했다.

## 공개 API 확정 및 확장 (13개 공개 헤더 구조 고정)

- [`include/graphics/Bindings.hpp`](../include/graphics/Bindings.hpp) & [`src/foundation/Bindings.cpp`](../src/foundation/Bindings.cpp)
  - `BindingLayoutEntry::dynamicOffset` (`bool`, 기본값 `false`): `ConstantBuffer` / `StorageBuffer` (`count == 1`)에서만 허용, Texture2D 및 `count > 1`은 `validateBindingLayout`에서 `InvalidArgument` 거부
- [`include/graphics/CommandList.hpp`](../include/graphics/CommandList.hpp)
  - `CommandList::setDynamicOffsets(std::span<const std::uint32_t> offsets)`: 256바이트 정렬 및 바인딩된 버퍼 범위(`baseOffset + dynOffset + boundSize <= bufferSize`) 검증 후 디스크립터 재할당 없이 즉시 오프셋 갱신
- [`include/graphics/Backend.hpp`](../include/graphics/Backend.hpp)
  - `GFX_VERSION_MAJOR 0`, `GFX_VERSION_MINOR 5`, `GFX_VERSION_PATCH 0`, `GFX_API_FREEZE_STAGE "0.5.0-freeze-draft"` (기존 `gfx::version` 계약 보존)
- [`docs/PUBLIC_API.md`](PUBLIC_API.md)
  - 13개 공개 헤더 맵, `ErrorCode` 계약, 3계층 스레드 모델(`creating-thread` / `CommandPool::bindRecordingThread` / `DeviceDesc::allowConcurrentResourceCreation`), 바인딩·Push Constants·Dynamic Offset 계약 및 `1.0` 호환성 정책 고정

## 백엔드 구현 요약

- **D3D12** ([`src/backends/d3d12/D3D12.cpp`](../src/backends/d3d12/D3D12.cpp)): `dynamicOffset == true` 엔트리를 Root Descriptor(`D3D12_ROOT_PARAMETER_TYPE_CBV` / `UAV`)로 매핑하여 `setDynamicOffsets` 호출 시 descriptor heap 복사 없이 `SetGraphicsRootConstantBufferView` / `SetComputeRootConstantBufferView` / `SetComputeRootUnorderedAccessView`를 즉시 갱신. 다중 `space`(`register(b0, space1)`)와 `allowConcurrentResourceCreation` 워커 스레드 생성을 함께 검증.
- **Vulkan** ([`src/backends/vulkan/Vulkan.cpp`](../src/backends/vulkan/Vulkan.cpp)): `dynamicOffset == true` 엔트리를 `VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC` / `VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC`으로 매핑하여 `setDynamicOffsets` 호출 시 `VkDescriptorPool`/`VkDescriptorSet` 재할당 없이 `vkCmdBindDescriptorSets` 동적 오프셋만 즉시 갱신.

## 실제 검증 결과 (Windows x64 · MSVC 19.44 · Release)

대상 물리 GPU: **NVIDIA GeForce GTX 1660 SUPER**, **Intel(R) UHD Graphics 770**, **Microsoft Basic Render Driver (WARP)**.

| 테스트 | 백엔드 / 환경 | 결과 | 세부 지표 |
| --- | --- | --- | --- |
| `api_freeze_050_vulkan` | Vulkan 2GPU | PASS | `adapters=2`, `assertions=97`, `rejections=6` |
| `api_freeze_050_vulkan_validation` | Vulkan 2GPU + 고정 VVL 1.3.290 | PASS | `validationErrorCount=0`, `assertions=101`, `rejections=6` |
| `windows-release` 전체 회귀 CTest (`api_freeze_050_{d3d12,d3d12_validation,warp}` 포함, `memory_reclamation_{gpu,validation}` 제외) | CPU / D3D12 2GPU / GBV / WARP | PASS | **135/135 (100%) 통과** (`278.09s`) |
