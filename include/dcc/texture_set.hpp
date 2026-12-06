#pragma once
// Texture-set materials: a folder of texture maps as material sites ship
// them (ambientCG, Poly Haven, Quixel and the like: Bricks076_4K_Color.jpg,
// brick_wall_02_rough_4k.png, ..._Displacement.png), imported as a
// patterned brush material. Import reads the maps a pattern paints -- base
// colour, roughness (or gloss), metallic and height, or a packed
// AO/roughness/metallic map -- shrinks them to one tile, and saves that copy
// (PNGs and a small manifest) beside the settings, so the library loads
// quickly and keeps working when the original folder moves.
#include "dcc/material_graph.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

enum class TextureMapKind : std::uint8_t {
    none,
    base_color,
    roughness,
    gloss,
    metallic,
    height,
    normal,
    ambient_occlusion,
    // Ambient occlusion, roughness and metallic in R, G and B (Poly Haven's
    // "arm", Unreal's "orm").
    packed_arm,
    opacity,
};

// What a texture file holds, from the words of its name ("_Color",
// "_diff_4k", "_NormalGL", "-Displacement"); resolution and format words
// ("4K", "JPG") are skipped. A name with no map word (a pack's preview
// image) is `none`.
[[nodiscard]] TextureMapKind classify_texture_map(std::string_view file_name);
[[nodiscard]] const char *texture_map_label(TextureMapKind kind);

// A readable material name from a texture folder's: "Bricks076_4K-JPG" ->
// "Bricks076", "brick_wall_02_4k" -> "Brick wall 02".
[[nodiscard]] std::string texture_set_name(std::string_view folder_name);

// A place in the brush material tree from a material's name ("Rusty metal"
// -> "Metal/Corroded & worn"); "Imported" when no word is known.
[[nodiscard]] std::string texture_set_category(std::string_view name);

struct TextureSetMaterial {
    std::string name, category, uses;
    std::vector<std::string> tags;
    // The folder it was imported from.
    std::string source;
    // Map kinds found that a pattern does not paint (normal, opacity, ...).
    std::vector<std::string> unused;
    // "base_color" (RGBA, display values), "roughness", "metallic",
    // "height" (gray, stretched to 0..1): those found, top row first.
    std::map<std::string, GraphImage> images;
};

// One tile's longer side, in pixels.
inline constexpr std::uint32_t kTextureSetSide = 512;

// Reads the maps in `folder` (not its subfolders) and shrinks them to
// `side` on their longer side. Throws std::runtime_error naming the folder
// when it holds no colour or height map.
[[nodiscard]] TextureSetMaterial
import_texture_set(const std::filesystem::path &folder,
                   std::uint32_t side = kTextureSetSide);

// The saved copy: base_color.png, roughness.png, metallic.png, height.png
// (those it has) and material.txt, a "key<TAB>value" line each for name,
// category, tags, uses, source and unused. Throws std::runtime_error when
// it cannot be written or read.
void save_texture_set(const TextureSetMaterial &material,
                      const std::filesystem::path &dir);
[[nodiscard]] TextureSetMaterial
load_texture_set(const std::filesystem::path &dir);

} // namespace dcc
