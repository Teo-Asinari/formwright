#include "dcc/texture_paint.hpp"
#include "dcc/detail/weld.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace dcc {
namespace {
constexpr std::size_t ci(PbrChannel c) { return static_cast<std::size_t>(c); }
float clamp(float v) { return std::clamp(v, 0.F, 1.F); }
std::array<float, 4> defaults(PbrChannel c) {
    switch (c) {
    case PbrChannel::base_color:
        return {.8F, .8F, .8F, 1.0F};
    case PbrChannel::roughness:
        return {.5F, .5F, .5F, 1.0F};
    case PbrChannel::normal:
        return {.5F, .5F, 1.0F, 1.0F};
    case PbrChannel::opacity:
        return {1.0F, 1.0F, 1.0F, 1.0F};
    default:
        return {0.0F, 0.0F, 0.0F, 1.0F};
    }
}
TextureLayer &find(PbrMaterialDocument &d, LayerId id) {
    auto it = std::ranges::find(d.layers(), id, &TextureLayer::id);
    if (it == d.layers().end() || it->group)
        throw std::invalid_argument("paint layer missing or is a group");
    return *it;
}
} // namespace
std::size_t unwrap_planar_uvs(std::span<SeamVertex> vertices,
                              std::span<const std::uint32_t> indices) {
    if (vertices.empty() || indices.size() < 3 || indices.size() % 3 != 0)
        return 0;
    Vec3 lo{std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::infinity()};
    Vec3 hi{-lo.x, -lo.y, -lo.z};
    for (const auto &v : vertices) {
        if (!std::isfinite(v.position.x) || !std::isfinite(v.position.y) ||
            !std::isfinite(v.position.z))
            return 0;
        lo.x = std::min(lo.x, v.position.x);
        lo.y = std::min(lo.y, v.position.y);
        lo.z = std::min(lo.z, v.position.z);
        hi.x = std::max(hi.x, v.position.x);
        hi.y = std::max(hi.y, v.position.y);
        hi.z = std::max(hi.z, v.position.z);
    }
    const float ex = hi.x - lo.x, ey = hi.y - lo.y, ez = hi.z - lo.z;
    // Drop the thinnest axis; for a planar mesh this is its normal and keeps
    // the broad face from collapsing to a line.
    int drop = 0;
    if (ey < ex && ey <= ez)
        drop = 1;
    else if (ez < ex && ez < ey)
        drop = 2;
    const auto coord = [drop](Vec3 p) {
        if (drop == 0)
            return std::array<float, 2>{p.y, p.z};
        if (drop == 1)
            return std::array<float, 2>{p.x, p.z};
        return std::array<float, 2>{p.x, p.y};
    };
    const auto base = coord(lo);
    const float sx = drop == 0 ? ey : ex, sy = drop == 2 ? ey : ez;
    std::size_t valid = 0;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
        if (a >= vertices.size() || b >= vertices.size() ||
            c >= vertices.size())
            continue;
        const auto pa = coord(vertices[a].position),
                   pb = coord(vertices[b].position),
                   pc = coord(vertices[c].position);
        if (std::abs((pb[0] - pa[0]) * (pc[1] - pa[1]) -
                     (pb[1] - pa[1]) * (pc[0] - pa[0])) > 1e-12F)
            ++valid;
    }
    for (auto &v : vertices) {
        const auto p = coord(v.position);
        v.u = sx > 1e-12F ? (p[0] - base[0]) / sx : 0.5F;
        v.v = sy > 1e-12F ? (p[1] - base[1]) / sy : 0.5F;
        v.u = std::clamp(v.u, 0.F, 1.F);
        v.v = std::clamp(v.v, 0.F, 1.F);
    }
    return valid;
}
PbrMaterialDocument::PbrMaterialDocument(std::uint32_t w, std::uint32_t h)
    : width_(w), height_(h) {
    if (!w || !h || static_cast<std::uint64_t>(w) * h > 268435456ULL)
        throw std::invalid_argument("invalid material dimensions");
}
LayerId PbrMaterialDocument::add_layer(std::string n,
                                       std::optional<LayerId> p) {
    if (n.empty())
        throw std::invalid_argument("empty layer name");
    if (p) {
        auto it = std::ranges::find(layers_, *p, &TextureLayer::id);
        if (it == layers_.end() || !it->group)
            throw std::invalid_argument("parent group missing");
    }
    TextureLayer l;
    l.id = next_id_++;
    l.name = std::move(n);
    l.parent = p;
    l.visible.fill(true);
    l.mask.assign(static_cast<std::size_t>(width_) * height_, 1);
    for (auto &x : l.pixels)
        x.assign(static_cast<std::size_t>(width_) * height_ * 4, 0);
    layers_.push_back(std::move(l));
    return layers_.back().id;
}
LayerId PbrMaterialDocument::add_group(std::string n,
                                       std::optional<LayerId> p) {
    auto id = add_layer(std::move(n), p);
    layers_.back().group = true;
    for (auto &x : layers_.back().pixels)
        x.clear();
    return id;
}
void PbrMaterialDocument::move_layer(LayerId id, std::size_t pos) {
    auto it = std::ranges::find(layers_, id, &TextureLayer::id);
    if (it == layers_.end() || pos >= layers_.size())
        throw std::out_of_range("layer/order invalid");
    auto v = std::move(*it);
    layers_.erase(it);
    layers_.insert(layers_.begin() + static_cast<std::ptrdiff_t>(pos),
                   std::move(v));
}
void PbrMaterialDocument::remove_layer(LayerId id) {
    if (std::ranges::any_of(layers_, [&](auto &l) { return l.parent == id; }))
        throw std::invalid_argument("group has children");
    auto it = std::ranges::find(layers_, id, &TextureLayer::id);
    if (it == layers_.end())
        throw std::out_of_range("layer missing");
    layers_.erase(it);
}
const char *layer_blend_name(LayerBlend mode) noexcept {
    switch (mode) {
    case LayerBlend::normal:
        return "normal";
    case LayerBlend::multiply:
        return "multiply";
    case LayerBlend::add:
        return "add";
    case LayerBlend::screen:
        return "screen";
    case LayerBlend::overlay:
        return "overlay";
    case LayerBlend::soft_light:
        return "soft light";
    case LayerBlend::darken:
        return "darken";
    case LayerBlend::lighten:
        return "lighten";
    case LayerBlend::difference:
        return "difference";
    case LayerBlend::subtract:
        return "subtract";
    default:
        return "?";
    }
}

namespace {
// The separable blend function on straight colours: B(backdrop, source).
float separable(LayerBlend mode, float d, float s) {
    switch (mode) {
    case LayerBlend::overlay:
        return d <= 0.5F ? 2.F * d * s : 1.F - 2.F * (1.F - d) * (1.F - s);
    case LayerBlend::soft_light:
        return (1.F - 2.F * s) * d * d + 2.F * s * d;
    case LayerBlend::darken:
        return std::min(d, s);
    case LayerBlend::lighten:
        return std::max(d, s);
    case LayerBlend::difference:
        return std::abs(d - s);
    case LayerBlend::subtract:
        return std::max(d - s, 0.F);
    default:
        return s;
    }
}
} // namespace

PremultipliedRgba blend_premultiplied(PremultipliedRgba d, PremultipliedRgba s,
                                      LayerBlend mode) noexcept {
    switch (mode) {
    case LayerBlend::multiply: // GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA
        return {s.r * d.r + d.r * (1.F - s.a), s.g * d.g + d.g * (1.F - s.a),
                s.b * d.b + d.b * (1.F - s.a), s.a * d.a + d.a * (1.F - s.a)};
    case LayerBlend::add: // GL_ONE, GL_ONE
        return {s.r + d.r, s.g + d.g, s.b + d.b, s.a + d.a};
    case LayerBlend::screen: // GL_ONE, GL_ONE_MINUS_SRC_COLOR
        return {s.r + d.r * (1.F - s.r), s.g + d.g * (1.F - s.g),
                s.b + d.b * (1.F - s.b), s.a + d.a * (1.F - s.a)};
    case LayerBlend::normal: // GL_ONE, GL_ONE_MINUS_SRC_ALPHA
        return {s.r + d.r * (1.F - s.a), s.g + d.g * (1.F - s.a),
                s.b + d.b * (1.F - s.a), s.a + d.a * (1.F - s.a)};
    default: {
        // W3C separable compositing: where only one side has coverage it
        // shows through as itself, and where both do the blend applies.
        const float sa = s.a, da = d.a;
        const auto channel = [&](float sc, float dc) {
            const float straight_s = sa > 0.F ? sc / sa : 0.F;
            const float straight_d = da > 0.F ? dc / da : 0.F;
            return sc * (1.F - da) + dc * (1.F - sa) +
                   sa * da * separable(mode, straight_d, straight_s);
        };
        return {channel(s.r, d.r), channel(s.g, d.g), channel(s.b, d.b),
                sa + da * (1.F - sa)};
    }
    }
}

