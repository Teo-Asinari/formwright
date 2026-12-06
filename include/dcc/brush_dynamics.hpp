#pragma once
// Texture brush dynamics: what pen pressure drives, how much each dab
// varies, and saved brush presets.
//
// Every per-dab choice is a pure function of the dab's serial in the paint
// session (dab_random), so the pass that finds a stroke's undo tiles and the
// pass that paints place, size and turn each dab identically, and a replay
// paints the same picture.
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

struct BrushDynamics {
    // Pressure scales opacity (as it always has), and optionally size, from
    // `min_size` of the radius at no pressure to all of it at full. Both read
    // pressure through `pressure_gamma`: above 1 needs a firmer press.
    bool pressure_opacity{true};
    bool pressure_size{false};
    float min_size{0.2F};
    float pressure_gamma{1.F};
    // Per-dab variation, each 0..1: opacity lowered by up to this much;
    // the alpha turned by up to this fraction of a half turn either way;
    // hue shifted by up to this fraction of the wheel either way, and
    // saturation and value scaled by up to this much either way.
    float opacity_jitter{};
    float angle_jitter{};
    float hue_jitter{};
    float saturation_jitter{};
    float value_jitter{};
    // Dabs laid at each spacing step, 1..8, each scattered on its own.
    int cluster{1};
    auto operator<=>(const BrushDynamics &) const = default;
};
inline constexpr int kMaxBrushCluster = 8;

// 0..1, from the dab's serial and a salt naming the choice. Salts 1-4 are
// scatter x, scatter y, size and turn; 5 opacity, 6-8 hue, saturation and
// value.
[[nodiscard]] float dab_random(std::uint64_t serial,
                               std::uint64_t salt) noexcept;

struct DabVariation {
    float radius_scale{1.F}; // of the brush radius
    float opacity{1.F};      // multiplies the falloff
    float turn{};            // radians, added to the alpha's angle
    // dab_random for hue, saturation and value, as 8-bit steps packed into
    // one exactly representable float (h + 256 s + 65536 v), for the shader.
    float color_seed{};
};
// The dynamics' share of a dab: size and opacity from pressure and jitter,
// its extra turn, and its colour seed. `size_jitter` is the brush's own
// (salt 3) so the existing size jitter keeps its dabs.
[[nodiscard]] DabVariation vary_dab(const BrushDynamics &dynamics,
                                    float size_jitter, float pressure,
                                    std::uint64_t serial) noexcept;
// A colour varied as the dab shader varies it (sRGB 0..1 in and out).
[[nodiscard]] std::array<float, 3> jitter_color(std::array<float, 3> rgb,
                                                const BrushDynamics &dynamics,
                                                float color_seed) noexcept;
// The GLSL twin: `vec3 jitter_color(vec3 rgb, vec3 amounts, float seed)`,
// amounts being hue, saturation and value jitter.
[[nodiscard]] const char *jitter_color_glsl() noexcept;
[[nodiscard]] bool varies_color(const BrushDynamics &dynamics) noexcept;

// A saved texture brush: shape, spacing and scatter, and its dynamics. Not
// its size or colour, which stay as they are when a preset is chosen.
struct BrushPreset {
    std::string name;
    float hardness{0.5F};
    float opacity{1.F};
    float spacing{0.25F}; // of the radius
    float scatter{};
    float size_jitter{};
    bool random_turn{};
    BrushDynamics dynamics{};
    bool custom{}; // the user's own (saved to their file) or shipped
};
[[nodiscard]] const std::vector<BrushPreset> &default_brush_presets();
// One preset per line: its name, then key=value fields, tab separated.
// Unknown keys and malformed values are skipped, so a hand-edited file or
// one from a newer build cannot stop the app.
[[nodiscard]] std::string
brush_presets_to_text(std::span<const BrushPreset> presets);
[[nodiscard]] std::vector<BrushPreset>
brush_presets_from_text(std::string_view text);

} // namespace dcc
