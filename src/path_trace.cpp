// Path tracer integrator: camera rays, next-event estimation with multiple
// importance sampling, random-walk subsurface scattering, and the film.

#include "path_trace_internal.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <stdexcept>

namespace dcc {
namespace {

using namespace trace;

constexpr std::uint32_t kMaxWalkSteps = 256;
constexpr std::uint32_t kRouletteDepth = 3;

struct Context {
    const TraceScene &scene;
    const TraceSettings &settings;
    std::size_t pixel{};
    const TraceCamera *camera{};
};

// Whether lights and emitters are chosen by the light tree (Cycles' default)
// rather than every light at every point and emitters by power alone.
bool use_tree(const Context &ctx) {
    return ctx.settings.light_tree && !ctx.scene.light_tree.nodes.empty();
}

// A shading point as the light tree weighs lights for it.
LightReceiver receiver_of(const SurfacePoint &p) {
    return {p.position, p.normal, p.transmission > 0.F, p.medium};
}

Ray spawn(Vec3 position, Vec3 ng, Vec3 dir, float eps) {
    const float side = dot(ng, dir) >= 0.F ? eps : -eps;
    return {position + ng * side, dir, 1e30F};
}

float power_heuristic(float a, float b) {
    const float a2 = a * a;
    return a2 / std::max(a2 + b * b, 1e-30F);
}

// The ray types a BSDF sample from a shading point may still continue as:
// none at the total bounce limit. Light sampling is weighted only against
// the BSDF samples the path can continue, so a spent budget leaves the
// light it would have shared to the light sample, and direct light is not
// lost (as in Cycles, where direct light needs no bounce).
struct Budget {
    bool diffuse{}, glossy{}, transmission{}, volume{};
};

// The density of the BSDF samples toward `wi` the path can continue: the
// lobes sample_bsdf sends as ray types with budget left.
float continuable_pdf(const Budget &budget, const SurfacePoint &p, Vec3 wi,
                      float pdf, float pdf_diffuse) {
    if (p.medium)
        return budget.volume ? pdf : 0.F;
    if (dot(p.geometric_normal, wi) < 0.F)
        return budget.transmission ? pdf : 0.F;
    return (budget.diffuse ? pdf_diffuse : 0.F) +
           (budget.glossy ? std::max(pdf - pdf_diffuse, 0.F) : 0.F);
}

// A light sample's MIS weight against the BSDF samples that continue.
float light_weight(float light, float continuable) {
    return continuable > 0.F ? power_heuristic(light, continuable) : 1.F;
}

// The MIS weight of light a BSDF sample met that a light sample of density
// `light` could also have found. The sample was divided by its whole
// density `bsdf`, but only its `continuable` part competes, so the two
// weights sum to one. 1 for a camera ray, or light no light sample draws.
float hit_weight(float bsdf, float continuable, float light) {
    if (bsdf <= 0.F || light <= 0.F)
        return 1.F;
    return bsdf * continuable /
           std::max(continuable * continuable + light * light, 1e-30F);
}

Vec3 clamp_luminance(Vec3 c, float limit) {
    if (limit <= 0.F)
        return c;
    const float lum = luminance(c);
    return lum > limit ? c * (limit / lum) : c;
}

// Hits an alpha surface lets through before a ray gives up and stops there.
constexpr std::uint32_t kMaxTransparentBounces = 1024;

Vec3 exp3(Vec3 v);

// The summed coefficients of the volumes in `media` (they add, as in Cycles).
struct MediumSum {
    Vec3 sigma_s, sigma_t, emission;
};
MediumSum medium_sum(const TraceScene &scene, const MediumStack &media) {
    MediumSum sum;
    for (std::uint32_t i = 0; i < media.count; ++i) {
        const trace::Material &m = scene.materials[media.material[i]];
        sum.sigma_s += m.sigma_s;
        sum.sigma_t += m.sigma_t;
        sum.emission += m.volume_emission;
    }
    return sum;
}

// A ray crossing the surface of a material with a volume enters it from
// the side its normals face out of, and leaves it the other way.
void cross_boundary(const TraceScene &scene, const SurfacePoint &p,
                    MediumStack &media) {
    if (p.material == UINT32_MAX || !scene.materials[p.material].has_volume)
        return;
    if (p.inside)
        media.leave(p.material);
    else
        media.enter(p.material);
}

// The volumes on the far side of `p` along `dir`: those it is in, changed
// when `dir` crosses its surface.
MediumStack media_toward(const TraceScene &scene, const SurfacePoint &p,
                         Vec3 dir) {
    MediumStack media = p.media;
    if (!p.medium && dot(p.geometric_normal, dir) < 0.F)
        cross_boundary(scene, p, media);
    return media;
}

// How much of a shadow ray's light reaches its end: nothing past an opaque
// surface, else the transmittance of the volumes it passes through. Through
// alpha and volume boundaries it walks hit by hit, which only scenes with
// them pay for; `media` are the volumes it starts in.
Vec3 transmittance(const Context &ctx, Ray ray, MediumStack media, Rng &rng,
                   std::uint32_t ray_type = kRayShadow) {
    const std::uint32_t hidden =
        (ray_type << kTraceRayShift) & ctx.scene.hidden_ray_flags;
    if (!ctx.scene.has_alpha && !ctx.scene.has_volume)
        return occluded(ctx.scene.bvh, ray, ctx.scene.shading, hidden)
                   ? Vec3{}
                   : Vec3{1.F, 1.F, 1.F};
    const std::uint32_t limit =
        std::min(ctx.settings.transparent_bounces, kMaxTransparentBounces);
    Vec3 tr{1.F, 1.F, 1.F};
    for (std::uint32_t skip = 0;; ++skip) {
        const Hit hit =
            intersect(ctx.scene.bvh, ray, ctx.scene.shading, hidden);
        if (!media.empty()) {
            const float reach = hit.valid() ? hit.t : ray.t_max;
            tr *= exp3(medium_sum(ctx.scene, media).sigma_t * -reach);
            if (!(max_component(tr) > 1e-8F))
                return {};
        }
        if (!hit.valid())
            return tr;
        const SurfacePoint p =
            resolve_surface(ctx.scene, ray, hit, ctx.settings);
        const bool through =
            !ctx.scene.materials[p.material].surface ||
            (p.alpha_mode != AlphaMode::opaque &&
             alpha_passes(p, p.alpha_mode == AlphaMode::blend ? rng.next()
                                                              : 0.F));
        if (!through || skip >= limit)
            return {};
        cross_boundary(ctx.scene, p, media);
        const Vec3 at = ray.origin + ray.dir * hit.t;
        ray.origin = at + p.geometric_normal * -ctx.scene.epsilon;
        ray.t_max -= hit.t;
    }
}

// What reaches `p`'s shadow ray toward its light.
Vec3 shadow_transmittance(const Context &ctx, const SurfacePoint &p,
                          const Ray &shadow, Rng &rng) {
    return transmittance(ctx, shadow, media_toward(ctx.scene, p, shadow.dir),
                         rng);
}

// Both shadows of a light sample: what arrives with every object casting
// them, and, at a catcher being measured, with only catchers casting them.
struct Shadows {
    Vec3 all, catchers;
    [[nodiscard]] bool none() const {
        return max_component(all) <= 0.F && max_component(catchers) <= 0.F;
    }
};
Shadows shadows_of(const Context &ctx, const SurfacePoint &p,
                   const Ray &shadow, Rng &rng) {
    const Vec3 all = shadow_transmittance(ctx, p, shadow, rng);
    if (!p.catcher)
        return {all, all};
    return {all,
            transmittance(ctx, shadow, media_toward(ctx.scene, p, shadow.dir),
                          rng, kRayCatcherShadow)};
}

struct LightSample {
    Vec3 dir;
    Vec3 radiance;
    float distance{1e30F};
    // Solid-angle density; 0 for a point or a direction, which only this
    // strategy can find.
    float pdf{};
};

// A spot's cone, eased from its outer angle to its inner one, seen along
// `from_light`.
float spot_falloff(const Light &light, Vec3 from_light) {
    if (light.type != PreviewLightType::spot)
        return 1.F;
    const float c = dot(from_light, light.direction);
    const float span = std::max(light.inner_cos - light.outer_cos, 1e-6F);
    const float t = std::clamp((c - light.outer_cos) / span, 0.F, 1.F);
    return t * t * (3.F - 2.F * t);
}

// The density of drawing a direction within a cone of cosine `cos_max`.
float cone_pdf(float cos_max) {
    return 1.F / (2.F * kPi * std::max(1.F - cos_max, 1e-12F));
}

Vec3 sample_cone(Vec3 axis, float cos_max, float u1, float u2) {
    const float c = 1.F - u1 * (1.F - cos_max);
    const float s = std::sqrt(std::max(1.F - c * c, 0.F));
    const float phi = 2.F * kPi * u2;
    return Frame(axis).to_world({s * std::cos(phi), s * std::sin(phi), c});
}

// The cone a sphere light fills seen from `position`; 1 from inside it or
// so far away that it is a point.
float sphere_cos_max(const Light &light, Vec3 position) {
    const Vec3 to = light.position - position;
    const float d2 = dot(to, to);
    const float r2 = light.radius * light.radius;
    if (d2 <= r2 * 1.0001F)
        return 1.F;
    const float c = std::sqrt(1.F - r2 / d2);
    return c > 0.9999999F ? 1.F : c;
}

// Where a ray from `origin` along `dir` meets a panel light, from its front;
// 0 when it misses.
float panel_hit(const Light &light, Vec3 origin, Vec3 dir) {
    const float facing = dot(dir, light.direction);
    if (facing >= 0.F)
        return 0.F;
    const float t = dot(light.position - origin, light.direction) / facing;
    if (!(t > 0.F))
        return 0.F;
    const Vec3 local = origin + dir * t - light.position;
    const float a = dot(local, light.half_u) / dot(light.half_u, light.half_u);
    const float b = dot(local, light.half_v) / dot(light.half_v, light.half_v);
    const bool inside = light.ellipse
                            ? a * a + b * b <= 1.F
                            : std::abs(a) <= 1.F && std::abs(b) <= 1.F;
    return inside ? t : 0.F;
}

// Where a ray meets a sphere light; 0 when it misses.
float sphere_hit(const Light &light, Vec3 origin, Vec3 dir) {
    const Vec3 to = light.position - origin;
    const float b = dot(to, dir);
    const float disc = b * b - (dot(to, to) - light.radius * light.radius);
    if (disc < 0.F)
        return 0.F;
    const float root = std::sqrt(disc);
    const float t = b - root > 0.F ? b - root : b + root;
    return t > 0.F ? t : 0.F;
}

// Solid-angle sampling where it is well conditioned, as pbrt-v4 bounds it;
// a triangle or panel too small or too large in view is drawn over its area
// instead.
bool solid_angle_sampled(float area) { return area > 3e-4F && area < 6.22F; }

// A rectangular panel as seen from a point, for drawing directions evenly
// over the solid angle it fills (Urena, Fajardo and King 2013, "An
// Area-Preserving Parametrization for Spherical Rectangles", as Cycles
// samples rectangle lights). Coordinates are in the frame x, y along the
// panel's edges and z away from it, origin at the point.
struct SphericalRect {
    Vec3 x, y, z;
    float x0{}, x1{}, y0{}, y1{}, z0{};
    float b0{}, b1{}, k{};
    float solid_angle{}; // 0 when not usable: drawn over the area instead
};

SphericalRect spherical_rect(const Light &light, Vec3 position) {
    SphericalRect r;
    const float lu = length(light.half_u), lv = length(light.half_v);
    if (light.ellipse || !(lu > 0.F) || !(lv > 0.F))
        return r;
    r.x = light.half_u * (1.F / lu);
    r.y = light.half_v * (1.F / lv);
    // A sheared panel is no rectangle; its area sampling stays exact.
    if (std::abs(dot(r.x, r.y)) > 1e-3F)
        return r;
    r.z = cross(r.x, r.y);
    const Vec3 d = light.position - light.half_u - light.half_v - position;
    r.z0 = dot(d, r.z);
    if (r.z0 > 0.F) {
        r.z = -r.z;
        r.z0 = -r.z0;
    }
    r.x0 = dot(d, r.x);
    r.y0 = dot(d, r.y);
    r.x1 = r.x0 + 2.F * lu;
    r.y1 = r.y0 + 2.F * lv;
    // The planes through the point and each edge, and the angles between
    // them: the rectangle's spherical angles.
    const Vec3 v00{r.x0, r.y0, r.z0}, v01{r.x0, r.y1, r.z0},
        v10{r.x1, r.y0, r.z0}, v11{r.x1, r.y1, r.z0};
    const Vec3 n0 = normalize(cross(v00, v10)),
               n1 = normalize(cross(v10, v11)),
               n2 = normalize(cross(v11, v01)),
               n3 = normalize(cross(v01, v00));
    const auto angle = [](Vec3 a, Vec3 b) {
        return std::acos(std::clamp(-dot(a, b), -1.F, 1.F));
    };
    const float g0 = angle(n0, n1), g1 = angle(n1, n2), g2 = angle(n2, n3),
                g3 = angle(n3, n0);
    r.b0 = n0.z;
    r.b1 = n2.z;
    r.k = 2.F * kPi - g2 - g3;
    const float s = g0 + g1 - r.k;
    // Well conditioned only between these, as for triangles.
    r.solid_angle = std::isfinite(s) && solid_angle_sampled(s) ? s : 0.F;
    return r;
}

// The point on the panel whose direction from the origin is drawn by
// (u1, u2), relative to the origin.
Vec3 sample_spherical_rect(const SphericalRect &r, float u1, float u2) {
    const float au = u1 * r.solid_angle + r.k;
    const float fu = (std::cos(au) * r.b0 - r.b1) / std::sin(au);
    const float cu = std::clamp(
        std::copysign(1.F / std::sqrt(fu * fu + r.b0 * r.b0), fu), -1.F, 1.F);
    const float xu = std::clamp(
        -(cu * r.z0) / std::max(std::sqrt(1.F - cu * cu), 1e-7F), r.x0, r.x1);
    const float d = std::sqrt(xu * xu + r.z0 * r.z0);
    const float h0 = r.y0 / std::sqrt(d * d + r.y0 * r.y0);
    const float h1 = r.y1 / std::sqrt(d * d + r.y1 * r.y1);
    const float hv = h0 + u2 * (h1 - h0), hv2 = hv * hv;
    const float yv = hv2 < 1.F - 1e-6F ? hv * d / std::sqrt(1.F - hv2) : r.y1;
    return r.x * xu + r.y * yv + r.z * r.z0;
}

// Scene light intensities follow Rendered shading exactly: a directional
// intensity is irradiance, a point or spot intensity is power spread over
// 4*pi steradians, clamped close to the light the way the shader clamps it.
// A light with a size is drawn over it, as Cycles draws it: a sphere and a
// sun's disc by the cone they fill, a panel by its area.
LightSample light_sample(const Light &light, Vec3 position, Rng &rng) {
    if (light.type == PreviewLightType::directional) {
        if (light.cos_angle >= 1.F)
            return {-light.direction, light.radiance, 1e30F, 0.F};
        const float u1 = rng.next(), u2 = rng.next();
        return {sample_cone(-light.direction, light.cos_angle, u1, u2),
                light.emitted, 1e30F, cone_pdf(light.cos_angle)};
    }
    if (light.type == PreviewLightType::area) {
        // Seen from a moderate distance a rectangle is drawn over the solid
        // angle it fills, which keeps near panels from being noisy.
        if (const SphericalRect rect = spherical_rect(light, position);
            rect.solid_angle > 0.F) {
            if (dot(position - light.position, light.direction) <= 0.F)
                return {};
            const float u1 = rng.next(), u2 = rng.next();
            const Vec3 to = sample_spherical_rect(rect, u1, u2);
            const float dist = length(to);
            if (!(dist > 1e-6F))
                return {};
            return {to * (1.F / dist), light.emitted, dist,
                    1.F / rect.solid_angle};
        }
        const float u1 = rng.next() * 2.F - 1.F, u2 = rng.next() * 2.F - 1.F;
        float a = u1, b = u2;
        if (light.ellipse) {
            // Shirley's concentric map, onto the unit disc.
            const float r = std::abs(u1) > std::abs(u2) ? u1 : u2;
            const float phi =
                std::abs(u1) > std::abs(u2)
                    ? kPi * 0.25F * (u2 / (u1 != 0.F ? u1 : 1.F))
                    : kPi * 0.5F - kPi * 0.25F * (u1 / (u2 != 0.F ? u2 : 1.F));
            a = r * std::cos(phi);
            b = r * std::sin(phi);
        }
        const Vec3 at = light.position + light.half_u * a + light.half_v * b;
        const Vec3 to = at - position;
        const float d2 = dot(to, to);
        if (d2 <= 1e-12F)
            return {};
        const float dist = std::sqrt(d2);
        const Vec3 dir = to * (1.F / dist);
        const float cos_light = -dot(dir, light.direction);
        if (cos_light <= 0.F)
            return {};
        return {dir, light.emitted, dist,
                d2 / (std::max(light.area, 1e-12F) * cos_light)};
    }
    const Vec3 to_light = light.position - position;
    const float dist2 = std::max(dot(to_light, to_light), 1e-12F);
    const float dist = std::sqrt(dist2);
    const Vec3 dir = to_light * (1.F / dist);
    const float cos_max =
        light.radius > 0.F ? sphere_cos_max(light, position) : 1.F;
    if (cos_max >= 1.F) {
        const float atten = 1.F / (4.F * kPi * std::max(dist2, 0.04F));
        return {dir, light.radiance * (atten * spot_falloff(light, -dir)),
                dist, 0.F};
    }
    const float u1 = rng.next(), u2 = rng.next();
    const Vec3 wi = sample_cone(dir, cos_max, u1, u2);
    return {wi, light.emitted * spot_falloff(light, -dir),
            sphere_hit(light, position, wi), cone_pdf(cos_max)};
}

// The density light_sample gives `dir` from `position`, for a ray the BSDF
// sent that met the light `t` along it.
float light_pdf(const Light &light, Vec3 position, Vec3 dir, float t) {
    if (light.type == PreviewLightType::directional)
        return cone_pdf(light.cos_angle);
    if (light.type == PreviewLightType::area) {
        if (const SphericalRect rect = spherical_rect(light, position);
            rect.solid_angle > 0.F)
            return 1.F / rect.solid_angle;
        return t * t /
               (std::max(light.area, 1e-12F) *
                std::max(-dot(dir, light.direction), 1e-6F));
    }
    return cone_pdf(sphere_cos_max(light, position));
}

// Light reaching a point straight from the lights and the environment, and
// the part of it the diffuse lobes reflect.
struct Direct {
    Vec3 total, diffuse;
    // At a catcher being measured, `total` with only catchers in the way.
    Vec3 unshadowed;
    Direct &operator+=(const Direct &o) {
        total += o.total;
        diffuse += o.diffuse;
        unshadowed += o.unshadowed;
        return *this;
    }
};

// A light sample's contribution `f` (BSDF times its light) through both
// shadows.
Direct shadowed(Vec3 f, Vec3 diffuse, const Shadows &tr) {
    return {f * tr.all, diffuse * tr.all, f * tr.catchers};
}

// What one scene light sends to `p`, the light chosen with probability
// `chosen` (1 when every light is sampled): the sample's density is that
// times the light's own.
Direct one_light(const Context &ctx, const SurfacePoint &p, Vec3 wo, Rng &rng,
                 const Budget &budget, const Light &light, float chosen) {
    const LightSample s = light_sample(light, p.position, rng);
    if (max_component(s.radiance) <= 0.F)
        return {};
    const BsdfEval e = eval_bsdf(p, wo, s.dir);
    if (max_component(e.value) <= 0.F)
        return {};
    Ray shadow =
        spawn(p.position, p.geometric_normal, s.dir, ctx.scene.epsilon);
    shadow.t_max = s.distance - 2.F * ctx.scene.epsilon;
    const Shadows tr = shadows_of(ctx, p, shadow, rng);
    if (tr.none())
        return {};
    // A light with a size is also found by the BSDF's rays.
    const float pdf = s.pdf * chosen;
    const Vec3 li =
        s.pdf > 0.F
            ? s.radiance *
                  (light_weight(pdf, continuable_pdf(budget, p, s.dir, e.pdf,
                                                     e.pdf_diffuse)) /
                   pdf)
            : s.radiance * (1.F / chosen);
    return shadowed(e.value * li, e.diffuse * li, tr);
}

// Every light the light tree does not choose: all of them without it, and
// the suns with it.
Direct direct_scene_lights(const Context &ctx, const SurfacePoint &p, Vec3 wo,
                           Rng &rng, const Budget &budget) {
    const bool tree = use_tree(ctx);
    Direct sum{};
    for (std::size_t i = 0; i < ctx.scene.lights.size(); ++i)
        if (!tree || ctx.scene.light_tree.light_leaf[i] == kNoLeaf)
            sum +=
                one_light(ctx, p, wo, rng, budget, ctx.scene.lights[i], 1.F);
    return sum;
}

// The chance light `i` was chosen for a light sample from `from`.
float light_chance(const Context &ctx, std::size_t i,
                   const LightReceiver &from) {
    if (!use_tree(ctx))
        return 1.F;
    const std::uint32_t leaf = ctx.scene.light_tree.light_leaf[i];
    return leaf == kNoLeaf ? 1.F
                           : light_tree_pmf(ctx.scene.light_tree, leaf, from);
}

// What a ray sees of the lights with a size before `t_max`: their light,
// weighted against light_sample by `bsdf_pdf` (0 for a camera ray, which
// takes all of it). Lights are not in the way of anything, as in Cycles.
// A ray's stretch through the volumes it is in, as bounce draws where it
// scatters: one RGB channel chosen by `pick`, then an exponential distance
// in that channel's extinction (single-sample MIS over the channels).
struct Segment {
    Vec3 sigma_t;
    std::array<float, 3> pick{};
    // The transmittance to `t` over the chance a drawn distance passes it:
    // the weight of what lies at `t` when nothing scattered before it.
    [[nodiscard]] Vec3 pass_weight(float t) const {
        const Vec3 tr = exp3(sigma_t * -t);
        const float p = pick[0] * tr.x + pick[1] * tr.y + pick[2] * tr.z;
        return p > 0.F ? tr * (1.F / p) : Vec3{};
    }
};

Vec3 lights_along(const Context &ctx, const Ray &ray, float t_max,
                  float bsdf_pdf, float continue_pdf,
                  const LightReceiver &from, bool camera,
                  const Segment *segment) {
    Vec3 sum{};
    for (std::size_t i = 0; i < ctx.scene.lights.size(); ++i) {
        const Light &light = ctx.scene.lights[i];
        if (!light_has_size(light) || max_component(light.emitted) <= 0.F)
            continue;
        float t = 0.F;
        Vec3 seen = light.emitted;
        if (light.type == PreviewLightType::directional) {
            // A sun lights the scene but is not seen from the camera.
            if (camera || t_max < 1e30F ||
                dot(ray.dir, -light.direction) < light.cos_angle)
                continue;
            t = 1e30F;
        } else if (light.type == PreviewLightType::area) {
            t = panel_hit(light, ray.origin, ray.dir);
        } else {
            t = sphere_hit(light, ray.origin, ray.dir);
            seen = seen *
                   spot_falloff(light, normalize(ray.origin - light.position));
        }
        if (!(t > 0.F) || (t >= t_max && t_max < 1e30F))
            continue;
        const float weight =
            bsdf_pdf > 0.F
                ? hit_weight(bsdf_pdf, continue_pdf,
                             light_pdf(light, ray.origin, ray.dir, t) *
                                 light_chance(ctx, i, from))
                : 1.F;
        sum += seen * (segment != nullptr ? segment->pass_weight(t) * weight
                                          : Vec3{weight, weight, weight});
    }
    return sum;
}

Direct direct_environment(const Context &ctx, const SurfacePoint &p, Vec3 wo,
                          Rng &rng, const Budget &budget) {
    const float u1 = rng.next(), u2 = rng.next();
    const EnvironmentSample s =
        sample_environment(ctx.scene.environment, u1, u2);
    if (s.pdf <= 0.F || max_component(s.radiance) <= 0.F)
        return {};
    const BsdfEval e = eval_bsdf(p, wo, s.dir);
    if (max_component(e.value) <= 0.F)
        return {};
    const Ray shadow =
        spawn(p.position, p.geometric_normal, s.dir, ctx.scene.epsilon);
    const Shadows tr = shadows_of(ctx, p, shadow, rng);
    if (tr.none())
        return {};
    const float weight = light_weight(
        s.pdf, continuable_pdf(budget, p, s.dir, e.pdf, e.pdf_diffuse));
    const Vec3 li = s.radiance * (ctx.settings.env_exposure * weight / s.pdf);
    return shadowed(e.value * li, e.diffuse * li, tr);
}

// An emissive triangle seen from a shading point, as a spherical triangle:
// the directions to its corners and its angles (Arvo 1995). `area` is the
// solid angle it fills, 0 when it is degenerate from there.
struct SphericalTriangle {
    Vec3 a, b, c;
    float alpha{}, area{};
};

float angle_between(Vec3 u, Vec3 v) {
    return dot(u, v) < 0.F
               ? kPi - 2.F * std::asin(std::min(length(u + v) * 0.5F, 1.F))
               : 2.F * std::asin(std::min(length(v - u) * 0.5F, 1.F));
}

SphericalTriangle spherical_triangle(const TriangleGeometry &g, Vec3 p) {
    SphericalTriangle s;
    const Vec3 to0 = g.v0 - p, to1 = g.v0 + g.e1 - p, to2 = g.v0 + g.e2 - p;
    if (!(dot(to0, to0) > 0.F) || !(dot(to1, to1) > 0.F) ||
        !(dot(to2, to2) > 0.F))
        return s;
    s.a = normalize(to0);
    s.b = normalize(to1);
    s.c = normalize(to2);
    Vec3 n_ab = cross(s.a, s.b), n_bc = cross(s.b, s.c),
         n_ca = cross(s.c, s.a);
    if (!(dot(n_ab, n_ab) > 0.F) || !(dot(n_bc, n_bc) > 0.F) ||
        !(dot(n_ca, n_ca) > 0.F))
        return s;
    n_ab = normalize(n_ab);
    n_bc = normalize(n_bc);
    n_ca = normalize(n_ca);
    s.alpha = angle_between(n_ab, -n_ca);
    const float beta = angle_between(n_bc, -n_ab);
    const float gamma = angle_between(n_ca, -n_bc);
    s.area = std::max(s.alpha + beta + gamma - kPi, 0.F);
    return s;
}

// The solid-angle density of drawing, from `origin`, the point `to` on
// emissive triangle `g` once it is chosen (one_emitter). Both faces emit.
float triangle_point_pdf(const TriangleGeometry &g, Vec3 origin, Vec3 to) {
    const SphericalTriangle st = spherical_triangle(g, origin);
    if (solid_angle_sampled(st.area))
        return 1.F / st.area;
    const Vec3 n = cross(g.e1, g.e2);
    const float twice_area = length(n);
    const Vec3 d = to - origin;
    const float d2 = dot(d, d);
    const float cos_light = std::abs(dot(d, n)) / (twice_area * std::sqrt(d2));
    if (!(cos_light > 1e-6F) || !(d2 > 1e-12F))
        return 0.F;
    return d2 / (0.5F * twice_area * cos_light);
}

// The chance emissive triangle `tri` is chosen for a light sample from
// `from`: by the light tree, or by power alone; 0 for one never drawn.
float emitter_chance(const Context &ctx, std::uint32_t tri,
                     const LightReceiver &from) {
    const float flat = ctx.scene.shading[tri].light_pmf;
    if (flat <= 0.F)
        return 0.F;
    const auto &emitters = ctx.scene.emitters;
    const auto k = static_cast<std::size_t>(
        std::lower_bound(emitters.begin(), emitters.end(), tri) -
        emitters.begin());
    // A face light sampling does not aim at is never drawn from here.
    if (!emitter_faces(ctx.scene.emitter_sides[k],
                       ctx.scene.bvh.triangles[tri], from.position))
        return 0.F;
    if (!use_tree(ctx))
        return flat;
    return light_tree_pmf(ctx.scene.light_tree,
                          ctx.scene.light_tree.emitter_leaf[k], from);
}

// A direction drawn evenly over the spherical triangle `s` (Arvo's method,
// as pbrt-v4's SampleSphericalTriangle writes it).
Vec3 sample_spherical_triangle(const SphericalTriangle &s, float u0,
                               float u1) {
    const float ap_pi = kPi + u0 * s.area; // the sub-triangle's area plus pi
    const float sin_alpha = std::sin(s.alpha), cos_alpha = std::cos(s.alpha);
    const float sin_phi =
        std::sin(ap_pi) * cos_alpha - std::cos(ap_pi) * sin_alpha;
    const float cos_phi =
        std::cos(ap_pi) * cos_alpha + std::sin(ap_pi) * sin_alpha;
    const float k1 = cos_phi + cos_alpha;
    const float k2 = sin_phi - sin_alpha * dot(s.a, s.b);
    float den = (k2 * sin_phi + k1 * cos_phi) * sin_alpha;
    if (std::abs(den) < 1e-12F)
        den = std::copysign(1e-12F, den);
    const float cos_bp = std::clamp(
        (k2 + (k2 * cos_phi - k1 * sin_phi) * cos_alpha) / den, -1.F, 1.F);
    const float sin_bp = std::sqrt(std::max(1.F - cos_bp * cos_bp, 0.F));
    const Vec3 cp =
        s.a * cos_bp + normalize(s.c - s.a * dot(s.c, s.a)) * sin_bp;
    const float cos_theta = 1.F - u1 * (1.F - dot(cp, s.b));
    const float sin_theta =
        std::sqrt(std::max(1.F - cos_theta * cos_theta, 0.F));
    return s.b * cos_theta + normalize(cp - s.b * dot(cp, s.b)) * sin_theta;
}

// Where a ray from `origin` along `dir` meets the plane of `g`, as
// barycentrics (u along e1, v along e2) clamped into the triangle.
bool plane_barycentrics(const TriangleGeometry &g, Vec3 origin, Vec3 dir,
                        float &u, float &v) {
    const Vec3 n = cross(g.e1, g.e2);
    const float facing = dot(dir, n);
    if (facing == 0.F)
        return false;
    const float t = dot(g.v0 - origin, n) / facing;
    if (!(t > 0.F))
        return false;
    const Vec3 q = origin + dir * t - g.v0;
    const float inv = 1.F / dot(n, n);
    u = std::max(dot(cross(q, g.e2), n) * inv, 0.F);
    v = std::max(dot(cross(g.e1, q), n) * inv, 0.F);
    if (u + v > 1.F) {
        const float sum = u + v;
        u /= sum;
        v /= sum;
    }
    return true;
}

// What emissive triangle `tri` sends to `p`, the triangle chosen with
// probability `chosen`: a point on it drawn evenly over the solid angle it
// fills (or its area), as Cycles draws mesh lights. Rays the BSDF sends that
// meet an emitter are weighted against this (emission_weight).
Direct one_emitter(const Context &ctx, const SurfacePoint &p, Vec3 wo,
                   Rng &rng, const Budget &budget, std::uint32_t tri,
                   std::uint8_t sides, float chosen) {
    const auto &scene = ctx.scene;
    float a = rng.next(), b = rng.next();
    const auto &g = scene.bvh.triangles[tri];
    if (!emitter_faces(sides, g, p.position))
        return {};
    const SphericalTriangle st = spherical_triangle(g, p.position);
    if (solid_angle_sampled(st.area)) {
        if (!plane_barycentrics(g, p.position,
                                sample_spherical_triangle(st, a, b), a, b))
            return {};
    } else if (a + b > 1.F) {
        a = 1.F - a;
        b = 1.F - b;
    }
    const Vec3 at = g.v0 + g.e1 * a + g.e2 * b;
    const float pdf = chosen * triangle_point_pdf(g, p.position, at);
    if (pdf <= 0.F)
        return {};
    const Vec3 to = at - p.position;
    const float dist = length(to);
    const Vec3 dir = to * (1.F / dist);
    const BsdfEval e = eval_bsdf(p, wo, dir);
    if (max_component(e.value) <= 0.F)
        return {};
    Hit hit;
    hit.t = dist;
    hit.u = a;
    hit.v = b;
    hit.triangle = tri;
    const Vec3 le =
        resolve_surface(scene, Ray{p.position, dir, dist}, hit, ctx.settings)
            .emission *
        ctx.settings.env_exposure;
    if (max_component(le) <= 0.F)
        return {};
    Ray shadow = spawn(p.position, p.geometric_normal, dir, scene.epsilon);
    shadow.t_max = dist - 2.F * scene.epsilon;
    const Shadows tr = shadows_of(ctx, p, shadow, rng);
    if (tr.none())
        return {};
    const Vec3 li =
        le * (light_weight(
                  pdf, continuable_pdf(budget, p, dir, e.pdf, e.pdf_diffuse)) /
              pdf);
    return shadowed(e.value * li, e.diffuse * li, tr);
}

// Without the light tree: one emissive triangle drawn by power alone.
Direct direct_emitters(const Context &ctx, const SurfacePoint &p, Vec3 wo,
                       Rng &rng, const Budget &budget) {
    const auto &scene = ctx.scene;
    if (!ctx.settings.emission_sampling || scene.emitters.empty() ||
        use_tree(ctx))
        return {};
    const float pick = rng.next();
    const auto first = scene.emitter_cdf.begin() + 1;
    const auto k = std::min<std::size_t>(
        static_cast<std::size_t>(
            std::upper_bound(first, scene.emitter_cdf.end(), pick) - first),
        scene.emitters.size() - 1);
    const std::uint32_t tri = scene.emitters[k];
    return one_emitter(ctx, p, wo, rng, budget, tri, scene.emitter_sides[k],
                       scene.shading[tri].light_pmf);
}

// With the light tree: one light or emitter, by its importance to `p`.
// Suns are sampled beside it (direct_scene_lights). With emission sampling
// off an emitter drawn gives nothing, and the lights stay unbiased since
// each is divided by its own chance.
Direct direct_tree(const Context &ctx, const SurfacePoint &p, Vec3 wo,
                   Rng &rng, const Budget &budget) {
    if (!use_tree(ctx))
        return {};
    const auto &tree = ctx.scene.light_tree;
    const LightTreeSample s =
        sample_light_tree(tree, receiver_of(p), rng.next());
    if (s.leaf == kNoLeaf)
        return {};
    const LightTreeEntry entry = tree.entries[tree.nodes[s.leaf].child];
    if (!entry.triangle)
        return one_light(ctx, p, wo, rng, budget,
                         ctx.scene.lights[entry.index], s.pmf);
    if (!ctx.settings.emission_sampling)
        return {};
    return one_emitter(ctx, p, wo, rng, budget,
                       ctx.scene.emitters[entry.index],
                       ctx.scene.emitter_sides[entry.index], s.pmf);
}

// The MIS weight of emission a BSDF ray from `from` met on `tri` at `at`,
// against the emitter samples; 1 for a camera ray or an emitter never drawn.
float emission_weight(const Context &ctx, float bsdf_pdf, float continue_pdf,
                      std::uint32_t tri, const LightReceiver &from, Vec3 at) {
    if (bsdf_pdf <= 0.F || !ctx.settings.emission_sampling)
        return 1.F;
    const float chance = emitter_chance(ctx, tri, from);
    return hit_weight(bsdf_pdf, continue_pdf,
                      chance > 0.F ? chance * triangle_point_pdf(
                                                  ctx.scene.bvh.triangles[tri],
                                                  from.position, at)
                                   : 0.F);
}

Direct direct_light(const Context &ctx, const SurfacePoint &p, Vec3 wo,
                    Rng &rng, const Budget &budget) {
    Direct d = direct_scene_lights(ctx, p, wo, rng, budget);
    d += direct_environment(ctx, p, wo, rng, budget);
    d += direct_emitters(ctx, p, wo, rng, budget);
    d += direct_tree(ctx, p, wo, rng, budget);
    return d;
}

// Single-scattering albedo that yields `albedo` after multiple scattering
// (Van de Hulst, as used by Chiang et al. 2016).
float single_scatter_albedo(float albedo) {
    const float a = std::clamp(albedo, 0.F, 0.999F);
    const float s = 4.09712F + 4.20863F * a -
                    std::sqrt(9.59217F + 41.6808F * a + 17.7126F * a * a);
    return std::clamp(1.F - s * s, 0.F, 1.F);
}

Vec3 sample_sphere(float u1, float u2) {
    const float z = 1.F - 2.F * u1;
    const float r = std::sqrt(std::max(1.F - z * z, 0.F));
    const float phi = 2.F * kPi * u2;
    return {r * std::cos(phi), r * std::sin(phi), z};
}

float average(Vec3 v) { return (v.x + v.y + v.z) * (1.F / 3.F); }

Vec3 exp3(Vec3 v) { return {std::exp(v.x), std::exp(v.y), std::exp(v.z)}; }

struct Medium {
    Vec3 sigma_t;
    Vec3 albedo;
};

Medium make_medium(const SurfacePoint &p) {
    const Vec3 r = max3(p.subsurface_radius, Vec3{1e-5F, 1e-5F, 1e-5F});
    return {{1.F / r.x, 1.F / r.y, 1.F / r.z},
            {single_scatter_albedo(p.base_color.x),
             single_scatter_albedo(p.base_color.y),
             single_scatter_albedo(p.base_color.z)}};
}

SurfacePoint exit_point(const Context &ctx, const Ray &ray, const Hit &hit) {
    SurfacePoint exit = resolve_surface(ctx.scene, ray, hit, ctx.settings);
    // resolve_surface orients toward the incoming ray, which is inside;
    // the exit faces the other way.
    exit.geometric_normal = -exit.geometric_normal;
    exit.normal = exit.geometric_normal;
    exit.emission = {};
    exit.diffuse_only = true;
    return exit;
}

struct WalkResult {
    bool exited{};
    SurfacePoint exit;
    Vec3 weight{1.F, 1.F, 1.F};
};

// Random walk inside the surface with spectral (hero channel) distance
// sampling, weighted by the one-sample balance heuristic over channels.
WalkResult random_walk(const Context &ctx, const SurfacePoint &p, Vec3 dir,
                       Rng &rng) {
    const Medium medium = make_medium(p);
    WalkResult out;
    Ray ray = spawn(p.position, p.geometric_normal, dir, ctx.scene.epsilon);
    for (std::uint32_t step = 0; step < kMaxWalkSteps; ++step) {
        const float pick = rng.next() * 3.F;
        const float sigma =
            pick < 1.F ? medium.sigma_t.x
                       : (pick < 2.F ? medium.sigma_t.y : medium.sigma_t.z);
        const float t = -std::log(std::max(1.F - rng.next(), 1e-12F)) / sigma;
        ray.t_max = t;
        const Hit hit = intersect(ctx.scene.bvh, ray);
        if (hit.valid()) {
            const Vec3 tr = exp3(medium.sigma_t * -hit.t);
            out.weight *= tr * (1.F / std::max(average(tr), 1e-30F));
            out.exit = exit_point(ctx, ray, hit);
            out.exited = true;
            return out;
        }
        const Vec3 tr = exp3(medium.sigma_t * -t);
        const Vec3 density = medium.sigma_t * tr;
        out.weight *= medium.albedo * density *
                      (1.F / std::max(average(density), 1e-30F));
        if (max_component(out.weight) < 1e-4F)
            break;
        ray.origin = ray.origin + ray.dir * t;
        ray.dir = sample_sphere(rng.next(), rng.next());
    }
    return out;
}

struct PathState {
    Ray ray;
    Vec3 throughput{1.F, 1.F, 1.F};
    Vec3 radiance{};
    float coverage{};
    float bsdf_pdf{}; // 0 means the last bounce cannot be MIS weighted
    // The part of bsdf_pdf the path could have continued (continuable_pdf)
    // when the last bounce was drawn.
    float continue_pdf{};
    // The vertex the last bounce left, as the light tree weighed lights for
    // it; MIS weights at what the bounce meets ask the tree from there.
    LightReceiver from;
    std::uint32_t depth{};
    std::uint32_t diffuse_depth{}, glossy_depth{}, transmission_depth{},
        transparent_depth{}, volume_depth{};
    // The volumes the ray is in.
    MediumStack media;
    // The camera ray passed a shadow catcher: what is behind it is darkened
    // by `catcher_shade`, the share of its direct light the other objects
    // leave it.
    bool caught{};
    float catcher_shade{1.F};
    std::uint32_t ray_type{kRayCamera};
    // What the camera ray hit first, for the denoiser.
    Vec3 albedo{1.F, 1.F, 1.F};
    Vec3 normal{};
    float distance{};
    // The passes (TraceFilm::aovs): the radiance split by where it came
    // from, the first hit's colours, and where the first hit was for AO.
    Vec3 emission, diffuse_direct, diffuse_indirect, glossy_direct,
        glossy_indirect, diffuse_color, glossy_color;
    // The diffuse share of the first bounce, which every later
    // contribution is split by.
    Vec3 share;
    Vec3 hit_position, hit_normal;
    std::uint32_t object{}, material{};
};

// What a BSDF sample from the path's current vertex may continue as.
Budget budget_of(const PathState &s, const Context &ctx) {
    if (s.depth >= ctx.settings.max_bounces)
        return {};
    return {s.diffuse_depth < ctx.settings.diffuse_bounces,
            s.glossy_depth < ctx.settings.glossy_bounces,
            s.transmission_depth < ctx.settings.transmission_bounces,
            s.volume_depth < ctx.settings.volume_bounces};
}

Vec3 add(PathState &s, const Context &ctx, Vec3 contribution) {
    Vec3 c = s.throughput * contribution;
    if (s.depth > 0)
        c = clamp_luminance(c, ctx.settings.indirect_clamp);
    s.radiance += c;
    return c;
}

// Light a ray found: the camera's is seen directly (the Emission pass); the
// first bounce's lights the first hit directly, as Cycles counts a light
// its BSDF finds; later ones are indirect. Bounces are split by the first
// one's lobes.
void add_found(PathState &s, const Context &ctx, Vec3 contribution) {
    const Vec3 c = add(s, ctx, contribution);
    if (s.depth == 0) {
        s.emission += c;
        return;
    }
    const Vec3 diffuse = c * s.share;
    if (s.depth == 1) {
        s.diffuse_direct += diffuse;
        s.glossy_direct += c - diffuse;
    } else {
        s.diffuse_indirect += diffuse;
        s.glossy_indirect += c - diffuse;
    }
}

// Light that came by a bounce, split by the first bounce's lobes.
void add_indirect(PathState &s, const Context &ctx, Vec3 contribution) {
    const Vec3 c = add(s, ctx, contribution);
    const Vec3 diffuse = c * s.share;
    s.diffuse_indirect += diffuse;
    s.glossy_indirect += c - diffuse;
}

Vec3 ratio(Vec3 part, Vec3 whole) {
    const auto one = [](float a, float b) {
        return b > 0.F ? std::clamp(a / b, 0.F, 1.F) : 0.F;
    };
    return {one(part.x, whole.x), one(part.y, whole.y), one(part.z, whole.z)};
}

// Light straight from the lights: at the first hit it is the direct passes'.
void add_direct(PathState &s, const Context &ctx, const Direct &d) {
    if (s.depth > 0) {
        add_indirect(s, ctx, d.total);
        return;
    }
    const Vec3 c = add(s, ctx, d.total);
    const Vec3 diffuse = c * ratio(d.diffuse, d.total);
    s.diffuse_direct += diffuse;
    s.glossy_direct += c - diffuse;
}

void add_escaped(PathState &s, const Context &ctx) {
    // A camera ray sees the background, where the world gives one.
    const auto &seen = s.depth == 0 && ctx.scene.background.width != 0
                           ? ctx.scene.background
                           : ctx.scene.environment;
    Vec3 radiance = environment_radiance(seen, s.ray.dir);
    if (s.depth == 0 && ctx.settings.camera_background) {
        const auto &rgb = ctx.settings.camera_background->rgb;
        auto pixel = ctx.pixel;
        bool inside = true;
        // A lens changes the direction even for a primary ray. Project that
        // direction back into the sky image so stars retain depth-of-field
        // bokeh; secondary rays still read the omnidirectional environment.
        if (ctx.camera && ctx.camera->fstop > 0.F &&
            !ctx.camera->orthographic) {
            const auto f = normalize(ctx.camera->forward);
            const auto r = normalize(cross(f, ctx.camera->up));
            const auto u = cross(r, f);
            const float t = std::tan(
                std::clamp(ctx.camera->vertical_fov, 1e-3F, 3.1F) * 0.5F);
            const float z = dot(s.ray.dir, f);
            const float aspect =
                float(ctx.settings.width) / float(ctx.settings.height);
            const float x =
                (dot(s.ray.dir, r) / (z * t * aspect) * 0.5F + 0.5F) *
                float(ctx.settings.width);
            const float y = (0.5F - dot(s.ray.dir, u) / (z * t) * 0.5F) *
                            float(ctx.settings.height);
            inside = z > 0.F && x >= 0.F && y >= 0.F &&
                     x < float(ctx.settings.width) &&
                     y < float(ctx.settings.height);
            if (inside)
                pixel = std::size_t(y) * ctx.settings.width + std::size_t(x);
        }
        if (inside) {
            const auto at = pixel * 3;
            radiance = {rgb[at], rgb[at + 1], rgb[at + 2]};
        }
    }
    const Vec3 le = radiance * ctx.settings.env_exposure;
    if (s.depth == 0) {
        if (ctx.settings.show_environment) {
            s.radiance += le;
            s.coverage = 1.F;
        }
        return;
    }
    const float env_pdf = environment_pdf(ctx.scene.environment, s.ray.dir);
    const float weight = hit_weight(s.bsdf_pdf, s.continue_pdf, env_pdf);
    add_found(s, ctx, le * weight);
}

// Continues the path along a sampled reflection. Returns false when the
// path ends.
bool continue_path(PathState &s, const Context &ctx, const SurfacePoint &p,
                   const BsdfSample &b) {
    if (b.lobe != Lobe::reflect && b.lobe != Lobe::transmit)
        return false;
    auto &count = b.ray == kRayDiffuse         ? s.diffuse_depth
                  : b.ray == kRayTransmission  ? s.transmission_depth
                  : b.ray == kRayVolumeScatter ? s.volume_depth
                                               : s.glossy_depth;
    const auto limit =
        b.ray == kRayDiffuse         ? ctx.settings.diffuse_bounces
        : b.ray == kRayTransmission  ? ctx.settings.transmission_bounces
        : b.ray == kRayVolumeScatter ? ctx.settings.volume_bounces
                                     : ctx.settings.glossy_bounces;
    if (count >= limit)
        return false;
    s.continue_pdf =
        continuable_pdf(budget_of(s, ctx), p, b.wi, b.pdf, b.pdf_diffuse);
    s.from = receiver_of(p);
    ++count;
    s.ray_type = b.ray;
    s.throughput *= b.weight;
    s.ray = spawn(p.position, p.geometric_normal, b.wi, ctx.scene.epsilon);
    s.media = media_toward(ctx.scene, p, b.wi);
    s.bsdf_pdf = b.pdf;
    if (s.depth == 0)
        s.share = b.diffuse_share;
    return true;
}

bool enter_subsurface(PathState &s, const Context &ctx, const SurfacePoint &p,
                      const BsdfSample &b, Rng &rng) {
    if (s.diffuse_depth >= ctx.settings.diffuse_bounces)
        return false;
    const WalkResult walk = random_walk(ctx, p, b.wi, rng);
    if (!walk.exited)
        return false;
    s.throughput *= b.weight * walk.weight;
    SurfacePoint exit = walk.exit;
    exit.media = s.media;
    const Vec3 wo = exit.normal;
    add_direct(s, ctx, direct_light(ctx, exit, wo, rng, budget_of(s, ctx)));
    return continue_path(s, ctx, exit, sample_bsdf(exit, wo, rng));
}

bool survive_roulette(PathState &s, Rng &rng) {
    if (s.depth < kRouletteDepth)
        return true;
    const float q = std::clamp(max_component(s.throughput), 0.05F, 1.F);
    if (rng.next() >= q)
        return false;
    s.throughput *= 1.F / q;
    return true;
}

// A surface the path stops at: its emission, direct light and the next
// bounce. Returns false when the path ends.
bool shade_surface(PathState &s, const Context &ctx, Rng &rng, const Hit &hit,
                   const SurfacePoint &p) {
    // A holdout is a hole in the image: nothing of it, and no coverage.
    if (s.depth == 0 &&
        (ctx.scene.shading[hit.triangle].visibility & kTraceHoldout) != 0) {
        s.coverage = 0.F;
        return false;
    }
    const Vec3 wo = -s.ray.dir;
    if (s.depth == 0) {
        s.coverage = 1.F;
        s.albedo = p.base_color;
        s.normal = p.normal;
        s.distance = hit.t;
        const PassColors colors = pass_colors(p, wo);
        s.diffuse_color = colors.diffuse;
        s.glossy_color = colors.glossy;
        s.hit_position = p.position;
        s.hit_normal = p.geometric_normal;
        const auto &shading = ctx.scene.shading[hit.triangle];
        s.object = shading.object;
        s.material = ctx.scene.materials[shading.material].index;
    }
    if (max_component(p.emission) > 0.F)
        add_found(s, ctx,
                  p.emission *
                      (ctx.settings.env_exposure *
                       emission_weight(ctx, s.bsdf_pdf, s.continue_pdf,
                                       hit.triangle, s.from, p.position)));
    const float nov = dot(p.normal, wo);
    if (nov <= 0.F)
        return false;
    // At the total limit there is no competing BSDF sample. Keeping its MIS
    // weight would darken direct lighting, including a zero-bounce render.
    add_direct(s, ctx, direct_light(ctx, p, wo, rng, budget_of(s, ctx)));
    if (s.depth >= ctx.settings.max_bounces)
        return false;
    const BsdfSample b = sample_bsdf(p, wo, rng);
    if (b.lobe == Lobe::subsurface)
        return enter_subsurface(s, ctx, p, b, rng);
    return continue_path(s, ctx, p, b);
}

// A scattering point `t` along the ray inside the volumes `m` sums: one of
// them, chosen by how much it scatters, lends its phase function. Direct
// light there, then a bounce while the volume budget lasts.
bool scatter_in_volume(PathState &s, const Context &ctx, Rng &rng, float t,
                       const MediumSum &m) {
    SurfacePoint p;
    p.medium = true;
    p.position = s.ray.origin + s.ray.dir * t;
    p.normal = -s.ray.dir;
    p.media = s.media;
    float total = 0.F;
    for (std::uint32_t i = 0; i < s.media.count; ++i)
        total += luminance(ctx.scene.materials[s.media.material[i]].sigma_s);
    if (!(total > 0.F))
        return false;
    float pick = rng.next() * total;
    std::uint32_t k = s.media.material[s.media.count - 1];
    for (std::uint32_t i = 0; i < s.media.count; ++i) {
        const float w =
            luminance(ctx.scene.materials[s.media.material[i]].sigma_s);
        if (pick < w || i + 1 == s.media.count) {
            k = s.media.material[i];
            break;
        }
        pick -= w;
    }
    const trace::Material &chosen = ctx.scene.materials[k];
    p.anisotropy = chosen.anisotropy;
    // Its share of the scattering, over the chance it was chosen.
    const float chance = luminance(chosen.sigma_s) / total;
    s.throughput *= ratio(chosen.sigma_s, m.sigma_s) * (1.F / chance);
    const Vec3 wo = -s.ray.dir;
    if (s.depth == 0) {
        s.coverage = 1.F;
        s.albedo = ratio(m.sigma_s, m.sigma_t);
        s.normal = {};
        s.distance = t;
        s.diffuse_color = {1.F, 1.F, 1.F};
        s.hit_position = p.position;
        s.hit_normal = wo;
    }
    add_direct(s, ctx, direct_light(ctx, p, wo, rng, budget_of(s, ctx)));
    if (s.depth >= ctx.settings.max_bounces)
        return false;
    return continue_path(s, ctx, p, sample_bsdf(p, wo, rng));
}

// A camera ray's first catcher: the share of its direct light that the other
// objects leave it (all light sampled, as one estimate with and without
// them), then on through it to what is behind, which trace_path darkens by
// that share. Cycles splits the path the same way.
void catch_shadow(PathState &s, const Context &ctx, Rng &rng,
                  const SurfacePoint &p) {
    SurfacePoint q = p;
    q.catcher = true;
    const Direct d = direct_light(ctx, q, -s.ray.dir, rng, Budget{});
    const float open = luminance(d.unshadowed);
    s.catcher_shade =
        open > 0.F ? std::clamp(luminance(d.total) / open, 0.F, 1.F) : 1.F;
    s.caught = true;
    s.ray =
        spawn(p.position, p.geometric_normal, s.ray.dir, ctx.scene.epsilon);
}

// One bounce: the ray's stretches through the volumes it is in, past what
// alpha and volume boundaries let through, to where it scatters, stops at a
// surface or escapes. Returns false when the path is finished.
bool bounce(PathState &s, const Context &ctx, Rng &rng) {
    const auto hidden = (s.ray_type << kTraceRayShift) |
                        (s.ray_type == kRayCamera ? kTraceCameraHidden : 0U);
    for (;;) {
        const Hit hit = intersect(ctx.scene.bvh, s.ray, ctx.scene.shading,
                                  hidden & ctx.scene.hidden_ray_flags);
        const float end = hit.valid() ? hit.t : 1e30F;
        float stop = end;
        bool scattered = false;
        Vec3 weight{1.F, 1.F, 1.F};
        Segment segment;
        MediumSum m;
        if (!s.media.empty()) {
            m = medium_sum(ctx.scene, s.media);
            // Volume emission along the whole stretch, per unit length,
            // attenuated on the way: E (1 - exp(-sigma_t d)) / sigma_t.
            if (max_component(m.emission) > 0.F) {
                const auto integral = [end](float sigma) {
                    return sigma > 0.F ? (1.F - std::exp(-sigma * end)) / sigma
                           : end < 1e30F ? end
                                         : 0.F;
                };
                add_found(s, ctx,
                          m.emission * Vec3{integral(m.sigma_t.x),
                                            integral(m.sigma_t.y),
                                            integral(m.sigma_t.z)});
            }
            segment.sigma_t = m.sigma_t;
            const Vec3 by = s.throughput;
            const float sum = by.x + by.y + by.z;
            segment.pick =
                sum > 0.F
                    ? std::array<float, 3>{by.x / sum, by.y / sum, by.z / sum}
                    : std::array<float, 3>{1.F / 3.F, 1.F / 3.F, 1.F / 3.F};
            const float uc = rng.next(), ud = rng.next();
            const int c = uc < segment.pick[0]                     ? 0
                          : uc < segment.pick[0] + segment.pick[1] ? 1
                                                                   : 2;
            const float sigma = axis(m.sigma_t, c);
            const float t = sigma > 0.F ? -std::log(1.F - ud) / sigma : 1e30F;
            if (t < end) {
                scattered = true;
                stop = t;
                const Vec3 tr = exp3(m.sigma_t * -t);
                const float pdf = segment.pick[0] * m.sigma_t.x * tr.x +
                                  segment.pick[1] * m.sigma_t.y * tr.y +
                                  segment.pick[2] * m.sigma_t.z * tr.z;
                weight = pdf > 0.F ? m.sigma_s * tr * (1.F / pdf) : Vec3{};
            } else {
                weight = segment.pass_weight(end);
            }
        }
        // The lights with a size this stretch passes before it stops.
        if (const Vec3 seen = lights_along(
                ctx, s.ray, scattered || hit.valid() ? stop : 1e30F,
                s.bsdf_pdf, s.continue_pdf, s.from, s.depth == 0,
                s.media.empty() ? nullptr : &segment);
            max_component(seen) > 0.F)
            add_found(s, ctx, seen);
        s.throughput *= weight;
        if (scattered)
            return max_component(s.throughput) > 0.F &&
                   scatter_in_volume(s, ctx, rng, stop, m);
        if (!hit.valid()) {
            add_escaped(s, ctx);
            return false;
        }
        SurfacePoint p = resolve_surface(ctx.scene, s.ray, hit, ctx.settings);
        p.media = s.media;
        const bool through =
            !ctx.scene.materials[p.material].surface ||
            (p.alpha_mode != AlphaMode::opaque &&
             alpha_passes(p, p.alpha_mode == AlphaMode::blend ? rng.next()
                                                              : 0.F));
        if (!through && s.depth == 0 && !s.caught &&
            (ctx.scene.shading[hit.triangle].visibility &
             kTraceShadowCatcher) != 0) {
            catch_shadow(s, ctx, rng, p);
            continue;
        }
        if (!through)
            return shade_surface(s, ctx, rng, hit, p);
        if (s.transparent_depth >=
            std::min(ctx.settings.transparent_bounces, kMaxTransparentBounces))
            return false;
        ++s.transparent_depth;
        cross_boundary(ctx.scene, p, s.media);
        s.ray = spawn(p.position, p.geometric_normal, s.ray.dir,
                      ctx.scene.epsilon);
    }
}

PathState trace_path(const Context &ctx, const Ray &camera_ray, Rng &rng) {
    PathState s;
    s.ray = camera_ray;
    const auto max_depth = std::min(ctx.settings.max_bounces, 64U);
    for (; s.depth <= max_depth; ++s.depth) {
        if (!bounce(s, ctx, rng) || !survive_roulette(s, rng))
            break;
    }
    if (!finite(s.radiance))
        s.radiance = {};
    // A shadow catcher: what is behind it, darkened by the shadow, over
    // the shadow as black with alpha where nothing is behind.
    if (s.caught) {
        const float k = s.catcher_shade;
        s.radiance *= k;
        for (Vec3 *pass : {&s.emission, &s.diffuse_direct, &s.diffuse_indirect,
                           &s.glossy_direct, &s.glossy_indirect})
            *pass *= k;
        s.coverage = (1.F - k) + s.coverage * k;
    }
    return s;
}

struct CameraBasis {
    Vec3 position, forward, right, up;
    float half_width{}, half_height{};
    bool orthographic{};
    float aperture{}, focus{};
    float blades{}, blade_rotation{}, inv_ratio{1.F};
};

CameraBasis camera_basis(const TraceCamera &camera, float aspect) {
    CameraBasis b;
    b.position = camera.position;
    b.forward = normalize(camera.forward);
    b.right = normalize(cross(b.forward, camera.up));
    if (length(cross(b.forward, camera.up)) < 1e-6F)
        b.right = Frame(b.forward).t;
    b.up = cross(b.right, b.forward);
    b.orthographic = camera.orthographic;
    b.half_height =
        camera.orthographic
            ? camera.orthographic_half_height
            : std::tan(std::clamp(camera.vertical_fov, 1e-3F, 3.1F) * 0.5F);
    b.half_width = b.half_height * aspect;
    b.aperture = trace_aperture_radius(camera, aspect);
    b.focus = std::max(camera.focus_distance, 1e-4F);
    b.blades = camera.blades >= 3 ? static_cast<float>(camera.blades) : 0.F;
    b.blade_rotation = camera.blade_rotation;
    b.inv_ratio =
        camera.aperture_ratio > 0.F ? 1.F / camera.aperture_ratio : 1.F;
    return b;
}

} // namespace
} // namespace dcc

