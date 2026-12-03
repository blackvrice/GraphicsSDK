#pragma once
#include "Types.hpp"
#include <string_view>
#include <vector>

#define GFX_VERSION_MAJOR 0
#define GFX_VERSION_MINOR 5
#define GFX_VERSION_PATCH 0
#define GFX_API_FREEZE_STAGE "0.5.0-freeze-draft"

namespace gfx {
[[nodiscard]] bool backendCompiled(Backend) noexcept;
[[nodiscard]] std::string_view buildFingerprint() noexcept;
// Fresh candidate metadata; device creation separately checks required feature support.
// D3D12: hardware in high-performance preference order, then WARP when available.
[[nodiscard]] Result<std::vector<AdapterInfo>> enumerateAdapters(Backend backend = Backend::D3D12);
inline constexpr std::string_view version = "0.0.1";
}
