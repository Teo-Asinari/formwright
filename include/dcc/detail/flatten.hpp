#pragma once
// Implementation detail, not API: one patch flattened conformally, as
// unwrap_seams_strict flattens each of its patches, for the merged unwrap
// (src/uv_merge.cpp), which flattens many trial patches.
#include "dcc/texture_paint.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dcc::detail {

// `indices`' triangles flattened as one disk, at one unit of UV per unit of
// surface: a UV per corner, in index order, or nothing when they are not
// one disk, fold, or overlap their own boundary. `guess`, one UV per corner
// or empty, starts the solver near its answer (any rotation, scale and
// place); `tolerance` is the relative residual it stops at. Degenerate
// triangles are left out of the solve and take their corners' UVs, as
// unwrap_seams_strict does. Not packed.
[[nodiscard]] std::optional<std::vector<std::array<float, 2>>>
flatten_disk(std::span<const SeamVertex> vertices,
             std::span<const std::uint32_t> indices,
             std::span<const std::array<float, 2>> guess = {},
             double tolerance = 1e-12);

} // namespace dcc::detail
