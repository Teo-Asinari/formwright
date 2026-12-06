// Bounding volume hierarchy for the path tracer: binned SAH build and a
// stack traversal with near-child-first ordering.

#include "parallel_for.hpp"
#include "path_trace_internal.hpp"

#include <numeric>

namespace dcc::trace {
namespace {

constexpr std::uint32_t kBins = 16;
constexpr std::uint32_t kLeafSize = 4;
constexpr std::size_t kStackSize = 64;

struct Box {
    Vec3 lo{1e30F, 1e30F, 1e30F};
    Vec3 hi{-1e30F, -1e30F, -1e30F};
    void grow(Vec3 p) {
        lo = min3(lo, p);
        hi = max3(hi, p);
    }
    void grow(const Box &b) {
        lo = min3(lo, b.lo);
        hi = max3(hi, b.hi);
    }
    [[nodiscard]] float area() const {
        const Vec3 d = hi - lo;
        if (d.x < 0.F)
            return 0.F;
        return 2.F * (d.x * d.y + d.y * d.z + d.z * d.x);
    }
};

struct Primitive {
    Box box;
    Vec3 centroid;
};

struct Split {
    int axis{-1};
    float position{};
    float cost{1e30F};
};

struct BuildState {
    std::vector<Primitive> prims;
    std::vector<std::uint32_t> order;
};

// Nodes above this many primitives bin in parallel; subtrees at or below
// the task size are built whole on one thread each.
constexpr std::uint32_t kParallelNode = 1U << 16U;
constexpr std::size_t kChunk = 1U << 14U;

Primitive make_primitive(const TriangleGeometry &tri) {
    Primitive p;
    p.box.grow(tri.v0);
    p.box.grow(tri.v0 + tri.e1);
    p.box.grow(tri.v0 + tri.e2);
    p.centroid = (p.box.lo + p.box.hi) * 0.5F;
    return p;
}

std::uint32_t bin_of(float c, float lo, float scale) {
    const auto b = static_cast<std::int64_t>((c - lo) * scale);
    return static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(b, 0, kBins - 1));
}

// A node's bounds and its primitives' centroid bounds, in one pass.
struct Extent {
    Box box, centroids;
    void grow(const Extent &e) {
        box.grow(e.box);
        centroids.grow(e.centroids);
    }
};

Extent extent_of(const BuildState &s, std::uint32_t first,
                 std::uint32_t count) {
    const auto range = [&](std::size_t lo, std::size_t hi) {
        Extent e;
        for (std::size_t i = lo; i < hi; ++i) {
            const auto &p = s.prims[s.order[first + i]];
            e.box.grow(p.box);
            e.centroids.grow(p.centroid);
        }
        return e;
    };
    if (count <= kParallelNode)
        return range(0, count);
    const std::size_t chunks = (count + kChunk - 1) / kChunk;
    std::vector<Extent> parts(chunks);
    detail::parallel_for(chunks, 1, [&](std::size_t lo, std::size_t hi) {
        for (std::size_t c = lo; c < hi; ++c)
            parts[c] = range(c * kChunk,
                             std::min<std::size_t>((c + 1) * kChunk, count));
    });
    Extent out;
    for (const auto &part : parts)
        out.grow(part);
    return out;
}

struct Bins {
    std::array<std::array<Box, kBins>, 3> boxes{};
    std::array<std::array<std::uint32_t, kBins>, 3> counts{};
    void add(const Bins &o) {
        for (std::size_t a = 0; a < 3; ++a)
            for (std::size_t b = 0; b < kBins; ++b) {
                boxes[a][b].grow(o.boxes[a][b]);
                counts[a][b] += o.counts[a][b];
            }
    }
};

Split find_split(const BuildState &s, const BvhNode &node,
                 const Box &centroids) {
    std::array<float, 3> lo{}, scale{};
    for (int a = 0; a < 3; ++a) {
        const auto k = static_cast<std::size_t>(a);
        lo[k] = axis(centroids.lo, a);
        const float extent = axis(centroids.hi, a) - lo[k];
        scale[k] = extent > 0.F ? static_cast<float>(kBins) / extent : 0.F;
    }
    const auto range = [&](std::size_t from, std::size_t to) {
        Bins bins;
        for (std::size_t i = from; i < to; ++i) {
            const auto &p = s.prims[s.order[node.first + i]];
            for (int a = 0; a < 3; ++a) {
                const auto k = static_cast<std::size_t>(a);
                const auto b = bin_of(axis(p.centroid, a), lo[k], scale[k]);
                bins.boxes[k][b].grow(p.box);
                ++bins.counts[k][b];
            }
        }
        return bins;
    };
    Bins bins;
    if (node.count <= kParallelNode) {
        bins = range(0, node.count);
    } else {
        const std::size_t chunks = (node.count + kChunk - 1) / kChunk;
        std::vector<Bins> parts(chunks);
        detail::parallel_for(chunks, 1, [&](std::size_t a, std::size_t b) {
            for (std::size_t c = a; c < b; ++c)
                parts[c] =
                    range(c * kChunk,
                          std::min<std::size_t>((c + 1) * kChunk, node.count));
        });
        for (const auto &part : parts)
            bins.add(part);
    }
    Split best;
    for (int a = 0; a < 3; ++a) {
        const auto k = static_cast<std::size_t>(a);
        if (scale[k] <= 0.F)
            continue;
        std::array<float, kBins> right_cost{};
        Box right;
        std::uint32_t right_count = 0;
        for (std::uint32_t b = kBins - 1; b > 0; --b) {
            right.grow(bins.boxes[k][b]);
            right_count += bins.counts[k][b];
            right_cost[b] = right.area() * static_cast<float>(right_count);
        }
        Box left;
        std::uint32_t left_count = 0;
        for (std::uint32_t b = 0; b + 1 < kBins; ++b) {
            left.grow(bins.boxes[k][b]);
            left_count += bins.counts[k][b];
            const float cost = left.area() * static_cast<float>(left_count) +
                               right_cost[b + 1];
            if (left_count > 0 && left_count < node.count && cost < best.cost)
                best = {a, lo[k] + static_cast<float>(b + 1) / scale[k], cost};
        }
    }
    return best;
}

// Fits the node and partitions its range; returns the left count, 0 if no
// split is worth making.
std::uint32_t split_node(BuildState &s, BvhNode &node) {
    const Extent e = extent_of(s, node.first, node.count);
    node.lo = e.box.lo;
    node.hi = e.box.hi;
    if (node.count <= kLeafSize)
        return 0;
    const Split split = find_split(s, node, e.centroids);
    const float leaf_cost = e.box.area() * static_cast<float>(node.count);
    if (split.axis < 0 || split.cost >= leaf_cost)
        return 0;
    const auto begin = s.order.begin() + node.first;
    const auto middle =
        std::partition(begin, begin + node.count, [&](std::uint32_t i) {
            return axis(s.prims[i].centroid, split.axis) < split.position;
        });
    const auto left = static_cast<std::uint32_t>(middle - begin);
    return left == 0 || left == node.count ? 0 : left;
}

// Builds the subtree rooted at nodes[root]. Nodes whose range is at most
// `defer` primitives are left unsplit and listed in `deferred` instead.
void build_nodes(BuildState &s, std::vector<BvhNode> &nodes,
                 std::uint32_t root, std::uint32_t defer,
                 std::vector<std::uint32_t> *deferred) {
    std::vector<std::uint32_t> pending{root};
    while (!pending.empty()) {
        const auto index = pending.back();
        pending.pop_back();
        if (deferred && nodes[index].count <= defer) {
            deferred->push_back(index);
            continue;
        }
        BvhNode node = nodes[index];
        const std::uint32_t left_count = split_node(s, node);
        nodes[index] = node;
        if (left_count == 0)
            continue;
        const auto left = static_cast<std::uint32_t>(nodes.size());
        nodes.push_back({{}, {}, node.first, left_count});
        nodes.push_back(
            {{}, {}, node.first + left_count, node.count - left_count});
        nodes[index].first = left;
        nodes[index].count = 0;
        pending.push_back(left);
        pending.push_back(left + 1);
    }
}

// The top of the tree is split here, with parallel binning; the subtrees
// below are then built concurrently into their own node lists and spliced
// in. Every subtree owns a disjoint span of `order`, so the partitions do
// not interfere.
std::vector<BvhNode> build_tree(BuildState &s, std::uint32_t count) {
    std::vector<BvhNode> nodes;
    nodes.reserve(count * 2 / kLeafSize + 1);
    nodes.push_back({{}, {}, 0, count});
    const std::uint32_t defer = std::max<std::uint32_t>(4096U, count / 256U);
    std::vector<std::uint32_t> tasks;
    build_nodes(s, nodes, 0, defer, &tasks);
    std::vector<std::vector<BvhNode>> subtrees(tasks.size());
    detail::parallel_for(tasks.size(), 1, [&](std::size_t lo, std::size_t hi) {
        for (std::size_t t = lo; t < hi; ++t) {
            auto &local = subtrees[t];
            local.push_back(nodes[tasks[t]]);
            build_nodes(s, local, 0, 0, nullptr);
        }
    });
    // Local node i > 0 lands at base + i - 1; the local root replaces the
    // placeholder it grew from.
    for (std::size_t t = 0; t < tasks.size(); ++t) {
        const auto &local = subtrees[t];
        const auto base = static_cast<std::uint32_t>(nodes.size());
        const auto place = [&](BvhNode n) {
            if (n.count == 0)
                n.first = base + n.first - 1;
            return n;
        };
        nodes[tasks[t]] = place(local[0]);
        for (std::size_t i = 1; i < local.size(); ++i)
            nodes.push_back(place(local[i]));
    }
    return nodes;
}

bool box_hit(const BvhNode &n, Vec3 origin, Vec3 inv, float t_max,
             float &t_enter) {
    const float tx0 = (n.lo.x - origin.x) * inv.x;
    const float tx1 = (n.hi.x - origin.x) * inv.x;
    const float ty0 = (n.lo.y - origin.y) * inv.y;
    const float ty1 = (n.hi.y - origin.y) * inv.y;
    const float tz0 = (n.lo.z - origin.z) * inv.z;
    const float tz1 = (n.hi.z - origin.z) * inv.z;
    const float t0 = std::max(
        {std::min(tx0, tx1), std::min(ty0, ty1), std::min(tz0, tz1), 0.F});
    const float t1 = std::min(
        {std::max(tx0, tx1), std::max(ty0, ty1), std::max(tz0, tz1), t_max});
    t_enter = t0;
    return t0 <= t1;
}

// Moller-Trumbore, two-sided.
bool triangle_hit(const TriangleGeometry &tri, const Ray &ray, Hit &hit) {
    const Vec3 p = cross(ray.dir, tri.e2);
    const float det = dot(tri.e1, p);
    if (std::abs(det) < 1e-12F)
        return false;
    const float inv = 1.F / det;
    const Vec3 s = ray.origin - tri.v0;
    const float u = dot(s, p) * inv;
    if (u < 0.F || u > 1.F)
        return false;
    const Vec3 q = cross(s, tri.e1);
    const float v = dot(ray.dir, q) * inv;
    if (v < 0.F || u + v > 1.F)
        return false;
    const float t = dot(tri.e2, q) * inv;
    if (t <= 0.F || t >= hit.t)
        return false;
    hit.t = t;
    hit.u = u;
    hit.v = v;
    return true;
}

Vec3 inverse_direction(Vec3 d) {
    const auto inv = [](float x) {
        return 1.F / (std::abs(x) > 1e-20F ? x : std::copysign(1e-20F, x));
    };
    return {inv(d.x), inv(d.y), inv(d.z)};
}

bool leaf_hit(const Bvh &bvh, const BvhNode &node, const Ray &ray, Hit &hit,
              bool any, std::span<const TriangleShading> shading,
              std::uint32_t hidden) {
    bool found = false;
    for (std::uint32_t i = 0; i < node.count; ++i) {
        if (hidden != 0 && (shading[node.first + i].visibility & hidden) != 0)
            continue;
        if (!triangle_hit(bvh.triangles[node.first + i], ray, hit))
            continue;
        hit.triangle = node.first + i;
        found = true;
        if (any)
            return true;
    }
    return found;
}

// Shared traversal: closest hit, or the first hit when `any` is set.
bool traverse(const Bvh &bvh, const Ray &ray, Hit &hit, bool any,
              std::span<const TriangleShading> shading, std::uint32_t hidden) {
    if (bvh.nodes.empty())
        return false;
    const Vec3 inv = inverse_direction(ray.dir);
    std::array<std::uint32_t, kStackSize> stack{};
    std::size_t top = 0;
    stack[top++] = 0;
    bool found = false;
    while (top > 0) {
        const BvhNode &node = bvh.nodes[stack[--top]];
        float t_enter = 0.F;
        if (!box_hit(node, ray.origin, inv, hit.t, t_enter))
            continue;
        if (node.count > 0) {
            found =
                leaf_hit(bvh, node, ray, hit, any, shading, hidden) || found;
            if (found && any)
                return true;
            continue;
        }
        float near_t = 0.F, far_t = 0.F;
        const auto a = node.first, b = node.first + 1;
        const bool hit_a =
            box_hit(bvh.nodes[a], ray.origin, inv, hit.t, near_t);
        const bool hit_b =
            box_hit(bvh.nodes[b], ray.origin, inv, hit.t, far_t);
        const bool a_first = !hit_b || (hit_a && near_t <= far_t);
        if (top + 2 > kStackSize)
            continue;
        if (hit_a || hit_b) {
            if (hit_a && hit_b)
                stack[top++] = a_first ? b : a;
            stack[top++] = a_first ? a : b;
        }
    }
    return found;
}

} // namespace

