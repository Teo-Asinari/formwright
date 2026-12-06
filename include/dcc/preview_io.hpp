#pragma once
#include "dcc/core.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

// Display snapshot. Not a scene/history document.
// ANDCCM01: geometry only (position+normal, triangle indices).
// ANDCCM02: vertices with UVs, per-draw materials, RGBA8 albedo textures,
//           and visible lights.
// ANDCCM03: ANDCCM02 plus named object ranges for the outliner.
// ANDCCM04: ANDCCM03 plus parent index and collection/object kind.
// ANDCCM05: ANDCCM04 plus a texture index per PBR channel, so roughness,
//           metallic, normal, height and emissive maps survive an import
//           instead of being averaged into the scalars above.
// ANDCCM06: ANDCCM05 plus seam marks.
// ANDCCM07: ANDCCM06 plus camera projection and clipping data.
// ANDCCM08: ANDCCM07 plus stable transactional object IDs.
// ANDCCM09: ANDCCM08 plus camera world-space pose.
// ANDCCM10: ANDCCM09 plus sibling order among outliner children.
// ANDCCM11: ANDCCM10 plus each camera's display size.
// ANDCCM12: ANDCCM11 plus what an interchange round trip needs: each object's
//           rest matrix, the scene's import units, each orthographic
//           camera's aspect, and each texture's sampler state.
// ANDCCM13: ANDCCM12 plus each draw's surface-sculpt face sets and hidden
//           triangles.

inline constexpr std::uint32_t kRayCamera = 1U, kRayDiffuse = 2U,
                               kRayGlossy = 4U, kRayTransmission = 8U,
                               kRayShadow = 16U, kRayAll = 31U;

struct PreviewVertex {
    Vec3 position{};
    Vec3 normal{};
    float u{}, v{};
    auto operator<=>(const PreviewVertex &) const = default;
};
// glTF sampler state, in glTF's own GL enum values so an import writes back
// exactly what it read. A filter of 0 means the file named none.
struct PreviewSampler {
    std::uint16_t wrap_s{10497}; // REPEAT
    std::uint16_t wrap_t{10497};
    std::uint16_t mag_filter{};
    std::uint16_t min_filter{};
    auto operator<=>(const PreviewSampler &) const = default;
};
struct PreviewTexture {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t>
        rgba; // 8-bit sRGB, tight RGBA, bottom-left origin
    PreviewSampler sampler{};
};
enum class PreviewLightType : std::uint8_t { directional, point, spot, area };
// Blender's area light shapes. A square and a disk are `size` across both
// ways; a rectangle and an ellipse are `size` by `size_y`.
enum class AreaShape : std::uint8_t { square, rectangle, disk, ellipse };
struct PreviewLight {
    PreviewLightType type{PreviewLightType::directional};
    Vec3 color{1.F, 1.F, 1.F};
    // Power (watts) for point, spot and area lights, as Blender's; a sun's
    // irradiance.
    float intensity{1.F};
    Vec3 position{};
    Vec3 direction{0.F, -1.F, 0.F};
    float inner_cos{1.F};
    float outer_cos{0.F};
    // Soft shadows, as Blender's lights cast them: a point or spot light is
    // a sphere `radius` across in scene units, a sun a disc `angle` wide in
    // radians. 0 is a hard shadow.
    float radius{};
    float angle{};
    // An area light is a one-sided panel facing `direction`, `size` long
    // along `axis` (perpendicular to `direction`) and `size_y` across.
    AreaShape shape{AreaShape::square};
    float size{1.F};
    float size_y{1.F};
    Vec3 axis{1.F, 0.F, 0.F};
};
// The panel's extent along `axis` and across it, by its shape.
[[nodiscard]] inline float area_light_width(const PreviewLight &light) {
    return light.size;
}
[[nodiscard]] inline float area_light_height(const PreviewLight &light) {
    return light.shape == AreaShape::rectangle ||
                   light.shape == AreaShape::ellipse
               ? light.size_y
               : light.size;
}
struct PreviewCamera {
    bool orthographic{};
    float vertical_fov{0.9F};
    float orthographic_scale{2.F};
    float near_clip{0.01F};
    float far_clip{1000.F};
    Vec3 position{};
    Vec3 direction{0.F, 0.F, -1.F};
    Vec3 up{0.F, 1.F, 0.F};
    // Width of the drawn camera frame, in scene units: Blender's display size.
    // Framing an import scales it with the scene, so the gizmo keeps its
    // proportion to the geometry instead of staying one unit wide.
    float display_size{1.F};
    // Horizontal over vertical extent of an orthographic frustum (glTF xmag /
    // ymag). orthographic_scale is the vertical one.
    float orthographic_aspect{1.F};
    // Depth of field, as Blender's camera has it: off unless `dof`. The
    // plane `focus_distance` ahead (scene units, along the view) is sharp;
    // the f-stop sizes the aperture from the focal length. Only projects
    // store these (format 29); .andmesh and glTF read them as off.
    bool dof{};
    float fstop{2.8F};
    float focus_distance{10.F};
    // The aperture's shape, as Blender's camera has it: 0 blades is round,
    // 3 or more a regular polygon turned by `aperture_rotation` (radians);
    // `aperture_ratio` squeezes it sideways for anamorphic bokeh. A focus
    // object (an index into PreviewScene::objects, -1 none) sets the focus
    // distance from where its origin is at render time. Format 37.
    std::uint32_t aperture_blades{};
    float aperture_rotation{};
    float aperture_ratio{1.F};
    std::int32_t focus_object{-1};
};
// How a surface's alpha (its factor times the base colour map's alpha) is
// used: ignored, a cutout at `alpha_cutoff`, or a stochastic blend -- glTF's
// OPAQUE, MASK and BLEND, Blender's Opaque, Alpha Clip and Hashed/Blend.
enum class AlphaMode : std::uint8_t { opaque, clip, blend };
// Whether light sampling aims at a material's emission: Blender's Emission
// Sampling (material.cycles.emission_sampling), in its order. Automatic
// samples emission brighter than 0.5 on both faces, as Cycles decides.
// It changes noise only, never the converged image.
enum class EmissionSampling : std::uint8_t {
    none,
    automatic,
    front,
    back,
    both
};

