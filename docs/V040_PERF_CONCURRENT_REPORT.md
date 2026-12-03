# `0.4.0` 마일스톤 보고서: Phase 6 격리 후보 (`P6-OPT-18~21`) · Vulkan 성능 통합 · Thread-safe `Device` (`P6-OPT-22`)

작성일: 2026-12-03. 정식 `1.0.0` 로드맵의 세 번째 마일스톤(`0.4.0`)으로, Phase 6 잔여 격리 성능 후보 4종(`P6-OPT-18~21`) 및 `RingRanges` `O(1)` 티켓 조회 최적화를 Windows 물리 2GPU(GTX 1660 SUPER + Intel UHD 770)와 고정 VVL 1.3.290에서 실측·검증하고, 검증된 풀링·캐시 최적화(`VkFence`, `VkCommandPool`, `VkQueryPool`, `VkRenderPass` 캐시)를 제품 [`src/backends/vulkan/Vulkan.cpp`](../src/backends/vulkan/Vulkan.cpp)에 통합했으며, D3D12/Vulkan 백엔드에 opt-in 워커 스레드 동시 리소스·파이프라인 생성(`DeviceDesc::allowConcurrentResourceCreation`)을 구현했다.

## 1. Phase 6 격리 성능 후보 (`P6-OPT-18~21`) 및 `RingRanges` `O(1)` 최적화

- **`RingRanges` `O(1)` 티켓 조회** ([`experiments/vulkan_upload_ring/RingRanges.hpp`](../experiments/vulkan_upload_ring/RingRanges.hpp)): `entries_`의 단조 증가 `serial`을 활용한 직접 인덱싱으로 `canWrite`/`seal`/`cancel`/`canSubmit`/`submit`의 선형 탐색 제거 (`upload_ring_ranges`: `assertions=461,773`, `stress_steps=120,000`, 경고 0 통과).
- **4종 격리 후보** ([`experiments/vulkan_opt_candidates/`](../experiments/vulkan_opt_candidates/)):
  - `P6-OPT-18` ([`VulkanDeferredRelease.hpp`](../experiments/vulkan_opt_candidates/VulkanDeferredRelease.hpp)): 단조 fence 시리얼 기반 지연 파괴 큐 (`reclaimCompleted`, 미제출 즉시 해제, 완료 전 회수 차단, 퇴역 정리)
  - `P6-OPT-19` ([`VulkanDescriptorCache.hpp`](../experiments/vulkan_opt_candidates/VulkanDescriptorCache.hpp)): 청크 기반 `VkDescriptorPool` 재사용(`vkResetDescriptorPool`) + 프레임 내 불변 set 캐시 + 256 한도 초과 거부 원자성
  - `P6-OPT-20` ([`VulkanPassQueryCache.hpp`](../experiments/vulkan_opt_candidates/VulkanPassQueryCache.hpp)): `VkRenderPass`/`VkFramebuffer` 키 캐시 + Plain 시 `VkQueryPool` 생략 및 Timestamp 재사용 + `Framebuffer → RenderPass` 파괴 순서 보장
  - `P6-OPT-21` ([`VulkanSubmitPool.hpp`](../experiments/vulkan_opt_candidates/VulkanSubmitPool.hpp)): `VkCommandPool`/`VkCommandBuffer`/`VkFence` 풀링(`vkResetCommandPool`, `vkResetFences`)

### 격리 후보 2GPU 실측 요약 (VVL OFF 중앙값 µs · 고정 VVL 1.3.290 `validationErrorCount=0`)

