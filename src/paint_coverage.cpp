#include "dcc/paint_coverage.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dcc {
namespace {
using Plane = std::array<double, 4>;
using Planes = std::array<Plane, 4>;

double axis(Vec3 p, int n) { return n == 0 ? p.x : n == 1 ? p.y : p.z; }

Planes planes(const PaintCoverageProjection &p) {
    Planes out{};
    const double edges[]{p.ndc.min_x, p.ndc.max_x, p.ndc.min_y, p.ndc.max_y};
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t c = 0; c < 4; ++c) {
            const double v =
                p.matrix[(i / 2) * 4 + c] - edges[i] * p.matrix[8 + c];
            out[i][c] = i % 2 == 0 ? v : -v;
        }
    return out;
}

std::pair<double, double> interval(const Plane &p, Vec3 lo, Vec3 hi) {
    double a = p[3], b = p[3];
    for (int i = 0; i < 3; ++i) {
        const auto coefficient = p[static_cast<std::size_t>(i)];
        a += coefficient * axis(coefficient >= 0 ? lo : hi, i);
        b += coefficient * axis(coefficient >= 0 ? hi : lo, i);
    }
    return {a, b};
}

// -1 outside, 0 crossing, 1 completely inside the brush rectangle.
int classify(const Planes &clip, Vec3 lo, Vec3 hi) {
    int result = 1;
    for (const auto &plane : clip) {
        const auto [a, b] = interval(plane, lo, hi);
        if (b < 0)
            return -1;
        if (a < 0)
            result = 0;
    }
    return result;
}

struct ClipVertex {
    std::array<double, 3> point;
    double u{}, v{};
};

double distance(const Plane &p, const std::array<double, 3> &v) {
    return p[0] * v[0] + p[1] * v[1] + p[2] * v[2] + p[3];
}

ClipVertex interpolate(const ClipVertex &a, const ClipVertex &b, double t) {
    return {{a.point[0] + (b.point[0] - a.point[0]) * t,
             a.point[1] + (b.point[1] - a.point[1]) * t,
             a.point[2] + (b.point[2] - a.point[2]) * t},
            a.u + (b.u - a.u) * t,
            a.v + (b.v - a.v) * t};
}

std::size_t clip_polygon(std::span<const ClipVertex> input,
                         std::span<ClipVertex> output, const Plane &plane) {
    std::size_t count = 0;
    if (input.empty())
        return 0;
    auto previous = input.back();
    double a = distance(plane, previous.point);
    for (const auto &current : input) {
        const double b = distance(plane, current.point);
        if ((a >= 0) != (b >= 0))
            output[count++] = interpolate(previous, current, a / (a - b));
        if (b >= 0)
            output[count++] = current;
        previous = current;
        a = b;
    }
    return count;
}

std::array<double, 4> triangle_uv(PaintCoverageGeometry g, std::uint32_t at,
                                  const Planes &clip) {
    std::array<ClipVertex, 8> a{}, b{};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto &v = g.vertices[g.indices[at + i]];
        a[i] = {{v.position.x, v.position.y, v.position.z}, v.u, v.v};
    }
    std::size_t count = 3;
    for (const auto &plane : clip) {
        count = clip_polygon({a.data(), count}, b, plane);
        std::swap(a, b);
    }
    std::array<double, 4> uv{1, 1, 0, 0};
    for (std::size_t i = 0; i < count; ++i) {
        uv[0] = std::min(uv[0], a[i].u);
        uv[1] = std::min(uv[1], a[i].v);
        uv[2] = std::max(uv[2], a[i].u);
        uv[3] = std::max(uv[3], a[i].v);
    }
    return uv;
}

void mark(TileMask &mask, const std::array<double, 4> &uv,
          TileImageSize size) {
    if (uv[0] > uv[2] || uv[1] > uv[3] || uv[2] < -3.0 / size.width ||
        uv[3] < -3.0 / size.height || uv[0] > 1 + 3.0 / size.width ||
        uv[1] > 1 + 3.0 / size.height)
        return;
    const auto tile = [](double u, std::uint32_t resolution, double pad) {
        return static_cast<std::uint32_t>(std::clamp(u * resolution + pad, 0.0,
                                                     double(resolution - 1))) /
               kPaintUndoTileSize;
    };
    // Two texels for the existing UV skirt plus rounding slack.
    const auto x0 = tile(uv[0], size.width, -3),
               x1 = tile(uv[2], size.width, 3),
               y0 = tile(uv[1], size.height, -3),
               y1 = tile(uv[3], size.height, 3);
    for (auto y = y0; y <= y1; ++y)
        for (auto x = x0; x <= x1; ++x)
            mask.cells[static_cast<std::size_t>(y) * mask.columns + x] = 1;
}
} // namespace

bool PaintCoverageIndex::reset(PaintCoverageGeometry g) {
    nodes_.clear();
    triangles_.clear();
    for (const auto &draw : g.draws) {
        if (draw.first_index > g.indices.size() ||
            draw.index_count > g.indices.size() - draw.first_index ||
            draw.index_count % 3 != 0)
            return false;
        for (std::uint32_t i = 0; i < draw.index_count; i += 3) {
            for (std::uint32_t k = 0; k < 3; ++k) {
                const auto index = g.indices[draw.first_index + i + k];
                if (index >= g.vertices.size())
                    return false;
                const auto &v = g.vertices[index];
                if (!std::isfinite(v.position.x) ||
                    !std::isfinite(v.position.y) ||
                    !std::isfinite(v.position.z) || !std::isfinite(v.u) ||
                    !std::isfinite(v.v))
                    return false;
            }
            triangles_.push_back(draw.first_index + i);
        }
    }
    if (triangles_.empty())
        return false;
    nodes_.reserve(triangles_.size() / 4 + 1);
    build(g, 0, static_cast<std::uint32_t>(triangles_.size()));
    return true;
}