namespace dcc::trace {

LensPoint sample_aperture(float blades, float rotation, float inv_ratio,
                          float u1, float u2) {
    LensPoint p;
    if (blades < 3.F) {
        const float r = std::sqrt(u1);
        const float phi = 2.F * kPi * u2;
        p = {r * std::cos(phi), r * std::sin(phi)};
    } else {
        // One of the polygon's triangles (centre and two corners on the unit
        // circle), then a uniform point in it, turned into place.
        const float corner = std::floor(u1 * blades);
        const float s = std::sqrt(std::min(u1 * blades - corner, 1.F));
        const float half = kPi / blades;
        const float a = 1.F - s, b = u2 * s; // weights of the two corners
        const float x = (a + b) * std::cos(half), y = (a - b) * std::sin(half);
        const float turn = rotation + corner * 2.F * half;
        const float c = std::cos(turn), sn = std::sin(turn);
        p = {c * x - sn * y, sn * x + c * y};
    }
    p.x *= inv_ratio;
    return p;
}

} // namespace dcc::trace

namespace dcc {
namespace {
using namespace trace;

// A pinhole draws no random numbers, so its pixels are what they were
// before the lens; a lens moves the origin across the aperture and aims at
// the point the pinhole ray meets the focal plane, as Cycles' thin lens does.
Ray camera_ray(const CameraBasis &b, float ndc_x, float ndc_y, Rng &rng) {
    const Vec3 offset =
        b.right * (ndc_x * b.half_width) + b.up * (ndc_y * b.half_height);
    Ray ray = b.orthographic
                  ? Ray{b.position + offset, b.forward, 1e30F}
                  : Ray{b.position, normalize(b.forward + offset), 1e30F};
    if (b.aperture <= 0.F)
        return ray;
    const Vec3 focus = b.orthographic
                           ? ray.origin + b.forward * b.focus
                           : b.position + (b.forward + offset) * b.focus;
    const float u1 = rng.next(), u2 = rng.next();
    const LensPoint lens =
        sample_aperture(b.blades, b.blade_rotation, b.inv_ratio, u1, u2);
    ray.origin = ray.origin + b.right * (b.aperture * lens.x) +
                 b.up * (b.aperture * lens.y);
    ray.dir = normalize(focus - ray.origin);
    return ray;
}

std::uint64_t pixel_seed(std::uint32_t x, std::uint32_t y,
                         std::uint32_t sample) {
    std::uint64_t h = (static_cast<std::uint64_t>(y) << 32U) | x;
    h ^= static_cast<std::uint64_t>(sample) * 0xD1B54A32D192ED03ULL;
    h *= 0x9E3779B97F4A7C15ULL;
    return h ^ (h >> 29U);
}

struct PassJob {
    const Context &ctx;
    const CameraBasis &basis;
    std::uint32_t width, height, sample;
    std::vector<float> &out;
    std::vector<float> &features;
    std::vector<float> &aovs; // empty when the film has none
    std::vector<std::array<std::uint32_t, 2>> &crypto;
    std::span<const std::uint32_t> active;
};

// The Ambient Occlusion pass's one ray: 1 when nothing lies within the AO
// distance in a cosine-distributed direction. Its own random numbers, so
// the passes leave the image's samples as they were.
float ambient_occlusion(const Context &ctx, const PathState &s,
                        std::uint64_t seed) {
    if (s.coverage <= 0.F || ctx.settings.ao_distance <= 0.F)
        return 0.F;
    Rng rng(seed ^ 0xA0A0A0A05EEDULL);
    const float u1 = rng.next(), u2 = rng.next();
    const Vec3 dir = Frame(s.hit_normal).to_world(sample_cosine(u1, u2));
    Ray ray = spawn(s.hit_position, s.hit_normal, dir, ctx.scene.epsilon);
    ray.t_max = ctx.settings.ao_distance;
    return max_component(transmittance(ctx, ray, {}, rng)) > 0.F ? 1.F : 0.F;
}

void store_aovs(const PassJob &job, std::size_t pixel, const PathState &s,
                float ao) {
    // The indices are the first sample's, so summing keeps them whole.
    const bool first = job.sample == 0;
    const auto index = [&](std::uint32_t v) {
        return first ? static_cast<float>(v) : 0.F;
    };
    const std::array<float, kTraceAovCount> values{
        s.emission.x,         s.emission.y,
        s.emission.z,         ao,
        s.diffuse_direct.x,   s.diffuse_direct.y,
        s.diffuse_direct.z,   index(s.object),
        s.diffuse_indirect.x, s.diffuse_indirect.y,
        s.diffuse_indirect.z, index(s.material),
        s.glossy_direct.x,    s.glossy_direct.y,
        s.glossy_direct.z,    0.F,
        s.glossy_indirect.x,  s.glossy_indirect.y,
        s.glossy_indirect.z,  0.F,
        s.diffuse_color.x,    s.diffuse_color.y,
        s.diffuse_color.z,    0.F,
        s.glossy_color.x,     s.glossy_color.y,
        s.glossy_color.z,     0.F};
    std::copy(values.begin(), values.end(), &job.aovs[pixel * kTraceAovCount]);
}

void store_sample(const PassJob &job, std::size_t pixel, const PathState &s) {
    const Vec3 c = s.radiance;
    float *rgba = &job.out[pixel * 4];
    rgba[0] = c.x;
    rgba[1] = c.y;
    rgba[2] = c.z;
    rgba[3] = s.coverage;
    const float lum = luminance(c);
    float *f = &job.features[pixel * kTraceFeatureCount];
    const std::array<float, kTraceFeatureCount> values{
        s.albedo.x, s.albedo.y, s.albedo.z, s.normal.x,
        s.normal.y, s.normal.z, s.distance, lum * lum};
    std::copy(values.begin(), values.end(), f);
}

void trace_row(const PassJob &job, std::uint32_t y) {
    for (std::uint32_t x = 0; x < job.width; ++x) {
        const auto pixel = static_cast<std::size_t>(y) * job.width + x;
        if (!job.active.empty() && !job.active[pixel])
            continue;
        Rng rng(pixel_seed(x, y, job.sample));
        const float px = (static_cast<float>(x) + rng.next()) /
                         static_cast<float>(job.width);
        const float py = (static_cast<float>(y) + rng.next()) /
                         static_cast<float>(job.height);
        const Ray ray =
            camera_ray(job.basis, px * 2.F - 1.F, 1.F - py * 2.F, rng);
        const Context pixel_context{job.ctx.scene, job.ctx.settings, pixel,
                                    job.ctx.camera};
        const PathState s = trace_path(pixel_context, ray, rng);
        store_sample(job, pixel, s);
        if (!job.crypto.empty() && s.coverage > 0.F)
            job.crypto[pixel] = {s.object, s.material};
        if (!job.aovs.empty())
            store_aovs(
                job, pixel, s,
                ambient_occlusion(job.ctx, s, pixel_seed(x, y, job.sample)));
    }
}

} // namespace

TraceFilm make_trace_film(std::uint32_t width, std::uint32_t height,
                          bool passes) {
    TraceFilm film;
    film.width = width;
    film.height = height;
    const auto pixels = static_cast<std::size_t>(width) * height;
    film.rgba.assign(pixels * 4, 0.F);
    film.features.assign(pixels * kTraceFeatureCount, 0.F);
    if (passes)
        film.aovs.assign(pixels * kTraceAovCount, 0.F);
    return film;
}

void enable_trace_crypto(TraceFilm &film, const TraceScene &scene) {
    if (film.samples != 0)
        throw std::invalid_argument(
            "Cryptomatte must be enabled before sampling");
    film.crypto.reset(static_cast<std::size_t>(film.width) * film.height);
    film.crypto.object_names = scene.crypto_objects;
    film.crypto.material_names = scene.crypto_materials;
}

void validate_trace_limits(const TraceSettings &settings) {
    if (settings.camera_background) {
        const auto &sky = *settings.camera_background;
        if (sky.width != settings.width || sky.height != settings.height ||
            sky.rgb.size() !=
                static_cast<std::size_t>(sky.width) * sky.height * 3)
            throw std::invalid_argument(
                "camera background does not match render size");
    }

    if (!std::isfinite(settings.noise_threshold) ||
        settings.noise_threshold <= 0 || settings.noise_threshold > 1 ||
        settings.adaptive_min_samples < 16 ||
        settings.adaptive_min_samples > 4096)
        throw std::invalid_argument("unsupported adaptive sampling settings");
    if (settings.max_bounces > 64 || settings.diffuse_bounces > 64 ||
        settings.glossy_bounces > 64 || settings.transmission_bounces > 64 ||
        settings.volume_bounces > 64 || settings.transparent_bounces > 1024)
        throw std::invalid_argument("unsupported trace bounce limit");
}

bool trace_sample_pass(const TraceScene &scene, const TraceCamera &camera,
                       const TraceSettings &settings, TraceFilm &film,
                       const std::atomic<bool> *cancel) {
    validate_trace_limits(settings);
    const auto pixels = static_cast<std::size_t>(film.width) * film.height;
    if (film.samples &&
        settings.adaptive_sampling != !film.sampling.counts.empty())
        throw std::invalid_argument(
            "reset film before changing sampling mode");
    if (!film.sampling.counts.empty() &&
        (film.sampling.counts.size() != pixels ||
         film.sampling.active.size() != pixels ||
         film.sampling.previous.size() != pixels ||
         film.sampling.stable.size() != pixels))
        throw std::invalid_argument("invalid adaptive film shape");
    if (film.width != settings.width || film.height != settings.height ||
        film.rgba.size() != pixels * 4 ||
        film.features.size() != pixels * kTraceFeatureCount ||
        (!film.aovs.empty() && film.aovs.size() != pixels * kTraceAovCount))
        throw std::invalid_argument("trace film does not match settings");
    if (trace_sampling_done(film))
        return true;
    if (film.width == 0 || film.height == 0)
        return true;
    const Context ctx{scene, settings, 0, &camera};
    const float aspect =
        static_cast<float>(film.width) / static_cast<float>(film.height);
    const CameraBasis basis = camera_basis(camera, aspect);
    std::vector<float> pass(film.rgba.size(), 0.F);
    std::vector<float> features(film.features.size(), 0.F);
    std::vector<float> aovs(film.aovs.size(), 0.F);
    std::vector<std::array<std::uint32_t, 2>> crypto(
        film.crypto.enabled() ? pixels : 0);
    const PassJob job{
        ctx,  basis,    film.width, film.height, film.samples,
        pass, features, aovs,       crypto,      film.sampling.active};
    std::atomic<bool> stopped{false};
    detail::parallel_for(film.height, 1, [&](std::size_t lo, std::size_t hi) {
        for (auto y = lo; y < hi; ++y) {
            if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
                stopped.store(true, std::memory_order_relaxed);
                return;
            }
            trace_row(job, static_cast<std::uint32_t>(y));
        }
    });
    if (stopped.load())
        return false;
    for (std::size_t i = 0; i < pass.size(); ++i)
        film.rgba[i] += pass[i];
    for (std::size_t i = 0; i < features.size(); ++i)
        film.features[i] += features[i];
    for (std::size_t i = 0; i < aovs.size(); ++i)
        film.aovs[i] += aovs[i];
    for (std::size_t i = 0; i < crypto.size(); ++i)
        if (film.sampling.active.empty() || film.sampling.active[i])
            film.crypto.add(i, crypto[i][0], crypto[i][1]);
    ++film.samples;
    if (settings.adaptive_sampling) {
        advance_trace_sampling(film.sampling, pixels);
        check_trace_sampling(film.sampling, film, settings);
    }
    return true;
}

} // namespace dcc
