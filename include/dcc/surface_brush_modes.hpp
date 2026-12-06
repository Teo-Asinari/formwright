#pragma once
// Shared brush identities for the sculpt engine, palette, Tool panel and
// search.
#include <cstddef>
#include <cstdint>

namespace dcc {

enum class SurfaceBrushMode : std::uint8_t {
    draw,
    clay,
    clay_strips,
    smooth,
    flatten,
    inflate,
    crease,
    grab,
    snake_hook,
    mask,
    pose,
    draw_sharp,
    pinch,
    scrape,
    fill,
    layer,
    subdivide,
    collapse,
    face_set,
    nudge,
    thumb,
    rotate,
    elastic,
    relax,
    multiplane_scrape,
    clay_thumb,
    layer_height
};
inline constexpr std::size_t kSurfaceBrushCount = 27;
inline constexpr const char *kSurfaceBrushNames[kSurfaceBrushCount]{
    "Draw",
    "Clay",
    "Clay Strips",
    "Smooth",
    "Flatten",
    "Inflate",
    "Crease",
    "Grab",
    "Snake Hook",
    "Mask",
    "Pose",
    "Draw Sharp",
    "Pinch",
    "Scrape",
    "Fill",
    "Plateau",
    "Subdivide",
    "Collapse",
    "Face Sets",
    "Nudge",
    "Thumb",
    "Rotate",
    "Elastic Grab",
    "Relax",
    "Multiplane Scrape",
    "Clay Thumb",
    "Layer"};

} // namespace dcc