| 항목 | GPU | 프로필 | 기준선 (µs) | 후보 (µs) | 배율 / 핵심 지표 |
| --- | --- | --- | ---: | ---: | --- |
| `P6-OPT-18` Deferred | GTX 1660 SUPER | 32쌍 | 7397.2 | wait 815.2 / reclaim 6357.4 | 완료 전 0회수, 잔여 0 |
| `P6-OPT-18` Deferred | Intel UHD 770 | 32쌍 | 2129.6 | wait 618.9 / reclaim 42.5 | 완료 전 0회수, 잔여 0 |
| `P6-OPT-19` Descriptor | GTX 1660 SUPER | 256회 반복 / 교대 | 82.9 / 82.8 | 0.6 / 0.8 | **138.17x / 110.40x** (`pools_created=1`) |
| `P6-OPT-19` Descriptor | Intel UHD 770 | 256회 반복 / 교대 | 56.5 / 56.7 | 0.7 / 0.8 | **80.79x / 70.88x** (`pools_created=1`) |
| `P6-OPT-20` Pass/Query | GTX 1660 SUPER | 1 / 16 pass Plain | 5.7 / 19.8 | 3.5 / 10.4 | **1.64x / 1.89x** (`RP=1, FB=1, QP=1`) |
| `P6-OPT-20` Pass/Query | Intel UHD 770 | 1 / 16 pass Plain | 75.5 / 99.6 | 11.6 / 26.4 | **6.51x / 3.77x** (`RP=1, FB=1, QP=1`) |
| `P6-OPT-21` SubmitPool | GTX 1660 SUPER | 16 / 4 / 1 제출 | 433.9 / 173.9 / 187.3 | 229.1 / 73.3 / 50.5 | **1.89x / 2.37x / 3.71x** |
| `P6-OPT-21` SubmitPool | Intel UHD 770 | 16 / 4 / 1 제출 | 5759.3 / 1690.6 / 1097.0 | 1011.8 / 365.9 / 282.8 | **5.69x / 4.62x / 3.88x** |

## 2. 제품 `Vulkan.cpp` 성능 통합 및 Thread-safe `Device` (`P6-OPT-22`)

- **제품 Vulkan 풀링·캐시 통합** ([`src/backends/vulkan/Vulkan.cpp`](../src/backends/vulkan/Vulkan.cpp)):
  - 기존 제품 Vulkan의 전용 메모리 할당 정책(`P6-POOL-05`)을 100% 보존하면서, `VkFence` 풀(최대 32개, `vkResetFences`), 큐별 `VkCommandPool+VkCommandBuffer` 풀(최대 16개, `vkResetCommandPool`), 큐별 `VkQueryPool` 풀(최대 16개), 장치별 `VkRenderPass` 캐시(최대 64개)를 통합했다.
  - `State::retire()`에서 `recordings` release(모든 `VkFramebuffer` 파괴)를 선행한 뒤 캐시된 `VkRenderPass`와 풀 자원을 전량 정리해 VVL 파괴 순서 계약을 보장한다.
- **Opt-in Thread-safe `Device` 리소스/파이프라인 생성**:
  - [`include/graphics/Types.hpp`](../include/graphics/Types.hpp): `DeviceDesc::allowConcurrentResourceCreation` (기본값 `false`, 기존 creating-thread affinity 계약 100% 보존).
  - [`src/backends/d3d12/D3D12.cpp`](../src/backends/d3d12/D3D12.cpp), [`src/backends/vulkan/Vulkan.cpp`](../src/backends/vulkan/Vulkan.cpp): `allowConcurrentResourceCreation = true` 시 4개 이상 워커 스레드에서 `createBuffer`, `createTexture`, `createGraphicsPipeline`, `createComputePipeline`을 안전하게 동시 호출할 수 있도록 내부 추적 목록(`children`/`allocations`/`pipelines`/`objects`)과 `cachedPsoBlobs`를 mutex로 보호했다.

## 3. 실제 제품 검증 결과 (Windows x64 · MSVC 19.44 · Release)

| 테스트 | 백엔드 / 환경 | 결과 | 세부 지표 |
| --- | --- | --- | --- |
| `vulkan_opt_candidates` (VVL OFF / Pinned VVL 1.3.290) | Vulkan 2GPU | PASS | `adapters=2`, `validationErrorCount=0` |
| `upload_ring_ranges` | CPU | PASS | `assertions=461,773`, `stress_steps=120,000` |
| `concurrent_device_040_vulkan` | Vulkan 2GPU | PASS | `adapters=2`, `assertions=863`, `rejections=4` |
| `concurrent_device_040_vulkan_validation` | Vulkan 2GPU + 고정 VVL 1.3.290 | PASS | `validationErrorCount=0`, `assertions=867`, `rejections=4` |
| `modern_rhi_030_vulkan_validation` (회귀) | Vulkan 2GPU + 고정 VVL 1.3.290 | PASS | `validationErrorCount=0`, `assertions=275`, `rejections=7` |
| `windows-release` 전체 회귀 CTest (`concurrent_device_040_{d3d12,d3d12_validation,warp}` 포함, `memory_reclamation_{gpu,validation}` 제외) | CPU / D3D12 2GPU / GBV / WARP | PASS | **132/132 (100%) 통과** (`185.79s`) |
