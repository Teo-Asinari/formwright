#include "dcc/ibl.hpp"

#include <algorithm>
#include <cmath>

namespace dcc {
namespace {

constexpr float kPi = 3.14159265358979323846F;

Vec3 add(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(Vec3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec3 cross(Vec3 a, Vec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 normalize(Vec3 a) noexcept {
    const float n = std::sqrt(dot(a, a));
    return n > 1e-20F ? Vec3{a.x / n, a.y / n, a.z / n} : Vec3{0.F, 0.F, 1.F};
}

} // namespace

std::array<float, 9> sh9_basis(Vec3 d) noexcept {
    return {0.282095F,
            0.488603F * d.y,
            0.488603F * d.z,
            0.488603F * d.x,
            1.092548F * d.x * d.y,
            1.092548F * d.y * d.z,
            0.315392F * (3.0F * d.z * d.z - 1.0F),
            1.092548F * d.x * d.z,
            0.546274F * (d.x * d.x - d.y * d.y)};
}

void sh9_accumulate(Sh9 &sh, Vec3 direction, Vec3 radiance,
                    float solid_angle) noexcept {
    const auto basis = sh9_basis(direction);
    for (std::size_t i = 0; i < 9; ++i)
        sh.coefficients[i] =
            add(sh.coefficients[i], mul(radiance, basis[i] * solid_angle));
}

Vec3 sh9_irradiance(const Sh9 &sh, Vec3 normal) noexcept {
    // Convolving the environment with the clamped-cosine lobe collapses to one
    // constant per band (Ramamoorthi & Hanrahan): pi, 2pi/3, pi/4.
    constexpr float a0 = kPi;
    constexpr float a1 = 2.0F * kPi / 3.0F;
    constexpr float a2 = kPi / 4.0F;
    constexpr std::array<float, 9> band{a0, a1, a1, a1, a2, a2, a2, a2, a2};
    const auto basis = sh9_basis(normalize(normal));
    Vec3 total{};
    for (std::size_t i = 0; i < 9; ++i)
        total = add(total, mul(sh.coefficients[i], band[i] * basis[i]));
    return total;
}

Sh9 sh9_project_equirect(const float *rgb, std::uint32_t width,
                         std::uint32_t height) {
    Sh9 sh;
    if (rgb == nullptr || width == 0 || height == 0)
        return sh;
    // A production environment map is millions of texels, so the running sums
    // are kept in double. Accumulating this many terms in float loses enough
    // precision to show up as a visible tint in the irradiance.
    std::array<std::array<double, 3>, 9> total{};
    // Row 0 is +Z (the pole); phi sweeps +X towards +Y. The shader samples
    // with the matching convention.
    const double d_phi = 2.0 * static_cast<double>(kPi) / width;
    const double d_theta = static_cast<double>(kPi) / height;
    for (std::uint32_t y = 0; y < height; ++y) {
        const double theta = (y + 0.5) * d_theta;
        const double sin_theta = std::sin(theta);
        const double cos_theta = std::cos(theta);
        // Texel solid angle shrinks towards the poles, which is what keeps the
        // projection from over-weighting them.
        const double solid_angle = d_phi * d_theta * sin_theta;
        for (std::uint32_t x = 0; x < width; ++x) {
            const double phi = (x + 0.5) * d_phi;
            const Vec3 direction{static_cast<float>(sin_theta * std::cos(phi)),
                                 static_cast<float>(sin_theta * std::sin(phi)),
                                 static_cast<float>(cos_theta)};
            const auto basis = sh9_basis(direction);
            const auto *texel =
                rgb + (static_cast<std::size_t>(y) * width + x) * 3;
            for (std::size_t i = 0; i < 9; ++i) {
                const double weight =
                    static_cast<double>(basis[i]) * solid_angle;
                total[i][0] += texel[0] * weight;
                total[i][1] += texel[1] * weight;
                total[i][2] += texel[2] * weight;
            }
        }
    }
    for (std::size_t i = 0; i < 9; ++i)
        sh.coefficients[i] = {static_cast<float>(total[i][0]),
                              static_cast<float>(total[i][1]),
                              static_cast<float>(total[i][2])};
    return sh;
}

float radical_inverse_vdc(std::uint32_t bits) noexcept {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<float>(bits) * 2.3283064365386963e-10F; // / 2^32
}

std::array<float, 2> hammersley(std::uint32_t index,
                                std::uint32_t count) noexcept {
    const float u =
        count == 0 ? 0.0F
                   : static_cast<float>(index) / static_cast<float>(count);
    return {u, radical_inverse_vdc(index)};
}

Vec3 importance_sample_ggx(float u1, float u2, Vec3 normal,
                           float roughness) noexcept {
    const float alpha = roughness * roughness;
    const float phi = 2.0F * kPi * u1;
    // Inverting the GGX NDF's CDF; at alpha = 0 this collapses to the normal.
    const float denominator = 1.0F + (alpha * alpha - 1.0F) * u2;
    const float cos_theta =
        std::sqrt(std::max(0.0F, (1.0F - u2) / std::max(denominator, 1e-8F)));
    const float sin_theta =
        std::sqrt(std::max(0.0F, 1.0F - cos_theta * cos_theta));
    const Vec3 tangent_h{sin_theta * std::cos(phi), sin_theta * std::sin(phi),
                         cos_theta};

    const Vec3 n = normalize(normal);
    const Vec3 up =
        std::fabs(n.z) < 0.999F ? Vec3{0.F, 0.F, 1.F} : Vec3{1.F, 0.F, 0.F};
    const Vec3 tangent = normalize(cross(up, n));
    const Vec3 bitangent = cross(n, tangent);
    return normalize(
        add(add(mul(tangent, tangent_h.x), mul(bitangent, tangent_h.y)),
            mul(n, tangent_h.z)));
}

float smith_geometry_ibl(float n_dot_v, float n_dot_l,
                         float roughness) noexcept {
    // The IBL remap k = alpha/2, distinct from the direct-lighting (r+1)^2/8.
    const float alpha = roughness * roughness;
    const float k = alpha * 0.5F;
    const float gv = n_dot_v / std::max(n_dot_v * (1.0F - k) + k, 1e-8F);
    const float gl = n_dot_l / std::max(n_dot_l * (1.0F - k) + k, 1e-8F);
    return gv * gl;
}

std::array<float, 2> integrate_brdf(float n_dot_v, float roughness,
                                    std::uint32_t samples) noexcept {
    n_dot_v = std::clamp(n_dot_v, 1e-4F, 1.0F);
    const Vec3 view{std::sqrt(std::max(0.0F, 1.0F - n_dot_v * n_dot_v)), 0.0F,
                    n_dot_v};
    constexpr Vec3 normal{0.0F, 0.0F, 1.0F};
    float scale = 0.0F;
    float bias = 0.0F;
    for (std::uint32_t i = 0; i < samples; ++i) {
        const auto [u1, u2] = hammersley(i, samples);
        const Vec3 h = importance_sample_ggx(u1, u2, normal, roughness);
        const float v_dot_h = dot(view, h);
        const Vec3 light = add(mul(h, 2.0F * v_dot_h), mul(view, -1.0F));
        if (light.z <= 0.0F)
            continue;
        const float n_dot_l = light.z;
        const float n_dot_h = std::max(h.z, 0.0F);
        const float vh = std::max(v_dot_h, 0.0F);
        const float g = smith_geometry_ibl(n_dot_v, n_dot_l, roughness);
        // The pdf and the BRDF share terms; what survives is this visibility
        // ratio.
        const float g_vis = g * vh / std::max(n_dot_h * n_dot_v, 1e-8F);
        // Splitting Schlick's Fresnel lets F0 be factored out of the integral.
        const float fc = std::pow(1.0F - vh, 5.0F);
        scale += (1.0F - fc) * g_vis;
        bias += fc * g_vis;
    }
    const float inv = samples == 0 ? 0.0F : 1.0F / static_cast<float>(samples);
    return {scale * inv, bias * inv};
}

std::vector<float> build_brdf_lut(std::uint32_t size, std::uint32_t samples) {
    std::vector<float> lut(static_cast<std::size_t>(size) * size * 2, 0.0F);
    for (std::uint32_t y = 0; y < size; ++y) {
        const float roughness =
            (static_cast<float>(y) + 0.5F) / static_cast<float>(size);
        for (std::uint32_t x = 0; x < size; ++x) {
            const float n_dot_v =
                (static_cast<float>(x) + 0.5F) / static_cast<float>(size);
            const auto texel = integrate_brdf(n_dot_v, roughness, samples);
            const auto index = (static_cast<std::size_t>(y) * size + x) * 2;
            lut[index] = texel[0];
            lut[index + 1] = texel[1];
        }
    }
    return lut;
}

} // namespace dcc
