#pragma once
// Shared between the retopo engine's files (src/retopo.cpp,
// src/retopo_flow.cpp); not part of the public interface.
#include "dcc/retopo.hpp"

#include <cstdint>
#include <vector>

namespace dcc::retopo::detail {
// One Catmull-Clark step of topology: every face becomes quads.
[[nodiscard]] Mesh subdivide(const Mesh &in);
// Field-aligned quads over a fine, even triangle mesh: a 4-RoSy cross
// field pulled toward principal curvature, a position lattice `scale`
// apart locked to it, and the lattice extracted as a polygon mesh, divided
// once so it is all quads. `half`: the mesh is the +X half cut at x = 0;
// vertices within `on_plane` of it stay on it.
[[nodiscard]] Mesh flow_quads(const std::vector<Vec3> &positions,
                              const std::vector<std::uint32_t> &indices,
                              float scale, float feature_weight, bool half,
                              float on_plane, const AutoOptions &options);
// Reports progress (0..1 of the whole job) and throws Cancelled if asked.
void report(const AutoOptions &options, float done);
} // namespace dcc::retopo::detail
