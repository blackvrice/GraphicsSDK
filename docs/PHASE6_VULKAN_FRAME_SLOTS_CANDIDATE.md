# P6-OPT-17 Vulkan Frame-in-flight slots 격리 후보·2GPU 수명 회귀 및 동일 조건 실측 (Windows 준비)

작성일: 2026-11-29. 이 문서는 [`P6-OPT-11` 기준선](PHASE6_VULKAN_FRAME_SLOTS_BASELINE.md)과
동일한 `257×129` RGBA8 오프스크린 clear + readback 프로필에 대해 슬롯별 전용 `VkCommandPool`
(`vkResetCommandPool` 재사용) · `VkFence` (`vkResetFences`) · `HOST_CACHED` 우선 영속 매핑
readback 버퍼를 결합한 격리 후보의 구현·검증·실측 기록이다.

제품 `src/backends/vulkan/Vulkan.cpp`는 변경하지 않았으며, Shader/PSO 수용(`P5-SHD-08`) 이후
최종 채택 판정(`P6-OPT-02`)과 분리된 독립 준비 작업으로 `experiments/vulkan_frame_slots/`에 격리했다.

## 격리 구현

- [`experiments/vulkan_frame_slots/VulkanFrameSlots.hpp`](../experiments/vulkan_frame_slots/VulkanFrameSlots.hpp)
  - 고정 `N`개(`1`, `2`, `4`) 슬롯 각각에 전용 `VkCommandPool` (`VK_COMMAND_POOL_CREATE_TRANSIENT_BIT`),
    `VkCommandBuffer`, `VkFence`, 오프스크린 RGBA8 `VkImage`, 영속 매핑 readback `VkBuffer`
    (`HOST_VISIBLE | HOST_COHERENT | HOST_CACHED` 우선)를 배치한다.
  - 순환 재사용 시 `waitAndRetireSlot`에서 `vkWaitForFences` → 전체 픽셀 RGBA8 비교 →
    `vkResetFences` → `vkResetCommandPool`을 수행해 프레임당 native 할당 호출을 **0회**로 유지한다.
  - in-flight 슬롯 조기 재기록, 미제출 슬롯 wait, 은퇴(`retire`) 후 접근을 명시적 `SlotError`로
    거부하고 `maxOutstanding == slotCount` 및 종료 시 `nativeAllocCalls == nativeFreeCalls`를 보장한다.
- [`experiments/vulkan_frame_slots/VulkanFrameSlotsTests.cpp`](../experiments/vulkan_frame_slots/VulkanFrameSlotsTests.cpp)
  - 2GPU(GTX 1660 SUPER + Intel UHD 770)에서 슬롯 1·2·4 각각 13프레임 전체 픽셀 검증 +
    계약 거부 18건 + 고정 VVL 1.3.290 검증 + 13프레임 워밍업 후 121프레임 실측을 수행한다.

## 정확성·수명·Validation 검증 (Windows x64 · MSVC 19.44 · Release)

| 실행 | 대상 | 결과 | 세부 지표 |
| --- | --- | --- | --- |
| `vulkan_frame_slots_candidate` (CTest) | 2GPU (VVL OFF) | PASS | `gpus=2`, `frames=78`, `assertions=282`, `rejections=18`, `bytesVerified=10,343,736` |
| `vulkan_frame_slots_candidate --validation` | 2GPU (고정 VVL 1.3.290, core+sync) | PASS | `validationErrorCount=0`, `frames=78`, `bytesVerified=10,343,736` |

## 2GPU 실측 결과 (VVL OFF, 257×129 RGBA8, 13프레임 워밍업 + 121프레임 측정)

매 프레임 전체 `132,612` 바이트 RGBA8 픽셀 검증 포함, 프레임당 native 할당 호출 `0`회.

| GPU | 슬롯 | 전체 121프레임 (ms) | slots=1 대비 | 기록 (µs) | 제출 (µs) | 대기·검증 (µs) | 프레임당 할당 | 장치 자원 (KiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| GTX 1660 SUPER | 1 | 15.11 | 1.00x | 7.60 | 25.00 | 75.10 | 0 | 401.52 |
| GTX 1660 SUPER | 2 | 8.00 | 1.89x | 4.40 | 14.60 | 32.90 | 0 | 803.03 |
| GTX 1660 SUPER | 4 | 6.84 | 2.21x | 3.90 | 13.30 | 31.10 | 0 | 1,606.06 |
| Intel UHD 770 | 1 | 27.63 | 1.00x | 10.80 | 21.70 | 193.30 | 0 | 309.56 |
| Intel UHD 770 | 2 | 11.35 | 2.43x | 6.70 | 21.50 | 65.40 | 0 | 619.12 |
| Intel UHD 770 | 4 | 7.16 | 3.86x | 6.60 | 12.60 | 35.10 | 0 | 1,238.25 |

### 분석 및 비교 경계

- 슬롯 수 증가(1 → 2 → 4)에 따라 GTX 1660 SUPER는 **2.21x** (`15.11 → 6.84 ms`), Intel UHD 770은
  **3.86x** (`27.63 → 7.16 ms`) 단축되었으며, 두 GPU 모두 프레임당 native 할당 호출 0회와
  `validationErrorCount=0`을 달성했다.
- `P6-OPT-11` 기준선(공개 SDK 래퍼 경로)에서 Intel UHD 770의 기록 구간이 `531~579 µs`,
  readback·비교가 `914~1,093 µs`였던 반면, 슬롯별 `VkCommandPool` 재사용 + `HOST_CACHED`
  영속 매핑 readback 후보에서는 기록 `6.6~10.8 µs`, 대기·검증 `35.1~193.3 µs`로 측정됐다.
  단, `P6-OPT-11`은 공개 SDK 래퍼·render pass clear·매 프레임 map/unmap을 포함하는 경로이므로
  제품 채택 최종 판정(`P6-OPT-02`)은 `P5-SHD-08` 이후 공개 SDK 통합 경로에서 동일 조건으로
  재비교해 결정한다. GPU timestamp는 `null`(미측정)이다.

## 재현 명령

```powershell
cmake -S experiments/vulkan_frame_slots -B out/frame-slots-candidate-win -G "Visual Studio 17 2022" -A x64
cmake --build out/frame-slots-candidate-win --config Release --parallel
ctest --test-dir out/frame-slots-candidate-win -C Release --output-on-failure -V
$env:VK_LAYER_PATH = "D:\source\GraphicsSDK\out\vulkan-validation-runtime\build\Vulkan-ValidationLayers\layers\Release"
out\frame-slots-candidate-win\Release\vulkan_frame_slots_candidate.exe --validation
Remove-Item Env:VK_LAYER_PATH
out\frame-slots-candidate-win\Release\vulkan_frame_slots_candidate.exe --benchmark
```