// The Principled BSDF's inputs beyond base colour, roughness, metallic and
// subsurface, as Blender 4 names them. Colours are linear (unlike
// PreviewDraw::base_color, which is stored sRGB-coded). The defaults are a
// surface that renders as it did before these existed: no emission beyond
// an emissive map (which replaces `emission_color`), opaque, no
// transmission, coat or sheen, and F0 0.04 (IOR 1.5 at level 0.5).
struct BsdfInputs {
    Vec3 emission_color{};
    float emission_strength{1.F};
    float alpha{1.F};
    AlphaMode alpha_mode{AlphaMode::opaque};
    float alpha_cutoff{0.5F};
    float transmission{};
    float ior{1.5F};
    float coat{};
    float coat_roughness{0.03F};
    float sheen{};
    float sheen_roughness{0.5F};
    Vec3 sheen_tint{1.F, 1.F, 1.F};
    // Blender's Specular IOR Level: 0.5 is F0 from the IOR, 0 none, 1 twice.
    float specular_level{0.5F};
    Vec3 specular_tint{1.F, 1.F, 1.F};
    EmissionSampling emission_sampling{EmissionSampling::automatic};
    auto operator<=>(const BsdfInputs &) const = default;
};
// Rejects values a BSDF cannot take: non-finite numbers, weights outside
// 0..1, an IOR below 1, negative colours or strength. Throws.
void validate_bsdf_inputs(const BsdfInputs &bsdf);

// What fills a material's inside: Blender's Principled Volume on its Volume
// output, with uniform density (no density textures or attributes yet).
// Linear colours. Cycles' coefficients follow from them (path_trace):
// scattering density * color, extinction density * (color + (1 - color) *
// (1 - sqrt(absorption_color))), emission per unit length.
struct VolumeInputs {
    float density{}; // per scene unit; 0 is no volume
    Vec3 color{0.5F, 0.5F, 0.5F};
    Vec3 absorption_color{};
    float anisotropy{}; // Henyey-Greenstein g, -1..1
    Vec3 emission_color{1.F, 1.F, 1.F};
    float emission_strength{};
    // Whether the material has a surface: false for one with only a Volume
    // output, whose boundary rays pass straight through.
    bool surface{true};
    [[nodiscard]] bool present() const noexcept {
        return density > 0.F || emission_strength > 0.F;
    }
    auto operator<=>(const VolumeInputs &) const = default;
};
// Rejects negative or non-finite densities and colours, and an anisotropy
// outside -1..1. Throws.
void validate_volume_inputs(const VolumeInputs &volume);

