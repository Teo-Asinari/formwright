#include "dcc/texture_paint.hpp"

#include <algorithm>
#include <cmath>

namespace dcc {
namespace {

constexpr double kAreaEpsilon = 1e-20;

double triangle_surface_area(Vec3 a, Vec3 b, Vec3 c) {
    const double abx = static_cast<double>(b.x) - a.x;
    const double aby = static_cast<double>(b.y) - a.y;
    const double abz = static_cast<double>(b.z) - a.z;
    const double acx = static_cast<double>(c.x) - a.x;
    const double acy = static_cast<double>(c.y) - a.y;
    const double acz = static_cast<double>(c.z) - a.z;
    const double cx = aby * acz - abz * acy;
    const double cy = abz * acx - abx * acz;
    const double cz = abx * acy - aby * acx;
    return 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
}

double triangle_uv_area(const SeamVertex &a, const SeamVertex &b,
                        const SeamVertex &c) {
    const double abu = static_cast<double>(b.u) - a.u;
    const double abv = static_cast<double>(b.v) - a.v;
    const double acu = static_cast<double>(c.u) - a.u;
    const double acv = static_cast<double>(c.v) - a.v;
    return 0.5 * std::abs(abu * acv - abv * acu);
}

double triangle_stretch(const SeamVertex &a, const SeamVertex &b,
                        const SeamVertex &c) {
    const double abx = static_cast<double>(b.position.x) - a.position.x;
    const double aby = static_cast<double>(b.position.y) - a.position.y;
    const double abz = static_cast<double>(b.position.z) - a.position.z;
    const double acx = static_cast<double>(c.position.x) - a.position.x;
    const double acy = static_cast<double>(c.position.y) - a.position.y;
    const double acz = static_cast<double>(c.position.z) - a.position.z;
    const double x1 = std::sqrt(abx * abx + aby * aby + abz * abz);
    if (x1 <= kAreaEpsilon)
        return 0.0;

    const double x2 = (abx * acx + aby * acy + abz * acz) / x1;
    const double ac2 = acx * acx + acy * acy + acz * acz;
    const double y2_squared = std::max(0.0, ac2 - x2 * x2);
    const double y2 = std::sqrt(y2_squared);
    if (y2 <= kAreaEpsilon)
        return 0.0;

    const double du1 = static_cast<double>(b.u) - a.u;
    const double dv1 = static_cast<double>(b.v) - a.v;
    const double du2 = static_cast<double>(c.u) - a.u;
    const double dv2 = static_cast<double>(c.v) - a.v;
    const double j00 = du1 / x1;
    const double j10 = dv1 / x1;
    const double j01 = (du2 - j00 * x2) / y2;
    const double j11 = (dv2 - j10 * x2) / y2;

    const double s00 = j00 * j00 + j10 * j10;
    const double s01 = j00 * j01 + j10 * j11;
    const double s11 = j01 * j01 + j11 * j11;
    const double trace = s00 + s11;
    const double disc =
        std::sqrt(std::max(0.0, (s00 - s11) * (s00 - s11) + 4.0 * s01 * s01));
    const double largest = 0.5 * (trace + disc);
    const double smallest = 0.5 * (trace - disc);
    if (smallest <= kAreaEpsilon || largest <= kAreaEpsilon)
        return 0.0;
    return std::sqrt(largest / smallest);
}

UvTriangleMetrics triangle_metrics(const SeamVertex &a, const SeamVertex &b,
                                   const SeamVertex &c,
                                   const UvMetricTransform &transform) {
    const auto edge = [&](Vec3 p) {
        const std::array<double, 3> delta{
            static_cast<double>(p.x) - a.position.x,
            static_cast<double>(p.y) - a.position.y,
            static_cast<double>(p.z) - a.position.z};
        const auto &m = transform.linear;
        return std::array<double, 3>{
            m[0] * delta[0] + m[3] * delta[1] + m[6] * delta[2],
            m[1] * delta[0] + m[4] * delta[1] + m[7] * delta[2],
            m[2] * delta[0] + m[5] * delta[1] + m[8] * delta[2]};
    };
    const auto ab = edge(b.position), ac = edge(c.position);
    const std::array<double, 3> cross{ab[1] * ac[2] - ab[2] * ac[1],
                                      ab[2] * ac[0] - ab[0] * ac[2],
                                      ab[0] * ac[1] - ab[1] * ac[0]};
    const auto length = [](const auto &v) {
        return std::hypot(v[0], v[1], v[2]);
    };
    const double area2 = length(cross), x1 = length(ab);
    UvTriangleMetrics out{area2 * 0.5, triangle_uv_area(a, b, c), 0};
    if (!std::isfinite(area2) || !std::isfinite(out.uv_area) || area2 <= 0 ||
        x1 <= 0)
        return {};
    const double x2 = (ab[0] * ac[0] + ab[1] * ac[1] + ab[2] * ac[2]) / x1;
    const double y2 = area2 / x1;
    const double j00 = (static_cast<double>(b.u) - a.u) / x1;
    const double j10 = (static_cast<double>(b.v) - a.v) / x1;
    const double j01 = (static_cast<double>(c.u) - a.u - j00 * x2) / y2;
    const double j11 = (static_cast<double>(c.v) - a.v - j10 * x2) / y2;
    const double trace = j00 * j00 + j10 * j10 + j01 * j01 + j11 * j11;
    const double determinant = j00 * j11 - j01 * j10;
    const double discriminant = std::sqrt(
        std::max(0.0, trace * trace - 4 * determinant * determinant));
    // Product of the singular values is |det J|. This avoids cancellation
    // when the smaller eigenvalue is tiny on a highly distorted triangle.
    if (determinant != 0)
        out.stretch = std::max(1.0, (trace + discriminant) * 0.5 /
                                        std::abs(determinant));
    return out;
}

} // namespace

double
UvIslandMetrics::texels_per_unit(std::uint32_t resolution) const noexcept {
    if (!valid() || resolution == 0)
        return 0.0;
    return static_cast<double>(resolution) * std::sqrt(uv_area / surface_area);
}

bool UvIslandMetrics::valid() const noexcept {
    return surface_area > kAreaEpsilon && uv_area > kAreaEpsilon &&
           std::isfinite(surface_area) && std::isfinite(uv_area);
}

double UvTriangleMetrics::density() const noexcept {
    return valid() ? std::sqrt(uv_area / surface_area) : 0;
}
bool UvTriangleMetrics::valid() const noexcept {
    return surface_area > 0 && uv_area > 0 && stretch >= 1 &&
           std::isfinite(surface_area) && std::isfinite(uv_area) &&
           std::isfinite(stretch);
}
std::vector<UvTriangleMetrics>
measure_uv_triangles(std::span<const SeamVertex> vertices,
                     std::span<const std::uint32_t> indices,
                     const UvMetricTransform &transform) {
    std::vector<UvTriangleMetrics> result(indices.size() / 3);
    for (std::size_t t = 0; t < result.size(); ++t) {
        const auto a = indices[t * 3], b = indices[t * 3 + 1],
                   c = indices[t * 3 + 2];
        if (a < vertices.size() && b < vertices.size() && c < vertices.size())
            result[t] = triangle_metrics(vertices[a], vertices[b], vertices[c],
                                         transform);
    }
    return result;
}
double
uv_average_density(std::span<const UvTriangleMetrics> metrics) noexcept {
    double surface = 0, uv = 0;
    for (const auto &m : metrics) {
        surface += m.surface_area;
        uv += m.uv_area;
    }
    return surface > 0 && uv > 0 ? std::sqrt(uv / surface) : 0;
}
float uv_diagnostic_value(UvVisualization mode,
                          const UvTriangleMetrics &metric,
                          double reference) noexcept {
    if (!metric.valid())
        return 0;
    if (mode == UvVisualization::density) {
        if (!(reference > 0) || !std::isfinite(reference))
            return 0;
        return static_cast<float>(std::clamp(
            0.65 + 0.18 * std::log2(metric.density() / reference), 0.18, 1.0));
    }
    if (mode == UvVisualization::stretch)
        return static_cast<float>(
            std::clamp(1.0 - 0.205 * std::log2(metric.stretch), 0.18, 1.0));
    return 1;
}

std::array<float, 3> uv_density_tint(double density,
                                     double reference) noexcept {
    if (!(density > 0) || !(reference > 0) || !std::isfinite(density) ||
        !std::isfinite(reference))
        return {1.F, 1.F, 1.F};
    const double t =
        std::clamp(std::log2(density / reference) / kUvDensityTintOctaves,
                   -1.0, 1.0);
    const auto &end = t < 0 ? kUvDensityBelow : kUvDensityAbove;
    const auto f = static_cast<float>(std::abs(t));
    return {1.F + f * (end[0] - 1.F), 1.F + f * (end[1] - 1.F),
            1.F + f * (end[2] - 1.F)};
}

std::vector<UvIslandMetrics>
measure_uv_islands(std::span<const SeamVertex> vertices,
                   std::span<const std::uint32_t> indices,
                   std::span<const std::uint32_t> triangle_islands,
                   std::size_t island_count) {
    std::vector<UvIslandMetrics> result(island_count);
    const std::size_t triangle_count =
        std::min(indices.size() / 3, triangle_islands.size());
    for (std::size_t triangle = 0; triangle < triangle_count; ++triangle) {
        const auto island = triangle_islands[triangle];
        if (island >= result.size())
            continue;
        const auto ia = indices[triangle * 3];
        const auto ib = indices[triangle * 3 + 1];
        const auto ic = indices[triangle * 3 + 2];
        if (ia >= vertices.size() || ib >= vertices.size() ||
            ic >= vertices.size())
            continue;
        const auto &a = vertices[ia];
        const auto &b = vertices[ib];
        const auto &c = vertices[ic];
        auto &metrics = result[island];
        metrics.surface_area +=
            triangle_surface_area(a.position, b.position, c.position);
        metrics.uv_area += triangle_uv_area(a, b, c);
        metrics.max_stretch =
            std::max(metrics.max_stretch, triangle_stretch(a, b, c));
        ++metrics.triangles;
    }
    return result;
}

} // namespace dcc
