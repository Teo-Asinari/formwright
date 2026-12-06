#pragma once
// Impasto stacks from a .blend, as formwright paint layers.
//
// Impasto (a Blender add-on) keeps each material's paint as an ordered stack
// of Paint, Fill and Group layers, stored as custom properties on the node
// group that drives the material. Each layer contributes per channel from
// its own canvas, a constant colour or a value, through a blend mode,
// opacities and image masks. Its reference semantics are
// flatten_export.composite_channel in the add-on.
//
// The stack becomes a formwright PaintedTextureSet. Mix, Multiply, Screen and
// Add are the same equations as formwright' layer blends once opacity, masks
// and paint alpha are folded into each layer channel's alpha, so channels
// using only those stay editable layers. Tangent normals (reoriented normal
// mapping), emission (colour times strength) and any channel using
// Subtract or Overlay are composited here exactly and land, flattened, in
// the stack's opaque base layer. Groups pass their visibility and opacity
// down to their layers.

#include "blend_file.hpp"

#include "dcc/project.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dcc::blend {

// Straight RGBA8, bottom row first (PreviewTexture's orientation).
struct ImpastoImage {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;
};
using ImpastoImages =
    std::function<std::optional<ImpastoImage>(const std::string &name)>;

// The stack a material's node tree drives, if it has one.
[[nodiscard]] std::optional<IdProperty> impasto_stack(const BlendFile &file,
                                                      const View &material);

// Builds `object`'s painted stack. `images` finds a Blender image by name.
// Losses are appended to `warnings`, each prefixed with `owner`. When layers
// paint the subsurface radius or scale, `subsurface_radius` gets their
// product averaged over the canvas: formwright takes one radius a material.
// How many steps `impasto_painted_set` reports for `stack`: its base and
// every layer that is not a group.
[[nodiscard]] std::size_t impasto_step_count(const IdProperty &stack);

// `step`, when given, is called as each of the stack's layers is built,
// with how many of how many are done.
using ImpastoStep = std::function<void(std::size_t done, std::size_t total)>;
[[nodiscard]] PaintedTextureSet impasto_painted_set(
    const IdProperty &stack, const std::string &object,
    const ImpastoImages &images, const std::string &owner,
    std::vector<std::string> &warnings,
    std::optional<std::array<float, 3>> *subsurface_radius = nullptr,
    const ImpastoStep &step = {});

} // namespace dcc::blend