// Principled Volume values for summed coefficients per scene unit (what Add
// and Mix Shader make of several volume shaders): the density is the
// largest extinction, which keeps the colours within 0..1, and the
// absorption colour is what that leaves to absorb. The result scatters,
// absorbs and emits the same, though a single Principled Volume's own
// values may differ; `anisotropy` is the scattering-weighted mean.
[[nodiscard]] VolumeInputs volume_from_coefficients(Vec3 scatter, Vec3 absorb,
                                                    Vec3 emission,
                                                    float anisotropy);

// Renderer channel order: base colour, roughness, metallic, normal, height,
// emissive. Matches PbrChannel's first six and the viewport's kCh* constants.
inline constexpr std::size_t kPreviewChannelCount = 6;
// Meshes created in the viewport start matte. 0.45 still had a sharp
// environment reflection in Material shading. Imported draws keep their own
// roughness; a file that names none stays at the struct default below.
inline constexpr float kStartingRoughness = 0.85F;
struct PreviewDraw {
    std::uint32_t first_index{}, index_count{};
    Vec3 base_color{0.8F, 0.8F, 0.8F};
    float roughness{0.5F};
    float metallic{};
    // Indices into PreviewScene::textures, -1 for none. Slot 0 is what the
    // V1-V4 format called albedo_texture; the rest could not be expressed
    // before V5, which is why an imported roughness map used to collapse to
    // the scalar above. Texels are stored in the encoding the shader expects
    // per channel -- sRGB for base colour and emissive, linear for the others
    // -- which is also exactly what glTF mandates, so an import needs no
    // colour-space conversion.
    std::array<std::int32_t, kPreviewChannelCount> textures{-1, -1, -1,
                                                            -1, -1, -1};
    // Ambient occlusion (red channel), for glTF export only: it goes out as
    // occlusionTexture, packed into the metallic-roughness image's red. No
    // renderer reads it and projects do not keep it.
    std::int32_t occlusion_texture{-1};
    // Subsurface scattering, as Blender's Principled BSDF: how much of the
    // diffuse light scatters inside (a painted subsurface map overrides it),
    // and how far, per RGB channel in world units (Blender's radius times its
    // scale). Only projects store these (format 17); .andmesh reads defaults.
    float subsurface{};
    Vec3 subsurface_radius{0.12F, 0.06F, 0.03F};
    // Surface sculpting's regions, one entry per triangle of the draw in
    // index order: face set ids (0 is none) and hidden flags. Each is empty
    // when the draw has none, which is most draws. Kept by projects from
    // format 20 and .andmesh from ANDCCM13, so a sculpt's face sets and
    // hidden parts come back with it.
    std::vector<std::uint32_t> face_sets{};
    std::vector<std::uint8_t> hidden{};
    // The triangles sculpted by hand, which the agent's strokes leave alone
    // (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4); empty when none. Kept by
    // projects from format 28; .andmesh does not keep them.
    std::vector<std::uint8_t> hand{};
    // Quads, as triangle pairs: 1 where triangle t is the second half of the
    // quad triangle t - 1 began (a retopo writes these). Empty, or one entry
    // per triangle; kept by projects from format 40, and used by OBJ export
    // to write the quads back.
    std::vector<std::uint8_t> quad_second{};
    // Emission, alpha, transmission, coat, sheen and specular. Kept by
    // projects from format 30.
    BsdfInputs bsdf{};
    // The material's volume, and whether it has a surface. Kept by
    // projects from format 36.
    VolumeInputs volume{};
    // The PreviewScene::materials entry this draw shows, -1 for none: a
    // draw from before materials were named, or one that keeps its own
    // values. Kept by projects from format 31.
    std::int32_t material{-1};
    [[nodiscard]] std::int32_t albedo_texture() const noexcept {
        return textures[0];
    }
};
// A named material, which any number of draws show -- Blender's material
// datablock. The draws keep copies of its values, which is what the
// renderers read: assign_material copies all of it, maps included;
// apply_material copies its values (not its maps) to every user, so a draw
// painted on keeps its paint. Maps are those it was imported or made with.
struct PreviewMaterial {
    std::string name;
    Vec3 base_color{0.8F, 0.8F, 0.8F}; // sRGB-coded, as PreviewDraw's
    float roughness{0.5F};
    float metallic{};
    std::array<std::int32_t, kPreviewChannelCount> textures{-1, -1, -1,
                                                            -1, -1, -1};
    float subsurface{};
    Vec3 subsurface_radius{0.12F, 0.06F, 0.03F};
    BsdfInputs bsdf{};
    VolumeInputs volume{};
    auto operator<=>(const PreviewMaterial &) const = default;
};

