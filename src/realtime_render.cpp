#include "dcc/realtime_render.hpp"

#include "dcc/ibl.hpp"

#include <algorithm>
#include <cmath>

namespace dcc {
namespace {

constexpr float kPi = 3.14159265358979323846F;

Vec3 add(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(Vec3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
Vec3 mix(Vec3 a, Vec3 b, float t) noexcept {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t};
}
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
float smoothstep(float edge0, float edge1, float x) noexcept {
    const float t =
        std::clamp((x - edge0) / std::max(edge1 - edge0, 1e-8F), 0.F, 1.F);
    return t * t * (3.F - 2.F * t);
}

} // namespace

std::vector<PreviewLight>
realtime_scene_lights(const PreviewScene &scene, bool render_visibility,
                      std::span<const std::array<float, 16>> object_models,
                      std::span<const char> deleted) {
    std::vector<PreviewLight> lights;
    lights.reserve(8);
    std::size_t data = 0;
    for (std::size_t oi = 0;
         oi < scene.objects.size() && data < scene.lights.size(); ++oi) {
        if (scene.objects[oi].type != PreviewObjectType::light)
            continue;
        auto light = scene.lights[data++];
        if (lights.size() == 8 ||
            preview_object_hidden(scene.objects, static_cast<int>(oi),
                                  render_visibility, deleted))
            continue;
        if (oi < object_models.size()) {
            const auto &m = object_models[oi];
            const auto transform = [&](Vec3 v, float w) {
                return Vec3{m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12] * w,
                            m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13] * w,
                            m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14] * w};
            };
            light.position = transform(light.position, 1.F);
            light.direction = normalize(transform(light.direction, 0.F));
        }
        lights.push_back(light);
    }
    // Older snapshots may carry lights without corresponding outliner rows.
    while (data < scene.lights.size() && lights.size() < 8)
        lights.push_back(scene.lights[data++]);
    return lights;
}

Vec3 world_to_probe(Vec3 world) noexcept {
    return {world.x, -world.z, world.y};
}
Vec3 probe_to_world(Vec3 probe) noexcept {
    return {probe.x, probe.z, -probe.y};
}

Vec3 equirect_direction(std::uint32_t x, std::uint32_t y, std::uint32_t width,
                        std::uint32_t height) noexcept {
    if (width == 0 || height == 0)
        return {0.F, 0.F, 1.F};
    const float phi = (static_cast<float>(x) + 0.5F) *
                      (2.F * kPi / static_cast<float>(width));
    const float theta =
        (static_cast<float>(y) + 0.5F) * (kPi / static_cast<float>(height));
    const float sin_theta = std::sin(theta);
    return {sin_theta * std::cos(phi), sin_theta * std::sin(phi),
            std::cos(theta)};
}

std::vector<float> build_procedural_env(std::uint32_t width,
                                        std::uint32_t height,
                                        const SkyParams &params) {
    std::vector<float> image(static_cast<std::size_t>(width) * height * 3,
                             0.F);
    if (width == 0 || height == 0)
        return image;
    const Vec3 sun = world_to_probe(normalize(params.sun_direction));
    const float cos_inner =
        std::cos(std::max(params.sun_angular_radius * 0.6F, 1e-4F));
    const float cos_outer =
        std::cos(std::max(params.sun_angular_radius, 2e-4F));
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const Vec3 d = equirect_direction(x, y, width, height);
            // Probe +Z is world up, so d.z is the elevation cosine.
            const float up = d.z;
            Vec3 radiance;
            if (up >= 0.F) {
                // Sky brightens toward the horizon the way an overcast dome
                // does; the curve is squared so the gradient stays subtle
                // overhead.
                const float t = std::pow(std::clamp(up, 0.F, 1.F), 0.55F);
                radiance = mix(params.horizon, params.zenith, t);
            } else {
                // The ground half is not black: a floor bounce is what keeps
                // the underside of a model from reading as a hole.
                const float t = std::clamp(-up, 0.F, 1.F);
                radiance = mix(params.horizon, params.ground,
                               smoothstep(0.F, 0.35F, t));
            }
            // One disc with a soft rim. A hard-edged sun aliases badly once
            // the prefilter chain importance samples it.
            const float cos_sun = dot(d, sun);
            if (cos_sun > cos_outer) {
                const float edge = smoothstep(cos_outer, cos_inner, cos_sun);
                radiance = add(radiance, mul(params.sun_color,
                                             params.sun_intensity * edge));
            }
            radiance = mul(radiance, params.exposure);
            const auto index = (static_cast<std::size_t>(y) * width + x) * 3;
            image[index] = radiance.x;
            image[index + 1] = radiance.y;
            image[index + 2] = radiance.z;
        }
    }
    return image;
}

