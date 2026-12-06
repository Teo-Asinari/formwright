#include "dcc/headless_reference.hpp"

#include "dcc/ibl.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace dcc {
namespace {

constexpr float kPi = 3.14159265358979323846F;
constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

Vec3 add(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(Vec3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
Vec3 modulate(Vec3 a, Vec3 b) noexcept {
    return {a.x * b.x, a.y * b.y, a.z * b.z};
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
Vec3 mix(Vec3 a, Vec3 b, float t) noexcept {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t};
}
float component(Vec3 v, int axis) noexcept {
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

// ---------------------------------------------------------------------------
// Scene extraction
// ---------------------------------------------------------------------------

// A world-space triangle with its shading normals. Materials are carried by ID
// so the settings can override one without the renderer holding a pointer into
// the snapshot.
struct Triangle {
    Vec3 p0{}, p1{}, p2{};
    Vec3 n0{}, n1{}, n2{};
    std::uint64_t material{};
};

// Column-major 4x4, the convention the viewport's Mat4 uses.
using Mat4 = std::array<float, 16>;

// R = Rz * Ry * Rx, the XYZ Euler order dcc::Transform documents, pivoting on
// the object origin. This mirrors local_matrix() in src/viewport.cpp; the
// transactional Mesh is in object-local space, so there is no bounding-box
// pivot to undo here.
Mat4 object_matrix(const Transform &transform) noexcept {
    const float cx = std::cos(transform.rotation.x),
                sx = std::sin(transform.rotation.x);
    const float cy = std::cos(transform.rotation.y),
                sy = std::sin(transform.rotation.y);
    const float cz = std::cos(transform.rotation.z),
                sz = std::sin(transform.rotation.z);
    const float r00 = cz * cy, r01 = cz * sy * sx - sz * cx,
                r02 = cz * sy * cx + sz * sx;
    const float r10 = sz * cy, r11 = sz * sy * sx + cz * cx,
                r12 = sz * sy * cx - cz * sx;
    const float r20 = -sy, r21 = cy * sx, r22 = cy * cx;
    const auto &s = transform.scale;
    Mat4 m{};
    m[0] = r00 * s.x;
    m[1] = r10 * s.x;
    m[2] = r20 * s.x;
    m[3] = 0.F;
    m[4] = r01 * s.y;
    m[5] = r11 * s.y;
    m[6] = r21 * s.y;
    m[7] = 0.F;
    m[8] = r02 * s.z;
    m[9] = r12 * s.z;
    m[10] = r22 * s.z;
    m[11] = 0.F;
    m[12] = transform.translation.x;
    m[13] = transform.translation.y;
    m[14] = transform.translation.z;
    m[15] = 1.F;
    return m;
}

Vec3 transform_point(const Mat4 &m, Vec3 p) noexcept {
    return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
            m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
            m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
}

// Rotation and scale only. A non-uniform scale wants the inverse transpose;
// the snapshot's transforms are almost always uniform and the shading normal
// is renormalised anyway, so the linear part is what is used and the
// approximation is stated rather than hidden.
Vec3 transform_direction(const Mat4 &m, Vec3 v) noexcept {
    return {m[0] * v.x + m[4] * v.y + m[8] * v.z,
            m[1] * v.x + m[5] * v.y + m[9] * v.z,
            m[2] * v.x + m[6] * v.y + m[10] * v.z};
}

// Objects arrive in ObjectId order because Scene::objects() is a std::map, and
// triangles follow the mesh index order. Nothing here iterates an unordered
// container, which is half of what makes the output reproducible.
std::vector<Triangle> collect_triangles(const Scene &scene) {
    std::vector<Triangle> triangles;
    for (const auto &[id, object] : scene.objects()) {
        if (!object.mesh)
            continue;
        const auto mesh = scene.meshes().find(*object.mesh);
        if (mesh == scene.meshes().end())
            continue;
        const auto &source = mesh->second;
        const auto matrix = object_matrix(object.transform);
        const auto material = object.material ? object.material->value : 0ULL;
        for (std::size_t i = 0; i + 2 < source.indices.size(); i += 3) {
            const std::size_t a = source.indices[i], b = source.indices[i + 1],
                              c = source.indices[i + 2];
            if (a >= source.vertices.size() || b >= source.vertices.size() ||
                c >= source.vertices.size())
                continue;
            Triangle triangle;
            triangle.p0 = transform_point(matrix, source.vertices[a].position);
            triangle.p1 = transform_point(matrix, source.vertices[b].position);
            triangle.p2 = transform_point(matrix, source.vertices[c].position);
            triangle.n0 =
                transform_direction(matrix, source.vertices[a].normal);
            triangle.n1 =
                transform_direction(matrix, source.vertices[b].normal);
            triangle.n2 =
                transform_direction(matrix, source.vertices[c].normal);
            triangle.material = material;
            triangles.push_back(triangle);
        }
    }
    return triangles;
}

// ---------------------------------------------------------------------------
// Bounding volume hierarchy
// ---------------------------------------------------------------------------

struct Bounds {
    Vec3 lo{1e30F, 1e30F, 1e30F};
    Vec3 hi{-1e30F, -1e30F, -1e30F};
    void grow(Vec3 p) noexcept {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    [[nodiscard]] bool valid() const noexcept {
        return hi.x >= lo.x && hi.y >= lo.y && hi.z >= lo.z;
    }
    [[nodiscard]] Vec3 center() const noexcept {
        return {(lo.x + hi.x) * 0.5F, (lo.y + hi.y) * 0.5F,
                (lo.z + hi.z) * 0.5F};
    }
};

struct BvhNode {
    Bounds bounds{};
    std::uint32_t
        first{}; // interior: index of the left child; leaf: first index
    std::uint32_t count{}; // 0 marks an interior node
};

// Median split on the longest axis. The comparator is a total order --
// centroid first, triangle index as the tie break -- so the tree, and with it
// the order in which an exact depth tie is resolved, is the same on every run.
class Bvh {
  public:
    void build(const std::vector<Triangle> &triangles) {
        order_.resize(triangles.size());
        std::iota(order_.begin(), order_.end(), 0U);
        centers_.resize(triangles.size());
        for (std::size_t i = 0; i < triangles.size(); ++i) {
            const auto &t = triangles[i];
            centers_[i] = scale(add(add(t.p0, t.p1), t.p2), 1.F / 3.F);
        }
        nodes_.clear();
        if (order_.empty())
            return;
        nodes_.reserve(std::max<std::size_t>(1, triangles.size() * 2));
        subdivide(triangles, 0, static_cast<std::uint32_t>(order_.size()));
    }

    // Nearest hit along `direction` in [0, limit). Returns the index into the
    // triangle array, or -1.
    [[nodiscard]] int intersect(const std::vector<Triangle> &triangles,
                                Vec3 origin, Vec3 direction, float limit,
                                float &out_t, float &out_u,
                                float &out_v) const {
        if (nodes_.empty())
            return -1;
        const Vec3 inverse{1.F / (direction.x != 0.F ? direction.x : 1e-30F),
                           1.F / (direction.y != 0.F ? direction.y : 1e-30F),
                           1.F / (direction.z != 0.F ? direction.z : 1e-30F)};
        int best = -1;
        float best_t = limit;
        std::array<std::uint32_t, 64> stack{};
        std::size_t depth = 0;
        stack[depth++] = 0;
        while (depth != 0) {
            const auto &node = nodes_[stack[--depth]];
            if (!slab(node.bounds, origin, inverse, best_t))
                continue;
            if (node.count == 0) {
                // Right first onto the stack so the left child is popped
                // first: the traversal order is fixed, which is what keeps an
                // exact tie stable.
                if (depth + 2 <= stack.size()) {
                    stack[depth++] = node.first + 1;
                    stack[depth++] = node.first;
                }
                continue;
            }
            for (std::uint32_t i = 0; i < node.count; ++i) {
                const auto index = order_[node.first + i];
                float t = 0.F, u = 0.F, v = 0.F;
                if (!moller_trumbore(triangles[index], origin, direction, t, u,
                                     v))
                    continue;
                if (t <= 1e-5F || t >= best_t)
                    continue;
                best_t = t;
                best = static_cast<int>(index);
                out_t = t;
                out_u = u;
                out_v = v;
            }
        }
        return best;
    }

    // Any hit closer than `limit`, for shadow rays.
    [[nodiscard]] bool occluded(const std::vector<Triangle> &triangles,
                                Vec3 origin, Vec3 direction,
                                float limit) const {
        float t = 0.F, u = 0.F, v = 0.F;
        return intersect(triangles, origin, direction, limit, t, u, v) >= 0;
    }

  private:
    static bool moller_trumbore(const Triangle &triangle, Vec3 origin,
                                Vec3 direction, float &t, float &u,
                                float &v) noexcept {
        const Vec3 e1 = sub(triangle.p1, triangle.p0);
        const Vec3 e2 = sub(triangle.p2, triangle.p0);
        const Vec3 p = cross(direction, e2);
        const float determinant = dot(e1, p);
        if (std::fabs(determinant) < 1e-12F)
            return false; // double sided, parallel only
        const float inverse = 1.F / determinant;
        const Vec3 s = sub(origin, triangle.p0);
        u = dot(s, p) * inverse;
        if (u < 0.F || u > 1.F)
            return false;
        const Vec3 q = cross(s, e1);
        v = dot(direction, q) * inverse;
        if (v < 0.F || u + v > 1.F)
            return false;
        t = dot(e2, q) * inverse;
        return true;
    }

    static bool slab(const Bounds &bounds, Vec3 origin, Vec3 inverse,
                     float limit) noexcept {
        float enter = 0.F, exit = limit;
        for (int axis = 0; axis < 3; ++axis) {
            const float o = component(origin, axis),
                        d = component(inverse, axis);
            float t0 = (component(bounds.lo, axis) - o) * d;
            float t1 = (component(bounds.hi, axis) - o) * d;
            if (t0 > t1)
                std::swap(t0, t1);
            enter = std::max(enter, t0);
            exit = std::min(exit, t1);
            if (enter > exit)
                return false;
        }
        return true;
    }

    std::uint32_t subdivide(const std::vector<Triangle> &triangles,
                            std::uint32_t first, std::uint32_t count) {
        const auto self = static_cast<std::uint32_t>(nodes_.size());
        nodes_.push_back(BvhNode{});
        Bounds bounds;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto &t = triangles[order_[first + i]];
            bounds.grow(t.p0);
            bounds.grow(t.p1);
            bounds.grow(t.p2);
        }
        constexpr std::uint32_t kLeafSize = 4;
        if (count <= kLeafSize) {
            nodes_[self] = BvhNode{bounds, first, count};
            return self;
        }
        const Vec3 extent = sub(bounds.hi, bounds.lo);
        const int axis = extent.x >= extent.y && extent.x >= extent.z
                             ? 0
                             : (extent.y >= extent.z ? 1 : 2);
        const auto begin = order_.begin() + first;
        std::sort(begin, begin + count, [&](std::uint32_t a, std::uint32_t b) {
            const float ca = component(centers_[a], axis),
                        cb = component(centers_[b], axis);
            return ca != cb ? ca < cb : a < b;
        });
        const std::uint32_t half = count / 2;
        const auto left = subdivide(triangles, first, half);
        static_cast<void>(subdivide(triangles, first + half, count - half));
        // The children are adjacent, so one index is enough to reach both.
        nodes_[self] = BvhNode{bounds, left, 0};
        return self;
    }

    std::vector<std::uint32_t> order_;
    std::vector<Vec3> centers_;
    std::vector<BvhNode> nodes_;
};

// ---------------------------------------------------------------------------
// Environment
// ---------------------------------------------------------------------------

// The probe, the GGX prefilter chain and the split-sum table, all built once
// on the calling thread before any worker starts. Every worker only reads
// them.
struct Environment {
    Sh9 probe{};
    std::vector<std::vector<float>> levels;
    std::vector<std::uint32_t> widths;
    std::vector<std::uint32_t> heights;
    std::vector<float> brdf;
    std::uint32_t brdf_size{};
};

Environment build_environment(const HeadlessRenderSettings &settings) {
    Environment env;
    const auto width = std::max(settings.env_width, 4U);
    const auto height = std::max(settings.env_height, 2U);
    const auto base = build_procedural_env(width, height, settings.sky);
    env.probe = sh9_project_equirect(base.data(), width, height);
    const auto levels = std::clamp(settings.env_levels, 1U, 8U);
    for (std::uint32_t level = 0; level < levels; ++level) {
        const auto w = std::max(width >> level, 4U);
        const auto h = std::max(height >> level, 2U);
        env.widths.push_back(w);
        env.heights.push_back(h);
        env.levels.push_back(
            level == 0 ? base
                       : prefilter_env_level(
                             base.data(), width, height, w, h,
                             prefilter_roughness(level, levels),
                             std::max(settings.prefilter_samples, 1U)));
    }
    env.brdf_size = std::clamp(settings.brdf_size, 4U, 256U);
    env.brdf =
        build_brdf_lut(env.brdf_size, std::max(settings.brdf_samples, 1U));
    return env;
}

// textureLod on the equirect chain: bilinear inside two levels, linear across.
Vec3 sample_prefiltered(const Environment &env, Vec3 probe_direction,
                        float roughness) noexcept {
    const auto levels = static_cast<std::uint32_t>(env.levels.size());
    const float top = static_cast<float>(std::max(levels - 1U, 1U));
    const float mip = std::clamp(roughness, 0.F, 1.F) * top;
    const auto low =
        static_cast<std::uint32_t>(std::min(std::floor(mip), top));
    const auto high = std::min(low + 1U, levels - 1U);
    const float blend = mip - static_cast<float>(low);
    const Vec3 a = sample_equirect(env.levels[low].data(), env.widths[low],
                                   env.heights[low], probe_direction);
    if (high == low)
        return a;
    const Vec3 b = sample_equirect(env.levels[high].data(), env.widths[high],
                                   env.heights[high], probe_direction);
    return mix(a, b, blend);
}

// Bilinear fetch of the split-sum table with clamp-to-edge, mirroring the
// sampler state the viewport binds it with.
std::array<float, 2> sample_brdf(const Environment &env, float n_dot_v,
                                 float roughness) noexcept {
    const auto size = env.brdf_size;
    if (size == 0 ||
        env.brdf.size() < static_cast<std::size_t>(size) * size * 2)
        return {1.F, 0.F};
    const float fx =
        std::clamp(n_dot_v, 0.F, 1.F) * static_cast<float>(size) - 0.5F;
    const float fy =
        std::clamp(roughness, 0.F, 1.F) * static_cast<float>(size) - 0.5F;
    const float x0f = std::floor(fx), y0f = std::floor(fy);
    const float tx = fx - x0f, ty = fy - y0f;
    const auto clamp_index = [size](float v) {
        return static_cast<std::uint32_t>(
            std::clamp(v, 0.F, static_cast<float>(size) - 1.F));
    };
    const std::uint32_t xs[2]{clamp_index(x0f), clamp_index(x0f + 1.F)};
    const std::uint32_t ys[2]{clamp_index(y0f), clamp_index(y0f + 1.F)};
    const float weight[2][2]{{(1.F - tx) * (1.F - ty), tx * (1.F - ty)},
                             {(1.F - tx) * ty, tx * ty}};
    std::array<float, 2> total{0.F, 0.F};
    for (std::size_t j = 0; j < 2; ++j)
        for (std::size_t i = 0; i < 2; ++i) {
            const auto index =
                (static_cast<std::size_t>(ys[j]) * size + xs[i]) * 2;
            total[0] += env.brdf[index] * weight[j][i];
            total[1] += env.brdf[index + 1] * weight[j][i];
        }
    return total;
}

// ---------------------------------------------------------------------------
// Shading, mirroring the viewport's fragment shader
// ---------------------------------------------------------------------------

float d_ggx(float noh, float a) noexcept {
    const float a2 = a * a;
    const float d = noh * noh * (a2 - 1.F) + 1.F;
    return a2 / std::max(kPi * d * d, 1e-8F);
}

// Height-correlated Smith, already carrying the 1 / (4 NoV NoL) denominator.
float v_smith(float nov, float nol, float a) noexcept {
    const float a2 = a * a;
    const float gv = nol * std::sqrt(nov * nov * (1.F - a2) + a2);
    const float gl = nov * std::sqrt(nol * nol * (1.F - a2) + a2);
    return 0.5F / std::max(gv + gl, 1e-6F);
}

Vec3 f_schlick(float u, Vec3 f0) noexcept {
    const float f = std::pow(std::clamp(1.F - u, 0.F, 1.F), 5.F);
    return {f0.x + (1.F - f0.x) * f, f0.y + (1.F - f0.y) * f,
            f0.z + (1.F - f0.z) * f};
}

Vec3 to_srgb(Vec3 c) noexcept {
    return {std::pow(std::clamp(c.x, 0.F, 1.F), 0.45454545F),
            std::pow(std::clamp(c.y, 0.F, 1.F), 0.45454545F),
            std::pow(std::clamp(c.z, 0.F, 1.F), 0.45454545F)};
}

struct Frame {
    const std::vector<Triangle> *triangles{};
    const Bvh *bvh{};
    const Environment *env{};
    const HeadlessRenderSettings *settings{};
    Vec3 camera{};
    Vec3 forward{}, right{}, up{};
    float half_width{}, half_height{};
    bool ground{};
    float ground_y{};
    float ground_radius{};
    Vec3 ground_center{};
};

const RenderMaterial &material_for(const HeadlessRenderSettings &settings,
                                   std::uint64_t material) noexcept {
    const auto found = settings.material_overrides.find(material);
    return found == settings.material_overrides.end() ? settings.material
                                                      : found->second;
}

Vec3 shade(const Frame &frame, Vec3 position, Vec3 normal,
           const RenderMaterial &material, bool shadow_receiver) {
    const auto &settings = *frame.settings;
    const auto &env = *frame.env;
    const Vec3 v = normalize(sub(frame.camera, position));
    Vec3 n = normalize(normal);
    if (dot(n, v) < 0.F)
        n = scale(n, -1.F); // double sided, as the CPU has no cull
    const float nov = std::clamp(dot(n, v), 1e-4F, 1.F);
    const float rough = std::clamp(material.roughness, 0.045F, 1.F);
    const float metal = std::clamp(material.metallic, 0.F, 1.F);
    const Vec3 base{std::max(material.base_color.x, 0.F),
                    std::max(material.base_color.y, 0.F),
                    std::max(material.base_color.z, 0.F)};
    const Vec3 f0 = mix(Vec3{0.04F, 0.04F, 0.04F}, base, metal);
    const Vec3 diffuse_albedo = scale(base, 1.F - metal);

    const Vec3 irradiance = sh9_irradiance(env.probe, world_to_probe(n));
    const Vec3 ibl_diffuse =
        scale(modulate(irradiance, diffuse_albedo), 1.F / kPi);
    const Vec3 reflection = sub(scale(n, 2.F * dot(n, v)), v);
    const Vec3 prefiltered =
        sample_prefiltered(env, world_to_probe(reflection), rough);
    const auto ab = sample_brdf(env, nov, rough);
    const Vec3 specular_env{prefiltered.x * (f0.x * ab[0] + ab[1]),
                            prefiltered.y * (f0.y * ab[0] + ab[1]),
                            prefiltered.z * (f0.z * ab[0] + ab[1])};
    Vec3 lit = scale(add(ibl_diffuse, specular_env), settings.env_exposure);

    const float a = std::max(rough * rough, 1e-3F);
    Vec3 direct{};
    for (const auto &light : settings.lights) {
        const Vec3 l = normalize(scale(light.direction, -1.F));
        const float nol = std::max(dot(n, l), 0.F);
        if (nol <= 0.F)
            continue;
        const Vec3 h = normalize(add(v, l));
        const float noh = std::max(dot(n, h), 0.F);
        const float voh = std::max(dot(v, h), 0.F);
        const Vec3 fresnel = f_schlick(voh, f0);
        const float specular_term = d_ggx(noh, a) * v_smith(nov, nol, a);
        const Vec3 specular = scale(fresnel, specular_term);
        const Vec3 diffuse{(1.F - fresnel.x) * diffuse_albedo.x / kPi,
                           (1.F - fresnel.y) * diffuse_albedo.y / kPi,
                           (1.F - fresnel.z) * diffuse_albedo.z / kPi};
        float visibility = 1.F;
        if (light.casts_shadow && shadow_receiver) {
            // The floor is not in the BVH, so it never occludes anything; it
            // is a shadow catcher only.
            const Vec3 origin = add(position, scale(n, 1e-3F));
            if (frame.bvh->occluded(*frame.triangles, origin, l, 1e30F))
                visibility = 0.F;
        }
        direct =
            add(direct, scale(modulate(light.color, add(diffuse, specular)),
                              light.intensity * nol * visibility));
    }
    return add(lit, scale(direct, settings.exposure));
}

Vec3 trace(const Frame &frame, Vec3 origin, Vec3 direction) {
    const auto &env = *frame.env;
    float t = 0.F, u = 0.F, v = 0.F;
    const int index = frame.bvh->intersect(*frame.triangles, origin, direction,
                                           1e30F, t, u, v);

    float ground_t = 1e30F;
    bool ground_hit = false;
    if (frame.ground && std::fabs(direction.y) > 1e-8F) {
        const float candidate = (frame.ground_y - origin.y) / direction.y;
        if (candidate > 1e-4F) {
            const Vec3 p = add(origin, scale(direction, candidate));
            const float dx = p.x - frame.ground_center.x,
                        dz = p.z - frame.ground_center.z;
            if (dx * dx + dz * dz <=
                frame.ground_radius * frame.ground_radius) {
                ground_t = candidate;
                ground_hit = true;
            }
        }
    }

    if (index >= 0 && (!ground_hit || t < ground_t)) {
        const auto &triangle =
            (*frame.triangles)[static_cast<std::size_t>(index)];
        const Vec3 position = add(origin, scale(direction, t));
        Vec3 normal =
            add(add(scale(triangle.n0, 1.F - u - v), scale(triangle.n1, u)),
                scale(triangle.n2, v));
        if (dot(normal, normal) < 1e-12F)
            normal = cross(sub(triangle.p1, triangle.p0),
                           sub(triangle.p2, triangle.p0));
        return shade(frame, position, normal,
                     material_for(*frame.settings, triangle.material), true);
    }
    if (ground_hit) {
        const Vec3 position = add(origin, scale(direction, ground_t));
        return shade(frame, position, Vec3{0.F, 1.F, 0.F},
                     frame.settings->ground, true);
    }
    // A miss shows the environment itself, at the same exposure the surfaces
    // get.
    return scale(sample_equirect(env.levels[0].data(), env.widths[0],
                                 env.heights[0], world_to_probe(direction)),
                 frame.settings->env_exposure);
}

std::uint64_t hash_image(std::uint32_t width, std::uint32_t height,
                         const std::vector<std::uint8_t> &rgba) noexcept {
    std::uint64_t value = kFnvOffset;
    const auto feed = [&value](std::uint8_t byte) {
        value ^= byte;
        value *= kFnvPrime;
    };
    for (int shift = 0; shift < 32; shift += 8)
        feed(static_cast<std::uint8_t>(width >> shift));
    for (int shift = 0; shift < 32; shift += 8)
        feed(static_cast<std::uint8_t>(height >> shift));
    for (const auto byte : rgba)
        feed(byte);
    return value;
}

} // namespace

HeadlessImage render_headless(const SceneSnapshot &snapshot,
                              const HeadlessRenderSettings &settings,
                              const std::atomic_bool *cancelled) {
    HeadlessImage image;
    image.revision = snapshot.revision;
    image.scene_hash = snapshot.content_hash;
    image.width = settings.width;
    image.height = settings.height;
    if (settings.width == 0 || settings.height == 0) {
        image.content_hash = hash_image(image.width, image.height, image.rgba);
        return image;
    }

    const auto triangles = collect_triangles(snapshot.scene);
    Bvh bvh;
    bvh.build(triangles);

    Bounds scene_bounds;
    for (const auto &triangle : triangles) {
        scene_bounds.grow(triangle.p0);
        scene_bounds.grow(triangle.p1);
        scene_bounds.grow(triangle.p2);
    }
    if (!scene_bounds.valid()) {
        scene_bounds.lo = {-1.F, -1.F, -1.F};
        scene_bounds.hi = {1.F, 1.F, 1.F};
    }
    const Vec3 center = scene_bounds.center();
    const float radius =
        std::max(std::sqrt(dot(sub(scene_bounds.hi, scene_bounds.lo),
                               sub(scene_bounds.hi, scene_bounds.lo))) *
                     0.5F,
                 1e-3F);

    const auto environment = build_environment(settings);

    Frame frame;
    frame.triangles = &triangles;
    frame.bvh = &bvh;
    frame.env = &environment;
    frame.settings = &settings;
    const RenderCamera camera = settings.camera ? *settings.camera : [&] {
        // Framed from the scene bounds, which are themselves derived in ID
        // order, so an unspecified camera is still a deterministic camera.
        RenderCamera framed;
        framed.target = center;
        const float fov = std::clamp(framed.fov_y, 0.05F, 3.0F);
        // Exact bounding-sphere fit, then a small margin. Anything looser
        // leaves the subject as a speck in the middle of the sky.
        const float distance = radius / std::sin(fov * 0.5F) * 1.12F;
        framed.position =
            add(center, scale(normalize(Vec3{0.62F, 0.48F, 1.F}), distance));
        return framed;
    }();
    frame.camera = camera.position;
    frame.forward = normalize(sub(camera.target, camera.position));
    const Vec3 reference =
        std::fabs(dot(frame.forward, normalize(camera.up))) > 0.999F
            ? Vec3{0.F, 0.F, 1.F}
            : camera.up;
    frame.right = normalize(cross(frame.forward, reference));
    frame.up = cross(frame.right, frame.forward);
    frame.half_height = std::tan(std::clamp(camera.fov_y, 0.05F, 3.0F) * 0.5F);
    frame.half_width = frame.half_height * static_cast<float>(settings.width) /
                       static_cast<float>(settings.height);
    frame.ground = settings.ground_plane;
    frame.ground_y = scene_bounds.lo.y - radius * 0.02F;
    frame.ground_center = center;
    frame.ground_radius = radius * 8.F;

    const auto grid = std::clamp(settings.supersample, 1U, 8U);
    const float inverse_samples = 1.F / static_cast<float>(grid * grid);
    const auto rows = std::max(settings.rows_per_task, 1U);
    const auto bands = (settings.height + rows - 1U) / rows;

    std::vector<std::uint8_t> pixels(
        static_cast<std::size_t>(settings.width) * settings.height * 4, 0U);

    // Each task owns whole rows of the output, so no two threads ever write
    // the same byte and no float is accumulated across threads. That, not a
    // lock, is what makes the thread count invisible in the result.
    const auto render_band = [&](std::uint32_t band) {
        const auto y0 = band * rows;
        const auto y1 = std::min(y0 + rows, settings.height);
        for (std::uint32_t y = y0; y < y1; ++y) {
            for (std::uint32_t x = 0; x < settings.width; ++x) {
                Vec3 total{};
                for (std::uint32_t sy = 0; sy < grid; ++sy)
                    for (std::uint32_t sx = 0; sx < grid; ++sx) {
                        const float ox = (static_cast<float>(sx) + 0.5F) /
                                         static_cast<float>(grid);
                        const float oy = (static_cast<float>(sy) + 0.5F) /
                                         static_cast<float>(grid);
                        const float px =
                            (static_cast<float>(x) + ox) /
                                static_cast<float>(settings.width) * 2.F -
                            1.F;
                        const float py =
                            1.F - (static_cast<float>(y) + oy) /
                                      static_cast<float>(settings.height) *
                                      2.F;
                        const Vec3 direction = normalize(
                            add(frame.forward,
                                add(scale(frame.right, px * frame.half_width),
                                    scale(frame.up, py * frame.half_height))));
                        total =
                            add(total, trace(frame, frame.camera, direction));
                    }
                const Vec3 encoded = to_srgb(scale(total, inverse_samples));
                const auto index =
                    (static_cast<std::size_t>(y) * settings.width + x) * 4;
                pixels[index] =
                    static_cast<std::uint8_t>(encoded.x * 255.F + 0.5F);
                pixels[index + 1] =
                    static_cast<std::uint8_t>(encoded.y * 255.F + 0.5F);
                pixels[index + 2] =
                    static_cast<std::uint8_t>(encoded.z * 255.F + 0.5F);
                pixels[index + 3] = 255U;
            }
        }
    };

    std::atomic<std::uint32_t> next_band{0};
    std::atomic_bool aborted{false};
    const auto consume = [&] {
        for (;;) {
            const auto band =
                next_band.fetch_add(1, std::memory_order_relaxed);
            if (band >= bands)
                return;
            if (aborted.load(std::memory_order_acquire))
                return;
            if (cancelled != nullptr &&
                cancelled->load(std::memory_order_acquire)) {
                aborted.store(true, std::memory_order_release);
                return;
            }
            render_band(band);
        }
    };

    auto workers = settings.threads != 0
                       ? settings.threads
                       : std::max(1U, std::thread::hardware_concurrency());
    workers = std::clamp(workers, 1U, std::max(1U, bands));
    if (workers <= 1) {
        consume();
    } else {
        std::vector<std::thread> pool;
        pool.reserve(workers - 1);
        for (std::uint32_t i = 1; i < workers; ++i)
            pool.emplace_back(consume);
        consume();
        for (auto &thread : pool)
            thread.join();
    }

    if (aborted.load(std::memory_order_acquire)) {
        // A cancelled render reports the snapshot it was pinned to and nothing
        // else: partial pixels are not a result anyone may compare.
        HeadlessImage abandoned;
        abandoned.revision = snapshot.revision;
        abandoned.scene_hash = snapshot.content_hash;
        return abandoned;
    }
    image.rgba = std::move(pixels);
    image.content_hash = hash_image(image.width, image.height, image.rgba);
    return image;
}

std::pair<EvaluationJob, std::shared_ptr<HeadlessRenderOutput>>
schedule_headless_render(const EvaluationGraph &graph,
                         const HeadlessRenderSettings &settings) {
    auto output = std::make_shared<HeadlessRenderOutput>();
    std::vector<ObjectId> objects;
    if (const auto snapshot = graph.snapshot()) {
        objects.reserve(snapshot->scene.objects().size());
        for (const auto &[id, ignored] : snapshot->scene.objects())
            objects.push_back(id);
    }
    auto job = graph.schedule_cancellable(
        objects, [output, settings](const SceneSnapshot &snapshot,
                                    const std::vector<EvaluationStamp> &stamps,
                                    const std::atomic_bool &cancelled) {
            static_cast<void>(stamps);
            auto image = render_headless(snapshot, settings, &cancelled);
            if (image.empty())
                return; // cancelled: leave `complete` false
            output->image = std::move(image);
            output->complete = true;
        });
    return {std::move(job), std::move(output)};
}

std::string encode_ppm(const HeadlessImage &image) {
    std::string out = "P6\n" + std::to_string(image.width) + ' ' +
                      std::to_string(image.height) + "\n255\n";
    out.reserve(out.size() +
                static_cast<std::size_t>(image.width) * image.height * 3);
    const auto pixels = static_cast<std::size_t>(image.width) * image.height;
    for (std::size_t i = 0; i < pixels && (i * 4 + 2) < image.rgba.size();
         ++i) {
        out += static_cast<char>(image.rgba[i * 4]);
        out += static_cast<char>(image.rgba[i * 4 + 1]);
        out += static_cast<char>(image.rgba[i * 4 + 2]);
    }
    return out;
}

void write_ppm(const std::filesystem::path &path, const HeadlessImage &image) {
    const auto body = encode_ppm(image);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
        throw std::runtime_error("cannot open " + path.string() +
                                 " for writing");
    file.write(body.data(), static_cast<std::streamsize>(body.size()));
    file.flush();
    if (!file)
        throw std::runtime_error("cannot write " + path.string());
}

std::string hex_hash(std::uint64_t value) {
    std::array<char, 17> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string{buffer.data()};
}

} // namespace dcc
