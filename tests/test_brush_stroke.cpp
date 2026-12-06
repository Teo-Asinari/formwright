#include "dcc/brush_stroke.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <iterator>
#include <vector>

using namespace dcc;

namespace {

bool nearly(float a, float b, float tolerance) {
    return std::abs(a - b) <= tolerance;
}

void spacing_scales_with_radius_but_never_collapses() {
    assert(nearly(dab_spacing(40.F), 10.F, 1e-6F));
    assert(nearly(dab_spacing(100.F), 25.F, 1e-6F));
    // Tiny brushes would otherwise stamp thousands of dabs per pixel.
    assert(nearly(dab_spacing(1.F), kMinDabSpacingPx, 1e-6F));
    assert(dab_spacing(0.F) > 0.F);
    assert(dab_spacing(-5.F) > 0.F);
}

void falloff_is_flat_inside_the_core_and_zero_past_the_rim() {
    constexpr float radius = 20.F;
    assert(nearly(brush_falloff(0.F, radius, 0.5F), 1.F, 1e-6F));
    // Inside the hardness core the brush deposits at full strength.
    assert(nearly(brush_falloff(radius * 0.4F, radius, 0.5F), 1.F, 1e-6F));
    assert(nearly(brush_falloff(radius, radius, 0.5F), 0.F, 1e-6F));
    assert(nearly(brush_falloff(radius * 2.F, radius, 0.5F), 0.F, 1e-6F));
    // Halfway across the falloff band smoothstep is exactly one half.
    assert(nearly(brush_falloff(radius * 0.75F, radius, 0.5F), 0.5F, 1e-5F));
    // Monotone decreasing across the band.
    float previous = 1.1F;
    for (int i = 0; i <= 40; ++i) {
        const float value = brush_falloff(
            radius * static_cast<float>(i) / 40.F, radius, 0.25F);
        assert(value <= previous + 1e-6F);
        assert(value >= 0.F && value <= 1.F);
        previous = value;
    }
    // A fully hard brush still has a defined rim rather than a divide by zero.
    assert(brush_falloff(radius * 0.99F, radius, 1.F) > 0.F);
    assert(nearly(brush_falloff(radius, radius, 1.F), 0.F, 1e-6F));
    // A degenerate radius must not produce NaN.
    assert(std::isfinite(brush_falloff(1.F, 0.F, 0.5F)));
}

void dabs_land_at_even_spacing_along_a_segment() {
    const auto run = interpolate_dabs(0.F, 0.F, 100.F, 0.F, 10.F);
    assert(run.dabs.size() == 10);
    for (std::size_t i = 0; i < run.dabs.size(); ++i) {
        assert(nearly(run.dabs[i].x, static_cast<float>(i + 1) * 10.F, 1e-3F));
        assert(nearly(run.dabs[i].y, 0.F, 1e-6F));
        assert(run.dabs[i].t > 0.F && run.dabs[i].t <= 1.F);
    }
    assert(nearly(run.leftover, 0.F, 1e-3F));
    assert(!run.truncated);
}

void pressure_interpolates_with_the_dab_position() {
    const auto run = interpolate_dabs(0.F, 0.F, 100.F, 0.F, 10.F, 0.F,
                                      kMaxDabsPerEvent, 0.2F, 1.0F);
    assert(run.dabs.size() == 10);
    assert(nearly(run.dabs.front().pressure, 0.28F, 1e-5F));
    assert(nearly(run.dabs.back().pressure, 1.0F, 1e-5F));
}

void leftover_keeps_spacing_even_across_events() {
    // Three short segments must deposit the same dabs as one long one.
    float leftover = 0.F;
    std::vector<float> stitched;
    const float points[]{0.F, 7.F, 23.F, 60.F};
    for (std::size_t i = 0; i + 1 < std::size(points); ++i) {
        const auto run = interpolate_dabs(points[i], 0.F, points[i + 1], 0.F,
                                          10.F, leftover);
        leftover = run.leftover;
        for (const auto &dab : run.dabs)
            stitched.push_back(dab.x);
    }
    const auto whole = interpolate_dabs(0.F, 0.F, 60.F, 0.F, 10.F);
    assert(stitched.size() == whole.dabs.size());
    for (std::size_t i = 0; i < stitched.size(); ++i)
        assert(nearly(stitched[i], whole.dabs[i].x, 1e-3F));
}

void a_segment_shorter_than_the_spacing_only_accumulates() {
    const auto run = interpolate_dabs(0.F, 0.F, 3.F, 4.F, 10.F);
    assert(run.dabs.empty());
    assert(nearly(run.leftover, 5.F, 1e-4F)); // 3-4-5 triangle
    // The carried distance fires the dab on the following segment.
    const auto next =
        interpolate_dabs(3.F, 4.F, 3.F, 12.F, 10.F, run.leftover);
    assert(next.dabs.size() == 1);
    assert(
        nearly(next.dabs[0].y, 9.F, 1e-3F)); // 5 carried + 5 into this segment
}

void a_zero_length_segment_is_inert() {
    const auto run = interpolate_dabs(12.F, 5.F, 12.F, 5.F, 8.F, 3.5F);
    assert(run.dabs.empty());
    assert(nearly(run.leftover, 3.5F, 1e-6F));
}

void a_huge_jump_is_capped_rather_than_flooding_the_frame() {
    const auto run = interpolate_dabs(0.F, 0.F, 100000.F, 0.F, 2.F, 0.F, 16);
    assert(run.dabs.size() == 16);
    assert(run.truncated);
    // A truncated run restarts spacing rather than queueing the same flood
    // again.
    assert(nearly(run.leftover, 0.F, 1e-6F));
}

void a_degenerate_spacing_does_not_hang() {
    const auto run = interpolate_dabs(0.F, 0.F, 10.F, 0.F, 0.F, 0.F, 32);
    assert(run.dabs.size() == 32);
    assert(run.truncated);
}

void mirror_images_cover_every_flip_once() {
    const auto none = mirror_images(false, false, false);
    assert(none.size() == 1 && none[0] == (std::array{1.F, 1.F, 1.F}));
    const auto x = mirror_images(true, false, false);
    assert(x.size() == 2 && x[1] == (std::array{-1.F, 1.F, 1.F}));
    const auto xz = mirror_images(true, false, true);
    assert(xz.size() == 4 && xz[0] == none[0]);
    assert(xz[3] == (std::array{-1.F, 1.F, -1.F}));
    const auto all = mirror_images(true, true, true);
    assert(all.size() == kMaxMirrorImages);
    for (std::size_t i = 0; i < all.size(); ++i)
        for (std::size_t j = i + 1; j < all.size(); ++j)
            assert(all[i] != all[j]);
}

} // namespace

int main() {
    spacing_scales_with_radius_but_never_collapses();
    falloff_is_flat_inside_the_core_and_zero_past_the_rim();
    dabs_land_at_even_spacing_along_a_segment();
    pressure_interpolates_with_the_dab_position();
    leftover_keeps_spacing_even_across_events();
    a_segment_shorter_than_the_spacing_only_accumulates();
    a_zero_length_segment_is_inert();
    a_huge_jump_is_capped_rather_than_flooding_the_frame();
    a_degenerate_spacing_does_not_hang();
    mirror_images_cover_every_flip_once();
    std::cout << "brush stroke ok\n";
    return 0;
}