std::vector<float> PbrMaterialDocument::composite(PbrChannel ch) const {
    auto base = defaults(ch);
    std::vector<float> out(static_cast<std::size_t>(width_) * height_ * 4);
    for (std::size_t p = 0; p < out.size() / 4; ++p)
        std::copy(base.begin(), base.end(),
                  out.begin() + static_cast<std::ptrdiff_t>(p * 4));
    for (const auto &l : layers_) {
        if (l.group || !l.visible[ci(ch)])
            continue;
        float group_alpha = 1;
        if (l.parent) {
            auto g = std::ranges::find(layers_, *l.parent, &TextureLayer::id);
            if (g == layers_.end() || !g->visible[ci(ch)])
                continue;
            group_alpha = g->opacity;
        }
        const auto &src = l.pixels[ci(ch)];
        for (std::size_t p = 0; p < out.size() / 4; ++p) {
            const float a =
                clamp(l.opacity * group_alpha * l.mask[p] * src[p * 4 + 3]);
            for (std::size_t k = 0; k < 3; ++k) {
                auto &d = out[p * 4 + k];
                const float s = src[p * 4 + k];
                switch (l.blend) {
                case LayerBlend::normal:
                    d = d * (1 - a) + s * a;
                    break;
                case LayerBlend::multiply:
                    d = d * (1 - a) + d * s * a;
                    break;
                case LayerBlend::add:
                    d = clamp(d + s * a);
                    break;
                case LayerBlend::screen:
                    d = d * (1 - a) + (1 - (1 - d) * (1 - s)) * a;
                    break;
                default:
                    d = d * (1 - a) + separable(l.blend, d, s) * a;
                    break;
                }
            }
            out[p * 4 + 3] =
                clamp(out[p * 4 + 3] * (1 - a) + src[p * 4 + 3] * a);
        }
    }
    return out;
}
std::vector<std::uint8_t>
PbrMaterialDocument::composite_rgba8(PbrChannel c) const {
    auto f = composite(c);
    std::vector<std::uint8_t> r(f.size());
    std::ranges::transform(f, r.begin(), [](float v) {
        return static_cast<std::uint8_t>(std::lround(clamp(v) * 255.F));
    });
    return r;
}

namespace {
// Welding key for a mesh position, quantised to a micron so an importer's
// float round-trip does not split a shared corner into two graph nodes.
struct PathWeldKey {
    std::int64_t x{}, y{}, z{};
    bool operator==(const PathWeldKey &) const = default;
};
struct PathWeldHash {
    std::size_t operator()(const PathWeldKey &k) const noexcept {
        // 64-bit FNV-1a over the three quantised coordinates. A hash map is
        // what takes graph construction off the std::map log factor it used to
        // pay on every single mouse motion.
        std::uint64_t h = 1469598103934665603ULL;
        for (const auto v : {k.x, k.y, k.z}) {
            auto bits = static_cast<std::uint64_t>(v);
            for (int byte = 0; byte < 8; ++byte) {
                h ^= bits & 0xFFULL;
                h *= 1099511628211ULL;
                bits >>= 8;
            }
        }
        return static_cast<std::size_t>(h);
    }
};
PathWeldKey path_weld_key(Vec3 p) {
    constexpr double s = 1000000.0;
    return PathWeldKey{
        static_cast<std::int64_t>(std::llround(static_cast<double>(p.x) * s)),
        static_cast<std::int64_t>(std::llround(static_cast<double>(p.y) * s)),
        static_cast<std::int64_t>(std::llround(static_cast<double>(p.z) * s))};
}
} // namespace

UvPathGraph::UvPathGraph(std::span<const SeamVertex> vertices,
                         std::span<const std::uint32_t> indices,
                         bool topology) {
    if (vertices.empty() || indices.size() < 3 || indices.size() % 3 != 0)
        return;
    // Node ids follow first appearance in `vertices`, not the order of a
    // sorted container, so the graph -- and every tie broken by node id below
    // -- is reproducible for a given mesh regardless of how the map buckets
    // fall.
    std::unordered_map<PathWeldKey, std::uint32_t, PathWeldHash> reps;
    reps.reserve(vertices.size() * 2);
    weld_.resize(vertices.size());
    positions_.reserve(vertices.size());
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto [it, inserted] =
            reps.emplace(path_weld_key(vertices[i].position),
                         static_cast<std::uint32_t>(positions_.size()));
        if (inserted)
            positions_.push_back(vertices[i].position);
        weld_[i] = it->second;
    }
    // Deduplicate undirected edges before counting degrees, so the CSR arrays
    // are sized exactly and each edge is stored once per endpoint.
    struct PairHash {
        std::size_t operator()(
            const std::pair<std::uint32_t, std::uint32_t> &p) const noexcept {
            return static_cast<std::size_t>(
                (static_cast<std::uint64_t>(p.first) << 32) ^ p.second);
        }
    };
    std::unordered_set<std::pair<std::uint32_t, std::uint32_t>, PairHash> seen;
    seen.reserve(indices.size());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> unique_edges;
    unique_edges.reserve(indices.size());
    const auto note = [&](std::uint32_t a, std::uint32_t b) {
        if (a >= weld_.size() || b >= weld_.size())
            return;
        const auto pair = std::minmax(weld_[a], weld_[b]);
        if (pair.first == pair.second)
            return;
        if (seen.emplace(pair.first, pair.second).second)
            unique_edges.emplace_back(pair.first, pair.second);
    };
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        note(indices[i], indices[i + 1]);
        note(indices[i + 1], indices[i + 2]);
        note(indices[i + 2], indices[i]);
    }
    offsets_.assign(positions_.size() + 1, 0);
    for (const auto &[a, b] : unique_edges) {
        ++offsets_[a + 1];
        ++offsets_[b + 1];
    }
    for (std::size_t i = 1; i < offsets_.size(); ++i)
        offsets_[i] += offsets_[i - 1];
    neighbours_.resize(offsets_.back());
    costs_.resize(offsets_.back());
    auto fill = offsets_;
    for (const auto &[a, b] : unique_edges) {
        const auto dx = positions_[a].x - positions_[b].x;
        const auto dy = positions_[a].y - positions_[b].y;
        const auto dz = positions_[a].z - positions_[b].z;
        const float cost =
            topology ? 1.F : std::sqrt(dx * dx + dy * dy + dz * dz);
        neighbours_[fill[a]] = b;
        costs_[fill[a]] = cost;
        ++fill[a];
        neighbours_[fill[b]] = a;
        costs_[fill[b]] = cost;
        ++fill[b];
    }
}

Vec3 UvPathGraph::welded_position(std::uint32_t corner) const {
    if (corner >= weld_.size())
        return {};
    return positions_[weld_[corner]];
}

std::vector<UvPathEdge>
UvPathGraph::shortest_path(std::uint32_t start, std::uint32_t target) const {
    if (start >= weld_.size() || target >= weld_.size())
        return {};
    const auto source = weld_[start], destination = weld_[target];
    if (source == destination)
        return {};
    const float inf = std::numeric_limits<float>::infinity();
    std::vector<float> dist(positions_.size(), inf);
    std::vector<std::uint32_t> prev(positions_.size(),
                                    std::numeric_limits<std::uint32_t>::max());
    using Item = std::pair<float, std::uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
    dist[source] = 0.F;
    queue.push({0.F, source});
    while (!queue.empty()) {
        const auto [d, v] = queue.top();
        queue.pop();
        if (d != dist[v])
            continue;
        if (v == destination)
            break;
        for (auto e = offsets_[v]; e < offsets_[v + 1]; ++e) {
            const auto to = neighbours_[e];
            const float nd = d + costs_[e];
            if (nd < dist[to]) {
                dist[to] = nd;
                prev[to] = v;
                queue.push({nd, to});
            }
        }
    }
    if (!std::isfinite(dist[destination]))
        return {};
    std::vector<std::uint32_t> walk;
    for (auto v = destination; v != source; v = prev[v]) {
        if (prev[v] == std::numeric_limits<std::uint32_t>::max())
            return {};
        walk.push_back(v);
        if (walk.size() > positions_.size())
            return {};
    }
    walk.push_back(source);
    std::ranges::reverse(walk);
    std::vector<UvPathEdge> result;
    result.reserve(walk.size() - 1);
    for (std::size_t i = 1; i < walk.size(); ++i)
        result.push_back({positions_[walk[i - 1]], positions_[walk[i]]});
    return result;
}

