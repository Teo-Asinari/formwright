// UV-space ray-cast baking: the maps smart materials read.
#include "dcc/baking.hpp"

#include "parallel_for.hpp"
#include "path_trace_internal.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace dcc {
namespace {

using trace::Bvh;
using trace::Frame;
using trace::Ray;
using trace::Rng;
using trace::TriangleGeometry;
using trace::TriangleShading;
using V = Vec3;

V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }

// A ray-castable copy of one surface with its interpolated normals.
struct Traceable {
    Bvh bvh;
    std::vector<TriangleShading> shading;
};

V face_normal(V a, V b, V c) {
    return trace::normalize(trace::cross(b - a, c - a));
}

void check(const BakeSurface &s, bool needs_uv) {
    if (s.indices.size() % 3 != 0)
        throw std::invalid_argument("bake: indices are not whole triangles");
    for (const auto i : s.indices)
        if (i >= s.positions.size())
            throw std::invalid_argument("bake: index past the vertices");
    if (!s.normals.empty() && s.normals.size() != s.positions.size())
        throw std::invalid_argument("bake: one normal per vertex, or none");
    if (needs_uv && s.uvs.size() != s.positions.size())
        throw std::invalid_argument("bake: one UV per vertex");
}

std::array<V, 3> corner_normals(const BakeSurface &s, std::size_t t) {
    const auto a = s.indices[t * 3], b = s.indices[t * 3 + 1],
               c = s.indices[t * 3 + 2];
    if (s.normals.empty()) {
        const V n =
            face_normal(s.positions[a], s.positions[b], s.positions[c]);
        return {n, n, n};
    }
    return {s.normals[a], s.normals[b], s.normals[c]};
}

Traceable make_traceable(const BakeSurface &s) {
    const std::size_t count = s.indices.size() / 3;
    std::vector<TriangleGeometry> geometry(count);
    std::vector<TriangleShading> shading(count);
    for (std::size_t t = 0; t < count; ++t) {
        const V p0 = s.positions[s.indices[t * 3]];
        const V p1 = s.positions[s.indices[t * 3 + 1]];
        const V p2 = s.positions[s.indices[t * 3 + 2]];
        geometry[t] = {p0, p1 - p0, p2 - p0};
        shading[t].normal = corner_normals(s, t);
        // The BVH reorders triangles; this remembers which one it was.
        shading[t].material = static_cast<std::uint32_t>(t);
    }
    Traceable out;
    out.bvh = trace::build_bvh(std::move(geometry), shading);
    out.shading = std::move(shading);
    return out;
}

// Where a hit landed and which way the surface faces there.
struct SurfaceHit {
    V position{}, normal{};
    std::uint32_t triangle{};
    // Barycentric weights of the triangle's second and third corners.
    float b1{}, b2{};
};
bool cast(const Traceable &scene, const Ray &ray, SurfaceHit &out) {
    const auto hit = trace::intersect(scene.bvh, ray);
    if (!hit.valid())
        return false;
    const auto &sh = scene.shading[hit.triangle];
    const float w = 1.F - hit.u - hit.v;
    out.triangle = sh.material;
    out.b1 = hit.u;
    out.b2 = hit.v;
    out.position = ray.origin + ray.dir * hit.t;
    out.normal = trace::normalize(sh.normal[0] * w + sh.normal[1] * hit.u +
                                  sh.normal[2] * hit.v);
    return true;
}

// Which low triangle covers each texel, and where in it.
struct TexelSample {
    std::uint32_t triangle{UINT32_MAX};
    float w1{}, w2{};
};

