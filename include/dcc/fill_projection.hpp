#pragma once
// How a fill layer's tileable material lands on the mesh. `uv` repeats it
// across the unwrap, as the texture was always stamped. `triplanar` projects
// it along the object's three axes and blends the three by how squarely the
// surface faces each one -- Substance's tri-planar projection -- so it runs
// across UV seams and does not stretch where the unwrap does. These are the
// CPU forms of what the viewport's tri-planar fill shader computes.
#include "dcc/core.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace dcc {

enum class FillProjection : std::uint8_t { uv, triplanar };

// How sharply the planes hand over: higher keeps each face on its own plane
// and narrows the band where two blend.
inline constexpr float kDefaultTriplanarSharpness = 4.F;
inline constexpr float kMinTriplanarSharpness = 1.F;
inline constexpr float kMaxTriplanarSharpness = 32.F;

// The X, Y and Z planes' weights for a surface normal: |n|^sharpness per
// component, summing to one. A zero normal weighs the planes evenly.
[[nodiscard]] inline std::array<float, 3> triplanar_weights(Vec3 n,
                                                            float sharpness) {
    std::array<float, 3> w{std::pow(std::abs(n.x), sharpness),
                           std::pow(std::abs(n.y), sharpness),
                           std::pow(std::abs(n.z), sharpness)};
    const float sum = w[0] + w[1] + w[2];
    if (!(sum > 0.F))
        return {1.F / 3.F, 1.F / 3.F, 1.F / 3.F};
    for (auto &x : w)
        x /= sum;
    return w;
}

// Each plane's axes: the object axes its texture's u and v run along. The X
// plane reads (z, y), Y reads (x, z) and Z reads (x, y).
[[nodiscard]] inline std::array<Vec3, 2> triplanar_axes(std::size_t plane) {
    constexpr Vec3 x{1.F, 0.F, 0.F}, y{0.F, 1.F, 0.F}, z{0.F, 0.F, 1.F};
    return plane == 0   ? std::array{z, y}
           : plane == 1 ? std::array{x, z}
                        : std::array{x, y};
}

// Where a point reads each plane's tile, in repeats: the bounding box's
// corner `origin` at 0 and its longest side `extent` spanning `repeats`
// tiles, so Ctrl+U means the same as it does for a UV fill on a unit square.
[[nodiscard]] inline std::array<std::array<float, 2>, 3>
triplanar_coords(Vec3 p, Vec3 origin, float extent, float repeats) {
    const float k = extent > 0.F ? repeats / extent : repeats;
    const Vec3 q{(p.x - origin.x) * k, (p.y - origin.y) * k,
                 (p.z - origin.z) * k};
    return {{{q.z, q.y}, {q.x, q.z}, {q.x, q.y}}};
}

// The surface normal bent by the three planes' tangent-space normals (each
// decoded to -1..1): each plane's x and y are a slope along that plane's u
// and v axes, weighted and added to `n` (the UDN blend). A flat map on
// every plane gives `n` back exactly, whatever the weights, which is what
// keeps a blend band from bending the surface on its own.
[[nodiscard]] inline Vec3
triplanar_normal(const std::array<Vec3, 3> &tangent_normals, Vec3 n,
                 const std::array<float, 3> &weights) {
    Vec3 out = n;
    for (std::size_t k = 0; k < 3; ++k) {
        const auto [u, v] = triplanar_axes(k);
        const auto &t = tangent_normals[k];
        out.x += weights[k] * (u.x * t.x + v.x * t.y);
        out.y += weights[k] * (u.y * t.x + v.y * t.y);
        out.z += weights[k] * (u.z * t.x + v.z * t.y);
    }
    const float len = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return len > 0.F ? Vec3{out.x / len, out.y / len, out.z / len} : n;
}

} // namespace dcc