enum class PreviewNodeKind : std::uint8_t { object = 0, collection = 1 };
enum class PreviewObjectType : std::uint8_t {
    mesh = 0,
    empty = 1,
    light = 2,
    camera = 3
};

// Spot cones and camera fields store the cosine or the radian. The panel
// speaks in degrees.
[[nodiscard]] inline float degrees_from_cosine(float cosine) noexcept {
    return std::acos(std::clamp(cosine, -1.F, 1.F)) * 57.2957795F;
}
[[nodiscard]] inline float cosine_from_degrees(float degrees) noexcept {
    return std::cos(std::clamp(degrees, 0.F, 89.F) * 0.0174532925F);
}
struct PreviewObject {
    std::string name;
    std::uint32_t first_draw{}, draw_count{};
    std::int32_t parent{-1};
    PreviewNodeKind kind{PreviewNodeKind::object};
    PreviewObjectType type{PreviewObjectType::mesh};
    bool hide_viewport{};
    bool hide_render{};
    std::uint64_t persistent_id{};
    std::int32_t sibling_order{};
    // The object's world matrix as imported, column-major, in scene units.
    // Geometry is stored baked into world space; this is what un-bakes it on
    // export, so a node's own transform and its mesh's local vertices come
    // back out rather than an identity node over world-space vertices.
    // Identity for anything made in the app.
    std::array<float, 16> rest{1.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F,
                               0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 0.F, 1.F};
    // Each of these reaches everything under the row. Excluded rows are out of
    // the view layer: not drawn, not rendered. An unselectable one is left out
    // of bulk selection. Holdout cuts a hole for the camera; Indirect Only is
    // unseen by the camera, and both go on casting light and shadow.
    bool exclude{};
    bool hide_select{};
    bool holdout{};
    bool indirect_only{};
    // Blender's Shadow Catcher: the camera sees through it to what is
    // behind, darkened by the shadows other objects cast on it (and, with a
    // transparent film, as a shadow with alpha). Its own object only.
    bool shadow_catcher{};
    // Shade Flat: every triangle lit by its own face normal rather than the
    // mesh's interpolated vertex normals, in the viewport and the tracers.
    bool flat_shading{};
    std::uint32_t ray_visibility{kRayAll};
    // A collection's tag: 0 is none, 1 to 8 Blender's eight colours.
    std::uint8_t color_tag{};
    // Further collections an object is linked into, by index; what holds it
    // up `parent` is its first. See docs/OUTLINER_MODEL.md.
    std::vector<std::int32_t> collections{};
    // On an Empty, the collection it instances; -1 for none.
    std::int32_t instance_of{-1};
};

// Which light or camera record belongs to this outliner row. Lights and
// cameras are stored in scene order, parallel to the objects of that type.
// Returns -1 when `object` is not of `type`.
[[nodiscard]] inline int
preview_component_index(const std::vector<PreviewObject> &objects, int object,
                        PreviewObjectType type) {
    if (object < 0 || static_cast<std::size_t>(object) >= objects.size())
        return -1;
    if (objects[static_cast<std::size_t>(object)].type != type)
        return -1;
    int index = 0;
    for (int i = 0; i < object; ++i)
        if (objects[static_cast<std::size_t>(i)].type == type)
            ++index;
    return index;
}

