#pragma once

#include <cmath>
#include <compare>
#include <cstdint>

namespace dcc {

enum class UvOverlayRole : std::uint8_t {
    open_boundary,
    generated_seam,
    committed_seam,
    live_path,
    session_mark,
    anchor,
    selection,
};

struct UvOverlayStyle {
    std::uint8_t r{}, g{}, b{};
    float width_px{};
    auto operator<=>(const UvOverlayStyle &) const = default;
};

// One testable visual policy for every UV-edit mark. Island borders the
// unwrap made are black; seams the user marked are the one strong red-orange
// on screen, heavier than any border and edged in black (kUvSeamHaloPx), so
// they read on any face tint; selection is cyan, the live path is blue, and
// its fixed anchor is green. Widths are screen pixels, not driver-dependent
// GL lines.
inline constexpr std::uint8_t kUvSeamRgb[3]{255, 72, 36};
// The seam's hue in degrees, which island tints keep away from.
inline constexpr float kUvSeamHue = 9.F;
inline constexpr float kUvSeamHaloPx = 2.5F;
[[nodiscard]] constexpr UvOverlayStyle uv_overlay_style(UvOverlayRole role) {
    switch (role) {
    case UvOverlayRole::open_boundary:
        return {0, 0, 0, 1.2F};
    case UvOverlayRole::generated_seam:
        return {0, 0, 0, 1.6F};
    case UvOverlayRole::committed_seam:
        return {kUvSeamRgb[0], kUvSeamRgb[1], kUvSeamRgb[2], 3.F};
    case UvOverlayRole::live_path:
        return {122, 162, 247, 4.F};
    case UvOverlayRole::session_mark:
        return {kUvSeamRgb[0], kUvSeamRgb[1], kUvSeamRgb[2], 3.F};
    case UvOverlayRole::anchor:
        return {64, 224, 92, 13.F};
    case UvOverlayRole::selection:
        return {38, 217, 255, 2.5F};
    }
    return {};
}

// Island tints, whatever hues the theme gives them, never come within
// kUvIslandSeamGap degrees of the seam colour: the circle less that band is
// what the theme's hues are spread over, in order. A theme whose islands ran
// through red made marked seams hard to find on them.
inline constexpr float kUvIslandSeamGap = 50.F;
[[nodiscard]] inline float uv_island_hue(float hue_degrees) {
    const float start = kUvSeamHue + kUvIslandSeamGap;
    const float span = 360.F - 2.F * kUvIslandSeamGap;
    float along = std::fmod(hue_degrees - start, 360.F);
    if (along < 0.F)
        along += 360.F;
    return std::fmod(start + along * (span / 360.F), 360.F);
}

} // namespace dcc
