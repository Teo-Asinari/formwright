#include "dcc/remesh_cost.hpp"

#include <algorithm>

#include <cmath>
#include <limits>

namespace dcc {
namespace {

// Saturating multiply, so an absurd scale reports the cap instead of wrapping.
std::uint64_t saturating_multiply(std::uint64_t a, std::uint64_t b) noexcept {
    if (a == 0 || b == 0)
        return 0;
    if (a > kSaturationCap / b)
        return kSaturationCap;
    return a * b;
}

} // namespace

float default_sculpt_voxel_size(const float extent[3]) noexcept {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(extent[i]) || extent[i] < 0.F)
            return 0.F;
    return std::max({extent[0], extent[1], extent[2]}) /
           static_cast<float>(kDefaultSculptResolution);
}

JoinVoxel join_voxel_size(std::span<const float> part_voxels,
                          const float combined_extent[3],
                          std::uint64_t max_cells) noexcept {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(combined_extent[i]) || combined_extent[i] < 0.F)
            return {};
    float voxel = std::numeric_limits<float>::infinity();
    for (const float wanted : part_voxels)
        if (std::isfinite(wanted) && wanted > 0.F)
            voxel = std::min(voxel, wanted);
    if (!std::isfinite(voxel) || max_cells == 0)
        return {};
    const auto cells = [&](float size) {
        double product = 1.0;
        for (int i = 0; i < 3; ++i)
            product *= std::max(
                1.0,
                std::ceil(static_cast<double>(combined_extent[i]) / size));
        return product;
    };
    const auto budget = static_cast<double>(max_cells);
    bool limited = false;
    // Scaling by the cube root of the overshoot lands on the budget for a
    // box that is not flat; a flat axis, held at one cell, needs a step or
    // two more.
    for (int step = 0; step < 64; ++step) {
        const double count = cells(voxel);
        if (count <= budget)
            break;
        limited = true;
        voxel = static_cast<float>(static_cast<double>(voxel) *
                                   std::cbrt(count / budget) * 1.0001);
        if (!std::isfinite(voxel))
            return {};
    }
    return {voxel, limited};
}

RemeshEstimate estimate_remesh(const float extent[3], float voxel_size,
                               float area, std::uint32_t padding,
                               double yellow_exp, double red_exp) noexcept {
    RemeshEstimate result;
    if (!std::isfinite(voxel_size) || voxel_size <= 0.0F ||
        !std::isfinite(area))
        return result;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(extent[i]) || extent[i] < 0.0F)
            return result;

    result.valid = true;
    const double v = static_cast<double>(voxel_size);
    std::uint64_t bounding = 1;
    double longest = 0.0;
    for (int i = 0; i < 3; ++i) {
        const double d = static_cast<double>(extent[i]);
        longest = std::max(longest, d);
        const double raw = std::ceil(d / v);
        // Clamp before the cast: a huge extent over a tiny voxel overflows
        // uint64.
        const double padded = std::min(raw + static_cast<double>(padding),
                                       static_cast<double>(kSaturationCap));
        result.axis_cells[i] = static_cast<std::uint64_t>(padded);
        bounding = saturating_multiply(bounding, result.axis_cells[i]);
    }
    result.bounding_cells = bounding;
    const double longest_raw =
        std::min(std::ceil(longest / v), static_cast<double>(kSaturationCap));
    result.longest_axis_cells = static_cast<std::uint64_t>(longest_raw);
    result.surface_cells = static_cast<double>(area) / (v * v);

    // Bands compare log10(bounding_cells); zero cells cannot be logged and are
    // trivially green.
    if (result.bounding_cells == 0) {
        result.risk = RemeshRisk::green;
    } else {
        const double exponent =
            std::log10(static_cast<double>(result.bounding_cells));
        result.risk = exponent >= red_exp      ? RemeshRisk::red
                      : exponent >= yellow_exp ? RemeshRisk::yellow
                                               : RemeshRisk::green;
    }
    return result;
}

const char *remesh_risk_name(RemeshRisk risk) noexcept {
    switch (risk) {
    case RemeshRisk::green:
        return "OK";
    case RemeshRisk::yellow:
        return "HEAVY";
    case RemeshRisk::red:
        return "EXTREME";
    default:
        return "INVALID";
    }
}

RemeshAdvice remesh_advice(const RemeshEstimate &estimate,
                           const float extent[3], float voxel_size,
                           std::size_t current_triangles) noexcept {
    if (!estimate.valid)
        return RemeshAdvice::invalid;
    // A remesh makes about two triangles per surface cell.
    const double triangles = estimate.surface_cells * 2.0;
    if (estimate.risk == RemeshRisk::red || triangles >= 2.0e7)
        return RemeshAdvice::far_too_fine;
    if (estimate.risk == RemeshRisk::yellow || triangles >= 5.0e6)
        return RemeshAdvice::fine;
    // The thinnest side the mesh has; a flat one has no thickness to lose.
    float thinnest = 0.F;
    for (int axis = 0; axis < 3; ++axis)
        if (extent[axis] > 0.F && (thinnest == 0.F || extent[axis] < thinnest))
            thinnest = extent[axis];
    const double kept =
        current_triangles >= 100 && triangles > 0.0
            ? triangles / static_cast<double>(current_triangles)
            : 1.0;
    if (estimate.longest_axis_cells < 8 || thinnest < voxel_size || kept < 0.1)
        return RemeshAdvice::far_too_coarse;
    if (estimate.longest_axis_cells < 24 || thinnest < voxel_size * 3.F ||
        kept < 0.5)
        return RemeshAdvice::coarse;
    return RemeshAdvice::good;
}

const char *remesh_advice_text(RemeshAdvice advice) noexcept {
    switch (advice) {
    case RemeshAdvice::good:
        return "Good size";
    case RemeshAdvice::coarse:
        return "Low res: detail will be lost";
    case RemeshAdvice::far_too_coarse:
        return "Too low res: will destroy the shape";
    case RemeshAdvice::fine:
        return "High res: slow, and a heavy mesh";
    case RemeshAdvice::far_too_fine:
        return "Too high res: may stall or run out of memory";
    default:
        return "Invalid size";
    }
}

bool remesh_needs_confirm(RemeshAdvice advice) noexcept {
    return advice == RemeshAdvice::far_too_coarse ||
           advice == RemeshAdvice::fine ||
           advice == RemeshAdvice::far_too_fine;
}

} // namespace dcc