std::vector<UvPathEdge>
uv_shortest_path(std::span<const SeamVertex> vertices,
                 std::span<const std::uint32_t> indices, std::uint32_t start,
                 std::uint32_t target, bool topology) {
    if (vertices.empty() || start >= vertices.size() ||
        target >= vertices.size())
        return {};
    return UvPathGraph(vertices, indices, topology)
        .shortest_path(start, target);
}
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#endif
namespace {
// Everything below works in texel space, not UV: the brush radius is texels
// and a non-square atlas makes a UV-space similarity a pixel-space shear.
float cross2(float ax, float ay, float bx, float by) {
    return ax * by - ay * bx;
}
float falloff(float dist, float rad, const PaintBrush &b) {
    float edge = rad > 0 ? dist / rad : 1;
    return edge <= b.hardness ? 1.F
                              : (1 - edge) / std::max(.0001F, 1 - b.hardness);
}
// One side of a seam edge as a frame: origin e0, unit direction e0->e1,
// length, and which side of that direction the owning triangle occupies.
struct SeamFrame {
    float ox{}, oy{}, dx{}, dy{}, len{}, interior{};
};
SeamFrame frame_of(const std::array<float, 2> &e0,
                   const std::array<float, 2> &e1, float interior, float w,
                   float h) {
    SeamFrame f;
    f.ox = e0[0] * w;
    f.oy = e0[1] * h;
    const float ex = e1[0] * w - f.ox, ey = e1[1] * h - f.oy;
    f.len = std::hypot(ex, ey);
    if (f.len > 0) {
        f.dx = ex / f.len;
        f.dy = ey / f.len;
    }
    f.interior = interior;
    return f;
}
// Similarity taking `from` onto `to` with the interior flipped, so what spills
// off the far side of one island lands inside the other. Its own inverse with
// the frames swapped, which is what the gather below relies on.
void seam_map(const SeamFrame &from, const SeamFrame &to, float px, float py,
              float &qx, float &qy) {
    const float scale = to.len / from.len, rx = px - from.ox,
                ry = py - from.oy;
    const float t = (rx * from.dx + ry * from.dy) * scale;
    const float n = -(cross2(from.dx, from.dy, rx, ry) * from.interior) *
                    scale * to.interior;
    qx = to.ox + t * to.dx - n * to.dy;
    qy = to.oy + t * to.dy + n * to.dx;
}
float seg_dist(const SeamFrame &f, float px, float py) {
    const float rx = px - f.ox, ry = py - f.oy;
    const float t = std::clamp(rx * f.dx + ry * f.dy, 0.F, f.len);
    return std::hypot(rx - t * f.dx, ry - t * f.dy);
}
// Wrapping texel write that also grows the dirty extent. Callers pass every
// texel inside the footprint, alpha zero included, matching the reference's
// long-standing "touched" definition.
struct DabWriter {
    std::vector<float> &px;
    const std::array<float, 4> &value;
    std::uint32_t w{}, h{};
    std::uint32_t minx{}, miny{}, maxx{}, maxy{};
    bool any{};
    void put(int x, int y, float a) {
        x %= static_cast<int>(w);
        if (x < 0)
            x += static_cast<int>(w);
        y %= static_cast<int>(h);
        if (y < 0)
            y += static_cast<int>(h);
        const auto ux = static_cast<std::uint32_t>(x),
                   uy = static_cast<std::uint32_t>(y);
        const auto o = (static_cast<std::size_t>(uy) * w + ux) * 4;
        for (std::size_t k = 0; k < 4; ++k)
            px[o + k] = px[o + k] * (1 - a) + value[k] * a;
        minx = std::min(minx, ux);
        miny = std::min(miny, uy);
        maxx = std::max(maxx, ux);
        maxy = std::max(maxy, uy);
        any = true;
    }
};
// Mirrors one dab across one seam edge. Gathering (walk the mated footprint,
// pull each texel back through the edge) rather than splatting: a splat leaves
// holes wherever the mated edge is the longer of the two, and a hole is the
// seam we are here to remove.
void seam_dab(DabWriter &out, const PaintStroke &stroke, const SeamFrame &src,
              const SeamFrame &dst, float cx, float cy, float rad,
              float pressure, float gutter) {
    if (src.len <= 0 || dst.len <= 0)
        return;
    if (seg_dist(src, cx, cy) > rad + gutter)
        return; // this dab never reaches the cut
    float mx = 0, my = 0;
    seam_map(src, dst, cx, cy, mx, my);
    const float fx = std::floor(cx),
                fy = std::floor(cy); // the forward dab's texel origin
    const int bx = static_cast<int>(std::floor(mx)),
              by = static_cast<int>(std::floor(my));
    const int ir =
        static_cast<int>(std::ceil(rad * (dst.len / src.len) + gutter)) + 1;
    for (int oy = -ir; oy <= ir; ++oy)
        for (int ox = -ir; ox <= ir; ++ox) {
            const auto tx = static_cast<float>(bx + ox),
                       ty = static_cast<float>(by + oy);
            const float rx = tx - dst.ox, ry = ty - dst.oy;
            const float along = rx * dst.dx + ry * dst.dy,
                        height = cross2(dst.dx, dst.dy, rx, ry) * dst.interior;
            // Stay on the mated island's side and between the edge's ends:
            // past an end the transform extrapolates onto surface this edge
            // knows nothing about, and the next edge of the island border
            // covers that stretch correctly.
            if (height < -gutter || along < -gutter ||
                along > dst.len + gutter)
                continue;
            float sx = 0, sy = 0;
            seam_map(dst, src, tx, ty, sx, sy);
            const float ddx = sx - fx, ddy = sy - fy;
            const float dist = stroke.brush.shape == BrushShape::circle
                                   ? std::hypot(ddx, ddy)
                                   : std::max(std::abs(ddx), std::abs(ddy));
            if (dist > rad)
                continue;
            out.put(bx + ox, by + oy,
                    clamp(falloff(dist, rad, stroke.brush) *
                          stroke.brush.opacity * pressure));
        }
}
PaintResult paint_impl(PbrMaterialDocument &d, const PaintStroke &s,
                       const UvSeamMap *seams, float gutter) {
    if (s.points.empty())
        return {};
    if (!std::isfinite(s.brush.radius) || s.brush.radius <= 0 ||
        s.brush.spacing <= 0 || s.brush.hardness < 0 || s.brush.hardness > 1)
        throw std::invalid_argument("invalid brush");
    if (!std::isfinite(gutter) || gutter < 0)
        throw std::invalid_argument("invalid seam gutter");
    auto &l = find(d, s.layer);
    auto &px = l.pixels[ci(s.channel)];
    std::vector<PaintPoint> samples;
    samples.push_back(s.points.front());
    for (std::size_t i = 1; i < s.points.size(); ++i) {
        auto a = s.points[i - 1], b = s.points[i];
        float dx = (b.u - a.u) * d.width(), dy = (b.v - a.v) * d.height(),
              len = std::hypot(dx, dy),
              step = std::max(1.F, s.brush.radius * s.brush.spacing);
        auto n = static_cast<unsigned>(std::floor(len / step));
        for (unsigned j = 1; j <= n; ++j) {
            float t = std::min(1.F, j * step / std::max(len, step));
            samples.push_back({a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
                               a.pressure + (b.pressure - a.pressure) * t});
        }
        if (n == 0 || len > 0)
            samples.push_back(b);
    }
    DabWriter out{px,         s.value, d.width(), d.height(), d.width(),
                  d.height(), 0,       0,         false};
    const auto fw = static_cast<float>(d.width()),
               fh = static_cast<float>(d.height());
    // Edge frames are resolution-dependent but stroke-invariant, so they are
    // built once here rather than per dab.
    std::vector<std::pair<SeamFrame, SeamFrame>> frames;
    if (seams) {
        frames.reserve(seams->edges.size());
        for (const auto &e : seams->edges)
            frames.emplace_back(frame_of(e.a0, e.a1, e.a_interior, fw, fh),
                                frame_of(e.b0, e.b1, e.b_interior, fw, fh));
    }
    for (auto q : samples) {
        float cx = q.u * fw, cy = q.v * fh,
              rad = s.brush.radius * clamp(q.pressure);
        int ir = static_cast<int>(std::ceil(rad));
        for (int oy = -ir; oy <= ir; ++oy)
            for (int ox = -ir; ox <= ir; ++ox) {
                float dist = s.brush.shape == BrushShape::circle
                                 ? std::hypot(static_cast<float>(ox),
                                              static_cast<float>(oy))
                                 : static_cast<float>(
                                       std::max(std::abs(ox), std::abs(oy)));
                if (dist > rad)
                    continue;
                out.put(static_cast<int>(std::floor(cx)) + ox,
                        static_cast<int>(std::floor(cy)) + oy,
                        clamp(falloff(dist, rad, s.brush) * s.brush.opacity *
                              q.pressure));
            }
        // Both directions: a stroke on either island has to reach across.
        for (const auto &[fa, fb] : frames) {
            seam_dab(out, s, fa, fb, cx, cy, rad, q.pressure, gutter);
            seam_dab(out, s, fb, fa, cx, cy, rad, q.pressure, gutter);
        }
    }
    return {out.any ? ImageRegion{out.minx, out.miny, out.maxx - out.minx + 1,
                                  out.maxy - out.miny + 1}
                    : ImageRegion{},
            samples.size()};
}
// Position weld. A grid cell per epsilon plus a 27-cell neighbour sweep,
// because quantisation alone splits two points that straddle a cell wall --
// exactly the pair a seam duplicate tends to be. Representatives are the
// lowest vertex index found, so the result does not depend on hash order.
struct WeldKey {
    std::int64_t x{}, y{}, z{};
    bool operator==(const WeldKey &) const = default;
};
struct WeldHash {
    std::size_t operator()(const WeldKey &k) const noexcept {
        std::uint64_t h = 1469598103934665603ULL;
        for (std::int64_t v : {k.x, k.y, k.z}) {
            h ^= static_cast<std::uint64_t>(v);
            h *= 1099511628211ULL;
        }
        return static_cast<std::size_t>(h);
    }
};
std::vector<std::uint32_t> weld_points(std::span<const Vec3> vs, float eps) {
    std::vector<std::uint32_t> weld(vs.size());
    if (vs.empty())
        return weld;
    const float inv = 1.F / eps, e2 = eps * eps;
    // Points at exactly the same coordinates are one "site": they are within
    // tolerance of the same neighbours, so a point only needs each nearby
    // site's lowest representative so far, not every earlier point there.
    // Scanning points instead was quadratic in a cell's population, and a
    // sculpt whose UVs all sit at (0,0) puts every vertex in one cell -- a
    // partly unwrapped 40k-triangle mesh took minutes. Sites are bucketed by
    // cell in one flat array: this runs twice over every vertex on every UV
    // derivation, and a vector per cell was most of what entering UV edit
    // mode waited for on a sculpted mesh.
    constexpr auto kUnseen = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> site_of(vs.size());
    std::vector<WeldKey> site_cell;
    std::vector<Vec3> site_point;
    std::unordered_map<WeldKey, std::uint32_t, WeldHash> site_at;
    site_at.reserve(vs.size() * 2);
    for (std::size_t i = 0; i < vs.size(); ++i) {
        const auto &p = vs[i];
        const WeldKey exact{std::bit_cast<std::uint32_t>(p.x),
                            std::bit_cast<std::uint32_t>(p.y),
                            std::bit_cast<std::uint32_t>(p.z)};
        const auto [slot, fresh] = site_at.emplace(
            exact, static_cast<std::uint32_t>(site_point.size()));
        if (fresh) {
            site_point.push_back(p);
            site_cell.push_back(
                WeldKey{static_cast<std::int64_t>(std::floor(p.x * inv)),
                        static_cast<std::int64_t>(std::floor(p.y * inv)),
                        static_cast<std::int64_t>(std::floor(p.z * inv))});
        }
        site_of[i] = slot->second;
    }
    std::unordered_map<WeldKey, std::uint32_t, WeldHash> cell_of;
    cell_of.reserve(site_point.size() * 2);
    std::vector<std::uint32_t> counts;
    std::vector<std::uint32_t> cell_index(site_point.size());
    for (std::size_t g = 0; g < site_point.size(); ++g) {
        const auto [slot, fresh] = cell_of.emplace(
            site_cell[g], static_cast<std::uint32_t>(counts.size()));
        if (fresh)
            counts.push_back(0);
        ++counts[slot->second];
        cell_index[g] = slot->second;
    }
    std::vector<std::uint32_t> starts(counts.size() + 1, 0);
    for (std::size_t c = 0; c < counts.size(); ++c)
        starts[c + 1] = starts[c] + counts[c];
    std::vector<std::uint32_t> bucket(site_point.size());
    auto fill = starts;
    for (std::size_t g = 0; g < site_point.size(); ++g)
        bucket[fill[cell_index[g]]++] = static_cast<std::uint32_t>(g);
    // The same answer as welding point by point: each point takes the lowest
    // representative among the points before it, and a site's running
    // minimum holds exactly that for the points placed so far.
    std::vector<std::uint32_t> site_rep(site_point.size(), kUnseen);
    for (std::size_t i = 0; i < vs.size(); ++i) {
        const auto &p = vs[i];
        const auto &c = site_cell[site_of[i]];
        auto rep = static_cast<std::uint32_t>(i);
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const auto it =
                        cell_of.find(WeldKey{c.x + dx, c.y + dy, c.z + dz});
                    if (it == cell_of.end())
                        continue;
                    for (auto s = starts[it->second];
                         s < starts[it->second + 1]; ++s) {
                        const auto g = bucket[s];
                        if (site_rep[g] == kUnseen)
                            continue; // no point there placed yet
                        const auto &o = site_point[g];
                        const float ax = o.x - p.x, ay = o.y - p.y,
                                    az = o.z - p.z;
                        if (ax * ax + ay * ay + az * az <= e2)
                            rep = std::min(rep, site_rep[g]);
                    }
                }
        weld[i] = rep;
        auto &own = site_rep[site_of[i]];
        own = std::min(own, rep);
    }
    return weld;
}
// One triangle's use of one welded edge: its UV endpoints ordered by welded
// vertex id (so both sides of a cut describe the edge the same way round) plus
// the opposite corner, which is what reveals the interior side.
// A welded edge as a map key. The island layout used std::map for these and
// paid a log factor plus a node allocation per edge on every derivation, which
// on a sculpted mesh is most of what entering UV edit mode waits for.
struct UvEdgeHash {
    std::size_t operator()(
        const std::pair<std::uint32_t, std::uint32_t> &e) const noexcept {
        return static_cast<std::size_t>(
            (static_cast<std::uint64_t>(e.first) << 32) ^ e.second);
    }
};
struct EdgeUse {
    std::array<float, 2> e0{}, e1{}, opp{};
};
float side_of(const EdgeUse &u) {
    const float c = cross2(u.e1[0] - u.e0[0], u.e1[1] - u.e0[1],
                           u.opp[0] - u.e0[0], u.opp[1] - u.e0[1]);
    return c > 0 ? 1.F : (c < 0 ? -1.F : 0.F);
}
} // namespace
PaintResult paint_stroke(PbrMaterialDocument &d, const PaintStroke &s) {
    return paint_impl(d, s, nullptr, 0.F);
}
PaintResult paint_stroke(PbrMaterialDocument &d, const PaintStroke &s,
                         const UvSeamMap &seams, float gutter_texels) {
    return paint_impl(d, s, &seams, gutter_texels);
}
UvSeamMap build_uv_seam_map(std::span<const SeamVertex> vertices,
                            std::span<const std::uint32_t> indices,
                            float weld_epsilon, float uv_epsilon) {
    if (!std::isfinite(weld_epsilon) || weld_epsilon <= 0 ||
        !std::isfinite(uv_epsilon) || uv_epsilon < 0)
        throw std::invalid_argument("invalid seam tolerances");
    UvSeamMap map;
    if (vertices.empty() || indices.size() < 3)
        return map;
    for (auto i : indices)
        if (i >= vertices.size())
            throw std::out_of_range("seam index out of range");
    std::vector<Vec3> pos;
    pos.reserve(vertices.size());
    for (const auto &v : vertices)
        pos.push_back(v.position);
    const auto weld = weld_points(pos, weld_epsilon);
    // std::map, not unordered: the emitted edge order is part of the
    // determinism paint_stroke's oracle role depends on.
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<EdgeUse>>
        uses;
    // Welded representatives are vertex indices, so the shared 3D edge is just
    // the two representatives' positions.
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::pair<Vec3, Vec3>>
        ends;
    const auto uv = [&](std::uint32_t i) {
        return std::array<float, 2>{vertices[i].u, vertices[i].v};
    };
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const std::uint32_t c[3]{indices[t], indices[t + 1], indices[t + 2]};
        for (int k = 0; k < 3; ++k) {
            const auto ia = c[k], ib = c[(k + 1) % 3], io = c[(k + 2) % 3];
            const auto wa = weld[ia], wb = weld[ib];
            if (wa == wb)
                continue; // degenerate in 3D: no edge to cut
            EdgeUse u;
            u.opp = uv(io);
            if (wa < wb) {
                u.e0 = uv(ia);
                u.e1 = uv(ib);
            } else {
                u.e0 = uv(ib);
                u.e1 = uv(ia);
            }
            const auto key = std::pair{std::min(wa, wb), std::max(wa, wb)};
            ends.try_emplace(key, vertices[key.first].position,
                             vertices[key.second].position);
            uses[key].push_back(u);
        }
    }
    const auto same = [&](const std::array<float, 2> &p,
                          const std::array<float, 2> &q) {
        return std::abs(p[0] - q[0]) <= uv_epsilon &&
               std::abs(p[1] - q[1]) <= uv_epsilon;
    };
    for (const auto &[key, list] : uses) {
        for (std::size_t i = 0; i < list.size(); ++i)
            for (std::size_t j = i + 1; j < list.size(); ++j) {
                const auto &a = list[i];
                const auto &b = list[j];
                if (same(a.e0, b.e0) && same(a.e1, b.e1))
                    continue; // the unwrap kept these together
                if (same(a.e0, a.e1) || same(b.e0, b.e1))
                    continue; // collapsed in UV: no frame
                const float sa = side_of(a), sb = side_of(b);
                if (sa == 0 || sb == 0)
                    continue; // UV-degenerate triangle has no interior side
                const auto &[p0, p1] = ends.at(key);
                map.edges.push_back({a.e0, a.e1, b.e0, b.e1, sa, sb, p0, p1});
            }
    }
    return map;
}
UvIslandLayout build_uv_island_layout(std::span<const SeamVertex> vertices,
                                      std::span<const std::uint32_t> indices,
                                      float uv_epsilon, float weld_epsilon) {
    if (!std::isfinite(uv_epsilon) || uv_epsilon <= 0)
        throw std::invalid_argument("invalid uv tolerance");
    if (!std::isfinite(weld_epsilon) || weld_epsilon <= 0)
        throw std::invalid_argument("invalid seam tolerances");
    UvIslandLayout out;
    if (vertices.empty() || indices.size() < 3)
        return out;
    for (auto i : indices)
        if (i >= vertices.size())
            throw std::out_of_range("seam index out of range");
    // Callers hand over the whole scene's vertex array and one object's
    // indices, and the welds below run over every vertex they are given. On a
    // scene of sculpts whose UVs all coincide that put millions of points in
    // one cell of the UV weld, so painting a 4k-triangle sphere next to them
    // never started. Lay out only the vertices the triangles use. They keep
    // their relative order, so every "lowest index wins" choice below, and
    // with it the layout, is unchanged.
    {
        std::vector<std::uint32_t> local(
            vertices.size(), std::numeric_limits<std::uint32_t>::max());
        for (auto i : indices)
            local[i] = 0;
        std::vector<SeamVertex> used;
        for (std::size_t v = 0; v < vertices.size(); ++v)
            if (local[v] == 0) {
                local[v] = static_cast<std::uint32_t>(used.size());
                used.push_back(vertices[v]);
            }
        if (used.size() < vertices.size()) {
            std::vector<std::uint32_t> remapped(indices.size());
            for (std::size_t k = 0; k < indices.size(); ++k)
                remapped[k] = local[indices[k]];
            return build_uv_island_layout(used, remapped, uv_epsilon,
                                          weld_epsilon);
        }
    }
    // Nothing to lay out when every triangle is degenerate in UV -- the state
    // a voxel sculpt commits in, where commit_sculpt_to_scene gives every
    // vertex UV (0,0). It matters because the weld below buckets by UV cell,
    // so coincident UVs put every point in one cell and the per-point scan of
    // that cell's run is quadratic: 10k triangles took 8.3 s, 20k took 33 s
    // and 40k took 135 s, all to produce exactly this empty layout. The weld
    // now groups coincident points, so that is no longer quadratic, but the
    // scan here is still cheaper than building the layout it would discard.
    bool any_textured = false;
    for (std::size_t t = 0; t + 2 < indices.size() && !any_textured; t += 3) {
        const std::uint32_t c[3]{indices[t], indices[t + 1], indices[t + 2]};
        any_textured = cross2(vertices[c[1]].u - vertices[c[0]].u,
                              vertices[c[1]].v - vertices[c[0]].v,
                              vertices[c[2]].u - vertices[c[0]].u,
                              vertices[c[2]].v - vertices[c[0]].v) != 0;
    }
    if (!any_textured) {
        out.triangle_islands.assign(indices.size() / 3,
                                    std::numeric_limits<std::uint32_t>::max());
        return out;
    }
    std::vector<Vec3> uvp;
    uvp.reserve(vertices.size());
    for (const auto &v : vertices)
        uvp.push_back({v.u, v.v, 0.F});
    const auto weld = weld_points(uvp, uv_epsilon);
    // The 3D weld as well, because "is this border a seam" is the one question
    // the UV layout cannot answer on its own: it asks whether the surface
    // still joins across the cut, and only the positions know that.
    std::vector<Vec3> pos;
    pos.reserve(vertices.size());
    for (const auto &v : vertices)
        pos.push_back(v.position);
    const auto pweld = weld_points(pos, weld_epsilon);
    // How many triangles use each 3D edge. Counted over every triangle, not
    // only the UV-usable ones: a triangle that collapsed in UV still covers
    // surface, so it still decides whether its neighbour's border is a cut or
    // an end.
    std::unordered_map<std::pair<std::uint32_t, std::uint32_t>, std::size_t,
                       UvEdgeHash>
        solid_uses;
    solid_uses.reserve(indices.size());
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const std::uint32_t c[3]{indices[t], indices[t + 1], indices[t + 2]};
        for (int k = 0; k < 3; ++k) {
            const auto wa = pweld[c[k]], wb = pweld[c[(k + 1) % 3]];
            if (wa == wb)
                continue; // degenerate in 3D: no edge to join across
            ++solid_uses[{std::min(wa, wb), std::max(wa, wb)}];
        }
    }
    // Islands are connected components of the UV-welded vertices, joined by
    // the triangles that actually cover texels.
    std::vector<std::uint32_t> parent(vertices.size());
    for (std::size_t i = 0; i < parent.size(); ++i)
        parent[i] = static_cast<std::uint32_t>(i);
    const std::function<std::uint32_t(std::uint32_t)> find =
        [&](std::uint32_t x) {
            while (parent[x] != x) {
                parent[x] = parent[parent[x]];
                x = parent[x];
            }
            return x;
        };
    const auto join = [&](std::uint32_t a, std::uint32_t b) {
        const auto ra = find(a), rb = find(b);
        if (ra != rb)
            parent[std::max(ra, rb)] = std::min(ra, rb);
    };
    // First use wins: a border edge has exactly one, so the recorded
    // orientation is the one that owns it. std::map keeps the output order
    // deterministic.
    struct Slot {
        std::size_t uses{};
        UvIslandEdge edge{};
        std::uint32_t ia{}, ib{};
    };
    std::unordered_map<std::pair<std::uint32_t, std::uint32_t>, Slot,
                       UvEdgeHash>
        slots;
    slots.reserve(indices.size());
    std::set<std::uint32_t> roots;
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const std::uint32_t c[3]{indices[t], indices[t + 1], indices[t + 2]};
        const float area = cross2(vertices[c[1]].u - vertices[c[0]].u,
                                  vertices[c[1]].v - vertices[c[0]].v,
                                  vertices[c[2]].u - vertices[c[0]].u,
                                  vertices[c[2]].v - vertices[c[0]].v);
        // A UV-degenerate triangle covers no texels, so it must not count as
        // the cover on a neighbour's edge, and it has no interior side of its
        // own.
        if (area == 0)
            continue;
        ++out.textured_triangles;
        for (int k = 0; k < 3; ++k)
            join(weld[c[k]], weld[c[(k + 1) % 3]]);
        for (int k = 0; k < 3; ++k) {
            const auto ia = c[k], ib = c[(k + 1) % 3];
            const auto wa = weld[ia], wb = weld[ib];
            if (wa == wb)
                continue; // collapsed in UV
            auto &slot = slots[{std::min(wa, wb), std::max(wa, wb)}];
            if (slot.uses++ == 0) {
                slot.edge = {{vertices[ia].u, vertices[ia].v},
                             {vertices[ib].u, vertices[ib].v},
                             area > 0 ? 1.F : -1.F,
                             vertices[ia].position,
                             vertices[ib].position,
                             0U,
                             false};
                slot.ia = ia;
                slot.ib = ib;
            }
        }
    }
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const std::uint32_t c[3]{indices[t], indices[t + 1], indices[t + 2]};
        const float area = cross2(vertices[c[1]].u - vertices[c[0]].u,
                                  vertices[c[1]].v - vertices[c[0]].v,
                                  vertices[c[2]].u - vertices[c[0]].u,
                                  vertices[c[2]].v - vertices[c[0]].v);
        if (area == 0)
            continue;
        for (int k = 0; k < 3; ++k)
            roots.insert(find(weld[c[k]]));
    }
    // Ascending root order, so an island's id depends on the mesh and not on
    // the order the borders happened to come out in.
    std::map<std::uint32_t, std::uint32_t> island_of;
    for (const auto r : roots)
        island_of.emplace(r, static_cast<std::uint32_t>(island_of.size()));
    out.islands = island_of.size();
    out.triangle_islands.assign(indices.size() / 3,
                                std::numeric_limits<std::uint32_t>::max());
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const auto c = indices[t];
        const float area = cross2(vertices[indices[t + 1]].u - vertices[c].u,
                                  vertices[indices[t + 1]].v - vertices[c].v,
                                  vertices[indices[t + 2]].u - vertices[c].u,
                                  vertices[indices[t + 2]].v - vertices[c].v);
        if (area == 0)
            continue;
        const auto found = island_of.find(find(weld[c]));
        if (found != island_of.end())
            out.triangle_islands[t / 3] = found->second;
    }
    // A hash map has no order of its own, so the borders are collected and
    // sorted: the emitted order is part of what callers rely on.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> borders;
    borders.reserve(slots.size());
    for (const auto &[key, slot] : slots)
        if (slot.uses == 1)
            borders.push_back(key);
    std::ranges::sort(borders);
    std::set<std::pair<std::uint32_t, std::uint32_t>> emitted_solid_edges;
    for (const auto &border : borders) {
        const auto &slot = slots.find(border)->second;
        auto edge = slot.edge;
        const auto found = island_of.find(find(weld[slot.ia]));
        edge.island = found == island_of.end() ? 0U : found->second;
        const auto pa = pweld[slot.ia], pb = pweld[slot.ib];
        if (pa != pb) {
            const auto solid_key =
                std::pair{std::min(pa, pb), std::max(pa, pb)};
            emitted_solid_edges.insert(solid_key);
            const auto it = solid_uses.find(solid_key);
            edge.seam = it != solid_uses.end() && it->second >= 2;
        }
        out.edges.push_back(edge);
    }
    // An overlapping unwrap can put an unrelated triangle on the same UV edge.
    // UV-use counting then says "interior" even when the surface actually ends
    // at one of those triangles. Recover those open boundaries from 3D
    // adjacency and emit the owning UV edge separately.
    struct HiddenOpen {
        std::pair<std::uint32_t, std::uint32_t> solid{};
        std::uint32_t ia{}, ib{}, island{};
        float interior{};
    };
    std::vector<HiddenOpen> hidden_open;
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const std::uint32_t c[3]{indices[t], indices[t + 1], indices[t + 2]};
        const float area = cross2(vertices[c[1]].u - vertices[c[0]].u,
                                  vertices[c[1]].v - vertices[c[0]].v,
                                  vertices[c[2]].u - vertices[c[0]].u,
                                  vertices[c[2]].v - vertices[c[0]].v);
        if (area == 0)
            continue;
        const auto found = island_of.find(find(weld[c[0]]));
        if (found == island_of.end())
            continue;
        for (int k = 0; k < 3; ++k) {
            const auto ia = c[k], ib = c[(k + 1) % 3];
            const auto pa = pweld[ia], pb = pweld[ib];
            if (pa == pb)
                continue;
            const auto solid_key =
                std::pair{std::min(pa, pb), std::max(pa, pb)};
            const auto solid = solid_uses.find(solid_key);
            const auto wa = weld[ia], wb = weld[ib];
            if (solid == solid_uses.end() || solid->second != 1U || wa == wb ||
                emitted_solid_edges.contains(solid_key))
                continue;
            hidden_open.push_back(
                {solid_key, ia, ib, found->second, area > 0 ? 1.F : -1.F});
        }
    }
    std::ranges::sort(hidden_open,
                      [](const HiddenOpen &a, const HiddenOpen &b) {
                          if (a.solid != b.solid)
                              return a.solid < b.solid;
                          if (a.ia != b.ia)
                              return a.ia < b.ia;
                          return a.ib < b.ib;
                      });
    for (const auto &candidate : hidden_open) {
        const auto &a = vertices[candidate.ia], &b = vertices[candidate.ib];
        out.edges.push_back({{a.u, a.v},
                             {b.u, b.v},
                             candidate.interior,
                             a.position,
                             b.position,
                             candidate.island,
                             false});
    }
    return out;
}
std::vector<UvIslandEdge>
build_uv_island_border(std::span<const SeamVertex> vertices,
                       std::span<const std::uint32_t> indices,
                       float uv_epsilon) {
    return build_uv_island_layout(vertices, indices, uv_epsilon).edges;
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace {
// --- chart unwrap ----------------------------------------------------------
// Charts are grown over the surface, projected flat, and packed. The six axis
// directions are +X, -X, +Y, -Y, +Z, -Z, in that order.
Vec3 axis_vector(int axis) {
    const float sign = axis % 2 == 0 ? 1.F : -1.F;
    if (axis / 2 == 0)
        return {sign, 0.F, 0.F};
    if (axis / 2 == 1)
        return {0.F, sign, 0.F};
    return {0.F, 0.F, sign};
}
Vec3 triangle_normal(const SeamVertex &a, const SeamVertex &b,
                     const SeamVertex &c) {
    const Vec3 ab{b.position.x - a.position.x, b.position.y - a.position.y,
                  b.position.z - a.position.z};
    const Vec3 ac{c.position.x - a.position.x, c.position.y - a.position.y,
                  c.position.z - a.position.z};
    return {ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z,
            ab.x * ac.y - ab.y * ac.x};
}
// The axis a normal points at most. Ties go to the earlier axis, so the choice
// is a function of the normal alone.
int dominant_axis(Vec3 n) {
    const float ax = std::abs(n.x), ay = std::abs(n.y), az = std::abs(n.z);
    if (ax >= ay && ax >= az)
        return n.x >= 0.F ? 0 : 1;
    if (ay >= az)
        return n.y >= 0.F ? 2 : 3;
    return n.z >= 0.F ? 4 : 5;
}
// X keeps (y, z), Y keeps (z, x), Z keeps (x, y) -- right-handed in each case
// -- and a negative axis mirrors u, so a triangle facing its chart's axis
// winds the same way in UV as it does in 3D.
std::array<float, 2> project_axis(int axis, Vec3 p) {
    std::array<float, 2> uv{p.x, p.y};
    if (axis / 2 == 0)
        uv = {p.y, p.z};
    else if (axis / 2 == 1)
        uv = {p.z, p.x};
    if (axis % 2 == 1)
        uv[0] = -uv[0];
    return uv;
}
struct ChartBox {
    std::uint32_t chart{};
    float w{}, h{}, x{}, y{};
};
// Shelf packing, tallest first, into a strip about as wide as the square root
// of the total area. Returns the extent used.
void pack_shelves(std::vector<ChartBox> &boxes, float gutter, float &used_w,
                  float &used_h) {
    float total = 0.F;
    for (const auto &box : boxes)
        total += (box.w + gutter) * (box.h + gutter);
    const float strip = std::sqrt(std::max(total, 1e-20F));
    std::ranges::sort(boxes, [](const ChartBox &a, const ChartBox &b) {
        if (a.h != b.h)
            return a.h > b.h;
        if (a.w != b.w)
            return a.w > b.w;
        return a.chart < b.chart;
    });
    const float margin = gutter * 0.5F;
    float x = margin, y = margin, shelf = 0.F;
    used_w = 0.F;
    used_h = 0.F;
    for (auto &box : boxes) {
        if (x > margin && x + box.w > strip) {
            x = margin;
            y += shelf + gutter;
            shelf = 0.F;
        }
        box.x = x;
        box.y = y;
        x += box.w + gutter;
        shelf = std::max(shelf, box.h);
        used_w = std::max(used_w, x);
        used_h = std::max(used_h, y + box.h + margin);
    }
}
} // namespace

ChartUnwrap unwrap_charts(std::span<const SeamVertex> vertices,
                          std::span<const std::uint32_t> indices,
                          std::span<const std::array<Vec3, 2>> cuts) {
    ChartUnwrap out;
    if (indices.size() % 3 != 0)
        throw std::invalid_argument("unwrap_charts needs whole triangles");
    for (const auto index : indices)
        if (index >= vertices.size())
            throw std::invalid_argument("unwrap_charts index out of range");
    const std::size_t triangle_count = indices.size() / 3;
    if (triangle_count == 0)
        return out;
    const auto corner = [&](std::size_t t, std::size_t k) {
        return indices[t * 3 + k];
    };

    // Weld positions: a mesh split for normals or UVs is still one surface,
    // and charts have to grow across those splits.
    std::vector<Vec3> positions;
    positions.reserve(vertices.size());
    for (const auto &vertex : vertices)
        positions.push_back(vertex.position);
    const auto weld = weld_points(positions, 1e-4F);

    // Marked seams arrive as position pairs. They name welded ends, and an
    // edge between two of them is a cut charts do not grow across.
    std::unordered_map<PathWeldKey, std::uint32_t, PathWeldHash> welded_at;
    welded_at.reserve(vertices.size() * 2);
    for (std::size_t i = 0; i < vertices.size(); ++i)
        welded_at.emplace(path_weld_key(vertices[i].position), weld[i]);
    struct EdgeHash {
        std::size_t operator()(
            const std::pair<std::uint32_t, std::uint32_t> &e) const noexcept {
            return static_cast<std::size_t>(
                (static_cast<std::uint64_t>(e.first) << 32) ^ e.second);
        }
    };
    std::unordered_set<std::pair<std::uint32_t, std::uint32_t>, EdgeHash>
        cut_edges;
    for (const auto &cut : cuts) {
        const auto a = welded_at.find(path_weld_key(cut[0]));
        const auto b = welded_at.find(path_weld_key(cut[1]));
        if (a == welded_at.end() || b == welded_at.end() ||
            a->second == b->second)
            continue;
        cut_edges.emplace(std::min(a->second, b->second),
                          std::max(a->second, b->second));
    }

    // Which triangles share each welded edge. Any count other than two is not
    // adjacency: the surface branches there, and a chart stops at the branch.
    std::unordered_map<std::pair<std::uint32_t, std::uint32_t>,
                       std::array<std::uint32_t, 3>, EdgeHash>
        edge_users;
    edge_users.reserve(indices.size());
    for (std::size_t t = 0; t < triangle_count; ++t)
        for (std::size_t k = 0; k < 3; ++k) {
            const auto wa = weld[corner(t, k)],
                       wb = weld[corner(t, (k + 1) % 3)];
            if (wa == wb)
                continue;
            auto &users = edge_users[{std::min(wa, wb), std::max(wa, wb)}];
            // [0] and [1] are the two users; [2] counts them, so a third use
            // is visible without storing it.
            if (users[2] < 2)
                users[users[2]] = static_cast<std::uint32_t>(t);
            ++users[2];
        }

    std::vector<int> facing(triangle_count, -1);
    for (std::size_t t = 0; t < triangle_count; ++t) {
        const auto n =
            triangle_normal(vertices[corner(t, 0)], vertices[corner(t, 1)],
                            vertices[corner(t, 2)]);
        const float square = n.x * n.x + n.y * n.y + n.z * n.z;
        if (std::isfinite(square) && square > 0.F)
            facing[t] = dominant_axis(n);
    }

    // Grow charts from the lowest unassigned triangle: a neighbour joins when
    // it faces the same axis, and a degenerate triangle joins whatever reaches
    // it.
    constexpr auto kUnassigned = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> chart_of(triangle_count, kUnassigned);
    std::vector<int> chart_axis;
    std::vector<std::uint32_t> pending;
    for (std::size_t seed = 0; seed < triangle_count; ++seed) {
        if (chart_of[seed] != kUnassigned)
            continue;
        const auto id = static_cast<std::uint32_t>(chart_axis.size());
        chart_axis.push_back(facing[seed]);
        chart_of[seed] = id;
        pending.assign(1, static_cast<std::uint32_t>(seed));
        while (!pending.empty()) {
            const auto t = pending.back();
            pending.pop_back();
            for (std::size_t k = 0; k < 3; ++k) {
                const auto wa = weld[corner(t, k)],
                           wb = weld[corner(t, (k + 1) % 3)];
                if (wa == wb)
                    continue;
                const std::pair<std::uint32_t, std::uint32_t> key{
                    std::min(wa, wb), std::max(wa, wb)};
                if (cut_edges.contains(key))
                    continue;
                const auto found = edge_users.find(key);
                if (found == edge_users.end() || found->second[2] != 2)
                    continue;
                const auto other = found->second[0] == t ? found->second[1]
                                                         : found->second[0];
                if (chart_of[other] != kUnassigned)
                    continue;
                if (facing[other] != chart_axis[id] && facing[other] != -1)
                    continue;
                if (chart_axis[id] == -1)
                    chart_axis[id] = facing[other];
                chart_of[other] = id;
                pending.push_back(other);
            }
        }
    }

    // A chart too small to be worth its own gutter joins the neighbour it
    // shares the most edges with, but only where every one of its triangles
    // still faces that neighbour's axis. Union-find, smallest chart id first,
    // so the result does not depend on which chart was grown when.
    constexpr std::size_t kSmallChart = 16;
    std::vector<std::size_t> chart_size(chart_axis.size(), 0);
    for (const auto id : chart_of)
        ++chart_size[id];
    std::vector<std::uint32_t> merged(chart_axis.size());
    for (std::size_t i = 0; i < merged.size(); ++i)
        merged[i] = static_cast<std::uint32_t>(i);
    const std::function<std::uint32_t(std::uint32_t)> root =
        [&](std::uint32_t x) {
            while (merged[x] != x) {
                merged[x] = merged[merged[x]];
                x = merged[x];
            }
            return x;
        };
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t>
        shared_edges;
    for (const auto &[key, users] : edge_users) {
        if (users[2] != 2 || cut_edges.contains(key))
            continue;
        const auto ca = chart_of[users[0]], cb = chart_of[users[1]];
        if (ca != cb)
            ++shared_edges[{std::min(ca, cb), std::max(ca, cb)}];
    }
    for (std::uint32_t id = 0; id < chart_axis.size(); ++id) {
        if (chart_size[root(id)] >= kSmallChart)
            continue;
        std::uint32_t target = kUnassigned;
        std::size_t best = 0;
        for (const auto &[pair, count] : shared_edges) {
            std::uint32_t other = kUnassigned;
            if (pair.first == id)
                other = pair.second;
            else if (pair.second == id)
                other = pair.first;
            else
                continue;
            other = root(other);
            if (other == root(id))
                continue;
            if (count > best || (count == best && other < target)) {
                target = other;
                best = count;
            }
        }
        if (target == kUnassigned)
            continue;
        const int axis = chart_axis[target] >= 0 ? chart_axis[target]
                                                 : chart_axis[root(id)];
        if (axis < 0)
            continue;
        const auto direction = axis_vector(axis);
        bool faces_target = true;
        for (std::size_t t = 0; t < triangle_count && faces_target; ++t) {
            if (root(chart_of[t]) != root(id))
                continue;
            const auto n =
                triangle_normal(vertices[corner(t, 0)], vertices[corner(t, 1)],
                                vertices[corner(t, 2)]);
            const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (!(length > 0.F))
                continue;
            const float facing_target =
                (n.x * direction.x + n.y * direction.y + n.z * direction.z) /
                length;
            if (facing_target < 0.35F)
                faces_target = false;
        }
        if (!faces_target)
            continue;
        const auto from = root(id);
        merged[from] = target;
        chart_size[target] += chart_size[from];
        chart_size[from] = 0;
        if (chart_axis[target] < 0)
            chart_axis[target] = chart_axis[from];
    }

    // Compact ids in order of first use, so chart 0 owns the first triangle.
    std::map<std::uint32_t, std::uint32_t> final_id;
    out.triangle_charts.resize(triangle_count);
    for (std::size_t t = 0; t < triangle_count; ++t) {
        const auto found = final_id.try_emplace(
            root(chart_of[t]), static_cast<std::uint32_t>(final_id.size()));
        out.triangle_charts[t] = found.first->second;
    }
    out.charts = final_id.size();
    std::vector<int> final_axis(out.charts, -1);
    for (const auto &[chart_root, id] : final_id)
        final_axis[id] =
            chart_axis[chart_root] >= 0 ? chart_axis[chart_root] : 4;

    // One vertex per (chart, input vertex): a vertex two charts share is
    // copied, which is exactly the split a seam asks for.
    std::unordered_map<std::uint64_t, std::uint32_t> slots;
    slots.reserve(indices.size());
    std::vector<std::uint32_t> vertex_chart;
    out.vertices.reserve(indices.size());
    out.source.reserve(indices.size());
    out.indices.reserve(indices.size());
    for (std::size_t t = 0; t < triangle_count; ++t) {
        const auto chart = out.triangle_charts[t];
        for (std::size_t k = 0; k < 3; ++k) {
            const auto source = corner(t, k);
            const std::uint64_t key =
                (static_cast<std::uint64_t>(chart) << 32) | source;
            const auto [it, inserted] = slots.try_emplace(
                key, static_cast<std::uint32_t>(out.vertices.size()));
            if (inserted) {
                const auto uv =
                    project_axis(final_axis[chart], vertices[source].position);
                out.vertices.push_back(
                    {vertices[source].position, uv[0], uv[1]});
                out.source.push_back(source);
                vertex_chart.push_back(chart);
            }
            out.indices.push_back(it->second);
        }
    }

    // Stand each chart up (taller than wide becomes wider than tall, by a
    // rotation, never a mirror), then pack once to size the gutter and again
    // to place them, and scale everything by one factor into the unit square.
    const float big = std::numeric_limits<float>::max();
    std::vector<std::array<float, 4>> bounds(out.charts,
                                             {big, big, -big, -big});
    const auto measure = [&] {
        bounds.assign(out.charts, {big, big, -big, -big});
        for (std::size_t i = 0; i < out.vertices.size(); ++i) {
            auto &box = bounds[vertex_chart[i]];
            box[0] = std::min(box[0], out.vertices[i].u);
            box[1] = std::min(box[1], out.vertices[i].v);
            box[2] = std::max(box[2], out.vertices[i].u);
            box[3] = std::max(box[3], out.vertices[i].v);
        }
    };
    measure();
    std::vector<char> upright(out.charts, 0);
    for (std::size_t c = 0; c < out.charts; ++c)
        upright[c] =
            bounds[c][3] - bounds[c][1] > bounds[c][2] - bounds[c][0] ? 1 : 0;
    for (std::size_t i = 0; i < out.vertices.size(); ++i)
        if (upright[vertex_chart[i]] != 0) {
            const float u = out.vertices[i].u, v = out.vertices[i].v;
            out.vertices[i].u = -v;
            out.vertices[i].v = u;
        }
    measure();

    std::vector<ChartBox> boxes(out.charts);
    for (std::size_t c = 0; c < out.charts; ++c)
        boxes[c] = {static_cast<std::uint32_t>(c), bounds[c][2] - bounds[c][0],
                    bounds[c][3] - bounds[c][1], 0.F, 0.F};
    float used_w = 0.F, used_h = 0.F;
    pack_shelves(boxes, 0.F, used_w, used_h);
    const float side = std::max(used_w, used_h);
    const float gutter = side * 0.004F;
    pack_shelves(boxes, gutter, used_w, used_h);
    const float packed = std::max(used_w, used_h);
    std::vector<std::array<float, 2>> placement(out.charts, {0.F, 0.F});
    for (const auto &box : boxes)
        placement[box.chart] = {box.x, box.y};
    if (packed > 0.F) {
        const float scale = 1.F / packed;
        for (std::size_t i = 0; i < out.vertices.size(); ++i) {
            const auto c = vertex_chart[i];
            out.vertices[i].u =
                (out.vertices[i].u - bounds[c][0] + placement[c][0]) * scale;
            out.vertices[i].v =
                (out.vertices[i].v - bounds[c][1] + placement[c][1]) * scale;
        }
    } else {
        // Every chart is a point or a line: there is no area to lay out, so
        // they all sit in the middle rather than dividing by zero.
        for (auto &vertex : out.vertices) {
            vertex.u = 0.5F;
            vertex.v = 0.5F;
        }
    }
    return out;
}

std::uint32_t uv_island_at(std::span<const SeamVertex> vertices,
                           std::span<const std::uint32_t> indices,
                           std::span<const std::uint32_t> triangle_islands,
                           float u, float v) {
    auto found = std::numeric_limits<std::uint32_t>::max();
    for (std::size_t t = 0;
         t * 3 + 2 < indices.size() && t < triangle_islands.size(); ++t) {
        const auto island = triangle_islands[t];
        if (island == std::numeric_limits<std::uint32_t>::max() ||
            island >= found)
            continue;
        const auto ia = indices[t * 3], ib = indices[t * 3 + 1],
                   ic = indices[t * 3 + 2];
        if (ia >= vertices.size() || ib >= vertices.size() ||
            ic >= vertices.size())
            continue;
        const auto &a = vertices[ia];
        const auto &b = vertices[ib];
        const auto &c = vertices[ic];
        const float area = cross2(b.u - a.u, b.v - a.v, c.u - a.u, c.v - a.v);
        if (area == 0.F)
            continue;
        const float sign = area > 0.F ? 1.F : -1.F;
        // Inclusive: a click on a shared edge belongs to a triangle rather
        // than falling between two of them.
        if (cross2(b.u - a.u, b.v - a.v, u - a.u, v - a.v) * sign < 0.F)
            continue;
        if (cross2(c.u - b.u, c.v - b.v, u - b.u, v - b.v) * sign < 0.F)
            continue;
        if (cross2(a.u - c.u, a.v - c.v, u - c.u, v - c.v) * sign < 0.F)
            continue;
        found = island;
    }
    return found;
}

std::array<float, 2>
uv_island_centre(std::span<const SeamVertex> vertices,
                 std::span<const std::uint32_t> indices,
                 std::span<const std::uint32_t> triangle_islands,
                 std::uint32_t island) {
    const float big = std::numeric_limits<float>::max();
    float lo_u = big, lo_v = big, hi_u = -big, hi_v = -big;
    bool any = false;
    double area_sum = 0.0, weighted_u = 0.0, weighted_v = 0.0;
    for (std::size_t t = 0;
         t * 3 + 2 < indices.size() && t < triangle_islands.size(); ++t) {
        if (triangle_islands[t] != island)
            continue;
        const auto ia = indices[t * 3], ib = indices[t * 3 + 1],
                   ic = indices[t * 3 + 2];
        if (ia >= vertices.size() || ib >= vertices.size() ||
            ic >= vertices.size())
            continue;
        for (const auto index : {ia, ib, ic}) {
            const auto &vertex = vertices[index];
            lo_u = std::min(lo_u, vertex.u);
            lo_v = std::min(lo_v, vertex.v);
            hi_u = std::max(hi_u, vertex.u);
            hi_v = std::max(hi_v, vertex.v);
            any = true;
        }
        const auto &a = vertices[ia];
        const auto &b = vertices[ib];
        const auto &c = vertices[ic];
        const double area =
            0.5 * static_cast<double>(
                      cross2(b.u - a.u, b.v - a.v, c.u - a.u, c.v - a.v));
        area_sum += area;
        weighted_u += area * (static_cast<double>(a.u) + b.u + c.u) / 3.0;
        weighted_v += area * (static_cast<double>(a.v) + b.v + c.v) / 3.0;
    }
    if (!any)
        return {0.F, 0.F};
    if (std::abs(area_sum) > 1e-12)
        return {static_cast<float>(weighted_u / area_sum),
                static_cast<float>(weighted_v / area_sum)};
    return {(lo_u + hi_u) * 0.5F, (lo_v + hi_v) * 0.5F};
}

std::size_t apply_uv_island_transform(
    std::span<SeamVertex> vertices, std::span<const std::uint32_t> indices,
    std::span<const std::uint32_t> triangle_islands, std::uint32_t island,
    const UvIslandTransform &transform, std::array<float, 2> centre) {
    if (!std::isfinite(transform.move_u) || !std::isfinite(transform.move_v) ||
        !std::isfinite(transform.turns) || !std::isfinite(transform.scale))
        throw std::invalid_argument("invalid island transform");
    // Each vertex once: two triangles of an island share corners, and turning
    // a corner twice would rotate it twice as far.
    std::vector<char> moving(vertices.size(), 0);
    for (std::size_t t = 0;
         t * 3 + 2 < indices.size() && t < triangle_islands.size(); ++t) {
        if (triangle_islands[t] != island)
            continue;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto index = indices[t * 3 + k];
            if (index < vertices.size())
                moving[index] = 1;
        }
    }
    const float cos_turn = std::cos(transform.turns),
                sin_turn = std::sin(transform.turns);
    std::size_t moved = 0;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        if (moving[i] == 0)
            continue;
        const float du = (vertices[i].u - centre[0]) * transform.scale;
        const float dv = (vertices[i].v - centre[1]) * transform.scale;
        vertices[i].u =
            centre[0] + du * cos_turn - dv * sin_turn + transform.move_u;
        vertices[i].v =
            centre[1] + du * sin_turn + dv * cos_turn + transform.move_v;
        ++moved;
    }
    return moved;
}

