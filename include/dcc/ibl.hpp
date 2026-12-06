#pragma once

#include "dcc/core.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace dcc {

// Image-based lighting math for the real-time PBR viewport.
//
// Everything here is pure so it can be verified without a graphics context.
// The GPU passes consume the same functions: the irradiance probe is projected
// once on the CPU, and the split-sum BRDF lookup table is baked once and
// uploaded, so the shader only does two texture fetches and a lerp.

// Order-2 (nine coefficient) spherical harmonics, the standard cheap
// representation of diffuse environment lighting. Irradiance from a Lambertian
// surface is almost entirely captured by these bands.
struct Sh9 {
    std::array<Vec3, 9> coefficients{};
};

// Evaluates the nine real SH basis functions for a unit direction.
[[nodiscard]] std::array<float, 9> sh9_basis(Vec3 direction) noexcept;

// Accumulates one radiance sample covering `solid_angle` steradians.
void sh9_accumulate(Sh9 &sh, Vec3 direction, Vec3 radiance,
                    float solid_angle) noexcept;

// Irradiance E(n) arriving at a surface with the given normal. Lambertian
// outgoing radiance is E(n) * albedo / pi.
[[nodiscard]] Vec3 sh9_irradiance(const Sh9 &sh, Vec3 normal) noexcept;

// Projects an equirectangular latitude/longitude radiance map. `rgb` is
// row-major, three floats per texel, with row 0 at +Y (the standard HDR
// environment layout).
[[nodiscard]] Sh9 sh9_project_equirect(const float *rgb, std::uint32_t width,
                                       std::uint32_t height);

// Van der Corput radical inverse in base 2, the second Hammersley coordinate.
[[nodiscard]] float radical_inverse_vdc(std::uint32_t bits) noexcept;
[[nodiscard]] std::array<float, 2> hammersley(std::uint32_t index,
                                              std::uint32_t count) noexcept;

// GGX/Trowbridge-Reitz importance sample around `normal`. `roughness` is
// perceptual; alpha = roughness^2.
[[nodiscard]] Vec3 importance_sample_ggx(float u1, float u2, Vec3 normal,
                                         float roughness) noexcept;

// Smith height-correlated visibility with the IBL k = alpha/2 remap, which is
// the variant the split-sum approximation is derived against.
[[nodiscard]] float smith_geometry_ibl(float n_dot_v, float n_dot_l,
                                       float roughness) noexcept;

// One texel of the split-sum BRDF table: the scale and bias applied to F0.
[[nodiscard]] std::array<float, 2>
integrate_brdf(float n_dot_v, float roughness,
               std::uint32_t samples = 1024) noexcept;

// Bakes the full table as tightly packed RG float pairs, `size` by `size`,
// with x = N.V and y = roughness, both sampled at texel centres.
[[nodiscard]] std::vector<float> build_brdf_lut(std::uint32_t size,
                                                std::uint32_t samples = 1024);

} // namespace dcc