PaintCoverageIndex::Node
PaintCoverageIndex::bounds(PaintCoverageGeometry g, std::uint32_t first,
                           std::uint32_t count) const {
    Node node;
    node.first = first;
    node.count = count;
    node.lo = {1e30F, 1e30F, 1e30F};
    node.hi = {-1e30F, -1e30F, -1e30F};
    node.uv = {1e30, 1e30, -1e30, -1e30};
    for (std::uint32_t i = first; i < first + count; ++i) {
        const auto at = triangles_[i];
        const auto &a = g.vertices[g.indices[at]],
                   &b = g.vertices[g.indices[at + 1]],
                   &c = g.vertices[g.indices[at + 2]];
        node.area += .5 * std::abs((b.u - a.u) * double(c.v - a.v) -
                                   (c.u - a.u) * double(b.v - a.v));
        for (std::size_t k = 0; k < 3; ++k) {
            const auto &v = g.vertices[g.indices[at + k]];
            node.lo = {std::min(node.lo.x, v.position.x),
                       std::min(node.lo.y, v.position.y),
                       std::min(node.lo.z, v.position.z)};
            node.hi = {std::max(node.hi.x, v.position.x),
                       std::max(node.hi.y, v.position.y),
                       std::max(node.hi.z, v.position.z)};
            node.uv = {std::min(node.uv[0], double(v.u)),
                       std::min(node.uv[1], double(v.v)),
                       std::max(node.uv[2], double(v.u)),
                       std::max(node.uv[3], double(v.v))};
        }
    }
    return node;
}

std::uint32_t PaintCoverageIndex::build(PaintCoverageGeometry g,
                                        std::uint32_t first,
                                        std::uint32_t count) {
    const auto id = static_cast<std::uint32_t>(nodes_.size());
    const auto node = bounds(g, first, count);
    nodes_.push_back(node);
    if (count <= 16)
        return id;
    int split = 0;
    for (int i = 1; i < 3; ++i)
        if (axis(node.hi, i) - axis(node.lo, i) >
            axis(node.hi, split) - axis(node.lo, split))
            split = i;
    const auto centre = [&](std::uint32_t at) {
        return axis(g.vertices[g.indices[at]].position, split) +
               axis(g.vertices[g.indices[at + 1]].position, split) +
               axis(g.vertices[g.indices[at + 2]].position, split);
    };
    const auto mid = first + count / 2;
    std::nth_element(triangles_.begin() + first, triangles_.begin() + mid,
                     triangles_.begin() + first + count,
                     [&](auto a, auto b) { return centre(a) < centre(b); });
    const auto left = build(g, first, count / 2);
    const auto right = build(g, mid, count - count / 2);
    nodes_[id].left = left;
    nodes_[id].right = right;
    return id;
}

std::optional<TileMask> PaintCoverageIndex::query(
    PaintCoverageGeometry g, std::span<const PaintCoverageProjection> views,
    TileImageSize size, std::optional<std::size_t> max_tiles) const {
    if (nodes_.empty() || size.width == 0 || size.height == 0 ||
        size.width > 65536 || size.height > 65536)
        return std::nullopt;
    TileMask mask;
    mask.columns = (size.width + kPaintUndoTileSize - 1) / kPaintUndoTileSize;
    mask.rows = (size.height + kPaintUndoTileSize - 1) / kPaintUndoTileSize;
    mask.cells.resize(static_cast<std::size_t>(mask.columns) * mask.rows);
    std::size_t visited = 0;
    for (const auto &view : views) {
        if (view.ndc.empty() ||
            !std::all_of(view.matrix.begin(), view.matrix.end(),
                         [](double v) { return std::isfinite(v); }) ||
            !project(g, view, mask, size, visited))
            return std::nullopt;
    }
    mask = dilate_tile_mask(mask);
    if (mask.count() > max_tiles.value_or(mask.cells.size() / 2))
        return std::nullopt;
    return mask;
}
bool PaintCoverageIndex::project(PaintCoverageGeometry g,
                                 const PaintCoverageProjection &view,
                                 TileMask &mask, TileImageSize size,
                                 std::size_t &visited) const {
    const Plane w{view.matrix[8], view.matrix[9], view.matrix[10],
                  view.matrix[11]};
    const auto [a, b] = interval(w, nodes_[0].lo, nodes_[0].hi);
    if (b <= 0)
        return true;
    if (a <= 1e-6)
        return false;
    const auto clip = planes(view);
    std::vector<std::uint32_t> stack{0};
    while (!stack.empty()) {
        if (++visited > 8192)
            return false;
        const auto &node = nodes_[stack.back()];
        stack.pop_back();
        const int kind = classify(clip, node.lo, node.hi);
        if (kind < 0)
            continue;
        const double area =
            (node.uv[2] - node.uv[0]) * (node.uv[3] - node.uv[1]);
        if (kind > 0 && area <= node.area * 1.2 + 1e-12) {
            mark(mask, node.uv, size);
        } else if (node.count <= 16) {
            for (std::uint32_t i = node.first; i < node.first + node.count;
                 ++i)
                mark(mask, triangle_uv(g, triangles_[i], clip), size);
        } else {
            stack.push_back(node.left);
            stack.push_back(node.right);
        }
    }
    return true;
}
} // namespace dcc
