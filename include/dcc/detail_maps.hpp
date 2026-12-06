#pragma once
// Surface detail finer than a voxel: tiling height maps, generated here so
// nothing ships as an asset, laid on a surface triplanar -- projected along
// the three axes of the object's own space and blended by the normal -- so
// a sculpt with no UVs takes them, and they stay put as the object moves.
//
// A voxel names a pattern, a depth and a size (VoxelPbr::detail*); the
// viewport, the CPU tracer and both GPU tracers turn those into the same
// bent normal with detail_normal's arithmetic.
#include "dcc/core.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace dcc {

inline constexpr std::uint32_t kDetailMapSize = 256;
// Patterns 1..kDetailPatterns; 0 is none.
inline constexpr std::uint8_t kDetailPatterns = 6;

// "Hammered", "Leather", "Scratches", "Weave", "Pores", "Stone"; "None"
// for 0 and anything past the last.
[[nodiscard]] std::string_view detail_pattern_name(std::uint8_t pattern);
// Pattern `pattern`'s heights, kDetailMapSize squared, row by row, 0..255,
// tiling at every edge; empty for none.
[[nodiscard]] std::span<const std::uint8_t>
detail_heights(std::uint8_t pattern);

// One tile's width in scene units for a size byte: 2 mm at 0, about 8 cm
// at the default 128, 3.2 units at 255, doubling every 24 steps.
[[nodiscard]] float detail_tile(std::uint8_t size);
// How far the pattern bends the normal for a depth byte: its height's
// slope per tile, scaled; 0 is flat.
[[nodiscard]] float detail_slope(std::uint8_t depth);
inline constexpr float kDetailSlopeScale = 1.2F;

// The normal bent by `pattern` at `position` (the object's own space, as is
// `normal`): each axis' projection's height gradient, blended by the
// normal's fourth power, along the surface. Returns `normal` for none.
[[nodiscard]] Vec3 detail_normal(std::uint8_t pattern, std::uint8_t depth,
                                 std::uint8_t size, Vec3 position,
                                 Vec3 normal);

} // namespace dcc
