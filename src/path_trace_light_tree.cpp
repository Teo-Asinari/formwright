// The light tree: building it over the scene's lights and emissive
// triangles, and the importance, descent and probability the integrator
// samples it by. After Conty Estevez & Kulla, "Importance Sampling of Many
// Lights with Adaptive Tree Splitting" (2018), as Cycles uses it, without
// the splitting: one emitter per shading point.

#include "path_trace_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace dcc::trace {
namespace {

float angle_of(Vec3 a, Vec3 b) {
    return std::acos(std::clamp(dot(a, b), -1.F, 1.F));
}

// Rodrigues: `v` turned by `angle` about the unit `axis`.
Vec3 rotate(Vec3 v, Vec3 axis, float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1.F - c));
}

// The smallest cone holding both (Conty Estevez & Kulla, Algorithm 1).
LightCone merge(LightCone a, LightCone b) {
    if (b.theta_o > a.theta_o)
        std::swap(a, b);
    const float theta_d = angle_of(a.axis, b.axis);
    const float theta_e = std::max(a.theta_e, b.theta_e);
    if (std::min(theta_d + b.theta_o, kPi) <= a.theta_o)
        return {a.axis, a.theta_o, theta_e};
    const float theta_o = (a.theta_o + theta_d + b.theta_o) * 0.5F;
    if (theta_o >= kPi)
        return {a.axis, kPi, theta_e};
    const Vec3 turn = cross(a.axis, b.axis);
    if (dot(turn, turn) < 1e-12F)
        return {a.axis, kPi, theta_e};
    return {normalize(rotate(a.axis, normalize(turn), theta_o - a.theta_o)),
            theta_o, theta_e};
}

// The cone's measure of directions, its orientation cost in the SAOH.
float orientation_measure(const LightCone &c) {
    const float theta_w = std::min(c.theta_o + c.theta_e, kPi);
    const float so = std::sin(c.theta_o), co = std::cos(c.theta_o);
    return 2.F * kPi * (1.F - co) +
           kPi * 0.5F *
               (2.F * theta_w * so - std::cos(c.theta_o - 2.F * theta_w) -
                2.F * c.theta_o * so + co);
}

struct Item {
    Vec3 lo, hi, centre;
    LightCone cone;
    float energy{};
    LightTreeEntry entry;
};

struct Bounds {
    Vec3 lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
    LightCone cone;
    float energy{};
    bool empty{true};
    void add(const Item &item) {
        lo = min3(lo, item.lo);
        hi = max3(hi, item.hi);
        cone = empty ? item.cone : merge(cone, item.cone);
        energy += item.energy;
        empty = false;
    }
    void add(const Bounds &b) {
        if (b.empty)
            return;
        lo = min3(lo, b.lo);
        hi = max3(hi, b.hi);
        cone = empty ? b.cone : merge(cone, b.cone);
        energy += b.energy;
        empty = false;
    }
};

// A box's surface area, its sides no thinner than `floor`, so points and
// panels still compare by extent.
float area(const Bounds &b, float floor) {
    const Vec3 d = max3(b.hi - b.lo, Vec3{floor, floor, floor});
    return 2.F * (d.x * d.y + d.y * d.z + d.z * d.x);
}

float cost(const Bounds &b, float floor) {
    return b.empty ? 0.F
                   : b.energy * orientation_measure(b.cone) * area(b, floor);
}

constexpr int kBuckets = 12;

