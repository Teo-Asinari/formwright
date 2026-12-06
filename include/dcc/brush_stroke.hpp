#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace dcc {

// Stroke resampling and the brush falloff curve for the GPU paint session.
//
// The GPU stamps one dab per position at a fixed spacing so a slow stroke and
// a fast one deposit the same amount of paint. Both live here because the
// shader has to agree with a tested reference: `brush_falloff` is the CPU twin
// of the falloff the dab fragment shader computes.

inline constexpr float kDabSpacingFactor = 0.25F;
inline constexpr float kMinDabSpacingPx = 2.0F;
// One mouse event can cover a lot of screen after a stall; the cap keeps a
// single frame from queueing thousands of draws.
inline constexpr std::size_t kMaxDabsPerEvent = 256;

struct BrushDab {
    float x{}, y{};
    float t{}; // parameter along the segment, in (0, 1]
    float pressure{1.F};
};

struct DabRun {
    std::vector<BrushDab> dabs;
    // Distance already travelled past the last emitted dab, to be carried into
    // the next segment so spacing stays even across mouse events.
    float leftover{};
    bool truncated{};
};

[[nodiscard]] float dab_spacing(float radius_px,
                                float factor = kDabSpacingFactor,
                                float minimum = kMinDabSpacingPx) noexcept;

// 1 inside the hardness core, smoothstep to 0 at the rim, 0 beyond it.
[[nodiscard]] float brush_falloff(float distance_px, float radius_px,
                                  float hardness) noexcept;

[[nodiscard]] DabRun interpolate_dabs(float x0, float y0, float x1, float y1,
                                      float spacing, float leftover = 0.0F,
                                      std::size_t max_dabs = kMaxDabsPerEvent,
                                      float pressure0 = 1.0F,
                                      float pressure1 = 1.0F);

// One draw stamps a whole batch of dabs instead of one dab per pass over the
// mesh. That is not an approximation: premultiplied "over" of N dabs of one
// colour is exactly one "over" whose alpha is 1 - prod(1 - a_i), so a batch
// lands the same pixels the same way that the dabs drawn one at a time did.
// The cap is what the dab shader's uniform array holds; a frame that queues
// more simply issues another batch.
inline constexpr std::size_t kMaxDabsPerBatch = 64;

// Screen-space rectangle a batch can possibly reach. The dab shader rejects
// against it once, before touching the per-dab loop at all.
// Paint symmetry mirrors in the painted object's own space, through its
// origin. Each image is the scale that takes a surface point to its mirror:
// the identity first, then every combination of flips over the armed axes,
// so X and Y together paint four copies. The dab shader paints a texel when
// any image of its point is under the brush and in view.
inline constexpr std::size_t kMaxMirrorImages = 8;
[[nodiscard]] std::vector<std::array<float, 3>> mirror_images(bool x, bool y,
                                                              bool z);

struct DabBounds {
    float min_x{}, min_y{}, max_x{}, max_y{};
    [[nodiscard]] bool empty() const noexcept {
        return !(min_x <= max_x && min_y <= max_y);
    }
};
[[nodiscard]] DabBounds dab_batch_bounds(std::span<const BrushDab> dabs,
                                         float radius_px) noexcept;

// Combined coverage of a batch at one screen point: the CPU twin of the dab
// shader's loop, and the statement that batching preserves appearance.
[[nodiscard]] float batch_coverage(std::span<const BrushDab> dabs, float x_px,
                                   float y_px, float radius_px, float hardness,
                                   float opacity) noexcept;

} // namespace dcc