std::vector<TexelSample> rasterise(const BakeSurface &low, std::uint32_t n) {
    std::vector<TexelSample> texels(static_cast<std::size_t>(n) * n);
    const float size = static_cast<float>(n);
    for (std::size_t t = 0; t < low.indices.size() / 3; ++t) {
        const auto &a = low.uvs[low.indices[t * 3]];
        const auto &b = low.uvs[low.indices[t * 3 + 1]];
        const auto &c = low.uvs[low.indices[t * 3 + 2]];
        const float ax = a[0] * size, ay = a[1] * size;
        const float bx = b[0] * size, by = b[1] * size;
        const float cx = c[0] * size, cy = c[1] * size;
        const float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        if (std::abs(area) < 1e-12F)
            continue;
        const auto lo = [&](float v) {
            return static_cast<std::int64_t>(std::max(0.F, std::floor(v)));
        };
        const auto hi = [&](float v) {
            return static_cast<std::int64_t>(
                std::min(size - 1.F, std::ceil(v)));
        };
        for (std::int64_t y = lo(std::min({ay, by, cy}));
             y <= hi(std::max({ay, by, cy})); ++y)
            for (std::int64_t x = lo(std::min({ax, bx, cx}));
                 x <= hi(std::max({ax, bx, cx})); ++x) {
                const float px = static_cast<float>(x) + 0.5F;
                const float py = static_cast<float>(y) + 0.5F;
                const float w1 =
                    ((px - ax) * (cy - ay) - (cx - ax) * (py - ay)) / area;
                const float w2 =
                    ((bx - ax) * (py - ay) - (px - ax) * (by - ay)) / area;
                constexpr float e = -1e-5F;
                if (w1 < e || w2 < e || 1.F - w1 - w2 < e)
                    continue;
                texels[static_cast<std::size_t>(y) * n +
                       static_cast<std::size_t>(x)] = {
                    static_cast<std::uint32_t>(t), w1, w2};
            }
    }
    return texels;
}

// Grows every map `passes` texels past its islands: an empty texel next to
// covered ones takes their average, and counts as covered next pass.
void dilate(std::map<std::string, GraphImage> &maps,
            std::vector<std::uint8_t> covered, std::uint32_t n,
            std::uint32_t passes) {
    const auto size = static_cast<std::int64_t>(n);
    for (std::uint32_t pass = 0; pass < passes; ++pass) {
        std::vector<std::uint8_t> next = covered;
        for (std::int64_t y = 0; y < size; ++y)
            for (std::int64_t x = 0; x < size; ++x) {
                const auto at = static_cast<std::size_t>(y * size + x);
                if (covered[at] != 0)
                    continue;
                std::array<std::size_t, 8> from{};
                std::size_t found = 0;
                for (std::int64_t dy = -1; dy <= 1; ++dy)
                    for (std::int64_t dx = -1; dx <= 1; ++dx) {
                        const auto nx = x + dx, ny = y + dy;
                        if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 ||
                            nx >= size || ny >= size)
                            continue;
                        const auto other =
                            static_cast<std::size_t>(ny * size + nx);
                        if (covered[other] != 0)
                            from[found++] = other;
                    }
                if (found == 0)
                    continue;
                next[at] = 1;
                for (auto &[name, image] : maps) {
                    if (name == "coverage" || name == "miss")
                        continue;
                    const std::size_t c = image.channels;
                    if (name.ends_with("_id") || name == "source_uv") {
                        // A blend of two regions' colours is neither, and
                        // the mean of two islands' UVs lands on neither.
                        std::copy_n(
                            image.pixels.begin() +
                                static_cast<std::ptrdiff_t>(from[0] * c),
                            c,
                            image.pixels.begin() +
                                static_cast<std::ptrdiff_t>(at * c));
                        continue;
                    }
                    for (std::size_t k = 0; k < c; ++k) {
                        float sum = 0.F;
                        for (std::size_t i = 0; i < found; ++i)
                            sum += image.pixels[from[i] * c + k];
                        image.pixels[at * c + k] =
                            sum / static_cast<float>(found);
                    }
                }
            }
        covered = std::move(next);
    }
}

float unit(float v) { return std::clamp(v, 0.F, 1.F); }

std::uint32_t triangle_id(std::span<const std::uint32_t> ids, std::size_t t) {
    return t < ids.size() ? ids[t] : 0;
}

} // namespace

