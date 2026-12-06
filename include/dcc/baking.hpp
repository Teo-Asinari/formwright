#pragma once
#include "dcc/core.hpp"
#include "dcc/material_graph.hpp"
#include "dcc/texture_paint.hpp"
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
namespace dcc {
enum class BakeMap : std::uint8_t {
    normal,
    ambient_occlusion,
    curvature,
    position,
    thickness
};
struct BakeOptions {
    std::uint32_t width{256}, height{256};
    float cage_distance{0.01F};
};
using BakeMaps = std::map<BakeMap, std::vector<float>>;
// Deterministic planar CPU baker used by headless agents and as the
// correctness oracle for future ray-traced backends. Uncovered texels have
// alpha zero.
[[nodiscard]] BakeMaps bake_mesh_maps(const Mesh &, const BakeOptions &,
                                      std::span<const BakeMap>);
void apply_bake_as_layer(PbrMaterialDocument &, LayerId, PbrChannel,
                         std::span<const float>);

// --- UV-space ray-cast baking
// ------------------------------------------------- One mesh as the baker
// reads it. `normals` may be empty (face normals are used); `uvs` matter only
// on the mesh being baked into.
// A texture the baker samples: 8-bit RGBA with a bottom-left origin, as
// PreviewTexture stores it, repeated past 0..1. Empty `rgba` is no image.
struct BakeImage {
    std::uint32_t width{}, height{};
    std::span<const std::uint8_t> rgba;
    [[nodiscard]] bool empty() const noexcept {
        return width == 0 || height == 0 ||
               rgba.size() < std::size_t{width} * height * 4;
    }
};
// One material slot's PBR inputs, as the viewport shades them: an image
// replaces its constant rather than tinting it. Base colour and emission are
// sRGB-coded, as PreviewDraw stores them; the baked maps keep that coding.
struct BakeMaterial {
    std::array<float, 3> base_color{0.8F, 0.8F, 0.8F};
    float roughness{0.5F}, metallic{};
    std::array<float, 3> emission{};
    BakeImage base_color_map, roughness_map, metallic_map, emission_map;
};
struct BakeSurface {
    std::span<const Vec3> positions;
    std::span<const Vec3> normals;
    std::span<const std::array<float, 2>> uvs;
    std::span<const std::uint32_t> indices;
    // Per triangle, for the ID maps: the material slot and the sculpt face
    // set (0 is none). Either may be empty, which reads as all 0.
    std::span<const std::uint32_t> material_ids{};
    std::span<const std::uint32_t> face_sets{};
    // Per material id, for the PBR transfer maps; a missing entry reads as
    // the BakeMaterial defaults. Sampled through `uvs`, so a surface whose
    // material carries images needs its UVs even as the high-poly.
    std::span<const BakeMaterial> materials{};
    // Material held at points in space rather than on the surface -- a voxel
    // sculpt's volumetric paint. Given a hit point and its normal, it returns
    // sRGB base colour, roughness, metallic and sRGB emission (its colour
    // times its strength, clipped to 1), or nothing where nothing is painted
    // (the slot material then stands). Called from every bake thread, so it
    // must be safe to call concurrently.
    std::function<std::optional<std::array<float, 8>>(Vec3, Vec3)>
        point_material{};
    // Shading detail held in space -- a voxel sculpt's custom relief: the
    // normal at a hit point (unit, world space) bent by it. Read by the
    // "normal" and "world_normal" maps only; called from every bake thread.
    std::function<Vec3(Vec3, Vec3)> point_normal{};
};
// Thrown by bake_uv_maps when its cancel flag is raised.
struct BakeCancelled : std::runtime_error {
    BakeCancelled() : std::runtime_error("bake cancelled") {}
};
// The flat colour an ID map gives `id`: hues spread by the golden ratio, so
// the first few ids are far apart, with lightness varied to separate the
// rest. Face set 0 ("none") is a dark gray.
[[nodiscard]] std::array<float, 3> id_map_color(std::uint32_t id,
                                                bool face_set) noexcept;
// Distances are fractions of the low mesh's bounding-box diagonal, so one set
// of options suits a ring and a building.
// That diagonal, as bake_uv_maps measures it: twice the farthest vertex from
// the centroid, so it does not change as the mesh turns. "height" spans
// cage times this either side of 0.5.
[[nodiscard]] float bake_scale(const BakeSurface &low);
// The square texture size that puts `density` texels per unit of length on
// a surface of `surface_area` (units squared) whose UV islands cover
// `uv_area` of the 0..1 square: density * sqrt(surface_area / uv_area),
// rounded up to a power of two and clamped to [lo, hi].
[[nodiscard]] std::uint32_t
texture_size_for_density(double density, double surface_area, double uv_area,
                         std::uint32_t lo, std::uint32_t hi);
struct UvBakeOptions {
    std::uint32_t size{512};
    // How far outside the low surface rays toward a high mesh start, and how
    // far past it they may reach.
    float cage{0.02F};
    std::uint32_t ao_rays{32};
    float ao_distance{0.1F};
    // Width of the curvature band along edges and creases.
    float curvature_radius{0.01F};
    std::uint32_t curvature_rays{12};
    std::uint32_t thickness_rays{12};
    // Texels each map is grown past its UV islands, so filtering and mip
    // levels never pull in the empty atlas.
    std::uint32_t dilation{4};
    // The maps to make, by name (below). Empty makes every geometric map, as
    // before the PBR maps existed; naming maps skips the rays the others
    // need, so a normal-only bake casts no AO, curvature or thickness rays.
    // "coverage" is always made, and "miss" whenever there is a high mesh.
    std::vector<std::string> maps;
    // Tangent-space normals with green pointing down (DirectX, Unreal)
    // rather than up (OpenGL, glTF, Blender).
    bool directx_normals{false};
    // Raised from another thread to abandon the bake (BakeCancelled is
    // thrown), and counted up to size * size as texels finish.
    const std::atomic<bool> *cancel{};
    std::atomic<std::uint64_t> *progress{};
};
// Rasterises `low` in UV space and, per texel, ray casts the surface (`high`
// when given, `low` otherwise). Returns maps named as material-graph `input`
// nodes read them: "ambient_occlusion", "curvature" (0.5 flat, brighter on
// convex edges), "thickness", "world_normal" and "normal" (tangent space,
// OpenGL), "position" (bounding box, 0..1), "height" (high against low, 0.5
// where they agree), "coverage" (1 where a triangle covers the texel), and
// the ID maps "material_id" and "face_set_id" (id_map_color of the surface
// hit, flat per region, grown past islands without blending). Named in
// `maps`, the PBR transfer maps carry the surface's material across:
// "base_color" (RGBA, sRGB-coded), "roughness", "metallic" and "emission"
// (sRGB-coded). With a high mesh, "miss" is 1 where the low surface covers
// a texel but no ray within the cage found the high one, and "source_uv"
// (asked for by name) is the high mesh's own UV where the texel lands, in
// red and green, with blue 1 where a ray found it -- unquantised, for
// resampling the high mesh's textures onto the low one's UVs.
// Row 0 is v = 0. Deterministic at any thread count.
[[nodiscard]] std::map<std::string, GraphImage>
bake_uv_maps(const BakeSurface &low, const BakeSurface *high,
             const UvBakeOptions &options);
} // namespace dcc
