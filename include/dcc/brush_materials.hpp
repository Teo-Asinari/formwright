#pragma once
// Brush materials: named sets of paint-channel values, applied in one go to
// the texture brush and the voxel Paint tool (and clay sculpted with a
// material). A starter library ships with the app; a user's own are kept
// in a small text file beside their other settings.
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

struct BrushMaterial {
    std::string name;
    // Colours sRGB 0..1; the rest as the paint channels use them, except
    // emission strength (0..10) and subsurface scale (scene units).
    std::array<float, 3> base_color{0.8F, 0.8F, 0.8F};
    float roughness{0.5F};
    float metallic{};
    std::array<float, 3> emission{};
    float emission_strength{};
    float subsurface{};
    std::array<float, 3> subsurface_radius{1.F, 0.2F, 0.1F};
    float subsurface_scale{0.05F};
    // Whether the user made it (saved to their file) or it ships.
    bool custom{};
    // Where it sits in the library tree ("Metal/Polished"), what it is good
    // for, and extra words a search matches.
    std::string category;
    std::string uses;
    std::vector<std::string> tags;
};

// The library tree's folder for the user's own materials.
inline constexpr std::string_view kYourMaterials = "Yours";

// A procedural library material's place in the tree and its notes, by its
// file's stem ("rusted_steel"); an unknown one files under "Patterned".
struct BrushMaterialInfo {
    std::string category, uses;
    std::vector<std::string> tags;
};
[[nodiscard]] BrushMaterialInfo
procedural_material_info(std::string_view stem);

// Words that describe a material's values, for search and its card:
// metal, glossy, matte, glows, translucent.
[[nodiscard]] std::vector<std::string>
brush_material_traits(const BrushMaterial &material);

// Whether every space-separated word of `query` appears (ignoring case) in
// the name, category, uses, tags or traits.
[[nodiscard]] bool brush_material_matches(const BrushMaterial &material,
                                          std::string_view query);

inline constexpr int kBrushPreviewSize = 24;
using BrushMaterialPreview =
    std::array<std::array<float, 4>, kBrushPreviewSize * kBrushPreviewSize>;
// Fixed studio lighting with GGX specular and linear-light shading. This is
// a cheap look preview, not the scene renderer or a texture/graph evaluation.
[[nodiscard]] BrushMaterialPreview
brush_material_preview(const BrushMaterial &material);
// The same sphere at `size` pixels square (RGBA, sRGB-coded, straight alpha
// with an antialiased rim), row 0 at the top, for a texture.
[[nodiscard]] std::vector<std::array<float, 4>>
brush_material_preview(const BrushMaterial &material, int size);
// The sphere with a surface that varies over it, as a procedural material
// does: `surface` gives the colour (sRGB), roughness, metallic and height
// (0..1, shaded as relief) at each unit-sphere point, view axis +z. The
// material's emission still applies everywhere.
struct BrushPreviewTexel {
    std::array<float, 3> base_color{0.8F, 0.8F, 0.8F};
    float roughness{0.5F};
    float metallic{};
    float height{};
};
using BrushPreviewSurface =
    std::function<BrushPreviewTexel(const std::array<float, 3> &point)>;
[[nodiscard]] std::vector<std::array<float, 4>>
brush_material_preview(const BrushMaterial &material, int size,
                       const BrushPreviewSurface &surface);

// The library every install starts with.
[[nodiscard]] const std::vector<BrushMaterial> &default_brush_materials();

// One material per line: the name, then its numbers, then its category,
// comma-separated tags and uses, tab separated. Lines without the last three
// (older files) still load; malformed lines are skipped, so a hand-edited
// file cannot stop the app. A material without a category is filed under
// kYourMaterials.
[[nodiscard]] std::string
brush_materials_to_text(std::span<const BrushMaterial> materials);
[[nodiscard]] std::vector<BrushMaterial>
brush_materials_from_text(std::string_view text);

} // namespace dcc
