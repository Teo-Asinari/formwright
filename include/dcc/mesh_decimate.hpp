#pragma once

#include "dcc/core.hpp"

#include <cstddef>
#include <functional>

namespace dcc {

// How decimate_mesh simplifies. It stops at whichever comes first: the
// triangle target, or the point where every collapse left would move the
// surface further than `max_error`.
struct DecimateOptions {
    // Triangles to stop at; 0 takes `ratio` of the input's instead.
    std::size_t target_triangles = 0;
    float ratio = 0.1F;
    // The largest distance a collapse may put between the surface and the
    // original it replaces (the quadric's root-mean-square distance to the
    // original planes it gathered), as a fraction of the bounding-box
    // diagonal. 0 is no limit: only the target stops it.
    float max_error = 0.F;
    // The most a triangle's facing may turn in one collapse, in degrees.
    // Keeps folds and flips out; a triangle turning past 90 has flipped.
    float max_normal_turn = 60.F;
    // A collapse may not leave a triangle less well shaped than this (1 is
    // equilateral, 0 a sliver) unless the triangle was already worse.
    float min_quality = 0.15F;
    // How strongly open borders hold their place, against the surface.
    float boundary_weight = 100.F;
    // Called now and then with the share of the work done (0..1); returning
    // false abandons the decimation, which then returns an empty mesh.
    std::function<bool(float)> progress{};
};

struct DecimateStats {
    std::size_t triangles_in{}, triangles_out{};
    // The largest error of any collapse made, as a fraction of the
    // bounding-box diagonal (see DecimateOptions::max_error).
    float max_error{};
    // The error limit, not the target, stopped it.
    bool stopped_by_error{};
    bool cancelled{};
};

// Quadric error edge collapse (Garland and Heckbert) on an indexed triangle
// mesh: the cheapest collapse first, each merged vertex placed where it best
// keeps the planes of the triangles it stands for, so flat areas thin out
// first and creases, corners and fine relief last. The mesh's topology is
// kept: no collapse closes a handle or a hole, pinches two sheets together,
// or flips a triangle. Vertices are taken as indexed -- coincident vertices
// that are not shared stay apart, like a voxel surface's pinch copies -- and
// edges shared by more than two triangles hold still. Normals are remade,
// area-weighted, on the result. Deterministic.
[[nodiscard]] Mesh decimate_mesh(const Mesh &mesh,
                                 const DecimateOptions &options = {},
                                 DecimateStats *stats = nullptr);

} // namespace dcc