Bvh build_bvh(std::vector<TriangleGeometry> triangles,
              std::vector<TriangleShading> &shading) {
    Bvh bvh;
    if (triangles.empty())
        return bvh;
    BuildState s;
    s.prims.resize(triangles.size());
    detail::parallel_for(triangles.size(), kChunk,
                         [&](std::size_t lo, std::size_t hi) {
                             for (std::size_t i = lo; i < hi; ++i)
                                 s.prims[i] = make_primitive(triangles[i]);
                         });
    s.order.resize(triangles.size());
    std::iota(s.order.begin(), s.order.end(), 0U);
    bvh.nodes = build_tree(s, static_cast<std::uint32_t>(triangles.size()));
    bvh.triangles.resize(triangles.size());
    std::vector<TriangleShading> ordered(shading.size());
    detail::parallel_for(s.order.size(), kChunk,
                         [&](std::size_t lo, std::size_t hi) {
                             for (std::size_t i = lo; i < hi; ++i) {
                                 bvh.triangles[i] = triangles[s.order[i]];
                                 ordered[i] = shading[s.order[i]];
                             }
                         });
    shading = std::move(ordered);
    return bvh;
}

Hit intersect(const Bvh &bvh, const Ray &ray,
              std::span<const TriangleShading> shading, std::uint32_t hidden) {
    Hit hit;
    hit.t = ray.t_max;
    if (!traverse(bvh, ray, hit, false, shading, hidden))
        hit.triangle = UINT32_MAX;
    return hit;
}

bool occluded(const Bvh &bvh, const Ray &ray,
              std::span<const TriangleShading> shading, std::uint32_t hidden) {
    Hit hit;
    hit.t = ray.t_max;
    return traverse(bvh, ray, hit, true, shading, hidden);
}

} // namespace dcc::trace