std::array<float, 3> id_map_color(std::uint32_t id, bool face_set) noexcept {
    if (face_set && id == 0)
        return {0.2F, 0.2F, 0.2F};
    const float h =
        std::fmod(static_cast<float>(id) * 0.6180339887F, 1.F) * 6.F;
    // Lightness steps every few ids, once the hues start to crowd.
    const float value = 0.95F - 0.25F * static_cast<float>((id / 7U) % 3U);
    const float chroma = value * 0.75F;
    const float x = chroma * (1.F - std::abs(std::fmod(h, 2.F) - 1.F));
    const float m = value - chroma;
    std::array<float, 3> rgb{};
    switch (static_cast<int>(h)) {
    case 0:
        rgb = {chroma, x, 0.F};
        break;
    case 1:
        rgb = {x, chroma, 0.F};
        break;
    case 2:
        rgb = {0.F, chroma, x};
        break;
    case 3:
        rgb = {0.F, x, chroma};
        break;
    case 4:
        rgb = {x, 0.F, chroma};
        break;
    default:
        rgb = {chroma, 0.F, x};
        break;
    }
    return {rgb[0] + m, rgb[1] + m, rgb[2] + m};
}

// Bilinear, repeating, row 0 at v = 0: how the viewport samples a map.
std::array<float, 4> sample_image(const BakeImage &image, float u, float v) {
    const auto w = static_cast<std::int64_t>(image.width);
    const auto h = static_cast<std::int64_t>(image.height);
    const float x = u * static_cast<float>(w) - 0.5F;
    const float y = v * static_cast<float>(h) - 0.5F;
    const float fx = std::floor(x), fy = std::floor(y);
    const float tx = x - fx, ty = y - fy;
    const auto wrap = [](std::int64_t i, std::int64_t n) {
        return static_cast<std::size_t>(((i % n) + n) % n);
    };
    const auto x0 = static_cast<std::int64_t>(fx);
    const auto y0 = static_cast<std::int64_t>(fy);
    std::array<float, 4> out{};
    for (int k = 0; k < 4; ++k) {
        const auto at = [&](std::int64_t xi, std::int64_t yi) {
            const auto i =
                (wrap(yi, h) * static_cast<std::size_t>(w) + wrap(xi, w)) * 4 +
                static_cast<std::size_t>(k);
            return static_cast<float>(image.rgba[i]) / 255.F;
        };
        const float top = at(x0, y0) + (at(x0 + 1, y0) - at(x0, y0)) * tx;
        const float bottom =
            at(x0, y0 + 1) + (at(x0 + 1, y0 + 1) - at(x0, y0 + 1)) * tx;
        out[static_cast<std::size_t>(k)] = top + (bottom - top) * ty;
    }
    return out;
}

// The maps an empty `maps` option makes: every geometric one.
constexpr std::array<const char *, 10> kGeometricMaps{
    "ambient_occlusion", "curvature", "thickness", "height",
    "world_normal",      "normal",    "position",  "material_id",
    "face_set_id",       "coverage"};

std::uint32_t texture_size_for_density(double density, double surface_area,
                                       double uv_area, std::uint32_t lo,
                                       std::uint32_t hi) {
    if (!(density > 0.0) || !(surface_area > 0.0) || !(uv_area > 0.0))
        return lo;
    const double wanted = density * std::sqrt(surface_area / uv_area);
    std::uint32_t size = lo;
    while (size < hi && static_cast<double>(size) < wanted)
        size *= 2U;
    return std::min(size, hi);
}

float bake_scale(const BakeSurface &low) {
    double sum[3]{};
    for (const auto &p : low.positions) {
        sum[0] += p.x;
        sum[1] += p.y;
        sum[2] += p.z;
    }
    const double count =
        static_cast<double>(std::max<std::size_t>(low.positions.size(), 1));
    const V centroid{static_cast<float>(sum[0] / count),
                     static_cast<float>(sum[1] / count),
                     static_cast<float>(sum[2] / count)};
    float farthest = 0.F;
    for (const auto &p : low.positions)
        farthest = std::max(farthest, trace::length(p - centroid));
    return std::max(2.F * farthest, 1e-6F);
}

