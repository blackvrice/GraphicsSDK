# P6-OPT-16 Vulkan Upload Ring 격리 후보·2GPU 수명 회귀 및 동일 조건 실측 (Windows 준비)

작성일: 2026-11-29. 이 문서는 [`P6-OPT-07` 기준선](PHASE6_VULKAN_UPLOAD_STAGING_BASELINE.md)과
[`P6-OPT-10` CPU 범위·소유권 모델](PHASE6_VULKAN_UPLOAD_RING_RANGES.md)을 실제 Vulkan
영속 매핑 staging 버퍼·오프셋 복사·native fence와 연결한 격리 후보의 구현·검증·실측 기록이다.

제품 `src/backends/vulkan/Vulkan.cpp`의 기본 자원별 전용 할당 정책은 변경하지 않았으며,
Shader/PSO 수용(`P5-SHD-08`) 이후의 최종 채택 판정(`P6-OPT-08`/`P6-OPT-09`)과 분리된
독립 준비 작업으로 `experiments/vulkan_upload_ring/`에 격리했다.

## 격리 구현

- [`experiments/vulkan_upload_ring/VulkanUploadRing.hpp`](../experiments/vulkan_upload_ring/VulkanUploadRing.hpp)
  - 단일 `VkBuffer` (`VK_BUFFER_USAGE_TRANSFER_SRC_BIT`) + 단일 `VkDeviceMemory` (`HOST_VISIBLE`,
    `HOST_COHERENT` 우선, non-coherent 시 `nonCoherentAtomSize` 정렬 + `vkFlushMappedMemoryRanges`
    자동 처리) + 영속 `vkMapMemory` 1회.
  - `RingRanges` (`P6-OPT-10`)로 정렬·wrap·포화(`ReserveError::full`), `recordCopy` 시 `seal`,
    `submitBatch` 전 `canSubmit` 검증(native 제출 실패 시 sealed 티켓 소유권 보존), `completeFence`
    호출 시 선두 순차 회수, `retire` 시 native 자원 해제 및 이후 호출 거부를 강제한다.
- [`experiments/vulkan_upload_ring/VulkanUploadRingTests.cpp`](../experiments/vulkan_upload_ring/VulkanUploadRingTests.cpp)
  - 4개 동시 in-flight 배치, 8 KiB 작은 링 wrap-around·포화, 미제출 head 보유 및 `cancel` 일괄 회수,
    제출 실패 시뮬레이션 후 재시도, 0바이트/용량 초과/중복 seal/은퇴 후 거부 경계, `P6-OPT-07`
    동일 프로필(배치 1·16·64, 256/1,024/4,096 B 순환) 전체 바이트 readback 및 동일 조건 벤치마크를
    수행한다.

## 정확성·수명·Validation 검증 (Windows x64 · MSVC 19.44 · Release)

대상 물리 GPU: **NVIDIA GeForce GTX 1660 SUPER**, **Intel(R) UHD Graphics 770** (2GPU).
고정 VVL 1.3.290 (`VK_LAYER_KHRONOS_validation`, core + synchronization validation) 포함.

| 실행 | 대상 | 결과 | 세부 지표 |
| --- | --- | --- | --- |
| `upload_ring_ranges` (CTest) | CPU | PASS | `assertions=461,773`, `stress_steps=120,000` |
| `vulkan_upload_ring_candidate` (CTest) | 2GPU (VVL OFF) | PASS | `gpus=2`, `assertions=2,664`, `rejections=16`, `bytesVerified=1,484,288` |
| `vulkan_upload_ring_candidate --validation` | 2GPU (고정 VVL 1.3.290) | PASS | `validationErrorCount=0`, `assertions=2,664`, `bytesVerified=1,484,288` |

## 동일 조건 2GPU 성능 실측 (VVL OFF)

프로필: `P6-OPT-07`과 동일한 256 / 1,024 / 4,096 B 순환 payload, 배치 크기 1 / 16 / 64,
5회 워밍업 후 30개 표본의 CPU 경과 시간 중앙값(ms).

| GPU · 배치 | Transient (ms / alloc) | Reuse (ms / alloc) | UploadRing (ms / alloc) | UploadRing vs Transient | alloc 절감 (vs Reuse) |
| --- | ---: | ---: | ---: | ---: | ---: |
| GTX 1660 SUPER · 1 | 0.2806 / 30 | 0.0693 / 1 | 0.0643 / 1 | 4.36x | 1 → 1 |
| GTX 1660 SUPER · 16 | 2.6583 / 480 | 0.0681 / 16 | 0.0647 / 1 | 41.09x | 16 → 1 (-93.8%) |
| GTX 1660 SUPER · 64 | 10.1474 / 1,920 | 0.0985 / 64 | 0.1249 / 1 | 81.24x | 64 → 1 (-98.4%) |
| Intel UHD 770 · 1 | 0.3146 / 30 | 0.1989 / 1 | 0.1598 / 1 | 1.97x | 1 → 1 |
| Intel UHD 770 · 16 | 1.2158 / 480 | 0.2011 / 16 | 0.1880 / 1 | 6.47x | 16 → 1 (-93.8%) |
| Intel UHD 770 · 64 | 4.6993 / 1,920 | 0.4323 / 64 | 0.4615 / 1 | 10.18x | 64 → 1 (-98.4%) |

### 분석 및 향후 판정 근거 (`P6-OPT-08`/`09`)

- `UploadRing`은 단일 `vkAllocateMemory` (1회) + 영속 매핑으로 `Transient` 대비 최대 **81.24x**
  (GTX 1660 SUPER, batch 64) / **10.18x** (Intel UHD 770, batch 64) 빠르며, `Reuse` 대비
  `vkAllocateMemory` 호출을 **64회 → 1회(98.4% 절감)**로 줄이면서도 동시 다중 in-flight 배치를
  지원한다.
- Batch 64에서 `UploadRing`의 `record`/`submit` 구간이 `Reuse` 대비 수 µs 더 소요된 원인은
  `RingRanges`의 `seal`/`canSubmit`/`submit`이 `std::deque<Entry>`를 선형 탐색(`O(N)` per ticket)하기
  때문이다. 향후 제품 채택 판정(`P6-OPT-08`/`09`) 시 인덱스/해시 기반 `O(1)` 티켓 조회로 개선할
  명확한 근거가 확보됐다.
- 이 결과는 Windows 물리 2GPU 격리 후보의 CPU 경과 시간이며 GPU timestamp는 `null`(미측정)이다.

## 재현 명령

```powershell
cmake -S experiments/vulkan_upload_ring -B out/upload-ring-candidate-win -G "Visual Studio 17 2022" -A x64 -DGFX_BUILD_VULKAN_UPLOAD_RING_CANDIDATE=ON
cmake --build out/upload-ring-candidate-win --config Release --parallel
ctest --test-dir out/upload-ring-candidate-win -C Release --output-on-failure -V
$env:VK_LAYER_PATH = "D:\source\GraphicsSDK\out\vulkan-validation-runtime\build\Vulkan-ValidationLayers\layers\Release"
out\upload-ring-candidate-win\Release\vulkan_upload_ring_candidate.exe --validation
Remove-Item Env:VK_LAYER_PATH
out\upload-ring-candidate-win\Release\vulkan_upload_ring_candidate.exe --benchmark
```
