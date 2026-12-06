#pragma once
// Brush response measured on a flat slab. The measurement lives in the
// library, not a test, so the tuning table (dcc_sculpt_tuning) and the tests
// that pin it read the same numbers.
#include "dcc/voxel_sculpt.hpp"

namespace dcc {

struct StrokeResponse {
    float height{}; // peak displacement across the stroke, / radius; negative
                    // carves
    float width{};  // full width where displacement exceeds half the peak, /
                    // radius
    // Displacement on the stroke's own centre line, / radius. The same as
    // `height` for a brush that moves one way, and the one that means anything
    // for a brush that moves the surface both ways at once: sharpening lifts
    // the crest and deepens the shoulders beside it, and the deeper of the two
    // is what `height` reports.
    float centre{};
};

// What the viewport's reticle draws, from the brush's own arithmetic: its
// radius, the radius where the falloff has dropped to half, and how far one
// stroke moves the surface at its centre line (signed: negative carves; zero
// for smooth and flatten, which relax toward a target). World units.
struct BrushReticle {
    float radius{};
    float falloff_radius{};
    float stroke_displacement{};
};
[[nodiscard]] BrushReticle brush_reticle(const SculptBrush &brush,
                                         float pressure = 1.0F);

// One straight stroke of `passes` passes, four radii long, across a flat slab
// whose surface is z = 0, with the brush `radius_voxels` voxels in radius. The
// response is read across the stroke at its midpoint. Smooth and flatten are
// measured on a ridge first raised by an add stroke, and report how much of it
// they took away (negative).
[[nodiscard]] StrokeResponse measure_stroke(SculptBrush brush,
                                            int radius_voxels, float pressure,
                                            int passes);

} // namespace dcc
