#pragma once

#include "dcc/core.hpp"

#include <cstdint>

namespace dcc {

// Applies uniform Catmull-Clark refinement through OpenSubdiv's Far CPU API.
// The returned mesh owns all refined geometry and preserves input identity.
// Throws std::invalid_argument for malformed input or unsupported levels.
[[nodiscard]] Mesh subdivide_catmull_clark(const Mesh &mesh,
                                           std::uint32_t level);

} // namespace dcc
