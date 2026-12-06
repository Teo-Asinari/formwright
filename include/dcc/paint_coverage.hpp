#pragma once

#include "dcc/brush_stroke.hpp"
#include "dcc/paint_undo.hpp"
#include "dcc/preview_io.hpp"

namespace dcc {
struct PaintCoverageGeometry {
    std::span<const PreviewVertex> vertices;
    std::span<const std::uint32_t> indices;
    std::span<const PreviewDraw> draws;
};

struct PaintCoverageProjection {
    // Row-major homogeneous clip x, y, w from object coordinates.
    std::array<double, 12> matrix{};
    DabBounds ndc;
};

// Owns a triangle hierarchy, not geometry. Reset after geometry changes;
// query with the same immutable geometry. Transforms/cameras need no rebuild.
// Coverage is conservative, including texture gutters and tile neighbours.
// A missing result requests the exact GPU fallback (near-eye geometry,
// excessive traversal, or coverage too broad to benefit from this query).
class PaintCoverageIndex {
  public:
    bool reset(PaintCoverageGeometry geometry);
    // `max_tiles` bounds the answer: a broader one returns nothing, for the
    // exact path. The default is half the image's tiles.
    [[nodiscard]] std::optional<TileMask>
    query(PaintCoverageGeometry geometry,
          std::span<const PaintCoverageProjection> projections,
          TileImageSize image,
          std::optional<std::size_t> max_tiles = std::nullopt) const;

  private:
    struct Node {
        Vec3 lo{}, hi{};
        std::array<double, 4> uv{};
        double area{};
        std::uint32_t first{}, count{}, left{}, right{};
    };
    std::uint32_t build(PaintCoverageGeometry geometry, std::uint32_t first,
                        std::uint32_t count);
    [[nodiscard]] Node bounds(PaintCoverageGeometry geometry,
                              std::uint32_t first, std::uint32_t count) const;
    bool project(PaintCoverageGeometry geometry,
                 const PaintCoverageProjection &projection, TileMask &mask,
                 TileImageSize image, std::size_t &visited) const;
    std::vector<std::uint32_t> triangles_;
    std::vector<Node> nodes_;
};
} // namespace dcc
