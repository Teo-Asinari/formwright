#pragma once
// Internal: shared math and scene layout for the path tracer's translation
// units. Not part of the public headers.

#include "dcc/path_trace.hpp"
#include "dcc/surface_relief.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace dcc::trace {

inline constexpr float kPi = 3.14159265358979323846F;
inline constexpr float kInvPi = 1.F / kPi;

inline Vec3 operator+(Vec3 a, Vec3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline Vec3 operator-(Vec3 a, Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline Vec3 operator-(Vec3 a) { return {-a.x, -a.y, -a.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator*(float s, Vec3 a) { return a * s; }
inline Vec3 operator*(Vec3 a, Vec3 b) {
    return {a.x * b.x, a.y * b.y, a.z * b.z};
}
inline Vec3 &operator+=(Vec3 &a, Vec3 b) { return a = a + b; }
inline Vec3 &operator*=(Vec3 &a, Vec3 b) { return a = a * b; }
inline Vec3 &operator*=(Vec3 &a, float s) { return a = a * s; }

inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
inline float length(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(Vec3 a) {
    const float n = length(a);
    return n > 1e-20F ? a * (1.F / n) : Vec3{0.F, 0.F, 1.F};
}
inline Vec3 min3(Vec3 a, Vec3 b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}
inline Vec3 max3(Vec3 a, Vec3 b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}
inline float axis(Vec3 v, int a) {
    return a == 0 ? v.x : (a == 1 ? v.y : v.z);
}
inline float max_component(Vec3 v) { return std::max({v.x, v.y, v.z}); }
inline float luminance(Vec3 c) {
    return 0.2126F * c.x + 0.7152F * c.y + 0.0722F * c.z;
}
inline bool finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Orthonormal basis around a unit normal (Duff et al. 2017).
struct Frame {
    Vec3 t, b, n;
    explicit Frame(Vec3 normal) : n(normal) {
        const float sign = std::copysign(1.F, n.z);
        const float a = -1.F / (sign + n.z);
        const float c = n.x * n.y * a;
        t = {1.F + sign * n.x * n.x * a, sign * c, -sign * n.x};
        b = {c, sign + n.y * n.y * a, -n.y};
    }
    [[nodiscard]] Vec3 to_local(Vec3 v) const {
        return {dot(v, t), dot(v, b), dot(v, n)};
    }
    [[nodiscard]] Vec3 to_world(Vec3 v) const {
        return t * v.x + b * v.y + n * v.z;
    }
};

// Counter-based generator: every (pixel, sample, dimension) is independent,
// which is what makes a pass reproducible under any thread schedule.
class Rng {
  public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}
    float next() {
        state_ += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        z ^= z >> 31U;
        return static_cast<float>(z >> 40U) * 0x1.0p-24F;
    }

  private:
    std::uint64_t state_;
};

struct Ray {
    Vec3 origin;
    Vec3 dir;
    float t_max{1e30F};
};

// Geometry in BVH order: one vertex and two edges per triangle.
struct TriangleGeometry {
    Vec3 v0, e1, e2;
};
// Shading data per triangle, in the same order.
struct TriangleShading {
    std::array<Vec3, 3> normal;
    std::array<float, 6> uv;
    std::uint32_t material{};
    // The object's place in the scene plus one, for the Object Index pass.
    std::uint32_t object{};
    // What camera rays make of it; the GPU packs the same bits.
    std::uint32_t visibility{};
    // The chance next-event estimation draws this triangle among the
    // emissive ones (TraceScene::emitters); 0 when it is not drawn.
    float light_pmf{};
    // Its corners' voxel paint in TraceScene::paint, or kNoPaint.
    std::uint32_t paint{UINT32_MAX};
};
inline constexpr std::uint32_t kNoPaint = UINT32_MAX;
// A triangle's corners' voxel paint (PreviewVertexMaterial), in corner
// order, blended over the draw's material by its painted weight; and, for
// its surface detail, the corners in the object's own space and the
// object's normal matrix (columns, unnormalised) out of it.
struct TrianglePaint {
    std::array<PreviewVertexMaterial, 3> corners{};
    std::array<Vec3, 3> local{};
    std::array<Vec3, 3> local_normal{};
    std::array<Vec3, 3> to_world{};
};
inline constexpr std::uint32_t kTraceHoldout = 1U, kTraceCameraHidden = 2U;
// A shadow catcher's triangle (the object's own, not inherited).
inline constexpr std::uint32_t kTraceShadowCatcher = 4U;
// The shadow rays that find what a catcher would be lit by without the
// other objects: every triangle but a catcher's is hidden from them.
inline constexpr std::uint32_t kRayCatcherShadow = 64U;
inline constexpr std::uint32_t kTraceRayShift = 8U;

struct BvhNode {
    Vec3 lo, hi;
    std::uint32_t first{}; // first triangle, or right child for interiors
    std::uint32_t count{}; // triangles in a leaf, 0 for an interior node
};

struct Hit {
    float t{1e30F};
    float u{}, v{};
    std::uint32_t triangle{UINT32_MAX};
    [[nodiscard]] bool valid() const { return triangle != UINT32_MAX; }
};

struct Bvh {
    std::vector<BvhNode> nodes;
    std::vector<TriangleGeometry> triangles;
};

// Reorders `shading` into BVH order alongside the geometry.
[[nodiscard]] Bvh build_bvh(std::vector<TriangleGeometry> triangles,
                            std::vector<TriangleShading> &shading);
[[nodiscard]] Hit intersect(const Bvh &bvh, const Ray &ray,
                            std::span<const TriangleShading> shading = {},
                            std::uint32_t hidden = 0);
[[nodiscard]] bool occluded(const Bvh &bvh, const Ray &ray,
                            std::span<const TriangleShading> shading = {},
                            std::uint32_t hidden = 0);

struct Texture {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;
};

struct Material {
    Vec3 base_color{0.8F, 0.8F, 0.8F}; // linear
    float roughness{0.5F};
    float metallic{};
    std::array<std::int32_t, kTraceChannelCount> maps{-1, -1, -1, -1, -1,
                                                      -1, -1, -1, -1, -1};
    float subsurface{};                          // unless a map is bound
    Vec3 subsurface_radius{0.12F, 0.06F, 0.03F}; // mean free path, per RGB
    BsdfInputs bsdf{};
    // The draw's PreviewScene::materials entry plus one, 0 for none: the
    // Material Index pass.
    std::uint32_t index{};
    // The volume inside, per scene unit, as Cycles' Principled Volume makes
    // it from VolumeInputs (make_volume); `surface` false for a material
    // with only a volume, whose boundary rays pass through.
    bool has_volume{};
    bool surface{true};
    Vec3 sigma_s{}, sigma_t{}, volume_emission{};
    float anisotropy{};
};

// The volumes a ray is inside: their materials, innermost last. Overlapping
// volumes add, as in Cycles; more than four at once are not tracked.
struct MediumStack {
    std::array<std::uint32_t, 4> material{};
    std::uint32_t count{};
    [[nodiscard]] bool empty() const noexcept { return count == 0; }
    void enter(std::uint32_t m) noexcept {
        for (std::uint32_t i = 0; i < count; ++i)
            if (material[i] == m)
                return;
        if (count < material.size())
            material[count++] = m;
    }
    void leave(std::uint32_t m) noexcept {
        for (std::uint32_t i = 0; i < count; ++i)
            if (material[i] == m) {
                material[i] = material[--count];
                return;
            }
    }
};

struct Light {
    PreviewLightType type{PreviewLightType::directional};
    Vec3 radiance{}; // color * intensity
    Vec3 position{};
    Vec3 direction{0.F, -1.F, 0.F};
    float inner_cos{1.F}, outer_cos{0.F};
    // A point or spot light's sphere; 0 is a point.
    float radius{};
    // A sun's disc: the cosine of half its angular diameter, 1 a direction.
    float cos_angle{1.F};
    // An area light's panel: its half extents along its two axes, its
    // area, and whether it is an ellipse rather than a rectangle.
    Vec3 half_u{}, half_v{};
    float area{};
    bool ellipse{};
    // What a ray that meets the light sees: radiance per unit solid angle
    // for a sphere, panel or sun disc; 0 for a point or a direction.
    Vec3 emitted{};
};
// Whether a light has a size, and so is sampled over it and can be hit.
[[nodiscard]] inline bool light_has_size(const Light &light) {
    return light.type == PreviewLightType::area || light.radius > 0.F ||
           light.cos_angle < 1.F;
}

// Piecewise-constant importance sampling over the equirect texels.
struct EnvironmentSampler {
    std::uint32_t width{}, height{};
    std::vector<float> rgb;          // environment plus ambient
    std::vector<float> marginal_cdf; // height + 1 entries
    std::vector<float> row_cdf;      // height * (width + 1) entries
    float total{};
};

[[nodiscard]] EnvironmentSampler
build_environment_sampler(const TraceEnvironment &env, Vec3 ambient);
// Radiance of the texel `world_dir` falls in.
[[nodiscard]] Vec3 environment_radiance(const EnvironmentSampler &env,
                                        Vec3 world_dir);
[[nodiscard]] float environment_pdf(const EnvironmentSampler &env,
                                    Vec3 world_dir);
struct EnvironmentSample {
    Vec3 dir;
    Vec3 radiance;
    float pdf{};
};
[[nodiscard]] EnvironmentSample
sample_environment(const EnvironmentSampler &env, float u1, float u2);

// The light tree (Conty Estevez & Kulla 2018, as Cycles builds it): a BVH
// over the scene's lights and emissive triangles, each node bounding where
// its emitters are, which way they face and how much they emit, so a shading
// point can descend to one emitter in proportion to its likely contribution.

// A cone bounding the directions emitters face (`axis`, half angle
// `theta_o`) and how far past them their light spreads (`theta_e`).
struct LightCone {
    Vec3 axis{0.F, 0.F, 1.F};
    float theta_o{kPi};
    float theta_e{kPi * 0.5F};
};
struct LightTreeNode {
    Vec3 lo, hi;
    LightCone cone;
    float energy{};
    // An interior node's children are `child` and `child + 1`; a leaf's
    // `child` is its LightTree::entries index.
    std::uint32_t child{};
    std::uint32_t parent{UINT32_MAX}; // none for the root
    bool leaf{};
};
// What a leaf holds: a scene light, or a TraceScene::emitters entry.
struct LightTreeEntry {
    std::uint32_t index{};
    bool triangle{};
};
inline constexpr std::uint32_t kNoLeaf = UINT32_MAX;

// Which faces of an emissive triangle light sampling aims at (Blender's
// Emission Sampling): its front, the side cross(e1, e2) points to, and its
// back. Both faces emit regardless; an unsampled one is found by BSDF rays.
inline constexpr std::uint8_t kEmitFront = 1, kEmitBack = 2;
// Whether `origin` is on a face of `g` that `sides` samples.
[[nodiscard]] inline bool
emitter_faces(std::uint8_t sides, const TriangleGeometry &g, Vec3 origin) {
    const float side = dot(origin - g.v0, cross(g.e1, g.e2));
    return side > 0.F   ? (sides & kEmitFront) != 0
           : side < 0.F ? (sides & kEmitBack) != 0
                        : false;
}

// A point on the lens, in units of the aperture radius: uniform over the
// unit disc below 3 blades, else over the regular polygon of `blades`
// corners on the unit circle turned by `rotation`, as Cycles' bokeh is;
// then x divided by the aperture ratio (`inv_ratio` its inverse).
struct LensPoint {
    float x{}, y{};
};
[[nodiscard]] LensPoint sample_aperture(float blades, float rotation,
                                        float inv_ratio, float u1, float u2);
struct LightTree {
    std::vector<LightTreeNode> nodes; // root first; empty with no emitters
    std::vector<LightTreeEntry> entries;
    // Each scene light's leaf, kNoLeaf for those sampled outside the tree
    // (suns, and lights that emit nothing); each emitter's leaf.
    std::vector<std::uint32_t> light_leaf, emitter_leaf;
};
// The point light is gathered at: its shading normal, and whether light
// from behind it can arrive (a transmissive surface).
struct LightReceiver {
    Vec3 position, normal;
    bool two_sided{};
    // A point in a volume: light from every direction, no cosine.
    bool volume{};
};
// How much a node's emitters may light `r`: energy times the bounded cosines
// at the receiver and at the emitters, over the squared distance.
[[nodiscard]] float light_tree_importance(const LightTreeNode &node,
                                          const LightReceiver &r);
struct LightTreeSample {
    std::uint32_t leaf{kNoLeaf};
    float pmf{};
};
// Descends from the root by `u`, each child in proportion to its
// importance. No leaf when nothing in the tree can light `r`.
[[nodiscard]] LightTreeSample
sample_light_tree(const LightTree &tree, const LightReceiver &r, float u);
// The chance sample_light_tree reaches `leaf` from `r`.
[[nodiscard]] float light_tree_pmf(const LightTree &tree, std::uint32_t leaf,
                                   const LightReceiver &r);

} // namespace dcc::trace

namespace dcc {

class TraceScene {
  public:
    trace::Bvh bvh;
    std::vector<std::string> crypto_objects, crypto_materials;
    std::vector<trace::TriangleShading> shading;
    // The painted triangles' corners (TriangleShading::paint).
    std::vector<trace::TrianglePaint> paint;
    // Custom surface relief the painted corners name (PreviewScene::reliefs).
    ReliefSampler relief;
    std::vector<trace::Material> materials;
    std::vector<trace::Texture> textures;
    std::vector<trace::Light> lights;
    trace::EnvironmentSampler environment;
    // What camera rays that miss see, when it differs from `environment`;
    // width 0 when it does not.
    trace::EnvironmentSampler background;
    Vec3 lo{}, hi{};
    float epsilon{1e-4F};
    // Some material lets light through by alpha, so shadow rays and camera
    // rays must look past its hits instead of stopping at the first.
    bool has_alpha{};
    // Some material has a volume or no surface, so rays must track media and
    // shadow rays look past volume boundaries.
    bool has_volume{};
    // Some object is a shadow catcher (kTraceShadowCatcher).
    bool has_catcher{};
    std::uint32_t hidden_ray_flags{};
    // The emissive triangles next-event estimation draws from, by power
    // (luminance of the emission times area): BVH triangle indices, and the
    // cumulative distribution over them, emitters.size() + 1 entries from
    // 0 to 1. Empty when nothing emits.
    std::vector<std::uint32_t> emitters;
    std::vector<float> emitter_cdf;
    // Each emitter's sampled faces (kEmitFront, kEmitBack); its weight
    // counts each face once.
    std::vector<std::uint8_t> emitter_sides;
    // Over the lights with a position and the emitters; see LightTree.
    trace::LightTree light_tree;
};

} // namespace dcc

namespace dcc::trace {

// A surface point with its material resolved.
struct SurfacePoint {
    Vec3 position;
    Vec3 geometric_normal; // faces the incoming ray
    Vec3 normal;           // shading normal, same side
    Vec3 base_color;
    Vec3 emission;
    float roughness{};
    float metallic{};
    float subsurface{};
    Vec3 subsurface_radius{}; // the material's, times the settings' scale
    // The exit of a subsurface walk: a white Lambertian lobe and nothing
    // else, since the walk has already applied the surface colour.
    bool diffuse_only{};
    // Coverage (the alpha input times the base map's alpha) and how it is
    // used; see AlphaMode.
    float alpha{1.F};
    AlphaMode alpha_mode{AlphaMode::opaque};
    float alpha_cutoff{0.5F};
    // The dielectric F0, from IOR, specular level and tint.
    Vec3 f0_dielectric{0.04F, 0.04F, 0.04F};
    float transmission{};
    // Index of refraction across the surface: the far side's over the near
    // side's. Below 1 when the ray is leaving a transmissive object.
    float eta{1.5F};
    // The ray arrived from the side the vertex normals face away from.
    bool inside{};
    float coat{};
    float coat_alpha{};
    float sheen{};
    float sheen_alpha{};
    Vec3 sheen_tint{1.F, 1.F, 1.F};
    // The material's TraceScene::materials index (none for a volume point).
    std::uint32_t material{UINT32_MAX};
    // The volumes the point is in: for a surface, those on the side the ray
    // arrived from.
    MediumStack media;
    // A scattering point inside a volume rather than a surface: the BSDF is
    // a Henyey-Greenstein phase function of this anisotropy, and nothing has
    // a normal (geometric_normal is zero, so rays leave unoffset).
    bool medium{};
    float anisotropy{};
    // A shadow catcher being measured: light estimates also say what would
    // arrive were only catchers to cast shadows (Direct::unshadowed).
    bool catcher{};
};
// Whether a hit with this coverage is passed through; `u` is used only by
// the blend mode.
[[nodiscard]] bool alpha_passes(const SurfacePoint &p, float u);

[[nodiscard]] SurfacePoint resolve_surface(const TraceScene &scene,
                                           const Ray &ray, const Hit &hit,
                                           const TraceSettings &settings);

// Blender's Principled BSDF in the parts Formwright has: a GGX specular lobe
// and Lambert diffuse matching Rendered shading (height-correlated Smith,
// Schlick Fresnel), the diffuse scaled by (1 - subsurface) with the rest
// entering the random walk; a rough dielectric for transmission (pbrt-v4's,
// exact Fresnel, refraction tinted by the base colour on the way in); a
// coat (GGX, IOR 1.5) over everything, which takes its Fresnel off what is
// below; and sheen (Charlie distribution, Neubelt visibility).
struct BsdfEval {
    Vec3 value{}; // f * cos(theta_i)
    float pdf{};
    // The part of `value` from the diffuse, sheen and subsurface lobes;
    // the rest is glossy (specular, coat, transmission). For the passes.
    Vec3 diffuse{};
    // The part of `pdf` from the lobes sample_bsdf sends as diffuse rays
    // (diffuse and sheen); the rest goes as glossy rays above the surface
    // and transmission rays below it. Per-type bounce budgets need it.
    float pdf_diffuse{};
};
[[nodiscard]] BsdfEval eval_bsdf(const SurfacePoint &p, Vec3 wo, Vec3 wi);

enum class Lobe : std::uint8_t { reflect, transmit, subsurface, none };
// The ray a phase function sends from a volume point. Not a visibility type:
// no object hides from it, and it counts against the volume bounces.
inline constexpr std::uint32_t kRayVolumeScatter = 32U;
struct BsdfSample {
    Lobe lobe{Lobe::none};
    Vec3 wi;
    Vec3 weight; // f * cos / pdf, or the walk's entry weight
    float pdf{};
    // The diffuse share of `weight`, per channel (BsdfEval::diffuse over
    // its value); 1 for the subsurface walk.
    Vec3 diffuse_share;
    std::uint32_t ray{kRayGlossy};
    float pdf_diffuse{}; // BsdfEval::pdf_diffuse toward `wi`
};
// What the passes take as a hit's diffuse and glossy colour.
struct PassColors {
    Vec3 diffuse, glossy;
};
[[nodiscard]] PassColors pass_colors(const SurfacePoint &p, Vec3 wo);
[[nodiscard]] BsdfSample sample_bsdf(const SurfacePoint &p, Vec3 wo, Rng &rng);

[[nodiscard]] Vec3 sample_cosine(float u1, float u2);

// A TraceScene flattened for a GPU: every table is 32-bit words, four per
// texel, floats stored by their bits. The layouts are what the GPU tracer's
// shader reads (src/gpu_path_trace.cpp); each comment gives words per entry.
// Texels (four words each) per material in GpuScenePack::materials; the
// shaders' MATERIAL_TEXELS.
inline constexpr std::uint32_t kGpuMaterialTexels = 13;

inline constexpr std::size_t kGpuPaintWords = 15 + 27;
struct GpuScenePack {
    // 16: per child, lo.xyz link, hi.xyz count (see pack_nodes)
    std::vector<std::uint32_t> nodes;
    std::vector<std::uint32_t> triangles; // 12: v0, e1, e2 (xyz, pad)
    // 20: n0.xyz material, n1.xyz object, n2.xyz material index, uv0 uv1,
    // uv2 visibility light_pmf; the indices are the passes'
    // (TriangleShading, Material::index)
    std::vector<std::uint32_t> shading;
    // 36 (kGpuMaterialTexels texels): base.rgb roughness, metallic
    // sss_radius.rgb, maps 0-3, maps 4-6 sss_weight, emission.rgb strength,
    // alpha alpha_mode(uint) cutoff transmission, ior coat coat_roughness
    // sheen, sheen_roughness sheen_tint.rgb, specular_level specular_tint.rgb,
    // sigma_s.rgb flags (1 has a volume, 2 has a surface), sigma_t.rgb
    // anisotropy, volume emission.rgb (pad), maps 7-9 (pad);
    // a map is a texture index, or 0xFFFFFFFF for none
    std::vector<std::uint32_t> materials;
    std::vector<std::uint32_t> texture_table; // 4: texel offset, w, h, pad
    std::vector<std::uint8_t> texels;         // RGBA8, every texture in turn
    // 28 (LIGHT_TEXELS in the shaders): type inner_cos outer_cos ellipse,
    // radiance radius, position cos_angle, direction area, half_u (pad),
    // half_v (pad), emitted (pad); see trace::Light. Then emitter_count + 1
    // texels of the emissive distribution: cdf, triangle, leaf (pad), the
    // last one's triangle unused. Then, from texel tree_base, tree_nodes
    // light tree nodes of four texels (pack_lights). Each light's leaf is
    // its half_u texel's fourth word.
    std::vector<std::uint32_t> lights;
    // 4: rgb (pad); the background's texels follow, when it has one
    std::vector<std::uint32_t> environment;
    std::vector<std::uint32_t> marginal_cdf; // 1 per entry, height + 1
    std::vector<std::uint32_t> row_cdf;      // 1 per entry
    // Meshes' voxel paint, empty when there is none: the triangle count,
    // the detail maps' first word (0 for none), the relief table's and
    // tiles' first words (0 for none; ReliefPack), then per triangle the index
    // of its paint or kNoMap, then per painted triangle kGpuPaintWords: its
    // three corners' PreviewVertexMaterial (five words each), their
    // positions and normals in the object's space and the normal matrix's
    // columns (TrianglePaint); then the relief's table and tiles; then, when
    // any corner has detail, every pattern's heights, four bytes a word.
    std::vector<std::uint32_t> paint;
    std::uint32_t env_width{}, env_height{};
    bool env_background{};
    bool has_alpha{};  // see TraceScene::has_alpha
    bool has_volume{}; // see TraceScene::has_volume
    float env_total{};
    std::uint32_t light_count{};
    std::uint32_t emitter_count{};
    std::uint32_t tree_base{}, tree_nodes{};
    float epsilon{};
    bool textures_reduced{}; // some textures were halved to fit max_texels
};

// The light tree over `scene`'s lights and emitters, `emitter_weights`
// being each emitter's emission luminance times area.
[[nodiscard]] LightTree
build_light_tree(const TraceScene &scene,
                 const std::vector<float> &emitter_weights);

// `max_texels` bounds the texel table; textures are halved to fit it.
[[nodiscard]] GpuScenePack pack_gpu_scene(
    const TraceScene &scene,
    std::size_t max_texels = std::numeric_limits<std::size_t>::max());

} // namespace dcc::trace