float prefilter_roughness(std::uint32_t level, std::uint32_t levels) noexcept {
    if (levels <= 1)
        return 0.F;
    return static_cast<float>(level) / static_cast<float>(levels - 1);
}

Vec3 sample_equirect(const float *rgb, std::uint32_t width,
                     std::uint32_t height, Vec3 direction) noexcept {
    if (rgb == nullptr || width == 0 || height == 0)
        return {};
    const Vec3 d = normalize(direction);
    float phi = std::atan2(d.y, d.x);
    if (phi < 0.F)
        phi += 2.F * kPi;
    const float theta = std::acos(std::clamp(d.z, -1.F, 1.F));
    const float fx = phi * static_cast<float>(width) / (2.F * kPi) - 0.5F;
    const float fy = theta * static_cast<float>(height) / kPi - 0.5F;
    const float x0f = std::floor(fx);
    const float y0f = std::floor(fy);
    const float tx = fx - x0f;
    const float ty = fy - y0f;
    const auto wrap_x = [width](long v) {
        const auto w = static_cast<long>(width);
        v %= w;
        return static_cast<std::uint32_t>(v < 0 ? v + w : v);
    };
    const auto clamp_y = [height](long v) {
        return static_cast<std::uint32_t>(
            std::clamp(v, 0L, static_cast<long>(height) - 1));
    };
    const std::uint32_t xs[2]{wrap_x(static_cast<long>(x0f)),
                              wrap_x(static_cast<long>(x0f) + 1)};
    const std::uint32_t ys[2]{clamp_y(static_cast<long>(y0f)),
                              clamp_y(static_cast<long>(y0f) + 1)};
    const float weight[2][2]{{(1.F - tx) * (1.F - ty), tx * (1.F - ty)},
                             {(1.F - tx) * ty, tx * ty}};
    Vec3 total{};
    for (std::size_t j = 0; j < 2; ++j)
        for (std::size_t i = 0; i < 2; ++i) {
            const auto index =
                (static_cast<std::size_t>(ys[j]) * width + xs[i]) * 3;
            total = add(total,
                        mul(Vec3{rgb[index], rgb[index + 1], rgb[index + 2]},
                            weight[j][i]));
        }
    return total;
}

std::vector<float> prefilter_env_level(const float *rgb, std::uint32_t width,
                                       std::uint32_t height,
                                       std::uint32_t out_width,
                                       std::uint32_t out_height,
                                       float roughness,
                                       std::uint32_t samples) {
    std::vector<float> out(
        static_cast<std::size_t>(out_width) * out_height * 3, 0.F);
    if (rgb == nullptr || width == 0 || height == 0 || out_width == 0 ||
        out_height == 0)
        return out;
    for (std::uint32_t y = 0; y < out_height; ++y) {
        for (std::uint32_t x = 0; x < out_width; ++x) {
            const Vec3 n = equirect_direction(x, y, out_width, out_height);
            Vec3 total{};
            float weight = 0.F;
            for (std::uint32_t s = 0; s < samples; ++s) {
                const auto [u1, u2] = hammersley(s, samples);
                const Vec3 h = importance_sample_ggx(u1, u2, n, roughness);
                // N = V = R collapses the split-sum lobe onto the reflection
                // vector, which is what lets a single chain serve every view
                // direction.
                const Vec3 l = add(mul(h, 2.F * dot(n, h)), mul(n, -1.F));
                const float n_dot_l = dot(n, l);
                if (n_dot_l <= 0.F)
                    continue;
                total = add(total, mul(sample_equirect(rgb, width, height, l),
                                       n_dot_l));
                weight += n_dot_l;
            }
            const Vec3 filtered = weight > 0.F
                                      ? mul(total, 1.F / weight)
                                      : sample_equirect(rgb, width, height, n);
            const auto index =
                (static_cast<std::size_t>(y) * out_width + x) * 3;
            out[index] = filtered.x;
            out[index + 1] = filtered.y;
            out[index + 2] = filtered.z;
        }
    }
    return out;
}

