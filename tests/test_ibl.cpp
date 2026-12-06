#include "dcc/ibl.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace dcc;

namespace {

constexpr float kPi = 3.14159265358979323846F;

bool nearly(float a, float b, float tolerance) {
    return std::abs(a - b) <= tolerance;
}
float length(Vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

void radical_inverse_reverses_bits() {
    assert(radical_inverse_vdc(0) == 0.0F);
    assert(nearly(radical_inverse_vdc(1), 0.5F, 1e-7F));
    assert(nearly(radical_inverse_vdc(2), 0.25F, 1e-7F));
    assert(nearly(radical_inverse_vdc(3), 0.75F, 1e-7F));
    assert(nearly(radical_inverse_vdc(4), 0.125F, 1e-7F));
    // The sequence stays inside the unit interval across the whole range.
    for (std::uint32_t i = 0; i < 4096; ++i) {
        const auto [u, v] = hammersley(i, 4096);
        assert(u >= 0.0F && u < 1.0F && v >= 0.0F && v < 1.0F);
    }
}

// A uniformly bright environment must produce uniform irradiance of pi * L on
// every normal. This is the sharpest available check on the basis, the
// projection weights and the convolution constants at once.
void white_furnace_projects_to_uniform_irradiance() {
    constexpr float radiance = 0.75F;
    constexpr float target = kPi * radiance;
    auto furnace = [&](std::uint32_t h) {
        const std::uint32_t w = h * 2;
        const std::vector<float> image(static_cast<std::size_t>(w) * h * 3,
                                       radiance);
        return sh9_project_equirect(image.data(), w, h);
    };
    const auto sh = furnace(32);
    const Vec3 normals[]{{0, 0, 1},
                         {0, 0, -1},
                         {1, 0, 0},
                         {0, 1, 0},
                         {0.577F, 0.577F, 0.577F},
                         {-0.4F, 0.8F, -0.44F}};
    for (const auto &n : normals) {
        const auto e = sh9_irradiance(sh, n);
        // The residual here is the midpoint rule's discretisation error over
        // latitude, not bias: it shrinks with resolution, as asserted below.
        assert(nearly(e.x, target, 3e-3F));
        assert(nearly(e.y, e.x, 1e-5F) && nearly(e.z, e.x, 1e-5F));
    }
    // Refining the environment must converge on the analytic answer, and must
    // keep converging at sizes where a float accumulator would start to drift.
    const float coarse = std::abs(sh9_irradiance(sh, {0, 0, 1}).x - target);
    const float fine =
        std::abs(sh9_irradiance(furnace(128), {0, 0, 1}).x - target);
    const float finer =
        std::abs(sh9_irradiance(furnace(512), {0, 0, 1}).x - target);
    assert(fine < coarse);
    assert(finer < 1e-4F);
}

// A single bright hemisphere must light normals facing it far more than
// normals facing away, and the response must be smooth rather than binary.
void directional_environment_lights_the_facing_side() {
    constexpr std::uint32_t w = 64, h = 32;
    std::vector<float> image(static_cast<std::size_t>(w) * h * 3, 0.0F);
    for (std::uint32_t y = 0; y < h / 2; ++y) // upper hemisphere only (+Z)
        for (std::uint32_t x = 0; x < w; ++x)
            for (std::size_t c = 0; c < 3; ++c)
                image[(static_cast<std::size_t>(y) * w + x) * 3 + c] = 1.0F;
    const auto sh = sh9_project_equirect(image.data(), w, h);
    const float up = sh9_irradiance(sh, {0, 0, 1}).x;
    const float side = sh9_irradiance(sh, {1, 0, 0}).x;
    const float down = sh9_irradiance(sh, {0, 0, -1}).x;
    assert(up > side && side > down);
    assert(down >=
           -0.05F * up); // ringing may dip slightly below zero, not wildly
    assert(nearly(side, up * 0.5F, 0.12F * up)); // grazing sees about half
}

void degenerate_projection_input_is_rejected() {
    assert(sh9_project_equirect(nullptr, 8, 8).coefficients[0].x == 0.0F);
    const std::vector<float> pixel(3, 1.0F);
    assert(sh9_project_equirect(pixel.data(), 0, 8).coefficients[0].x == 0.0F);
    assert(sh9_project_equirect(pixel.data(), 8, 0).coefficients[0].x == 0.0F);
}

void ggx_samples_stay_on_the_hemisphere() {
    const Vec3 normal{0.0F, 0.0F, 1.0F};
    for (std::uint32_t i = 0; i < 256; ++i) {
        const auto [u1, u2] = hammersley(i, 256);
        for (const float roughness : {0.05F, 0.35F, 1.0F}) {
            const auto h = importance_sample_ggx(u1, u2, normal, roughness);
            assert(nearly(length(h), 1.0F, 1e-4F));
            assert(h.z >= -1e-5F); // never below the surface
        }
    }
    // A mirror concentrates every sample on the normal.
    const auto sharp = importance_sample_ggx(0.4F, 0.9F, normal, 0.0F);
    assert(nearly(sharp.z, 1.0F, 1e-5F));
    // Sampling around a tilted normal stays centred on that normal.
    const Vec3 tilted{1.0F, 0.0F, 0.0F};
    assert(nearly(importance_sample_ggx(0.3F, 0.7F, tilted, 0.0F).x, 1.0F,
                  1e-5F));
}

void smith_visibility_is_bounded_and_monotonic() {
    assert(nearly(smith_geometry_ibl(1.0F, 1.0F, 0.0F), 1.0F, 1e-6F));
    // Rougher surfaces shadow more at the same geometry.
    assert(smith_geometry_ibl(0.5F, 0.5F, 0.2F) >
           smith_geometry_ibl(0.5F, 0.5F, 0.9F));
    // Grazing angles shadow more than head-on ones.
    assert(smith_geometry_ibl(0.1F, 0.1F, 0.5F) <
           smith_geometry_ibl(0.9F, 0.9F, 0.5F));
    for (const float r : {0.0F, 0.5F, 1.0F})
        for (const float n : {0.05F, 0.5F, 1.0F}) {
            const float g = smith_geometry_ibl(n, n, r);
            assert(g >= 0.0F && g <= 1.0F + 1e-5F);
        }
}

void split_sum_table_conserves_energy() {
    for (const float roughness : {0.0F, 0.25F, 0.5F, 0.75F, 1.0F})
        for (const float n_dot_v : {0.05F, 0.3F, 0.7F, 1.0F}) {
            const auto [scale, bias] = integrate_brdf(n_dot_v, roughness, 512);
            assert(scale >= 0.0F && bias >= 0.0F);
            // F0 * scale + bias is a reflectance, so it can never exceed one.
            assert(scale + bias <= 1.0F + 1e-3F);
        }
    // A smooth surface viewed head-on reflects almost exactly F0.
    const auto [scale, bias] = integrate_brdf(1.0F, 0.0F, 1024);
    assert(scale > 0.95F && bias < 0.05F);
    // Roughness costs energy at a fixed viewing angle.
    assert(integrate_brdf(0.7F, 0.1F, 512)[0] >
           integrate_brdf(0.7F, 0.9F, 512)[0]);
}

void lut_is_dense_and_in_range() {
    constexpr std::uint32_t size = 16;
    const auto lut = build_brdf_lut(size, 128);
    assert(lut.size() == static_cast<std::size_t>(size) * size * 2);
    for (std::size_t i = 0; i < lut.size(); i += 2) {
        assert(std::isfinite(lut[i]) && std::isfinite(lut[i + 1]));
        assert(lut[i] >= 0.0F && lut[i] + lut[i + 1] <= 1.0F + 1e-3F);
    }
}

} // namespace

int main() {
    radical_inverse_reverses_bits();
    white_furnace_projects_to_uniform_irradiance();
    directional_environment_lights_the_facing_side();
    degenerate_projection_input_is_rejected();
    ggx_samples_stay_on_the_hemisphere();
    smith_visibility_is_bounded_and_monotonic();
    split_sum_table_conserves_energy();
    lut_is_dense_and_in_range();
    std::cout << "image-based lighting math ok\n";
    return 0;
}
