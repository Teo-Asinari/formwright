#pragma once
// Saved paint is a stack of layers beside the scene. Ordinary material
// rendering never sees that stack: it samples the textures a draw already
// points at. This binds the visible composite of each stack onto those draws
// so the paint survives leaving Paint mode and reopening the project.

#include "dcc/project.hpp"

#include <array>
#include <cstddef>
#include <functional>
#include <span>

namespace dcc {

// Writes one image per authored or non-flat channel onto every draw of the
// object named by the set. A flat channel nobody marked as authored is left
// alone, so an imported map is not replaced by the session's starting
// constant. The same call again replaces those images in place. Returns how
// many images were added or changed. Subsurface has no preview slot and is
// not written. `step`, when given, is called with how many of the sets are
// done, before each and after the last.
[[nodiscard]] std::size_t apply_painted_materials(
    PreviewScene &scene, std::span<const PaintedTextureSet> painted,
    const std::function<void(std::size_t done, std::size_t total)> &step = {});

// apply_painted_materials in two steps, so the costly one can run on a
// worker: a stack's composite per preview channel (empty where the channel
// is not to be written: no texels, or flat and never authored)...
struct PaintedComposite {
    std::array<PaintedChannel, kPreviewChannelCount> channels;
};
[[nodiscard]] PaintedComposite
composite_painted_set(const PaintedTextureSet &set);
// ...then bound onto the draws of the objects `set` names, as
// apply_painted_materials does. Returns how many images changed.
[[nodiscard]] std::size_t
apply_painted_composite(PreviewScene &scene, const PaintedTextureSet &set,
                        const PaintedComposite &composite);

} // namespace dcc