struct PreviewSeam {
    Vec3 p0{};
    Vec3 p1{};
    auto operator<=>(const PreviewSeam &) const = default;
};
// Volumetric voxel paint carried by a mesh, one per vertex: what the voxels
// under the vertex hold, and how much of it there is. 20 bytes, the layout
// the sculpt preview uploads (attributes 4-8 of the mesh shader):
//   0-3   base colour, sRGB, and alpha
//   4     metallic            5   roughness
//   6     painted weight: 0 shows the draw's own material, 255 this paint,
//         between blends them (a vertex at the edge of the paint)
//   7     subsurface scale
//   8-10  emission colour, sRGB   11  emission strength, of 10
//   12    subsurface weight       13-15 subsurface radius colour
//   16    detail pattern (dcc/detail_maps.hpp), 0 none
//   17    detail depth            18    detail size
//   19    custom surface relief: PreviewScene::reliefs[n - 1], 0 none
using PreviewVertexMaterial = std::array<std::uint8_t, 20>;
inline constexpr std::size_t kVertexDetailByte = 16;
inline constexpr std::size_t kVertexReliefByte = 19;
inline constexpr std::size_t kMaxPreviewReliefs = 255;

class SurfaceRelief;
// Custom relief painted on a voxel sculpt (dcc/surface_relief.hpp), in the
// object's own space, and the object it was painted for. Shared: a scene
// copy does not copy the field.
struct PreviewRelief {
    std::string object;
    std::shared_ptr<const SurfaceRelief> field;
};
inline constexpr std::size_t kVertexPaintWeight = 6;

struct PreviewScene {
    std::vector<PreviewVertex> vertices;
    // Empty when no mesh carries voxel paint; otherwise one per vertex, all
    // zero (weight 0) for vertices that carry none. Code that adds vertices
    // without it calls fit_vertex_materials, which pads with no paint.
    std::vector<PreviewVertexMaterial> vertex_materials;
    // Named by vertex_materials' relief byte.
    std::vector<PreviewRelief> reliefs;
    std::vector<std::uint32_t> indices;
    std::vector<PreviewDraw> draws;
    std::vector<PreviewTexture> textures;
    std::vector<PreviewLight> lights;
    // Camera objects map to this array in their outliner order, just as light
    // objects map to `lights`; legacy snapshots may have either data without
    // an object, and viewport setup synthesizes the missing outliner node.
    std::vector<PreviewCamera> cameras;
    std::vector<PreviewObject> objects;
    std::vector<PreviewSeam> seams;
    std::vector<PreviewMaterial> materials;
    Vec3 ambient{0.03F, 0.03F, 0.035F};
    // Import framing rescales a scene into a unit volume. A point in the
    // source file's units is scene point * unit_scale + unit_origin, which is
    // what export undoes to write the file's own units back.
    float unit_scale{1.F};
    Vec3 unit_origin{};
};

// `PreviewDraw{..., -1}` used to zero-fill every channel after albedo. Zero
// is a real texture once any image exists, so roughness, metal, normal and
// height then sampled it. A draw whose last five slots are all 0 has that
// bug; a real roughness map is left alone.
void repair_unbound_channel_slots(PreviewScene &scene);

// Material datablocks. A draw's values as a material named `name`.
[[nodiscard]] PreviewMaterial material_from_draw(const PreviewDraw &draw,
                                                 std::string name);
// Gives draw `draw` material `material` (-1 unlinks it, keeping its values):
// its values and maps.
void assign_material(PreviewScene &scene, std::size_t draw,
                     std::int32_t material);
// Copies material `material`'s values (not its maps) to every draw using it.
void apply_material(PreviewScene &scene, std::size_t material);
// How many draws show material `material`.
[[nodiscard]] std::size_t material_users(const PreviewScene &scene,
                                         std::int32_t material);
// `base`, or Blender's next free "base.001", "base.002", ...
[[nodiscard]] std::string unique_material_name(const PreviewScene &scene,
                                               std::string_view base);
// A new material from draw `draw`'s values, named after `base`, which only
// that draw then uses -- Blender's New, and Make Single User. Returns it.
std::int32_t make_draw_material(PreviewScene &scene, std::size_t draw,
                                std::string_view base = "Material");