UvAtlasGeometry
build_uv_atlas_geometry(std::span<const SeamVertex> vertices,
                        std::span<const std::uint32_t> indices,
                        const UvIslandLayout &layout,
                        std::span<const std::array<Vec3, 2>> marked) {
    UvAtlasGeometry out;
    const auto triangles =
        std::min(indices.size() / 3, layout.triangle_islands.size());
    out.fill.reserve(triangles * 3);
    for (std::size_t t = 0; t < triangles; ++t) {
        const auto island = layout.triangle_islands[t];
        if (island == std::numeric_limits<std::uint32_t>::max())
            continue;
        bool usable = true;
        for (std::size_t k = 0; k < 3 && usable; ++k)
            usable = indices[t * 3 + k] < vertices.size();
        if (!usable)
            continue;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto &vertex = vertices[indices[t * 3 + k]];
            out.fill.push_back(
                {vertex.u, vertex.v, static_cast<float>(island)});
        }
    }
    // Marked seams arrive as 3D position pairs, the way the viewport stores
    // them; a border is "marked" when its own 3D ends are one of those pairs.
    std::unordered_set<std::uint64_t> marked_edges;
    marked_edges.reserve(marked.size() * 2);
    const auto edge_key = [](const PathWeldKey &a, const PathWeldKey &b) {
        const PathWeldHash hash;
        const auto ha = static_cast<std::uint64_t>(hash(a)),
                   hb = static_cast<std::uint64_t>(hash(b));
        // Symmetric in the two ends, so the border and the mark key the same
        // way round.
        return ha ^ hb;
    };
    for (const auto &mark : marked)
        marked_edges.insert(
            edge_key(path_weld_key(mark[0]), path_weld_key(mark[1])));
    out.lines.reserve(layout.edges.size() * 2);
    for (const auto &edge : layout.edges) {
        const bool is_marked = marked_edges.contains(
            edge_key(path_weld_key(edge.p0), path_weld_key(edge.p1)));
        const float kind = is_marked ? 2.F : (edge.seam ? 1.F : 0.F);
        out.lines.push_back({edge.e0[0], edge.e0[1], kind});
        out.lines.push_back({edge.e1[0], edge.e1[1], kind});
    }
    return out;
}
namespace detail {
std::vector<std::uint32_t> weld_points(std::span<const Vec3> vs, float eps) {
    return dcc::weld_points(vs, eps);
}
} // namespace detail

} // namespace dcc
