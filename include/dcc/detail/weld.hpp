#pragma once
// Implementation detail, not API: the position weld behind the UV seam and
// island derivations, exposed so tests can hold it to the point-by-point
// definition.
#include "dcc/core.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace dcc::detail {

// For each point, the lowest index among it and the earlier points within
// `eps` of it (Euclidean), taking that point's own representative.
[[nodiscard]] std::vector<std::uint32_t> weld_points(std::span<const Vec3>,
                                                     float eps);

} // namespace dcc::detail
