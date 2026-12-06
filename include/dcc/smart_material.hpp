#pragma once

// Smart materials and mask stacks, in the style of Substance Painter.
//
// A layer's mask is a stack of effects applied in order to a starting value:
// a painted texture, a generator (a material graph whose "mask" output reads
// baked mesh maps), a constant fill, or a levels remap of what is below.
// Nothing in the stack is baked into pixels except the paint, so when the
// mesh or its bake changes the generators simply run again.
//
// A smart material is a stack of procedural layers -- fill materials under
// mask stacks -- saved as one JSON file and applied to any object.

#include "dcc/fill_projection.hpp"
#include "dcc/layer_filter.hpp"
#include "dcc/material_graph.hpp"
#include "dcc/texture_paint.hpp"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

// How an effect's value combines with the mask so far. `normal` replaces it
// (through the effect's opacity, and a painted texel's own coverage).
enum class MaskOp : std::uint8_t {
    normal,
    multiply,
    add,
    subtract,
    min,
    max,
    count
};
[[nodiscard]] const char *mask_op_name(MaskOp) noexcept;

// anchor: the composited result of another layer of the same stack -- the
// stack up to and including it -- in one channel, as a gray value (Substance's
// anchor point). It lets a mask follow what was painted below: wear on the
// painted height, dirt in the painted cavities.
enum class MaskEffectKind : std::uint8_t {
    paint,
    generator,
    fill,
    levels,
    anchor
};

struct MaskEffect {
    MaskEffectKind kind{MaskEffectKind::paint};
    std::string label;
    MaskOp op{MaskOp::normal};
    float opacity{1.F};
    bool enabled{true};
    // generator: a graph with a "mask" output.
    std::optional<MaterialGraph> generator;
    // fill: the constant.
    float value{1.F};
    // levels: remaps the mask so far from [low, high] to [0, 1], then
    // inverts it if asked.
    float low{0.F}, high{1.F};
    bool invert{};
    // anchor: the layer, by the session's layer id (persisted with the
    // project, see PaintedLayer::id), and the paint channel read.
    std::uint32_t anchor_layer{};
    std::uint32_t anchor_channel{};
};

// An anchored channel's gray value from a premultiplied composite texel:
// Rec. 709 luminance for the colour channels (base colour, emissive), red for
// the rest. Premultiplied, so thinly painted texels read as weakly present.
[[nodiscard]] float anchor_value(PremultipliedRgba texel,
                                 std::uint32_t channel) noexcept;

struct MaskStack {
    // What the mask is before the first effect: 1 shows the whole layer.
    float start{1.F};
    std::vector<MaskEffect> effects;
};

// The built-in generators, each a graph over the baked maps.
struct MaskGeneratorPreset {
    const char *name;
    MaterialGraph (*build)();
};
[[nodiscard]] std::span<const MaskGeneratorPreset> mask_generator_library();
[[nodiscard]] MaskEffect make_generator_effect(const MaskGeneratorPreset &);

// An ID mask: a generator that picks regions of a baked ID map by colour
// (Substance's colour selection). The graph is an `input` of the ID map
// feeding a `color_match`, so it evaluates, saves and travels in smart
// materials like any generator.
enum class IdMapSource : std::uint8_t { material, face_set };
// The baked map an ID mask reads: "material_id" or "face_set_id".
[[nodiscard]] const char *id_map_name(IdMapSource) noexcept;
struct IdMask {
    IdMapSource source{IdMapSource::material};
    std::vector<std::array<float, 3>> colors; // at most kColorMatchLimit
    float tolerance{0.1F};
};
[[nodiscard]] MaskEffect make_id_mask_effect(const IdMask &);
// The ID mask a generator effect holds, or nothing when it is another kind.
[[nodiscard]] std::optional<IdMask> id_mask_of(const MaskEffect &);

// CPU reference for the stack at `size`, reading `bake` for generators,
// `paint` (RGBA, straight colour, alpha as coverage) for paint effects, and
// `anchors` -- one gray image per anchor effect, in the stack's order of
// anchor effects -- for anchors. A missing paint image is an untouched one; a
// missing anchor image reads as black. Returns a gray image.
[[nodiscard]] GraphImage
evaluate_mask_stack(const MaskStack &, std::uint32_t size,
                    const GraphInputs &bake, const GraphImage *paint = nullptr,
                    std::span<const GraphImage> anchors = {});
// One step of the stack, shared by every evaluator: `mask` so far, the
// effect's value `v` and the coverage it has at this texel.
[[nodiscard]] float apply_mask_effect(const MaskEffect &, float mask, float v,
                                      float coverage) noexcept;
// Whether any enabled effect is an anchor.
[[nodiscard]] bool mask_stack_uses_anchor(const MaskStack &) noexcept;
// Whether any enabled effect reads the bake.
[[nodiscard]] bool mask_stack_uses_bake(const MaskStack &) noexcept;

[[nodiscard]] std::string mask_stack_to_json(const MaskStack &);
[[nodiscard]] MaskStack mask_stack_from_json(std::string_view);

struct SmartLayer {
    std::string name;
    LayerBlend blend{LayerBlend::normal};
    float opacity{1.F};
    // The fill's material; a layer without one keeps whatever is painted.
    std::optional<MaterialGraph> fill;
    float fill_scale{1.F};
    FillProjection fill_projection{FillProjection::uv};
    float fill_sharpness{kDefaultTriplanarSharpness};
    std::optional<MaskStack> mask;
    // A filter layer's filter, and the paint channels it changes (base colour
    // through subsurface, in the renderer's order).
    std::optional<LayerFilter> filter;
    std::array<bool, 7> filter_channels{};
};
struct SmartMaterial {
    std::string name;
    std::vector<SmartLayer> layers; // bottom first
};

// {"format": "formwright.smart_material/1", "name", "layers": [{"name",
// "blend", "opacity", "fill": <material graph>, "fill_scale", "mask":
// {"start", "effects": [{"kind", "label", "op", "opacity", "enabled",
// "generator": <material graph>, "value", "low", "high", "invert"}]},
// "filter": <layer filter>, "filter_channels": "1000000"}]}.
// In a smart material an anchor effect's "layer" is a position in `layers`,
// not a layer id: it names one of the material's own layers, below it.
// Graphs are embedded as formwright.material/1 objects. Parsing validates them.
[[nodiscard]] std::string smart_material_to_json(const SmartMaterial &);
[[nodiscard]] SmartMaterial smart_material_from_json(std::string_view);

// CPU preview: the layers flattened over a neutral base on `inputs` (for a
// swatch, material_preview_inputs), base colour only. Painted mask effects
// read as untouched.
[[nodiscard]] GraphImage render_smart_material_preview(const SmartMaterial &,
                                                       std::uint32_t size,
                                                       const GraphInputs &);
// The same flattening for every channel a thumbnail shades: base_color
// (blended as the layer says), roughness, metallic and normal (each layer
// over the ones below by its mask and opacity; normals renormalised).
[[nodiscard]] std::map<std::string, GraphImage>
render_smart_material_channels(const SmartMaterial &, std::uint32_t size,
                               const GraphInputs &);
// A material's thumbnail: its base colour (sRGB-coded), lit through its
// normal, roughness and metallic maps by a key light and a soft sky, so
// metal reads as metal and rough as rough. RGBA, sRGB-coded, opaque.
[[nodiscard]] GraphImage
shade_material_thumbnail(const std::map<std::string, GraphImage> &channels,
                         std::uint32_t size);

} // namespace dcc