// Where to split items[begin, end): the surface area orientation heuristic
// over buckets along each axis, regularised for long thin boxes as Cycles
// does; the median of the longest axis when no bucket boundary separates
// them. Returns the first index of the right half.
std::size_t split(std::vector<Item> &items, std::size_t begin, std::size_t end,
                  float floor) {
    Vec3 clo{1e30F, 1e30F, 1e30F}, chi{-1e30F, -1e30F, -1e30F};
    Bounds all;
    for (std::size_t i = begin; i < end; ++i) {
        clo = min3(clo, items[i].centre);
        chi = max3(chi, items[i].centre);
        all.add(items[i]);
    }
    const Vec3 extent = chi - clo;
    const float longest = max_component(extent);
    float best = 1e38F;
    int best_axis = -1, best_cut = 0;
    for (int a = 0; a < 3; ++a) {
        const float span = axis(extent, a);
        if (!(span > 0.F))
            continue;
        std::array<Bounds, kBuckets> buckets;
        for (std::size_t i = begin; i < end; ++i) {
            const int b = std::min(
                static_cast<int>((axis(items[i].centre, a) - axis(clo, a)) /
                                 span * kBuckets),
                kBuckets - 1);
            buckets[static_cast<std::size_t>(b)].add(items[i]);
        }
        const float regularise = longest / span;
        for (int cut = 1; cut < kBuckets; ++cut) {
            Bounds left, right;
            for (int b = 0; b < cut; ++b)
                left.add(buckets[static_cast<std::size_t>(b)]);
            for (int b = cut; b < kBuckets; ++b)
                right.add(buckets[static_cast<std::size_t>(b)]);
            if (left.empty || right.empty)
                continue;
            const float c =
                regularise * (cost(left, floor) + cost(right, floor));
            if (c < best) {
                best = c;
                best_axis = a;
                best_cut = cut;
            }
        }
    }
    if (best_axis >= 0) {
        const float span = axis(extent, best_axis);
        const auto mid = std::partition(
            items.begin() + static_cast<std::ptrdiff_t>(begin),
            items.begin() + static_cast<std::ptrdiff_t>(end),
            [&](const Item &item) {
                const int b =
                    std::min(static_cast<int>((axis(item.centre, best_axis) -
                                               axis(clo, best_axis)) /
                                              span * kBuckets),
                             kBuckets - 1);
                return b < best_cut;
            });
        const auto at = static_cast<std::size_t>(mid - items.begin());
        if (at > begin && at < end)
            return at;
    }
    // Coincident centres: halve by count.
    int a = 0;
    if (extent.y > axis(extent, a))
        a = 1;
    if (extent.z > axis(extent, a))
        a = 2;
    const std::size_t mid = begin + (end - begin) / 2;
    std::nth_element(items.begin() + static_cast<std::ptrdiff_t>(begin),
                     items.begin() + static_cast<std::ptrdiff_t>(mid),
                     items.begin() + static_cast<std::ptrdiff_t>(end),
                     [a](const Item &l, const Item &r) {
                         return axis(l.centre, a) < axis(r.centre, a);
                     });
    return mid;
}

Item light_item(const Light &l, std::uint32_t index) {
    Item item;
    item.entry = {index, false};
    if (l.type == PreviewLightType::area) {
        const Vec3 reach{std::abs(l.half_u.x) + std::abs(l.half_v.x),
                         std::abs(l.half_u.y) + std::abs(l.half_v.y),
                         std::abs(l.half_u.z) + std::abs(l.half_v.z)};
        item.lo = l.position - reach;
        item.hi = l.position + reach;
        item.cone = {l.direction, 0.F, kPi * 0.5F};
        item.energy = luminance(l.emitted) * l.area * kPi;
    } else {
        const Vec3 r{l.radius, l.radius, l.radius};
        item.lo = l.position - r;
        item.hi = l.position + r;
        if (l.type == PreviewLightType::spot)
            item.cone = {l.direction, 0.F,
                         std::acos(std::clamp(l.outer_cos, -1.F, 1.F))};
        item.energy = luminance(l.radiance);
    }
    item.centre = (item.lo + item.hi) * 0.5F;
    return item;
}

} // namespace

float light_tree_importance(const LightTreeNode &node,
                            const LightReceiver &r) {
    if (!(node.energy > 0.F))
        return 0.F;
    const Vec3 centre = (node.lo + node.hi) * 0.5F;
    const float radius = length(node.hi - node.lo) * 0.5F;
    const Vec3 to = centre - r.position;
    const float d2 = dot(to, to);
    // Inside the node's sphere nothing bounds the angles.
    if (d2 <= radius * radius)
        return node.energy / std::max(radius * radius, 1e-12F);
    const float d = std::sqrt(d2);
    const Vec3 dir = to * (1.F / d);
    const float theta_u = std::asin(std::min(radius / d, 1.F));
    // At the emitters: the light leaving toward the receiver.
    const float theta = angle_of(node.cone.axis, -dir);
    const float theta_p = std::max(theta - node.cone.theta_o - theta_u, 0.F);
    if (theta_p >= node.cone.theta_e)
        return 0.F;
    if (r.volume)
        return node.energy * std::cos(theta_p) / std::max(d2, 1e-12F);
    // At the receiver: the light arriving within its hemisphere (or either).
    float theta_i = angle_of(r.normal, dir);
    if (r.two_sided)
        theta_i = std::min(theta_i, kPi - theta_i);
    const float theta_ip = std::max(theta_i - theta_u, 0.F);
    if (theta_ip >= kPi * 0.5F)
        return 0.F;
    return node.energy * std::cos(theta_ip) * std::cos(theta_p) /
           std::max(d2, 1e-12F);
}

LightTreeSample sample_light_tree(const LightTree &tree,
                                  const LightReceiver &r, float u) {
    if (tree.nodes.empty())
        return {};
    std::uint32_t n = 0;
    float pmf = 1.F;
    while (!tree.nodes[n].leaf) {
        const std::uint32_t c = tree.nodes[n].child;
        const float a = light_tree_importance(tree.nodes[c], r);
        const float b = light_tree_importance(tree.nodes[c + 1], r);
        if (!(a + b > 0.F))
            return {};
        const float pa = a / (a + b);
        if (u < pa || pa >= 1.F) {
            u = std::min(u / pa, 0x1.fffffeP-1F);
            n = c;
            pmf *= pa;
        } else {
            u = std::min((u - pa) / (1.F - pa), 0x1.fffffeP-1F);
            n = c + 1;
            pmf *= 1.F - pa;
        }
    }
    return {n, pmf};
}