ShadowFit fit_directional_shadow(Vec3 direction, Vec3 lo, Vec3 hi,
                                 float padding) noexcept {
    ShadowFit fit;
    if (dot(direction, direction) < 1e-12F)
        return fit;
    if (hi.x < lo.x || hi.y < lo.y || hi.z < lo.z)
        return fit;
    const Vec3 forward = normalize(direction);
    const Vec3 reference = std::fabs(forward.y) > 0.99F ? Vec3{0.F, 0.F, 1.F}
                                                        : Vec3{0.F, 1.F, 0.F};
    const Vec3 right = normalize(cross(forward, reference));
    const Vec3 up = cross(right, forward);
    float min_x = 1e30F, min_y = 1e30F, min_z = 1e30F;
    float max_x = -1e30F, max_y = -1e30F, max_z = -1e30F;
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 p{(corner & 1) != 0 ? hi.x : lo.x,
                     (corner & 2) != 0 ? hi.y : lo.y,
                     (corner & 4) != 0 ? hi.z : lo.z};
        const float px = dot(right, p), py = dot(up, p), pz = dot(forward, p);
        min_x = std::min(min_x, px);
        max_x = std::max(max_x, px);
        min_y = std::min(min_y, py);
        max_y = std::max(max_y, py);
        min_z = std::min(min_z, pz);
        max_z = std::max(max_z, pz);
    }
    // A degenerate axis (a flat plane lit edge-on) still needs a non-zero
    // extent or the projection divides by zero.
    const float span =
        std::max({max_x - min_x, max_y - min_y, max_z - min_z, 1e-3F});
    const float margin = std::max(span * padding, 1e-3F);
    min_x -= margin;
    max_x += margin;
    min_y -= margin;
    max_y += margin;
    min_z -= margin;
    max_z += margin;
    const float sx = 2.F / (max_x - min_x);
    const float sy = 2.F / (max_y - min_y);
    const float sz = 2.F / (max_z - min_z);
    const float ox = -(max_x + min_x) / (max_x - min_x);
    const float oy = -(max_y + min_y) / (max_y - min_y);
    const float oz = -(max_z + min_z) / (max_z - min_z);
    // Column-major: m[c * 4 + r] is column c, row r, matching the viewport's
    // Mat4.
    auto &m = fit.view_projection;
    m[0] = right.x * sx;
    m[4] = right.y * sx;
    m[8] = right.z * sx;
    m[12] = ox;
    m[1] = up.x * sy;
    m[5] = up.y * sy;
    m[9] = up.z * sy;
    m[13] = oy;
    m[2] = forward.x * sz;
    m[6] = forward.y * sz;
    m[10] = forward.z * sz;
    m[14] = oz;
    m[3] = 0.F;
    m[7] = 0.F;
    m[11] = 0.F;
    m[15] = 1.F;
    fit.valid = true;
    return fit;
}

bool shadow_cache_stale(const ShadowCacheKey &cached,
                        const ShadowCacheKey &current) noexcept {
    return !(cached == current);
}

} // namespace dcc
