#pragma once
// A procedural material (dcc/material_graph.hpp) as a voxel paint source:
// its outputs rendered once to tiling images, then read triplanar in the
// object's own space -- each axis' projection weighted by the normal's
// fourth power, as surface detail and relief are -- so a sculpt with no UVs
// takes bricks or cobbles from any side.
#include "dcc/core.hpp"
#include "dcc/material_graph.hpp"
#include "dcc/voxel_material.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace dcc {

class PaintPattern {
  public:
    PaintPattern() = default;
    // Renders `graph` at `size` (its base_color, roughness, metallic and
    // height outputs; the rest are dropped).
    static PaintPattern from_graph(const MaterialGraph &graph,
                                   std::uint32_t size);
    // From images already made (an imported texture set's maps), by the
    // same output names; others are dropped.
    static PaintPattern from_images(std::string name,
                                    std::map<std::string, GraphImage> images);
    [[nodiscard]] bool has_height() const noexcept { return height_; }
    [[nodiscard]] const std::string &name() const noexcept { return name_; }
    // The material at `point` (unit `normal` there), one tile `tile` units
    // across: colour, roughness and metallic from the pattern where it has
    // them, everything else from `base`.
    [[nodiscard]] VoxelPbr material(Vec3 point, Vec3 normal, float tile,
                                    const VoxelPbr &base) const;
    // Its height there, 0..1 (0 where it has none).
    [[nodiscard]] float height(Vec3 point, Vec3 normal,
                               float tile) const noexcept;
    // The mean of height() over a tile: the level the pattern's relief is
    // laid around, so it bumps both ways from the surface instead of
    // standing on it as a plateau.
    [[nodiscard]] float height_mean() const noexcept { return height_mean_; }
    // The average colour, roughness and metallic over one tile: what a
    // flat brush material of this pattern is.
    struct Average {
        std::array<float, 3> color{0.5F, 0.5F, 0.5F};
        float roughness{0.5F};
        float metallic{};
    };
    [[nodiscard]] Average average() const;

  private:
    [[nodiscard]] float triplanar(const GraphImage &image, std::uint32_t c,
                                  Vec3 point, Vec3 normal,
                                  float tile) const noexcept;
    std::string name_;
    std::map<std::string, GraphImage> images_;
    bool height_{};
    float height_mean_{};
};

} // namespace dcc