// Remove superseded draw ranges and unreferenced vertices/indices. Retains
// every object (including hidden objects), all per-corner attributes, draw
// metadata, hierarchy, materials and cameras. Does not weld coincident UV or
// normal corners. Invalid referenced ranges are rejected before mutation.
void compact_preview_geometry(PreviewScene &scene);
// Keeps vertex_materials empty or one per vertex: pads the vertices added
// since with no paint, and drops entries past the last vertex.
inline void fit_vertex_materials(PreviewScene &scene) {
    if (!scene.vertex_materials.empty())
        scene.vertex_materials.resize(scene.vertices.size(),
                                      PreviewVertexMaterial{});
}
// Drops relief layers no vertex names and renumbers the rest, in order;
// clears relief bytes naming no layer.
void compact_preview_reliefs(PreviewScene &scene);
// Whether vertex_materials lines up with the vertices (and is not empty).
[[nodiscard]] inline bool has_vertex_materials(const PreviewScene &scene) {
    return !scene.vertex_materials.empty() &&
           scene.vertex_materials.size() == scene.vertices.size();
}

// Rejects round-trip data a file could not have been written with: a rest
// matrix that is not a finite affine transform, non-positive units or
// orthographic aspect, or a sampler value glTF does not define. Throws.
void validate_round_trip_data(const PreviewScene &scene);

[[nodiscard]] Mesh load_preview(const std::filesystem::path &path);
[[nodiscard]] PreviewScene
load_preview_scene(const std::filesystem::path &path);
void save_preview_scene(const std::filesystem::path &path,
                        const PreviewScene &scene);
// Stable dependency hash for render scheduling. It covers geometry, draw
// bindings, textures, lights, cameras, object visibility/hierarchy, seams,
// and ambient settings without serializing or copying the scene.
[[nodiscard]] std::uint64_t
preview_scene_hash(const PreviewScene &scene) noexcept;
// The same split in two: the vertices and indices, by far the costliest part,
// and a scene hash that takes that part as computed earlier. Geometry hashed
// once can be reused while it is known not to have changed, as after a
// transform edit.
[[nodiscard]] std::uint64_t
preview_geometry_hash(const PreviewScene &scene) noexcept;
[[nodiscard]] std::uint64_t
preview_scene_hash(const PreviewScene &scene, std::uint64_t geometry) noexcept;
[[nodiscard]] std::uint64_t
preview_texture_hash(const PreviewScene &scene) noexcept;
// One texture's content hash, and the scene's texture hash from its
// textures' own, in order: preview_texture_hash(scene) is
// combine_texture_hashes of each texture's, so a caller that keeps them per
// texture hashes every byte once and learns which textures changed.
[[nodiscard]] std::uint64_t
preview_texture_hash(const PreviewTexture &texture) noexcept;
[[nodiscard]] std::uint64_t
combine_texture_hashes(std::span<const std::uint64_t> hashes) noexcept;
// Visibility is edited without changing geometry. These lightweight queries
// let cached renderers track it without hashing textures or copying meshes.
[[nodiscard]] bool
preview_object_hidden(std::span<const PreviewObject> objects, int object,
                      bool render_visibility,
                      std::span<const char> deleted = {}) noexcept;
[[nodiscard]] std::uint64_t
preview_visibility_hash(const PreviewScene &scene,
                        std::span<const char> deleted = {}) noexcept;
void frame_preview(Mesh &mesh);
void frame_preview_scene(PreviewScene &scene);
[[nodiscard]] PreviewScene make_cube_preview();

struct PreviewOutliner {
    std::vector<std::vector<int>> children;
    std::vector<int> roots;
};
[[nodiscard]] PreviewOutliner preview_outliner(const PreviewScene &scene);
bool preview_reparent(PreviewScene &scene, int object, int parent);
bool preview_move_sibling(PreviewScene &scene, int object, int delta);
// Moves `object` under `parent` (-1 is the scene root), just before its child
// `before`, or last when `before` is -1 or not one of its children. False for
// what would make a cycle.
bool preview_place(PreviewScene &scene, int object, int parent, int before);

} // namespace dcc
