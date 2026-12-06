// Path tracer shading: texture lookup, surface resolution, the metallic/
// roughness BSDF, and environment importance sampling.

#include "path_trace_internal.hpp"

#include "dcc/detail_maps.hpp"
#include "dcc/realtime_render.hpp"
#include <algorithm>

namespace dcc::trace {
namespace {

using Texel = std::array<float, 4>;

Texel fetch(const Texture &t, std::int64_t x, std::int64_t y) {
    const auto w = static_cast<std::int64_t>(t.width);
    const auto h = static_cast<std::int64_t>(t.height);
    x %= w;
    y %= h;
    if (x < 0)
        x += w;
    if (y < 0)
        y += h;
    const auto i = static_cast<std::size_t>((y * w + x) * 4);
    constexpr float kByte = 1.F / 255.F;
    return {t.rgba[i] * kByte, t.rgba[i + 1] * kByte, t.rgba[i + 2] * kByte,
            t.rgba[i + 3] * kByte};
}

// Bilinear with repeat wrap. Row 0 is v = 0, matching the GL upload.
Texel sample(const Texture &t, float u, float v) {
    const float fx = u * static_cast<float>(t.width) - 0.5F;
    const float fy = v * static_cast<float>(t.height) - 0.5F;
    const float x0 = std::floor(fx), y0 = std::floor(fy);
    const float tx = fx - x0, ty = fy - y0;
    const auto ix = static_cast<std::int64_t>(x0);
    const auto iy = static_cast<std::int64_t>(y0);
    const Texel a = fetch(t, ix, iy), b = fetch(t, ix + 1, iy);
    const Texel c = fetch(t, ix, iy + 1), d = fetch(t, ix + 1, iy + 1);
    Texel out{};
    for (std::size_t k = 0; k < 4; ++k) {
        const float top = a[k] + (b[k] - a[k]) * tx;
        const float bottom = c[k] + (d[k] - c[k]) * tx;
        out[k] = top + (bottom - top) * ty;
    }
    return out;
}

Vec3 rgb(const Texel &t) { return {t[0], t[1], t[2]}; }
Vec3 to_linear(Vec3 c) {
    return {std::pow(std::max(c.x, 0.F), 2.2F),
            std::pow(std::max(c.y, 0.F), 2.2F),
            std::pow(std::max(c.z, 0.F), 2.2F)};
}

struct MapLookup {
    const TraceScene &scene;
    const Material &material;
    float u, v;
    [[nodiscard]] const Texture *texture(std::size_t channel) const {
        const auto id = material.maps[channel];
        return id < 0 ? nullptr
                      : &scene.textures[static_cast<std::size_t>(id)];
    }
    [[nodiscard]] Texel at(std::size_t channel) const {
        return sample(*texture(channel), u, v);
    }
};

struct TangentFrame {
    Vec3 t, b;
};

TangentFrame tangent_frame(const TriangleGeometry &tri,
                           const TriangleShading &s, Vec3 n) {
    const float du1 = s.uv[2] - s.uv[0], dv1 = s.uv[3] - s.uv[1];
    const float du2 = s.uv[4] - s.uv[0], dv2 = s.uv[5] - s.uv[1];
    const float det = du1 * dv2 - du2 * dv1;
    const Frame fallback(n);
    if (std::abs(det) < 1e-12F)
        return {fallback.t, fallback.b};
    const float r = 1.F / det;
    Vec3 t = (tri.e1 * dv2 - tri.e2 * dv1) * r;
    Vec3 b = (tri.e2 * du1 - tri.e1 * du2) * r;
    t = normalize(t - n * dot(n, t));
    b = normalize(b - n * dot(n, b) - t * dot(t, b));
    return {t, b};
}

// Normal map and painted height, both in tangent space.
Vec3 perturbed_normal(const MapLookup &maps, const TangentFrame &frame, Vec3 n,
                      float height_strength) {
    Vec3 tn{0.F, 0.F, 1.F};
    if (const auto *normal = maps.texture(3); normal != nullptr) {
        const Texel t = sample(*normal, maps.u, maps.v);
        tn = {t[0] * 2.F - 1.F, t[1] * 2.F - 1.F, t[2] * 2.F - 1.F};
    }
    if (const auto *height = maps.texture(4); height != nullptr) {
        const float du = 1.F / static_cast<float>(height->width);
        const float dv = 1.F / static_cast<float>(height->height);
        const auto h = [&](float u, float v) {
            return sample(*height, u, v)[0];
        };
        tn.x -= (h(maps.u + du, maps.v) - h(maps.u - du, maps.v)) * 0.5F *
                height_strength;
        tn.y -= (h(maps.u, maps.v + dv) - h(maps.u, maps.v - dv)) * 0.5F *
                height_strength;
    }
    return normalize(frame.t * tn.x + frame.b * tn.y + n * tn.z);
}

// Blender's dielectric F0: ((ior - 1) / (ior + 1))^2, times twice the
// specular level and the tint.
Vec3 dielectric_f0(const BsdfInputs &b) {
    const float r = (b.ior - 1.F) / (b.ior + 1.F);
    const float f = r * r * 2.F * b.specular_level;
    return max3(min3(b.specular_tint * f, Vec3{1.F, 1.F, 1.F}), Vec3{});
}

void resolve_layers(const BsdfInputs &b, SurfacePoint &p) {
    p.alpha_mode = b.alpha_mode;
    p.alpha_cutoff = b.alpha_cutoff;
    p.f0_dielectric = dielectric_f0(b);
    p.transmission = std::clamp(b.transmission, 0.F, 1.F);
    const float ior = std::max(b.ior, 1.0001F);
    p.eta = p.inside ? 1.F / ior : ior;
    p.coat = std::clamp(b.coat, 0.F, 1.F);
    const float coat_rough = std::clamp(b.coat_roughness, 0.045F, 1.F);
    p.coat_alpha = std::max(coat_rough * coat_rough, 1e-3F);
    p.sheen = std::clamp(b.sheen, 0.F, 1.F);
    const float sheen_rough = std::clamp(b.sheen_roughness, 0.07F, 1.F);
    p.sheen_alpha = sheen_rough * sheen_rough;
    p.sheen_tint = b.sheen_tint;
}

void resolve_material(const MapLookup &maps, const TraceSettings &settings,
                      SurfacePoint &p) {
    const Material &m = maps.material;
    const bool base_map = maps.texture(0) != nullptr;
    const Texel base = base_map ? maps.at(0) : Texel{};
    p.base_color = base_map ? to_linear(rgb(base)) : m.base_color;
    p.alpha = std::clamp(m.bsdf.alpha * (base_map ? base[3] : 1.F), 0.F, 1.F);
    const float rough =
        maps.texture(1) != nullptr ? maps.at(1)[0] : m.roughness;
    p.roughness = std::clamp(rough, 0.045F, 1.F);
    const float metal =
        maps.texture(2) != nullptr ? maps.at(2)[0] : m.metallic;
    p.metallic = std::clamp(metal, 0.F, 1.F);
    // An emissive map stands for the emission colour, as a texture linked
    // to Blender's Emission Color does.
    const Vec3 emission = maps.texture(5) != nullptr
                              ? to_linear(rgb(maps.at(5)))
                              : m.bsdf.emission_color;
    // The painted maps are premultiplied: an unpainted texel is the
    // material's own value.
    float strength = m.bsdf.emission_strength;
    if (maps.texture(kTraceEmissionStrength) != nullptr) {
        const Texel s = maps.at(kTraceEmissionStrength);
        strength =
            s[0] * kTraceEmissionStrengthRange + strength * (1.F - s[3]);
    }
    p.emission = emission * (strength * settings.emission_strength);
    const float sss = maps.texture(kTraceSubsurface) != nullptr
                          ? maps.at(kTraceSubsurface)[0]
                          : m.subsurface;
    p.subsurface = std::clamp(sss, 0.F, 1.F) * (1.F - p.metallic);
    Vec3 radius = m.subsurface_radius;
    const bool radius_map = maps.texture(kTraceSubsurfaceRadius) != nullptr;
    const bool scale_map = maps.texture(kTraceSubsurfaceScale) != nullptr;
    if (radius_map || scale_map) {
        const float top = std::max({radius.x, radius.y, radius.z, 0.F});
        Vec3 colour = top > 0.F ? radius * (1.F / top) : Vec3{1.F, 0.2F, 0.1F};
        float scale = top;
        if (radius_map) {
            const Texel t = maps.at(kTraceSubsurfaceRadius);
            colour = rgb(t) + colour * (1.F - t[3]);
        }
        if (scale_map) {
            const Texel t = maps.at(kTraceSubsurfaceScale);
            scale = t[0] * kTraceSubsurfaceScaleRange + scale * (1.F - t[3]);
        }
        radius = colour * scale;
    }
    p.subsurface_radius = radius * settings.subsurface_scale;
    resolve_layers(m.bsdf, p);
}

Vec3 schlick(float cos_theta, Vec3 f0) {
    const float m = std::clamp(1.F - cos_theta, 0.F, 1.F);
    const float m5 = m * m * m * m * m;
    return f0 + (Vec3{1.F, 1.F, 1.F} - f0) * m5;
}

float ggx_d(float noh, float a) {
    const float a2 = a * a;
    const float d = noh * noh * (a2 - 1.F) + 1.F;
    return a2 / std::max(kPi * d * d, 1e-12F);
}

float smith_vis(float nov, float nol, float a) {
    const float a2 = a * a;
    const float gv = nol * std::sqrt(nov * nov * (1.F - a2) + a2);
    const float gl = nov * std::sqrt(nol * nol * (1.F - a2) + a2);
    return 0.5F / std::max(gv + gl, 1e-8F);
}

float smith_g1(float nov, float a) {
    const float a2 = a * a;
    return 2.F * nov / (nov + std::sqrt(a2 + (1.F - a2) * nov * nov));
}

float schlick1(float cos_theta, float f0) {
    const float m = std::clamp(1.F - cos_theta, 0.F, 1.F);
    const float m5 = m * m * m * m * m;
    return f0 + (1.F - f0) * m5;
}

// Exact Fresnel reflectance of a dielectric, `eta` the far side's index
// over the near side's; 1 past the critical angle.
float fresnel_dielectric(float cos_i, float eta) {
    cos_i = std::clamp(cos_i, -1.F, 1.F);
    if (cos_i < 0.F) {
        eta = 1.F / eta;
        cos_i = -cos_i;
    }
    const float sin2_t = (1.F - cos_i * cos_i) / (eta * eta);
    if (sin2_t >= 1.F)
        return 1.F;
    const float cos_t = std::sqrt(1.F - sin2_t);
    const float parallel = (eta * cos_i - cos_t) / (eta * cos_i + cos_t);
    const float perpendicular = (cos_i - eta * cos_t) / (cos_i + eta * cos_t);
    return 0.5F * (parallel * parallel + perpendicular * perpendicular);
}

// Refracts `wo` through the microfacet `m` (both pointing away from the
// surface on wo's side); false on total internal reflection.
bool refract(Vec3 wo, Vec3 m, float eta, Vec3 &wi) {
    float cos_i = dot(m, wo);
    if (cos_i < 0.F) {
        eta = 1.F / eta;
        cos_i = -cos_i;
        m = -m;
    }
    const float sin2_t = std::max(1.F - cos_i * cos_i, 0.F) / (eta * eta);
    if (sin2_t >= 1.F)
        return false;
    const float cos_t = std::sqrt(1.F - sin2_t);
    wi = wo * (-1.F / eta) + m * (cos_i / eta - cos_t);
    return true;
}

// The coat's reflectance: Blender's coat IOR, 1.5.
constexpr float kCoatF0 = 0.04F;

// Charlie sheen (Estevez and Kulla) with Neubelt's visibility.
float charlie_d(float noh, float a) {
    const float inv = 1.F / a;
    const float sin2 = std::max(1.F - noh * noh, 0.F);
    return (2.F + inv) * std::pow(sin2, inv * 0.5F) / (2.F * kPi);
}
float neubelt_v(float nov, float nol) {
    return 1.F / std::max(4.F * (nol + nov - nol * nov), 1e-6F);
}

struct LobeWeights {
    Vec3 f0, diffuse_albedo, fresnel_view;
    float alpha{};
    // What the coat leaves for the layers under it, and the share of the
    // specular lobe that is metal or opaque dielectric (the rest of the
    // dielectric transmits).
    float under{1.F}, opaque{1.F};
    float spec{}, diffuse{}, subsurface{}, transmit{}, coat{}, sheen{};
};

// Sampling probabilities by each lobe's rough albedo. With no coat, sheen
// or transmission these are exactly the reflection-only model's.
LobeWeights lobe_weights(const SurfacePoint &p, float nov) {
    LobeWeights w;
    const float dielectric = 1.F - p.metallic;
    const float opaque_dielectric = dielectric * (1.F - p.transmission);
    w.opaque = p.metallic + opaque_dielectric;
    w.f0 = w.opaque > 0.F ? (p.f0_dielectric * opaque_dielectric +
                             p.base_color * p.metallic) *
                                (1.F / w.opaque)
                          : p.f0_dielectric;
    w.diffuse_albedo = p.base_color * opaque_dielectric;
    w.fresnel_view = schlick(nov, w.f0);
    w.alpha = std::max(p.roughness * p.roughness, 1e-3F);
    w.under = 1.F - p.coat * schlick1(nov, kCoatF0);
    const float base =
        luminance(w.diffuse_albedo * (Vec3{1.F, 1.F, 1.F} - w.fresnel_view));
    w.spec = std::max(luminance(w.fresnel_view) * w.opaque, 1e-3F) * w.under;
    w.diffuse = base * (1.F - p.subsurface) * w.under;
    w.subsurface = base * p.subsurface * w.under;
    if (p.transmission > 0.F) {
        const float r = fresnel_dielectric(nov, p.eta);
        w.transmit =
            dielectric * p.transmission * w.under *
            (r + (1.F - r) * std::max(luminance(p.base_color), 0.05F));
    }
    w.coat = p.coat * schlick1(nov, kCoatF0);
    w.sheen = p.sheen * luminance(p.sheen_tint) * 0.25F * w.under;
    const float total =
        w.spec + w.diffuse + w.subsurface + w.transmit + w.coat + w.sheen;
    w.spec /= total;
    w.diffuse /= total;
    w.subsurface /= total;
    w.transmit /= total;
    w.coat /= total;
    w.sheen /= total;
    return w;
}

// Inside a transmissive object only the dielectric interface is there.
bool dielectric_only(const SurfacePoint &p) {
    return p.inside && p.transmission > 0.F;
}

Vec3 sample_ggx_visible(Vec3 wo, float a, float u1, float u2) {
    const Vec3 vh = normalize({a * wo.x, a * wo.y, wo.z});
    const float lensq = vh.x * vh.x + vh.y * vh.y;
    const Vec3 t1 = lensq > 0.F
                        ? Vec3{-vh.y, vh.x, 0.F} * (1.F / std::sqrt(lensq))
                        : Vec3{1.F, 0.F, 0.F};
    const Vec3 t2 = cross(vh, t1);
    const float r = std::sqrt(u1);
    const float phi = 2.F * kPi * u2;
    const float p1 = r * std::cos(phi);
    const float s = 0.5F * (1.F + vh.z);
    const float p2 = (1.F - s) * std::sqrt(std::max(1.F - p1 * p1, 0.F)) +
                     s * r * std::sin(phi);
    const float p3 = std::sqrt(std::max(1.F - p1 * p1 - p2 * p2, 0.F));
    const Vec3 nh = t1 * p1 + t2 * p2 + vh * p3;
    return normalize({a * nh.x, a * nh.y, std::max(nh.z, 0.F)});
}

// Texel of a world direction, in the probe-frame equirect.
struct TexelCoord {
    std::uint32_t x{}, y{};
};

TexelCoord texel_of(const EnvironmentSampler &env, Vec3 world_dir) {
    const Vec3 d = normalize(world_to_probe(world_dir));
    float phi = std::atan2(d.y, d.x);
    if (phi < 0.F)
        phi += 2.F * kPi;
    const float theta = std::acos(std::clamp(d.z, -1.F, 1.F));
    const auto x = static_cast<std::uint32_t>(phi / (2.F * kPi) *
                                              static_cast<float>(env.width));
    const auto y = static_cast<std::uint32_t>(theta / kPi *
                                              static_cast<float>(env.height));
    return {std::min(x, env.width - 1), std::min(y, env.height - 1)};
}

float row_sin(const EnvironmentSampler &env, std::uint32_t y) {
    return std::sin((static_cast<float>(y) + 0.5F) * kPi /
                    static_cast<float>(env.height));
}

float texel_weight(const EnvironmentSampler &env, std::uint32_t x,
                   std::uint32_t y) {
    const auto i = (static_cast<std::size_t>(y) * env.width + x) * 3;
    const Vec3 c{env.rgb[i], env.rgb[i + 1], env.rgb[i + 2]};
    return std::max(luminance(c), 0.F) * row_sin(env, y);
}

// Index of the first cdf entry above u, within [0, count).
std::uint32_t search(const float *cdf, std::uint32_t count, float u) {
    const auto *end = cdf + count + 1;
    const auto *it = std::upper_bound(cdf + 1, end, u);
    const auto i = static_cast<std::uint32_t>(it - cdf - 1);
    return std::min(i, count - 1);
}

// Density per solid angle: the texel's probability, spread uniformly over
// its longitude/latitude rectangle.
float texel_pdf(const EnvironmentSampler &env, std::uint32_t x,
                std::uint32_t y, float sin_theta) {
    if (sin_theta <= 1e-6F)
        return 0.F;
    const float p = texel_weight(env, x, y) / env.total;
    const float texels =
        static_cast<float>(env.width) * static_cast<float>(env.height);
    return p * texels / (2.F * kPi * kPi * sin_theta);
}

float remainder_in(float lo, float hi, float value) {
    const float span = hi - lo;
    const float f = span > 0.F ? (value - lo) / span : 0.5F;
    // Kept off the edges so the direction maps back to the same texel.
    return std::clamp(f, 1e-3F, 1.F - 1e-3F);
}

} // namespace

Vec3 sample_cosine(float u1, float u2) {
    const float r = std::sqrt(u1);
    const float phi = 2.F * kPi * u2;
    return {r * std::cos(phi), r * std::sin(phi),
            std::sqrt(std::max(1.F - u1, 0.F))};
}

namespace {
// Custom relief the triangle's last corner names (as the viewport's flat
// attribute takes it), bent in the object's own space and carried out to
// the shading normal, painted weight or not.
void apply_relief(const TrianglePaint &paint, float w, float u, float v,
                  const ReliefSampler &relief, SurfacePoint &p) {
    const auto layer = paint.corners[2][kVertexReliefByte];
    if (layer == 0 || relief.empty())
        return;
    const Vec3 local =
        paint.local[0] * w + paint.local[1] * u + paint.local[2] * v;
    Vec3 n = paint.local_normal[0] * w + paint.local_normal[1] * u +
             paint.local_normal[2] * v;
    if (!(dot(n, n) > 1e-20F))
        return;
    n = normalize(n);
    const Vec3 bent = relief.bend(layer, local, n);
    const auto out = [&](Vec3 d) {
        return normalize(paint.to_world[0] * d.x + paint.to_world[1] * d.y +
                         paint.to_world[2] * d.z);
    };
    const Vec3 from = out(n);
    Vec3 delta = out(bent) - from;
    if (dot(p.normal, from) < 0.F)
        delta = -delta;
    p.normal = normalize(p.normal + delta);
}
// Relief paint, the surface finish finer than the voxels, over everything
// below it by its coverage -- read where the relief bends the normal, as the
// viewport and the GPU tracers read it.
void apply_relief_paint(const TrianglePaint &paint, float w, float u, float v,
                        const ReliefSampler &relief, SurfacePoint &p) {
    const auto layer = paint.corners[2][kVertexReliefByte];
    if (layer == 0 || relief.empty())
        return;
    const Vec3 local =
        paint.local[0] * w + paint.local[1] * u + paint.local[2] * v;
    Vec3 n = paint.local_normal[0] * w + paint.local_normal[1] * u +
             paint.local_normal[2] * v;
    if (!(dot(n, n) > 1e-20F))
        return;
    const auto read = relief.paint(layer, local, normalize(n));
    const float c = read.coverage;
    if (!(c > 0.F))
        return;
    p.base_color = p.base_color + (to_linear(read.color) - p.base_color) * c;
    p.roughness = std::clamp(
        p.roughness + (std::max(read.roughness, 0.045F) - p.roughness) * c,
        0.045F, 1.F);
    // Subsurface is scaled down by metal: keep it in step.
    const float before = p.metallic;
    p.metallic = std::clamp(before + (read.metallic - before) * c, 0.F, 1.F);
    if (before < 1.F)
        p.subsurface *= (1.F - p.metallic) / (1.F - before);
}

// Voxel paint a mesh carries (TrianglePaint), at barycentrics (w, u, v),
// blended over the material resolve_material made of the point by its
// painted weight -- as the viewport's mesh shader blends it: values
// interpolated as stored (colours in sRGB), then converted.
void apply_paint(const TrianglePaint &paint, float w, float u, float v,
                 const TraceSettings &settings, SurfacePoint &p) {
    const auto &c = paint.corners;
    const auto at = [&](std::size_t byte) {
        return (static_cast<float>(c[0][byte]) * w +
                static_cast<float>(c[1][byte]) * u +
                static_cast<float>(c[2][byte]) * v) *
               (1.F / 255.F);
    };
    const float weight = std::clamp(at(kVertexPaintWeight), 0.F, 1.F);
    if (!(weight > 0.F))
        return;
    const auto mix = [weight](auto a, auto b) { return a + (b - a) * weight; };
    const auto colour = [&](std::size_t first) {
        return Vec3{at(first), at(first + 1), at(first + 2)};
    };
    p.base_color = mix(p.base_color, to_linear(colour(0)));
    p.roughness = std::clamp(mix(p.roughness, at(5)), 0.045F, 1.F);
    // Subsurface is scaled down by metal; undo the material's metal before
    // blending, and apply the blended metal after.
    const float own_subsurface =
        p.metallic < 1.F ? p.subsurface / (1.F - p.metallic) : 0.F;
    p.metallic = std::clamp(mix(p.metallic, at(4)), 0.F, 1.F);
    const Vec3 emission =
        to_linear(colour(8)) *
        (at(11) * kTraceEmissionStrengthRange * settings.emission_strength);
    p.emission = mix(p.emission, emission);
    p.subsurface =
        std::clamp(mix(own_subsurface, at(12)), 0.F, 1.F) * (1.F - p.metallic);
    const Vec3 radius = colour(13) * (at(7) * kTraceSubsurfaceScaleRange *
                                      settings.subsurface_scale);
    p.subsurface_radius = mix(p.subsurface_radius, radius);
    // Surface detail, from the triangle's last corner as the viewport's flat
    // attribute takes it, its depth faded by the paint's weight; bent in
    // the object's own space and carried out to the shading normal.
    const auto &lead = c[2];
    const auto pattern = lead[kVertexDetailByte];
    if (pattern == 0)
        return;
    const auto depth = static_cast<std::uint8_t>(
        std::lround(static_cast<float>(lead[kVertexDetailByte + 1]) * weight));
    const Vec3 local =
        paint.local[0] * w + paint.local[1] * u + paint.local[2] * v;
    Vec3 n = paint.local_normal[0] * w + paint.local_normal[1] * u +
             paint.local_normal[2] * v;
    if (!(dot(n, n) > 1e-20F))
        return;
    n = normalize(n);
    const Vec3 bent =
        detail_normal(pattern, depth, lead[kVertexDetailByte + 2], local, n);
    const auto out = [&](Vec3 d) {
        return normalize(paint.to_world[0] * d.x + paint.to_world[1] * d.y +
                         paint.to_world[2] * d.z);
    };
    const Vec3 from = out(n);
    Vec3 delta = out(bent) - from;
    if (dot(p.normal, from) < 0.F)
        delta = -delta;
    p.normal = normalize(p.normal + delta);
}
} // namespace

SurfacePoint resolve_surface(const TraceScene &scene, const Ray &ray,
                             const Hit &hit, const TraceSettings &settings) {
    const auto &tri = scene.bvh.triangles[hit.triangle];
    const auto &s = scene.shading[hit.triangle];
    const float w = 1.F - hit.u - hit.v;
    SurfacePoint p;
    p.position = tri.v0 + tri.e1 * hit.u + tri.e2 * hit.v;
    const Vec3 ng = normalize(cross(tri.e1, tri.e2));
    p.geometric_normal = dot(ng, ray.dir) > 0.F ? -ng : ng;
    // Oriented by agreement with the facing side, not by the winding: a mesh
    // whose winding disagrees with its normals is still smooth.
    Vec3 n =
        normalize(s.normal[0] * w + s.normal[1] * hit.u + s.normal[2] * hit.v);
    // Vertex normals point out of a closed mesh more reliably than its
    // winding does, so they say which side of a glass object a ray is on.
    p.inside = dot(n, ray.dir) > 0.F;
    if (dot(n, p.geometric_normal) < 0.F)
        n = -n;
    const MapLookup maps{scene, scene.materials[s.material],
                         s.uv[0] * w + s.uv[2] * hit.u + s.uv[4] * hit.v,
                         s.uv[1] * w + s.uv[3] * hit.u + s.uv[5] * hit.v};
    if (maps.texture(3) != nullptr || maps.texture(4) != nullptr)
        n = perturbed_normal(maps, tangent_frame(tri, s, n), n,
                             settings.height_strength);
    if (dot(n, -ray.dir) < 1e-3F)
        n = p.geometric_normal;
    p.normal = n;
    resolve_material(maps, settings, p);
    if (s.paint != kNoPaint && s.paint < scene.paint.size()) {
        // Relief first, then the paint's own detail, as the GPU walks do.
        apply_relief(scene.paint[s.paint], w, hit.u, hit.v, scene.relief, p);
        apply_paint(scene.paint[s.paint], w, hit.u, hit.v, settings, p);
        apply_relief_paint(scene.paint[s.paint], w, hit.u, hit.v, scene.relief,
                           p);
    }
    p.material = s.material;
    return p;
}

bool alpha_passes(const SurfacePoint &p, float u) {
    switch (p.alpha_mode) {
    case AlphaMode::clip:
        return p.alpha < p.alpha_cutoff;
    case AlphaMode::blend:
        return u >= p.alpha;
    default:
        return false;
    }
}

namespace {

// How often the dielectric reflects rather than refracts at a microfacet of
// reflectance `r`: by what each brings back, so dark glass, whose
// refraction is worth little, mostly samples its reflection.
float reflect_probability(float r, Vec3 tint) {
    const float through = (1.F - r) * std::max(luminance(tint), 0.05F);
    return r / std::max(r + through, 1e-12F);
}

// The rough dielectric of pbrt-v4, about the shading normal: reflection by
// exact Fresnel and refraction by its complement, with the radiance
// scaling by 1 / eta^2 on the way through. `tint` colours the refraction.
BsdfEval eval_dielectric(const SurfacePoint &p, Vec3 wo, Vec3 wi, float a,
                         Vec3 tint) {
    const Vec3 n = p.normal;
    const float cos_o = dot(n, wo), cos_i = dot(n, wi);
    if (cos_o <= 0.F || cos_i == 0.F)
        return {};
    const bool reflect = cos_i > 0.F;
    const float etap = reflect ? 1.F : p.eta;
    Vec3 m = wi * etap + wo;
    if (dot(m, m) <= 1e-20F)
        return {};
    m = normalize(m);
    if (dot(m, n) < 0.F)
        m = -m;
    if (dot(m, wi) * cos_i < 0.F || dot(m, wo) * cos_o < 0.F)
        return {};
    const float r = fresnel_dielectric(dot(wo, m), p.eta);
    const float pr = reflect_probability(r, tint);
    const float d = ggx_d(dot(n, m), a);
    const float g1o = smith_g1(cos_o, a);
    const float g = g1o * smith_g1(std::abs(cos_i), a);
    // The visible-normal density, which the sampler draws m from.
    const float d_vis = g1o / cos_o * d * std::abs(dot(wo, m));
    if (reflect) {
        const float f = d * g * r / (4.F * cos_i * cos_o);
        const float pdf = d_vis / (4.F * std::abs(dot(wo, m))) * pr;
        return {Vec3{f, f, f} * cos_i, pdf};
    }
    const float root = dot(wi, m) + dot(wo, m) / etap;
    const float denom = root * root;
    if (denom <= 1e-20F)
        return {};
    const float t = 1.F - r;
    const float ft =
        t * d * g *
        std::abs(dot(wi, m) * dot(wo, m) / (cos_i * cos_o * denom)) /
        (etap * etap);
    const float pdf = d_vis * std::abs(dot(wi, m)) / denom * (1.F - pr);
    return {tint * (ft * std::abs(cos_i)), pdf};
}

// The refraction is coloured once, entering: a glass object is tinted by
// its base colour, not by its square.
Vec3 transmission_tint(const SurfacePoint &p) {
    return p.inside ? Vec3{1.F, 1.F, 1.F} : p.base_color;
}

// Draws a direction from the dielectric: a visible microfacet normal, then
// reflection or refraction by its Fresnel.
Vec3 sample_dielectric(const SurfacePoint &p, Vec3 wo, float a, float u1,
                       float u2, float u3) {
    const Frame frame(p.normal);
    const Vec3 local_wo = frame.to_local(wo);
    const Vec3 m = frame.to_world(sample_ggx_visible(local_wo, a, u1, u2));
    const float r = fresnel_dielectric(dot(wo, m), p.eta);
    Vec3 wi;
    if (u3 >= reflect_probability(r, transmission_tint(p)) &&
        refract(wo, m, p.eta, wi))
        return normalize(wi);
    return m * (2.F * dot(wo, m)) - wo;
}

// Coat and sheen, the layers that sit over the rest; `nol` > 0.
void add_layers(const SurfacePoint &p, const LobeWeights &w, Vec3 wo, Vec3 wi,
                BsdfEval &e) {
    const float nov = dot(p.normal, wo), nol = dot(p.normal, wi);
    const Vec3 h = normalize(wo + wi);
    const float noh = std::max(dot(p.normal, h), 0.F);
    if (p.coat > 0.F) {
        const float fc = schlick1(std::max(dot(wo, h), 0.F), kCoatF0);
        const float dc = ggx_d(noh, p.coat_alpha);
        const float c = p.coat * fc * dc * smith_vis(nov, nol, p.coat_alpha);
        e.value += Vec3{c, c, c} * nol;
        e.pdf += w.coat * smith_g1(nov, p.coat_alpha) * dc / (4.F * nov);
    }
    if (p.sheen > 0.F) {
        const float sh = p.sheen * w.under * charlie_d(noh, p.sheen_alpha) *
                         neubelt_v(nov, nol);
        e.value += p.sheen_tint * (sh * nol);
        e.diffuse += p.sheen_tint * (sh * nol);
        e.pdf += w.sheen * nol * kInvPi;
        e.pdf_diffuse += w.sheen * nol * kInvPi;
    }
}

} // namespace

// Henyey-Greenstein for directions `wo` and `wi` both pointing away from the
// point (pbrt-v4's convention): positive g scatters forward, wi near -wo.
float henyey_greenstein(float cos_theta, float g) {
    const float denom = 1.F + g * g + 2.F * g * cos_theta;
    return (1.F - g * g) /
           (4.F * kPi * denom * std::sqrt(std::max(denom, 1e-12F)));
}

BsdfEval eval_bsdf(const SurfacePoint &p, Vec3 wo, Vec3 wi) {
    if (p.medium) {
        // The phase function: its value is its density, and the passes
        // count volume light as diffuse.
        const float f = henyey_greenstein(dot(wo, wi), p.anisotropy);
        return {Vec3{f, f, f}, f, Vec3{f, f, f}, f};
    }
    const float nov = dot(p.normal, wo);
    const float nol = dot(p.normal, wi);
    const float ngl = dot(p.geometric_normal, wi);
    const bool upper = nol > 0.F && ngl > 0.F;
    const bool lower = nol < 0.F && ngl < 0.F;
    if (nov <= 0.F || !(upper || lower))
        return {};
    if (p.diffuse_only) {
        if (!upper)
            return {};
        const float d = nol * kInvPi;
        return {Vec3{d, d, d}, d, Vec3{d, d, d}, d};
    }
    const float a = std::max(p.roughness * p.roughness, 1e-3F);
    if (dielectric_only(p))
        return eval_dielectric(p, wo, wi, a, transmission_tint(p));
    const LobeWeights w = lobe_weights(p, nov);
    BsdfEval out;
    if (w.transmit > 0.F) {
        const BsdfEval t =
            eval_dielectric(p, wo, wi, w.alpha, transmission_tint(p));
        out.value += t.value * ((1.F - p.metallic) * p.transmission * w.under);
        out.pdf += w.transmit * t.pdf;
    }
    if (!upper)
        return out;
    const Vec3 h = normalize(wo + wi);
    const float noh = std::max(dot(p.normal, h), 0.F);
    const float voh = std::max(dot(wo, h), 0.F);
    const Vec3 f = schlick(voh, w.f0);
    const float d = ggx_d(noh, w.alpha);
    const Vec3 spec =
        f * (d * smith_vis(nov, nol, w.alpha) * w.opaque * w.under);
    const Vec3 diff = (Vec3{1.F, 1.F, 1.F} - f) * w.diffuse_albedo *
                      (kInvPi * (1.F - p.subsurface) * w.under);
    const float pdf_spec = smith_g1(nov, w.alpha) * d / (4.F * nov);
    const float pdf_diff = nol * kInvPi;
    out.value += (spec + diff) * nol;
    out.diffuse += diff * nol;
    out.pdf += w.spec * pdf_spec + w.diffuse * pdf_diff;
    out.pdf_diffuse += w.diffuse * pdf_diff;
    add_layers(p, w, wo, wi, out);
    return out;
}

namespace {

float share(float part, float whole) {
    return whole > 0.F ? std::clamp(part / whole, 0.F, 1.F) : 0.F;
}

// The direction a reflection or refraction lobe chose, weighted by the
// whole BSDF: eval_bsdf's pdf carries every lobe's selection probability,
// so it is the density of the whole strategy.
BsdfSample weigh(const SurfacePoint &p, Vec3 wo, Vec3 wi,
                 bool diffuse = false) {
    const BsdfEval e = eval_bsdf(p, wo, wi);
    if (e.pdf <= 0.F || max_component(e.value) <= 0.F)
        return {};
    BsdfSample out;
    out.lobe =
        dot(p.geometric_normal, wi) < 0.F ? Lobe::transmit : Lobe::reflect;
    out.ray = out.lobe == Lobe::transmit ? kRayTransmission
              : diffuse                  ? kRayDiffuse
                                         : kRayGlossy;
    out.wi = wi;
    out.pdf = e.pdf;
    out.pdf_diffuse = e.pdf_diffuse;
    out.weight = e.value * (1.F / e.pdf);
    out.diffuse_share = {share(e.diffuse.x, e.value.x),
                         share(e.diffuse.y, e.value.y),
                         share(e.diffuse.z, e.value.z)};
    return out;
}

Vec3 reflect_ggx(const Frame &frame, Vec3 wo, float a, float u1, float u2) {
    const Vec3 local_wo = frame.to_local(wo);
    const Vec3 m = sample_ggx_visible(local_wo, a, u1, u2);
    return frame.to_world(m * (2.F * dot(local_wo, m)) - local_wo);
}

} // namespace

BsdfSample sample_bsdf(const SurfacePoint &p, Vec3 wo, Rng &rng) {
    if (p.medium) {
        // Inverts Henyey-Greenstein about wo (pbrt-v4's
        // SampleHenyeyGreenstein); the weight is exactly 1.
        const float u1 = rng.next(), u2 = rng.next();
        const float g = p.anisotropy;
        float cos_theta = 1.F - 2.F * u1;
        if (std::abs(g) >= 1e-3F) {
            const float s = (1.F - g * g) / (1.F + g - 2.F * g * u1);
            cos_theta =
                std::clamp(-(1.F + g * g - s * s) / (2.F * g), -1.F, 1.F);
        }
        const float sin_theta =
            std::sqrt(std::max(1.F - cos_theta * cos_theta, 0.F));
        const float phi = 2.F * kPi * u2;
        const Vec3 wi = Frame(wo).to_world(
            {sin_theta * std::cos(phi), sin_theta * std::sin(phi), cos_theta});
        const float pdf = henyey_greenstein(cos_theta, g);
        return {Lobe::reflect,
                wi,
                Vec3{1.F, 1.F, 1.F},
                pdf,
                Vec3{1.F, 1.F, 1.F},
                kRayVolumeScatter,
                pdf};
    }
    const float nov = dot(p.normal, wo);
    if (nov <= 0.F)
        return {};
    const Frame frame(p.normal);
    if (p.diffuse_only) {
        const float u1 = rng.next(), u2 = rng.next();
        const Vec3 wi = frame.to_world(sample_cosine(u1, u2));
        const BsdfEval e = eval_bsdf(p, wo, wi);
        if (e.pdf <= 0.F)
            return {};
        return {Lobe::reflect,       wi,          Vec3{1.F, 1.F, 1.F}, e.pdf,
                Vec3{1.F, 1.F, 1.F}, kRayDiffuse, e.pdf_diffuse};
    }
    const float a = std::max(p.roughness * p.roughness, 1e-3F);
    if (dielectric_only(p)) {
        const float u1 = rng.next(), u2 = rng.next(), u3 = rng.next();
        return weigh(p, wo, sample_dielectric(p, wo, a, u1, u2, u3));
    }
    const LobeWeights w = lobe_weights(p, nov);
    const float pick = rng.next();
    const float u1 = rng.next(), u2 = rng.next();
    if (pick < w.subsurface) {
        BsdfSample out;
        out.lobe = Lobe::subsurface;
        out.ray = kRayDiffuse;
        out.wi = -frame.to_world(sample_cosine(u1, u2));
        out.weight =
            (Vec3{1.F, 1.F, 1.F} - w.fresnel_view) *
            (p.subsurface * (1.F - p.transmission) * w.under / w.subsurface);
        out.diffuse_share = {1.F, 1.F, 1.F};
        return out;
    }
    float edge = w.subsurface + w.spec;
    if (pick < edge)
        return weigh(p, wo, reflect_ggx(frame, wo, w.alpha, u1, u2));
    if (pick < (edge += w.transmit))
        return weigh(p, wo,
                     sample_dielectric(p, wo, w.alpha, u1, u2, rng.next()));
    if (pick < (edge += w.coat))
        return weigh(p, wo, reflect_ggx(frame, wo, p.coat_alpha, u1, u2));
    if (pick < (edge += w.sheen))
        return weigh(p, wo, frame.to_world(sample_cosine(u1, u2)), true);
    return weigh(p, wo, frame.to_world(sample_cosine(u1, u2)), true);
}

// Cycles' colour passes are the closures' albedos. Here the diffuse colour
// is what the diffuse and subsurface lobes reflect, and the glossy colour
// the specular and coat Fresnel at the view angle with what transmits.
PassColors pass_colors(const SurfacePoint &p, Vec3 wo) {
    const float nov = std::max(dot(p.normal, wo), 0.F);
    if (p.diffuse_only)
        return {{1.F, 1.F, 1.F}, {}};
    const LobeWeights w = lobe_weights(p, std::max(nov, 1e-4F));
    PassColors out;
    out.diffuse = w.diffuse_albedo * w.under;
    const float coat = p.coat * schlick1(nov, kCoatF0);
    out.glossy =
        w.fresnel_view * (w.opaque * w.under) + Vec3{coat, coat, coat};
    if (p.transmission > 0.F)
        out.glossy +=
            p.base_color * ((1.F - p.metallic) * p.transmission * w.under);
    return out;
}

EnvironmentSampler build_environment_sampler(const TraceEnvironment &env,
                                             Vec3 ambient) {
    EnvironmentSampler s;
    const bool empty = env.width == 0 || env.height == 0;
    s.width = empty ? 8 : env.width;
    s.height = empty ? 4 : env.height;
    const auto texels = static_cast<std::size_t>(s.width) * s.height;
    s.rgb.resize(texels * 3);
    for (std::size_t i = 0; i < texels; ++i) {
        const Vec3 c = empty ? Vec3{}
                             : Vec3{env.rgb[i * 3], env.rgb[i * 3 + 1],
                                    env.rgb[i * 3 + 2]};
        const Vec3 total = max3(c + ambient, Vec3{});
        s.rgb[i * 3] = total.x;
        s.rgb[i * 3 + 1] = total.y;
        s.rgb[i * 3 + 2] = total.z;
    }
    s.row_cdf.assign(static_cast<std::size_t>(s.width + 1) * s.height, 0.F);
    s.marginal_cdf.assign(s.height + 1, 0.F);
    for (std::uint32_t y = 0; y < s.height; ++y) {
        float *row = &s.row_cdf[static_cast<std::size_t>(y) * (s.width + 1)];
        for (std::uint32_t x = 0; x < s.width; ++x)
            row[x + 1] = row[x] + texel_weight(s, x, y);
        s.marginal_cdf[y + 1] = s.marginal_cdf[y] + row[s.width];
    }
    s.total = s.marginal_cdf[s.height];
    return s;
}

// Bilinear, so a mirror shows a smooth sky. The sampling density stays
// piecewise constant; it only has to be a valid proposal for MIS.
Vec3 environment_radiance(const EnvironmentSampler &env, Vec3 world_dir) {
    if (env.width == 0)
        return {};
    return sample_equirect(env.rgb.data(), env.width, env.height,
                           world_to_probe(world_dir));
}

float environment_pdf(const EnvironmentSampler &env, Vec3 world_dir) {
    if (env.total <= 0.F)
        return 0.F;
    const TexelCoord c = texel_of(env, world_dir);
    // From the equatorial components: 1 - z^2 loses every digit near the
    // poles, where the density is largest.
    const Vec3 d = normalize(world_to_probe(world_dir));
    const float sin_theta = std::sqrt(d.x * d.x + d.y * d.y);
    return texel_pdf(env, c.x, c.y, sin_theta);
}

EnvironmentSample sample_environment(const EnvironmentSampler &env, float u1,
                                     float u2) {
    if (env.total <= 0.F)
        return {};
    const float target_row = u1 * env.total;
    const auto y = search(env.marginal_cdf.data(), env.height, target_row);
    const float *row =
        &env.row_cdf[static_cast<std::size_t>(y) * (env.width + 1)];
    const float target_col = u2 * row[env.width];
    const auto x = search(row, env.width, target_col);
    // Reuse the leftover fraction of each choice to place the direction
    // inside its texel.
    const float fy =
        remainder_in(env.marginal_cdf[y], env.marginal_cdf[y + 1], target_row);
    const float fx = remainder_in(row[x], row[x + 1], target_col);
    const float theta =
        (static_cast<float>(y) + fy) * kPi / static_cast<float>(env.height);
    const float phi = (static_cast<float>(x) + fx) * 2.F * kPi /
                      static_cast<float>(env.width);
    const float sin_theta = std::sin(theta);
    const Vec3 probe{sin_theta * std::cos(phi), sin_theta * std::sin(phi),
                     std::cos(theta)};
    // The density comes from the chosen texel itself, not from a lookup of
    // the direction, which rounding can push into a neighbour.
    const Vec3 dir = normalize(probe_to_world(probe));
    return {dir, environment_radiance(env, dir),
            texel_pdf(env, x, y, sin_theta)};
}

} // namespace dcc::trace
