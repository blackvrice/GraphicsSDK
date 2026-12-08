# Windows x64 결합 패키지 (D3D12 + Vulkan · Debug + Release)

[P7-PKG-13 배포 후보](PHASE7_WINDOWS_RELEASE_CANDIDATE.md)는 백엔드 하나 · Release 하나다. 두 Windows 백엔드를 한 실행 파일에
넣고 Debug (`/MDd`) 로도 빌드하는 소비자 (예: GraphicsSDK::Core 와 그 위의 UI 렌더러를 같은 SDK 로 링크하는 엔진) 는
이 패키지를 쓴다.

| 항목 | 내용 |
| --- | --- |
| 백엔드 | D3D12 · Vulkan (Metal · XCB 꺼짐) — `gfx::backendCompiled` 가 둘 다 참 |
| 구성 | Release `lib/GraphicsSDKCore.lib` (`/MD`) · Debug `lib/GraphicsSDKCored.lib` (`/MDd`, `/Z7` — PDB 없음). CMake export 는 `GraphicsSDKTargets-debug.cmake` · `-release.cmake` |
| 고지 | `share/GraphicsSDK/LICENSE`, Vulkan-Headers `share/GraphicsSDK/third_party/Vulkan-Headers/LICENSE.md` (헤더가 라이브러리에 컴파일된다) |
| 출처 | `share/GraphicsSDK/package.json` — 버전 · 소스 커밋 · MSVC · Windows SDK · Vulkan-Headers 커밋 |
| 외부 실행 전제 | D3D12 · DXGI, Vulkan loader (`vulkan-1.dll` — 동적으로 연다) · ICD, MSVC 런타임 |

Windows 에서 `DEBUG_POSTFIX d` 는 이 패키지를 위해 켰다 (Linux · macOS 의 라이브러리 이름은 그대로).

## 만들기 · 확인

```powershell
python tools/windows_combined_package.py build --output out/windows-combined --vulkan-headers .deps/Vulkan-Headers
python tools/windows_combined_package.py check --zip out/windows-combined/<이름>.zip --sha256 <값>
```

`build` 는 소스 (include · src · cmake · CMakeLists.txt) 가 커밋된 상태에서만 돈다. Visual Studio 2022 x64 로 두 구성을 빌드 ·
설치하고, ZIP 을 공백이 든 다른 경로에 풀어 소비자 (`find_package(GraphicsSDK <버전> EXACT)` · `GraphicsSDK::Core`) 를 Debug ·
Release 로 빌드 · 실행한다 (버전 · 두 백엔드 · Metal 없음). 결과: `<이름>.zip` · `.zip.sha256` · `.manifest.json` (파일별 크기 · 해시,
소비자 출력). GPU 실행은 하지 않는다 — 렌더링 검증은 P7-PKG-15 와 소비자 쪽 시험이 한다.