float light_tree_pmf(const LightTree &tree, std::uint32_t leaf,
                     const LightReceiver &r) {
    if (leaf >= tree.nodes.size())
        return 0.F;
    float pmf = 1.F;
    for (std::uint32_t n = leaf; tree.nodes[n].parent != kNoLeaf;) {
        const std::uint32_t parent = tree.nodes[n].parent;
        const std::uint32_t c = tree.nodes[parent].child;
        const std::uint32_t sibling = n == c ? c + 1 : c;
        const float a = light_tree_importance(tree.nodes[n], r);
        const float b = light_tree_importance(tree.nodes[sibling], r);
        if (!(a + b > 0.F))
            return 0.F;
        pmf *= a / (a + b);
        n = parent;
    }
    return pmf;
}

LightTree build_light_tree(const TraceScene &scene,
                           const std::vector<float> &emitter_weights) {
    LightTree tree;
    tree.light_leaf.assign(scene.lights.size(), kNoLeaf);
    tree.emitter_leaf.assign(scene.emitters.size(), kNoLeaf);
    std::vector<Item> items;
    for (std::uint32_t i = 0; i < scene.lights.size(); ++i) {
        const Light &l = scene.lights[i];
        if (l.type == PreviewLightType::directional)
            continue;
        Item item = light_item(l, i);
        if (item.energy > 0.F && std::isfinite(item.energy))
            items.push_back(item);
    }
    for (std::uint32_t k = 0; k < scene.emitters.size(); ++k) {
        const auto &g = scene.bvh.triangles[scene.emitters[k]];
        Item item;
        item.entry = {k, true};
        const Vec3 v1 = g.v0 + g.e1, v2 = g.v0 + g.e2;
        item.lo = min3(g.v0, min3(v1, v2));
        item.hi = max3(g.v0, max3(v1, v2));
        item.centre = (g.v0 + v1 + v2) * (1.F / 3.F);
        // Sampled from both faces the normals bound no direction; from one,
        // its normal is the cone's axis, as an area light's.
        const std::uint8_t faces = k < scene.emitter_sides.size()
                                       ? scene.emitter_sides[k]
                                       : kEmitFront | kEmitBack;
        const Vec3 n = normalize(cross(g.e1, g.e2));
        item.cone =
            faces == (kEmitFront | kEmitBack)
                ? LightCone{n, kPi, kPi * 0.5F}
                : LightCone{faces == kEmitBack ? -n : n, 0.F, kPi * 0.5F};
        // A Lambertian emitter's power: pi L A per sampled face (the weight
        // counts the faces).
        item.energy = emitter_weights[k] * kPi;
        items.push_back(item);
    }
    if (items.empty())
        return tree;
    Bounds whole;
    for (const auto &item : items)
        whole.add(item);
    const float floor =
        std::max(max_component(whole.hi - whole.lo) * 1e-3F, 1e-6F);
    tree.nodes.reserve(items.size() * 2);
    tree.nodes.emplace_back();
    struct Task {
        std::uint32_t node;
        std::size_t begin, end;
    };
    std::vector<Task> tasks{{0, 0, items.size()}};
    while (!tasks.empty()) {
        const Task t = tasks.back();
        tasks.pop_back();
        Bounds b;
        for (std::size_t i = t.begin; i < t.end; ++i)
            b.add(items[i]);
        LightTreeNode &node = tree.nodes[t.node];
        node.lo = b.lo;
        node.hi = b.hi;
        node.cone = b.cone;
        node.energy = b.energy;
        if (t.end - t.begin == 1) {
            node.leaf = true;
            node.child = static_cast<std::uint32_t>(tree.entries.size());
            const LightTreeEntry e = items[t.begin].entry;
            tree.entries.push_back(e);
            (e.triangle ? tree.emitter_leaf : tree.light_leaf)[e.index] =
                t.node;
            continue;
        }
        const std::size_t mid = split(items, t.begin, t.end, floor);
        const auto first = static_cast<std::uint32_t>(tree.nodes.size());
        tree.nodes[t.node].child = first;
        tree.nodes.emplace_back();
        tree.nodes.emplace_back();
        tree.nodes[first].parent = t.node;
        tree.nodes[first + 1].parent = t.node;
        tasks.push_back({first, t.begin, mid});
        tasks.push_back({first + 1, mid, t.end});
    }
    return tree;
}

} // namespace dcc::trace
