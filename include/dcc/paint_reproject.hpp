#pragma once
// A painted stack is laid on one UV layout. When the mesh under it is
// replaced -- a Game-Ready Copy refreshed after more sculpting -- the stack
// is carried onto the new layout through a "source_uv" map (bake_uv_maps
// with the old mesh as the high one): per new texel, the old UV it lands on.

#include "dcc/material_graph.hpp"
#include "dcc/project.hpp"

#include <span>

namespace dcc {

// Bilinear resample of a channel to `size` square (a 1x1 constant stays
// one). 16-bit texels, where present, are resampled too.
[[nodiscard]] PaintedChannel resample_painted_channel(const PaintedChannel &in,
                                                      std::uint32_t size);

// The stack on the new UVs, at the source_uv map's size. Every channel and
// mask of every layer is resampled through the map; texels it found no old
// surface for are transparent. The Base layer (the first, named "Base") is
// Paint's seed from the object's maps plus whatever was painted on it, so
// when `old_seed` and `new_seed` (one per channel, at the stack's old and
// the map's size, or 1x1 constants; empty skips this) are given, its core
// channels take the new seed wherever the old Base still matched the old
// seed and keep the carried paint where it did not: the new bake shows
// through, strokes on Base survive.
[[nodiscard]] PaintedTextureSet
reproject_painted_set(const PaintedTextureSet &set,
                      const GraphImage &source_uv,
                      std::span<const PaintedChannel> old_seed = {},
                      std::span<const PaintedChannel> new_seed = {});

} // namespace dcc
