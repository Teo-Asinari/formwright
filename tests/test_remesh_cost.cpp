#include "dcc/remesh_cost.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using namespace dcc;

namespace {

void default_sculpt_density_bounds_work_at_every_scale() {
    for (const float scale : {0.0001F, 1.F, 100000.F}) {
        for (const float width : {0.F, 0.01F, 1.F}) {
            const float extent[]{scale, scale * width, scale * 0.5F};
            const float voxel = default_sculpt_voxel_size(extent);
            const auto estimate = estimate_remesh(extent, voxel);
            assert(estimate.valid && estimate.risk == RemeshRisk::green);
            assert(estimate.longest_axis_cells >= 96);
            assert(estimate.longest_axis_cells <= 97);
            assert(estimate.bounding_cells < 1000000);
        }
    }
    const float empty[]{0.F, 0.F, 0.F};
    const float negative[]{-1.F, 1.F, 1.F};
    const float infinite[]{1.F, std::numeric_limits<float>::infinity(), 1.F};
    const float nan[]{1.F, std::numeric_limits<float>::quiet_NaN(), 1.F};
    assert(default_sculpt_voxel_size(empty) == 0.F);
    assert(default_sculpt_voxel_size(negative) == 0.F);
    assert(default_sculpt_voxel_size(infinite) == 0.F);
    assert(default_sculpt_voxel_size(nan) == 0.F);
}

void rejects_only_invalid_input() {
    constexpr float unit[3]{1.F, 1.F, 1.F};
    constexpr float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    assert(!estimate_remesh(unit, 0.0F).valid); // non-positive voxel size
    assert(!estimate_remesh(unit, -0.1F).valid);
    assert(!estimate_remesh(unit, nan).valid);
    assert(!estimate_remesh(unit, inf).valid); // non-finite voxel size
    assert(!estimate_remesh(unit, 0.1F, nan).valid);
    const float bad[3]{1.F, nan, 1.F};
    assert(!estimate_remesh(bad, 0.1F).valid);
    const float negative[3]{1.F, -1.F, 1.F};
    assert(!estimate_remesh(negative, 0.1F).valid);
    // A flat plane is a probed-valid remesh input, not an error.
    const float flat[3]{1.F, 0.F, 1.F};
    const auto plane = estimate_remesh(flat, 0.1F);
    assert(plane.valid && plane.axis_cells[1] == kDefaultPadding);
}

void axis_cells_are_ceiling_plus_padding() {
    const float extent[3]{1.0F, 0.55F, 0.05F};
    const auto e = estimate_remesh(extent, 0.1F);
    assert(e.valid);
    assert(e.axis_cells[0] == 11); // ceil(1.0/0.1) = 10, +1 padding
    assert(e.axis_cells[1] == 7);  // ceil(0.55/0.1) = 6, +1
    assert(e.axis_cells[2] == 2);  // ceil(0.05/0.1) = 1, +1
    assert(e.bounding_cells == 11ULL * 7ULL * 2ULL);
    // The headline number is raw and unpadded.
    assert(e.longest_axis_cells == 10);
}

void surface_cells_scale_with_inverse_voxel_area() {
    const float extent[3]{1.F, 1.F, 1.F};
    const auto e = estimate_remesh(extent, 0.1F, 6.0F);
    // 6 / 0.1^2 = 600, within the slop of widening 0.1F to double.
    assert(e.valid && std::abs(e.surface_cells - 600.0) / 600.0 < 1e-5);
}

void risk_bands_follow_the_documented_exponents() {
    // Blender's default 0.1 m voxel on a small object: comfortable.
    const float small[3]{1.F, 1.F, 1.F};
    assert(estimate_remesh(small, 0.1F).risk == RemeshRisk::green);
    // ~215 cells/axis crosses 1e7 bounding cells.
    const float medium[3]{21.5F, 21.5F, 21.5F};
    const auto m = estimate_remesh(medium, 0.1F);
    assert(std::log10(static_cast<double>(m.bounding_cells)) >=
           kDefaultYellowExp);
    assert(m.risk == RemeshRisk::yellow);
    // ~1000 cells/axis crosses 1e9: gigabytes of narrow band.
    const float large[3]{100.F, 100.F, 100.F};
    assert(estimate_remesh(large, 0.1F).risk == RemeshRisk::red);
    // The same geometry at a coarser voxel drops back to green.
    assert(estimate_remesh(large, 5.0F).risk == RemeshRisk::green);
}

void extreme_scales_saturate_instead_of_overflowing() {
    const float huge[3]{1e30F, 1e30F, 1e30F};
    const auto e = estimate_remesh(huge, 1e-6F);
    assert(e.valid);
    assert(e.bounding_cells == kSaturationCap);
    assert(e.risk == RemeshRisk::red);
    // A zero-volume result is trivially green rather than a log10 of zero.
    const float none[3]{0.F, 0.F, 0.F};
    const auto zero = estimate_remesh(none, 0.1F, 0.F, 0);
    assert(zero.valid && zero.bounding_cells == 0 &&
           zero.risk == RemeshRisk::green);
}

void bands_are_configurable() {
    const float extent[3]{1.F, 1.F, 1.F};
    // Force everything red by lowering the thresholds below the actual score.
    const auto e =
        estimate_remesh(extent, 0.1F, 0.F, kDefaultPadding, 0.5, 1.0);
    assert(e.risk == RemeshRisk::red);
}

void advice_warns_both_ways() {
    const float extent[3]{1.F, 1.F, 1.F};
    const auto advice = [&](float voxel, std::size_t triangles) {
        const auto e = estimate_remesh(extent, voxel, 6.F);
        return remesh_advice(e, extent, voxel, triangles);
    };
    assert(advice(0.5F, 12) == RemeshAdvice::far_too_coarse);
    assert(advice(0.1F, 12) == RemeshAdvice::coarse);
    assert(advice(0.02F, 12) == RemeshAdvice::good);
    // Fine enough for its size, but far fewer triangles than it has now.
    assert(advice(0.02F, 400000) == RemeshAdvice::far_too_coarse);
    assert(advice(0.02F, 70000) == RemeshAdvice::coarse);
    assert(advice(0.004F, 12) == RemeshAdvice::fine);
    assert(advice(0.0005F, 12) == RemeshAdvice::far_too_fine);
    // Thinner than a cell: the mesh would vanish whatever else it has.
    const float plate[3]{10.F, 10.F, 0.05F};
    const auto e = estimate_remesh(plate, 0.1F, 200.F);
    assert(remesh_advice(e, plate, 0.1F, 12) == RemeshAdvice::far_too_coarse);
    // A flat plane has no thickness to lose.
    const float flat[3]{10.F, 10.F, 0.F};
    const auto f = estimate_remesh(flat, 0.1F, 100.F);
    assert(remesh_advice(f, flat, 0.1F, 12) == RemeshAdvice::good);
    assert(!remesh_needs_confirm(RemeshAdvice::good));
    assert(!remesh_needs_confirm(RemeshAdvice::coarse));
    assert(remesh_needs_confirm(RemeshAdvice::far_too_coarse));
    assert(remesh_needs_confirm(RemeshAdvice::fine));
    assert(remesh_needs_confirm(RemeshAdvice::far_too_fine));
}

void join_keeps_the_finest_part_within_the_budget() {
    // Three parts: each asks for its own cell, and the finest wins.
    const float wanted[]{0.02F, 0.005F, 0.01F};
    const float near[]{1.F, 0.5F, 0.5F};
    const auto joined = join_voxel_size(wanted, near);
    assert(joined.voxel == 0.005F && !joined.limited);
    // Spread far apart, the same parts would need 2000^3 cells: the cell
    // grows until the box fits, and says so.
    const float far[]{10.F, 10.F, 10.F};
    const auto spread = join_voxel_size(wanted, far);
    assert(spread.limited && spread.voxel > 0.005F);
    const float far_cells[]{std::ceil(10.F / spread.voxel),
                            std::ceil(10.F / spread.voxel),
                            std::ceil(10.F / spread.voxel)};
    assert(static_cast<double>(far_cells[0]) * far_cells[1] * far_cells[2] <=
           static_cast<double>(kJoinMaxCells));
    // And not much coarser than the budget allows.
    assert(10.F / spread.voxel > 295.F);
    // A flat arrangement spends its budget across the plane: 10 x 10 at
    // 0.005 is 4 million cells and fits; 100 x 100 is capped near 5196.
    const float flat[]{10.F, 0.F, 10.F};
    assert(!join_voxel_size(wanted, flat).limited);
    const float wide[]{100.F, 0.F, 100.F};
    const auto plane = join_voxel_size(wanted, wide);
    assert(plane.limited && 100.F / plane.voxel > 5000.F &&
           100.F / plane.voxel <= 5197.F);
    // Nothing valid to join at.
    const float none[]{0.F, -1.F, std::numeric_limits<float>::quiet_NaN()};
    assert(join_voxel_size(none, near).voxel == 0.F);
    const float bad[]{1.F, std::numeric_limits<float>::infinity(), 1.F};
    assert(join_voxel_size(wanted, bad).voxel == 0.F);
}

} // namespace

int main() {
    default_sculpt_density_bounds_work_at_every_scale();
    rejects_only_invalid_input();
    axis_cells_are_ceiling_plus_padding();
    surface_cells_scale_with_inverse_voxel_area();
    risk_bands_follow_the_documented_exponents();
    extreme_scales_saturate_instead_of_overflowing();
    bands_are_configurable();
    advice_warns_both_ways();
    join_keeps_the_finest_part_within_the_budget();
    std::cout << "remesh cost model ok\n";
    return 0;
}