std::map<std::string, GraphImage> bake_uv_maps(const BakeSurface &low,
                                               const BakeSurface *high,
                                               const UvBakeOptions &options) {
    check(low, true);
    if (high != nullptr)
        check(*high, false);
    const std::uint32_t n = options.size;
    if (n == 0 || n > 8192)
        throw std::invalid_argument("bake: size must be 1..8192");
    V lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
    for (const auto &p : low.positions) {
        lo = trace::min3(lo, p);
        hi = trace::max3(hi, p);
    }
    // The "position" map spans the world bounding box; every reach below
    // (cage, AO, curvature, ray lift) scales with the low-poly's size, which
    // must not change as the pair turns: twice the farthest vertex from the
    // centroid. On a box centred on its centroid that is the bounding-box
    // diagonal of the box unrotated.
    const V extent = hi - lo;
    const float diagonal = bake_scale(low);
    const float cage = options.cage * diagonal;
    const float ao_reach = options.ao_distance * diagonal;
    const float radius = options.curvature_radius * diagonal;
    // Rays leave a surface this far off it, clear of its own triangles.
    const float lift = diagonal * 1e-4F;

    const Traceable low_scene = make_traceable(low);
    const Traceable high_scene =
        high != nullptr ? make_traceable(*high) : Traceable{};
    const Traceable &scene = high != nullptr ? high_scene : low_scene;
    const auto texels = rasterise(low, n);

    const auto wanted = [&](std::string_view name) {
        if (options.maps.empty())
            return std::ranges::find(kGeometricMaps, name) !=
                   kGeometricMaps.end();
        return std::ranges::find(options.maps, name) != options.maps.end();
    };
    std::map<std::string, GraphImage> maps;
    // Only the maps asked for get storage; the rest stay null and are
    // skipped below, rays and all.
    const auto make = [&](const char *name, std::uint32_t channels,
                          float fill) -> std::vector<float> * {
        const bool always = std::string_view(name) == "coverage" ||
                            (std::string_view(name) == "miss" && high);
        if (!always && !wanted(name))
            return nullptr;
        maps[name] = GraphImage(n, n, channels, fill);
        return &maps[name].pixels;
    };
    auto *ao = make("ambient_occlusion", 1, 0.F);
    auto *curvature = make("curvature", 1, 0.F);
    auto *thickness = make("thickness", 1, 0.F);
    auto *height = make("height", 1, 0.F);
    auto *coverage = make("coverage", 1, 0.F);
    auto *miss = make("miss", 1, 0.F);
    auto *world_normal = make("world_normal", 4, 1.F);
    auto *tangent_normal = make("normal", 4, 1.F);
    auto *position = make("position", 4, 1.F);
    auto *material_id = make("material_id", 4, 1.F);
    auto *face_set_id = make("face_set_id", 4, 1.F);
    auto *base_color = make("base_color", 4, 1.F);
    auto *roughness = make("roughness", 1, 0.F);
    auto *metallic = make("metallic", 1, 0.F);
    auto *emission = make("emission", 4, 1.F);
    auto *source_uv = make("source_uv", 4, 0.F);
    const bool any_material = base_color != nullptr || roughness != nullptr ||
                              metallic != nullptr || emission != nullptr;
    const auto set3 = [](std::vector<float> &map, std::size_t i, float r,
                         float g, float b) {
        map[i * 4] = r;
        map[i * 4 + 1] = g;
        map[i * 4 + 2] = b;
    };

    detail::parallel_for(
        texels.size(), 256, [&](std::size_t b, std::size_t e) {
            if (options.cancel != nullptr &&
                options.cancel->load(std::memory_order_relaxed))
                return;
            for (std::size_t i = b; i < e; ++i) {
                const auto &sample = texels[i];
                if (sample.triangle == UINT32_MAX) {
                    if (ao != nullptr)
                        (*ao)[i] = 1.F;
                    if (curvature != nullptr)
                        (*curvature)[i] = 0.5F;
                    if (height != nullptr)
                        (*height)[i] = 0.5F;
                    continue;
                }
                (*coverage)[i] = 1.F;
                const std::size_t t = sample.triangle;
                const auto i0 = low.indices[t * 3],
                           i1 = low.indices[t * 3 + 1],
                           i2 = low.indices[t * 3 + 2];
                const float w0 = 1.F - sample.w1 - sample.w2;
                const V p = low.positions[i0] * w0 +
                            low.positions[i1] * sample.w1 +
                            low.positions[i2] * sample.w2;
                const auto corners = corner_normals(low, t);
                V normal =
                    trace::normalize(corners[0] * w0 + corners[1] * sample.w1 +
                                     corners[2] * sample.w2);
                // The low triangle's tangent frame, from its UV gradients.
                const V e1 = low.positions[i1] - low.positions[i0];
                const V e2 = low.positions[i2] - low.positions[i0];
                const float du1 = low.uvs[i1][0] - low.uvs[i0][0];
                const float dv1 = low.uvs[i1][1] - low.uvs[i0][1];
                const float du2 = low.uvs[i2][0] - low.uvs[i0][0];
                const float dv2 = low.uvs[i2][1] - low.uvs[i0][1];
                const float det = du1 * dv2 - du2 * dv1;
                V tangent = std::abs(det) > 1e-12F
                                ? (e1 * dv2 - e2 * dv1) * (1.F / det)
                                : Frame(normal).t;
                const V bitangent_raw =
                    std::abs(det) > 1e-12F
                        ? (e2 * du1 - e1 * du2) * (1.F / det)
                        : Frame(normal).b;
                tangent = trace::normalize(
                    tangent - normal * trace::dot(normal, tangent));
                V bitangent = trace::cross(normal, tangent);
                if (trace::dot(bitangent, bitangent_raw) < 0.F)
                    bitangent = bitangent * -1.F;

                // The surface this texel stands for: the high mesh under the
                // cage when there is one.
                SurfaceHit surface{p, normal, sample.triangle, sample.w1,
                                   sample.w2};
                const BakeSurface *owner = &low;
                float offset = 0.F;
                if (high != nullptr) {
                    SurfaceHit found{};
                    if (cast(high_scene,
                             Ray{p + normal * cage, normal * -1.F, cage * 2.F},
                             found)) {
                        offset = trace::dot(found.position - p, normal);
                        surface = found;
                        owner = high;
                    } else
                        (*miss)[i] = 1.F;
                }
                if (trace::dot(surface.normal, normal) < 0.F)
                    surface.normal = surface.normal * -1.F;
                // Where the texel lands on the high mesh, in its UVs, and 1
                // when a ray found it: what a texture on the high mesh is
                // resampled through to land on the low one's UVs.
                if (source_uv != nullptr && owner == high &&
                    high->uvs.size() >= high->positions.size()) {
                    const auto ht = std::size_t{surface.triangle};
                    const auto &a = high->uvs[high->indices[ht * 3]];
                    const auto &b2 = high->uvs[high->indices[ht * 3 + 1]];
                    const auto &c = high->uvs[high->indices[ht * 3 + 2]];
                    const float hw = 1.F - surface.b1 - surface.b2;
                    (*source_uv)[i * 4] =
                        a[0] * hw + b2[0] * surface.b1 + c[0] * surface.b2;
                    (*source_uv)[i * 4 + 1] =
                        a[1] * hw + b2[1] * surface.b1 + c[1] * surface.b2;
                    (*source_uv)[i * 4 + 2] = 1.F;
                }
                if (height != nullptr)
                    (*height)[i] =
                        unit(0.5F + 0.5F * offset / std::max(cage, 1e-12F));
                const Frame frame(surface.normal);
                Rng rng(static_cast<std::uint64_t>(i) * 0x9E3779B97F4A7C15ULL +
                        17U);

                if (ao != nullptr) {
                    std::uint32_t blocked = 0;
                    for (std::uint32_t r = 0; r < options.ao_rays; ++r) {
                        // Cosine-weighted hemisphere.
                        const float u1 = rng.next(), u2 = rng.next();
                        const float rad = std::sqrt(u1),
                                    phi = 2.F * trace::kPi * u2;
                        const V dir = frame.to_world(
                            {rad * std::cos(phi), rad * std::sin(phi),
                             std::sqrt(std::max(0.F, 1.F - u1))});
                        if (trace::occluded(
                                scene.bvh,
                                Ray{surface.position + surface.normal * lift,
                                    dir, ao_reach}))
                            ++blocked;
                    }
                    (*ao)[i] =
                        options.ao_rays == 0
                            ? 1.F
                            : 1.F - static_cast<float>(blocked) /
                                        static_cast<float>(options.ao_rays);
                } else
                    // The stream stays where it would have been, so a map
                    // bakes the same alone or alongside AO.
                    for (std::uint32_t r = 0; r < options.ao_rays * 2; ++r)
                        static_cast<void>(rng.next());

                // Curvature: how far the surface around drops below (convex)
                // or rises above (concave) the tangent plane, a radius out. A
                // probe that finds nothing has fallen off an edge.
                const float spin = rng.next() * 2.F * trace::kPi;
                if (curvature != nullptr) {
                    float rise = 0.F;
                    for (std::uint32_t r = 0; r < options.curvature_rays;
                         ++r) {
                        const float a =
                            spin +
                            2.F * trace::kPi * static_cast<float>(r) /
                                static_cast<float>(options.curvature_rays);
                        const V start =
                            surface.position + surface.normal * radius +
                            frame.to_world({std::cos(a) * radius,
                                            std::sin(a) * radius, 0.F});
                        SurfaceHit probe{};
                        float h = -2.F * radius;
                        if (cast(scene,
                                 Ray{start, surface.normal * -1.F,
                                     radius * 3.F},
                                 probe))
                            h = trace::dot(probe.position - surface.position,
                                           surface.normal);
                        rise += h;
                    }
                    (*curvature)[i] =
                        options.curvature_rays == 0
                            ? 0.5F
                            : unit(0.5F - 0.5F * rise /
                                              (static_cast<float>(
                                                   options.curvature_rays) *
                                               radius));
                }

                // Thickness: the mean distance through the solid behind the
                // surface, against a quarter of the diagonal.
                if (thickness != nullptr) {
                    float through = 0.F;
                    for (std::uint32_t r = 0; r < options.thickness_rays;
                         ++r) {
                        const float u1 = rng.next(), u2 = rng.next();
                        const float rad = std::sqrt(u1),
                                    phi = 2.F * trace::kPi * u2;
                        const V dir = frame.to_world(
                            {rad * std::cos(phi), rad * std::sin(phi),
                             -std::sqrt(std::max(0.F, 1.F - u1))});
                        const auto hit = trace::intersect(
                            scene.bvh,
                            Ray{surface.position - surface.normal * lift, dir,
                                diagonal * 0.25F});
                        through += hit.valid() ? hit.t : diagonal * 0.25F;
                    }
                    (*thickness)[i] =
                        options.thickness_rays == 0
                            ? 0.F
                            : unit(through / (static_cast<float>(
                                                  options.thickness_rays) *
                                              diagonal * 0.25F));
                }

                V wn = surface.normal;
                if (owner->point_normal &&
                    (world_normal != nullptr || tangent_normal != nullptr)) {
                    const V bent = owner->point_normal(surface.position, wn);
                    if (trace::dot(bent, bent) > 1e-12F)
                        wn = trace::normalize(bent);
                }
                if (world_normal != nullptr)
                    set3(*world_normal, i, 0.5F + 0.5F * wn.x,
                         0.5F + 0.5F * wn.y, 0.5F + 0.5F * wn.z);
                if (tangent_normal != nullptr) {
                    const float green = trace::dot(wn, bitangent);
                    set3(*tangent_normal, i,
                         0.5F + 0.5F * trace::dot(wn, tangent),
                         0.5F +
                             0.5F * (options.directx_normals ? -green : green),
                         0.5F + 0.5F * trace::dot(wn, normal));
                }
                const auto paint_id = [&](std::vector<float> *map,
                                          std::span<const std::uint32_t> ids,
                                          bool face_set) {
                    if (map == nullptr)
                        return;
                    const auto c = id_map_color(
                        triangle_id(ids, surface.triangle), face_set);
                    set3(*map, i, c[0], c[1], c[2]);
                };
                paint_id(material_id, owner->material_ids, false);
                paint_id(face_set_id, owner->face_sets, true);
                if (position != nullptr) {
                    const auto along = [](float v, float from, float span) {
                        return span > 1e-12F ? unit((v - from) / span) : 0.5F;
                    };
                    set3(*position, i,
                         along(surface.position.x, lo.x, extent.x),
                         along(surface.position.y, lo.y, extent.y),
                         along(surface.position.z, lo.z, extent.z));
                }
                if (any_material) {
                    // The hit surface's material, read through its own UVs
                    // where it has them.
                    const auto slot =
                        triangle_id(owner->material_ids, surface.triangle);
                    const BakeMaterial fallback{};
                    const BakeMaterial &m = slot < owner->materials.size()
                                                ? owner->materials[slot]
                                                : fallback;
                    float u = 0.F, v = 0.F;
                    if (owner->uvs.size() >= owner->positions.size()) {
                        const auto ht = std::size_t{surface.triangle};
                        const auto &a = owner->uvs[owner->indices[ht * 3]];
                        const auto &b2 =
                            owner->uvs[owner->indices[ht * 3 + 1]];
                        const auto &c = owner->uvs[owner->indices[ht * 3 + 2]];
                        const float hw = 1.F - surface.b1 - surface.b2;
                        u = a[0] * hw + b2[0] * surface.b1 + c[0] * surface.b2;
                        v = a[1] * hw + b2[1] * surface.b1 + c[1] * surface.b2;
                    }
                    // Paint held in space (a voxel sculpt's) wins where
                    // there is some.
                    const auto painted =
                        owner->point_material
                            ? owner->point_material(surface.position,
                                                    surface.normal)
                            : std::nullopt;
                    if (base_color != nullptr) {
                        std::array<float, 4> c{m.base_color[0],
                                               m.base_color[1],
                                               m.base_color[2], 1.F};
                        if (!m.base_color_map.empty())
                            c = sample_image(m.base_color_map, u, v);
                        if (painted)
                            c = {(*painted)[0], (*painted)[1], (*painted)[2],
                                 1.F};
                        set3(*base_color, i, c[0], c[1], c[2]);
                        (*base_color)[i * 4 + 3] = c[3];
                    }
                    if (roughness != nullptr)
                        (*roughness)[i] =
                            painted ? (*painted)[3]
                            : m.roughness_map.empty()
                                ? m.roughness
                                : sample_image(m.roughness_map, u, v)[0];
                    if (metallic != nullptr)
                        (*metallic)[i] =
                            painted ? (*painted)[4]
                            : m.metallic_map.empty()
                                ? m.metallic
                                : sample_image(m.metallic_map, u, v)[0];
                    if (emission != nullptr) {
                        std::array<float, 4> c{m.emission[0], m.emission[1],
                                               m.emission[2], 1.F};
                        if (!m.emission_map.empty())
                            c = sample_image(m.emission_map, u, v);
                        if (painted)
                            c = {(*painted)[5], (*painted)[6], (*painted)[7],
                                 1.F};
                        set3(*emission, i, c[0], c[1], c[2]);
                    }
                }
            }
            if (options.progress != nullptr)
                options.progress->fetch_add(e - b, std::memory_order_relaxed);
        });
    if (options.cancel != nullptr && options.cancel->load())
        throw BakeCancelled();
    std::vector<std::uint8_t> covered(texels.size());
    for (std::size_t i = 0; i < texels.size(); ++i)
        covered[i] = (*coverage)[i] > 0.F ? 1 : 0;
    dilate(maps, std::move(covered), n, options.dilation);
    return maps;
}

} // namespace dcc
