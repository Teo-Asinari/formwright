#include "dcc/surface_mesh.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace dcc {
namespace {

constexpr std::uint32_t kNone = SurfaceMesh::npos;
// Corner arithmetic: the corner after and before `c` in its own triangle.
std::uint32_t nxt(std::uint32_t c) { return c % 3U == 2U ? c - 2U : c + 1U; }
std::uint32_t prv(std::uint32_t c) { return c % 3U == 0U ? c + 2U : c - 1U; }

Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
float length2(Vec3 a) { return dot(a, a); }
Vec3 unit(Vec3 a) {
    const float l = std::sqrt(length2(a));
    return l > 0.0F ? mul(a, 1.0F / l) : Vec3{};
}
Vec3 midpoint(Vec3 a, Vec3 b) {
    return {0.5F * (a.x + b.x), 0.5F * (a.y + b.y), 0.5F * (a.z + b.z)};
}
Vec3 vmin(Vec3 a, Vec3 b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}
Vec3 vmax(Vec3 a, Vec3 b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}
float axis_of(Vec3 p, int axis) {
    return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
}
bool overlaps(Vec3 alo, Vec3 ahi, Vec3 blo, Vec3 bhi) {
    return alo.x <= bhi.x && ahi.x >= blo.x && alo.y <= bhi.y &&
           ahi.y >= blo.y && alo.z <= bhi.z && ahi.z >= blo.z;
}
// The largest cosine among a triangle's three angles: its smallest angle is
// acos of this. Degenerate triangles report 1.
float max_cos(Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = sub(b, a), ac = sub(c, a), bc = sub(c, b);
    const float lab = std::sqrt(length2(ab)), lac = std::sqrt(length2(ac)),
                lbc = std::sqrt(length2(bc));
    if (!(lab > 0.0F) || !(lac > 0.0F) || !(lbc > 0.0F))
        return 1.0F;
    const float ca = dot(ab, ac) / (lab * lac);
    const float cb = -dot(ab, bc) / (lab * lbc);
    const float cc = dot(ac, bc) / (lac * lbc);
    return std::max({ca, cb, cc});
}
const float kCosFloor =
    std::cos(kSurfaceMinAngleDeg * std::numbers::pi_v<float> / 180.0F);
// What an operation may not go below: a tenth of a degree over the floor, so
// rounding between the check and quality() never lands a triangle under it.
const float kCosGuard = std::cos((kSurfaceMinAngleDeg + 0.1F) *
                                 std::numbers::pi_v<float> / 180.0F);

// Slab test; returns the entry distance or +inf.
float ray_box(Vec3 o, Vec3 inv, Vec3 lo, Vec3 hi, float best) {
    float t0 = 0.0F, t1 = best;
    for (int axis = 0; axis < 3; ++axis) {
        const float oa = axis_of(o, axis), ia = axis_of(inv, axis);
        float a = (axis_of(lo, axis) - oa) * ia,
              b = (axis_of(hi, axis) - oa) * ia;
        if (a > b)
            std::swap(a, b);
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1)
            return std::numeric_limits<float>::infinity();
    }
    return t0;
}
// Moller-Trumbore, both faces. Returns the distance, or +inf.
float ray_triangle(Vec3 o, Vec3 d, Vec3 a, Vec3 b, Vec3 c, float &u,
                   float &v) {
    const Vec3 e1 = sub(b, a), e2 = sub(c, a);
    const Vec3 p = cross(d, e2);
    const float det = dot(e1, p);
    if (std::abs(det) < 1e-20F)
        return std::numeric_limits<float>::infinity();
    const float inv = 1.0F / det;
    const Vec3 s = sub(o, a);
    u = dot(s, p) * inv;
    if (u < 0.0F || u > 1.0F)
        return std::numeric_limits<float>::infinity();
    const Vec3 q = cross(s, e1);
    v = dot(d, q) * inv;
    if (v < 0.0F || u + v > 1.0F)
        return std::numeric_limits<float>::infinity();
    const float t = dot(e2, q) * inv;
    return t >= 0.0F ? t : std::numeric_limits<float>::infinity();
}

std::uint64_t fnv(std::uint64_t h, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        h ^= (value >> (8 * i)) & 0xFFU;
        h *= 1099511628211ULL;
    }
    return h;
}
std::uint32_t bits(float f) { return std::bit_cast<std::uint32_t>(f); }

// Scratch for the constant member functions that walk vertex rings.
thread_local std::vector<std::uint32_t> t_ring_a, t_ring_b, t_ring_c;
} // namespace

// --- traversal --------------------------------------------------------------

template <class F>
bool SurfaceMesh::for_each_corner(std::uint32_t v, F &&f) const {
    const std::uint32_t start = vcorner_[v];
    if (start == kNone)
        return true;
    std::uint32_t c = start;
    bool boundary = false;
    std::size_t guard = 0;
    // One way round: across the edge (v, next) the neighbour's corner at v is
    // the one before the corner facing that edge.
    do {
        f(c);
        const std::uint32_t o = O_[prv(c)];
        if (o == kNone) {
            boundary = true;
            break;
        }
        c = prv(o);
        if (++guard > 1U << 16U)
            throw std::logic_error("surface mesh fan does not close");
    } while (c != start);
    if (boundary) {
        c = start;
        for (;;) {
            const std::uint32_t o = O_[nxt(c)];
            if (o == kNone)
                break;
            c = nxt(o);
            f(c);
            if (++guard > 1U << 16U)
                throw std::logic_error("surface mesh fan does not close");
        }
    }
    return !boundary;
}

void SurfaceMesh::ring(std::uint32_t v,
                       std::vector<std::uint32_t> &out) const {
    out.clear();
    const auto push = [&](std::uint32_t w) {
        if (std::find(out.begin(), out.end(), w) == out.end())
            out.push_back(w);
    };
    for_each_corner(v, [&](std::uint32_t c) {
        push(V_[nxt(c)]);
        push(V_[prv(c)]);
    });
}
void SurfaceMesh::triangles_around(std::uint32_t v,
                                   std::vector<std::uint32_t> &out) const {
    out.clear();
    for_each_corner(v, [&](std::uint32_t c) { out.push_back(c / 3); });
}
std::uint32_t SurfaceMesh::valence(std::uint32_t v) const {
    ring(v, t_ring_c);
    return static_cast<std::uint32_t>(t_ring_c.size());
}
bool SurfaceMesh::on_boundary(std::uint32_t v) const {
    return !for_each_corner(v, [](std::uint32_t) {});
}
std::uint32_t SurfaceMesh::find_edge(std::uint32_t a, std::uint32_t b) const {
    if (!vertex_alive(a) || !vertex_alive(b))
        return kNone;
    std::uint32_t found = kNone;
    for_each_corner(a, [&](std::uint32_t c) {
        if (found != kNone)
            return;
        if (V_[nxt(c)] == b)
            found = prv(c); // edge (a, b) faces the corner before a
        else if (V_[prv(c)] == b)
            found = nxt(c); // edge (b, a) faces the corner after a
    });
    return found;
}
Vec3 SurfaceMesh::face_normal(std::uint32_t t) const noexcept {
    const Vec3 a = pos_[V_[3 * t]], b = pos_[V_[3 * t + 1]],
               c = pos_[V_[3 * t + 2]];
    return unit(cross(sub(b, a), sub(c, a)));
}
float SurfaceMesh::triangle_min_cos(Vec3 a, Vec3 b, Vec3 c) const {
    return max_cos(a, b, c);
}
Vec3 SurfaceMesh::original_position(std::uint32_t v) const noexcept {
    // A vertex the edit created has no "before": its record is the dead slot
    // it took, whose position is whatever that slot last held.
    if (recording_ && vtouch_[v] == epoch_)
        if (const auto &s = edit_.vert_before[vslot_[v]]; s.alive)
            return s.position;
    return pos_[v];
}

std::optional<std::pair<Vec3, Vec3>> SurfaceMesh::bounds() const {
    if (root_ == kNone)
        return std::nullopt;
    return std::pair{nodes_[root_].lo, nodes_[root_].hi};
}

// --- construction
// -------------------------------------------------------------

SurfaceMesh SurfaceMesh::from_mesh(const Mesh &mesh,
                                   const SurfaceRegions *regions) {
    SurfaceMesh surface;
    const auto remap = surface.weld_input_vertices(mesh);
    const auto source = surface.add_input_triangles(mesh, remap);
    surface.pair_input_edges();
    surface.split_input_fans();
    surface.finish_input_mesh();
    if (regions != nullptr && !regions->empty()) {
        // Triangle ids are the order add_input_triangles kept them in.
        for (std::uint32_t t = 0;
             t < static_cast<std::uint32_t>(source.size()); ++t) {
            const auto from = source[t];
            if (from < regions->face_sets.size())
                surface.tface_[t] =
                    std::min(regions->face_sets[from], kSurfaceFaceSetMax);
            if (from < regions->hidden.size() && regions->hidden[from] != 0U) {
                surface.thidden_[t] = 1;
                ++surface.hidden_tris_;
            }
            if (from < regions->hand.size() && regions->hand[from] != 0U) {
                surface.thand_[t] = 1;
                ++surface.hand_tris_;
            }
        }
        surface.rebuilt_ = true;
    }
    return surface;
}

SurfaceRegions SurfaceMesh::regions() const {
    SurfaceRegions out;
    bool any_set = false, any_hidden = false;
    const bool any_hand = hand_tris_ != 0;
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(talive_.size());
         ++t)
        if (talive_[t] != 0U) {
            any_set |= tface_[t] != 0U;
            any_hidden |= thidden_[t] != 0U;
        }
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(talive_.size());
         ++t) {
        if (talive_[t] == 0U)
            continue;
        if (any_set)
            out.face_sets.push_back(tface_[t]);
        if (any_hidden)
            out.hidden.push_back(thidden_[t]);
        if (any_hand)
            out.hand.push_back(thand_[t]);
    }
    return out;
}

std::vector<std::uint32_t> SurfaceMesh::weld_input_vertices(const Mesh &mesh) {
    // Weld by exact position. Both extraction and importers repeat a shared
    // position bit for bit wherever normals or UVs split a vertex.
    struct Key {
        std::uint32_t x{}, y{}, z{};
        bool operator==(const Key &) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key &k) const noexcept {
            std::uint64_t h = 1469598103934665603ULL;
            h = fnv(h, k.x);
            h = fnv(h, k.y);
            h = fnv(h, k.z);
            return static_cast<std::size_t>(h);
        }
    };
    std::unordered_map<Key, std::uint32_t, KeyHash> weld;
    weld.reserve(mesh.vertices.size());
    std::vector<std::uint32_t> remap(mesh.vertices.size(), kNone);
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        Vec3 p = mesh.vertices[i].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            continue;
        p = {p.x == 0.0F ? 0.0F : p.x, p.y == 0.0F ? 0.0F : p.y,
             p.z == 0.0F ? 0.0F : p.z};
        const auto [it, inserted] =
            weld.emplace(Key{bits(p.x), bits(p.y), bits(p.z)},
                         static_cast<std::uint32_t>(pos_.size()));
        if (inserted)
            pos_.push_back(p);
        remap[i] = it->second;
    }
    return remap;
}

std::vector<std::uint32_t>
SurfaceMesh::add_input_triangles(const Mesh &mesh,
                                 std::span<const std::uint32_t> remap) {
    std::vector<std::uint32_t> source;
    // Triangles: no repeated corner, no zero area, no duplicate of one already
    // kept.
    struct TriHash {
        std::size_t
        operator()(const std::array<std::uint32_t, 3> &t) const noexcept {
            std::uint64_t h = 1469598103934665603ULL;
            for (const auto v : t)
                h = fnv(h, v);
            return static_cast<std::size_t>(h);
        }
    };
    std::unordered_set<std::array<std::uint32_t, 3>, TriHash> seen;
    seen.reserve(mesh.indices.size() / 3);
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto ia = mesh.indices[i], ib = mesh.indices[i + 1],
                   ic = mesh.indices[i + 2];
        if (ia >= remap.size() || ib >= remap.size() || ic >= remap.size())
            continue;
        const std::uint32_t a = remap[ia], b = remap[ib], c = remap[ic];
        if (a == kNone || b == kNone || c == kNone || a == b || b == c ||
            a == c)
            continue;
        if (!(length2(cross(sub(pos_[b], pos_[a]), sub(pos_[c], pos_[a]))) >
              0.0F))
            continue;
        std::array<std::uint32_t, 3> key{a, b, c};
        std::sort(key.begin(), key.end());
        if (!seen.insert(key).second)
            continue;
        V_.insert(V_.end(), {a, b, c});
        source.push_back(static_cast<std::uint32_t>(i / 3));
    }
    return source;
}

void SurfaceMesh::pair_input_edges() {
    O_.assign(V_.size(), kNone);
    // Pair corners across edges. An edge used once in each direction is an
    // ordinary manifold edge; anything else -- three or more triangles, or two
    // that disagree on orientation -- is cut open, and the vertex pass below
    // separates what the cut leaves pinched together.
    struct HalfEdge {
        std::uint32_t lo, hi, corner;
        bool forward;
    };
    std::vector<HalfEdge> halves;
    halves.reserve(V_.size());
    for (std::uint32_t c = 0; c < static_cast<std::uint32_t>(V_.size()); ++c) {
        const std::uint32_t a = V_[nxt(c)], b = V_[prv(c)];
        halves.push_back({std::min(a, b), std::max(a, b), c, a < b});
    }
    std::sort(halves.begin(), halves.end(),
              [](const HalfEdge &l, const HalfEdge &r) {
                  return std::tie(l.lo, l.hi, l.corner) <
                         std::tie(r.lo, r.hi, r.corner);
              });
    for (std::size_t i = 0; i < halves.size();) {
        std::size_t j = i;
        while (j < halves.size() && halves[j].lo == halves[i].lo &&
               halves[j].hi == halves[i].hi)
            ++j;
        if (j - i == 2 && halves[i].forward != halves[i + 1].forward) {
            O_[halves[i].corner] = halves[i + 1].corner;
            O_[halves[i + 1].corner] = halves[i].corner;
        }
        i = j;
    }
}

void SurfaceMesh::split_input_fans() {
    // One vertex per fan. Corners of each vertex in id order; each unvisited
    // corner starts a fan, and every fan after the first gets its own vertex.
    const auto verts = static_cast<std::uint32_t>(pos_.size());
    std::vector<std::uint32_t> first(verts + 1U, 0U);
    for (const auto v : V_)
        ++first[v + 1U];
    for (std::uint32_t v = 0; v < verts; ++v)
        first[v + 1U] += first[v];
    std::vector<std::uint32_t> corners(V_.size());
    {
        auto fill = first;
        for (std::uint32_t c = 0; c < static_cast<std::uint32_t>(V_.size());
             ++c)
            corners[fill[V_[c]]++] = c;
    }
    vcorner_.assign(verts, kNone);
    std::vector<std::uint8_t> visited(V_.size(), 0);
    std::vector<std::uint32_t> fan;
    for (std::uint32_t v = 0; v < verts; ++v) {
        bool first_fan = true;
        for (std::uint32_t i = first[v]; i < first[v + 1U]; ++i) {
            const std::uint32_t start = corners[i];
            if (visited[start] != 0U)
                continue;
            fan.clear();
            std::uint32_t c = start;
            bool boundary = false;
            do {
                fan.push_back(c);
                visited[c] = 1;
                const std::uint32_t o = O_[prv(c)];
                if (o == kNone) {
                    boundary = true;
                    break;
                }
                c = prv(o);
            } while (c != start && visited[c] == 0U);
            if (boundary) {
                c = start;
                for (;;) {
                    const std::uint32_t o = O_[nxt(c)];
                    if (o == kNone)
                        break;
                    c = nxt(o);
                    if (visited[c] != 0U)
                        break;
                    fan.push_back(c);
                    visited[c] = 1;
                }
            }
            std::uint32_t owner = v;
            if (!first_fan) {
                owner = static_cast<std::uint32_t>(pos_.size());
                const Vec3 position = pos_[v];
                pos_.push_back(position);
                vcorner_.push_back(kNone);
            }
            for (const auto k : fan)
                V_[k] = owner;
            vcorner_[owner] = start;
            first_fan = false;
        }
    }
}

void SurfaceMesh::finish_input_mesh() {
    const std::size_t tris = V_.size() / 3;
    nrm_.assign(pos_.size(), Vec3{});
    mask_.assign(pos_.size(), 0.0F);
    pose_weight_.assign(pos_.size(), 0.0F);
    valive_.assign(pos_.size(), 0);
    for (std::size_t v = 0; v < pos_.size(); ++v) {
        if (vcorner_[v] != kNone) {
            valive_[v] = 1;
            ++live_verts_;
        } else
            free_verts_.push_back(static_cast<std::uint32_t>(v));
    }
    // Unreferenced positions are dead slots from the start; hand them out
    // last.
    std::reverse(free_verts_.begin(), free_verts_.end());
    talive_.assign(tris, 1);
    live_tris_ = tris;
    tleaf_.assign(tris, 0);
    tslot_.assign(tris, 0);
    tface_.assign(tris, 0);
    thidden_.assign(tris, 0);
    hidden_tris_ = 0;
    thand_.assign(tris, 0);
    hand_tris_ = 0;
    ttouch_.assign(tris, 0);
    tpast_.assign(tris, 0);
    vtouch_.assign(pos_.size(), 0);
    vslot_.assign(pos_.size(), 0);
    vert_normal_flag_.assign(pos_.size(), 0);
    build_leaves();
    std::vector<std::uint32_t> all;
    all.reserve(live_verts_);
    for (std::uint32_t v = 0; v < static_cast<std::uint32_t>(pos_.size()); ++v)
        if (valive_[v] != 0U)
            all.push_back(v);
    compute_normals(all);
    rebuild_tree();
    rebuilt_ = true;
}

Mesh SurfaceMesh::to_mesh(MeshId id, std::string name) const {
    Mesh out{id, std::move(name)};
    std::vector<std::uint32_t> remap(pos_.size(), kNone);
    out.vertices.reserve(live_verts_);
    for (std::uint32_t v = 0; v < static_cast<std::uint32_t>(pos_.size()); ++v)
        if (valive_[v] != 0U) {
            remap[v] = static_cast<std::uint32_t>(out.vertices.size());
            out.vertices.push_back({pos_[v], nrm_[v]});
        }
    out.indices.reserve(live_tris_ * 3);
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(talive_.size());
         ++t)
        if (talive_[t] != 0U)
            for (std::uint32_t i = 0; i < 3; ++i)
                out.indices.push_back(remap[V_[3 * t + i]]);
    return out;
}

// --- leaves and the tree
// ---------------------------------------------------------

void SurfaceMesh::build_leaves() {
    leaves_.clear();
    std::vector<std::uint32_t> ids;
    ids.reserve(live_tris_);
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(talive_.size());
         ++t)
        if (talive_[t] != 0U)
            ids.push_back(t);
    std::vector<Vec3> centre(talive_.size());
    for (const auto t : ids)
        centre[t] = mul(add(add(pos_[V_[3 * t]], pos_[V_[3 * t + 1]]),
                            pos_[V_[3 * t + 2]]),
                        1.0F / 3.0F);
    // Median splits down to half a leaf's capacity, so leaves have room to
    // grow under a brush before they split again.
    const std::size_t target = kSurfaceLeafMax / 2;
    struct Range {
        std::size_t begin, end;
    };
    std::vector<Range> stack{{0, ids.size()}};
    std::vector<Range> done;
    while (!stack.empty()) {
        const Range r = stack.back();
        stack.pop_back();
        if (r.end - r.begin <= target) {
            done.push_back(r);
            continue;
        }
        Vec3 lo{std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()};
        Vec3 hi = mul(lo, -1.0F);
        for (std::size_t i = r.begin; i < r.end; ++i) {
            lo = vmin(lo, centre[ids[i]]);
            hi = vmax(hi, centre[ids[i]]);
        }
        const Vec3 e = sub(hi, lo);
        const int axis = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
        const std::size_t mid = r.begin + (r.end - r.begin) / 2;
        std::nth_element(ids.begin() + static_cast<std::ptrdiff_t>(r.begin),
                         ids.begin() + static_cast<std::ptrdiff_t>(mid),
                         ids.begin() + static_cast<std::ptrdiff_t>(r.end),
                         [&](std::uint32_t a, std::uint32_t b) {
                             const float ca = axis_of(centre[a], axis),
                                         cb = axis_of(centre[b], axis);
                             return ca < cb || (ca == cb && a < b);
                         });
        stack.push_back({mid, r.end});
        stack.push_back({r.begin, mid});
    }
    for (const auto &r : done) {
        const auto leaf = static_cast<std::uint32_t>(leaves_.size());
        leaves_.emplace_back();
        std::sort(ids.begin() + static_cast<std::ptrdiff_t>(r.begin),
                  ids.begin() + static_cast<std::ptrdiff_t>(r.end));
        for (std::size_t i = r.begin; i < r.end; ++i)
            leaf_insert(leaf, ids[i]);
    }
    leaf_box_flag_.assign(leaves_.size(), 0);
    box_dirty_.clear();
    for (std::uint32_t l = 0; l < static_cast<std::uint32_t>(leaves_.size());
         ++l)
        mark_leaf(l);
    // Boxes are computed by finish(); normals are not ready yet, so compute
    // boxes here.
    for (auto &leaf : leaves_) {
        Vec3 lo{std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()};
        Vec3 hi = mul(lo, -1.0F);
        for (const auto t : leaf.tris)
            for (std::uint32_t i = 0; i < 3; ++i) {
                lo = vmin(lo, pos_[V_[3 * t + i]]);
                hi = vmax(hi, pos_[V_[3 * t + i]]);
            }
        leaf.lo = lo;
        leaf.hi = hi;
    }
    for (const auto l : box_dirty_)
        leaf_box_flag_[l] = 0;
    box_dirty_.clear();
}

void SurfaceMesh::leaf_insert(std::uint32_t leaf, std::uint32_t t) {
    if (leaf >= leaves_.size())
        leaf = leaves_.empty()
                   ? 0
                   : static_cast<std::uint32_t>(leaves_.size() - 1);
    if (leaves_.empty())
        leaves_.emplace_back();
    auto &l = leaves_[leaf];
    if (!l.exists) {
        l.exists = true;
        tree_shape_dirty_ = true;
        l.lo = pos_[V_[3 * t]];
        l.hi = l.lo;
    }
    tslot_[t] = static_cast<std::uint32_t>(l.tris.size());
    l.tris.push_back(t);
    tleaf_[t] = leaf;
    mark_leaf(leaf);
}
void SurfaceMesh::leaf_erase(std::uint32_t t) {
    const std::uint32_t leaf = tleaf_[t];
    auto &tris = leaves_[leaf].tris;
    const std::uint32_t slot = tslot_[t];
    const std::uint32_t last = tris.back();
    tris[slot] = last;
    tslot_[last] = slot;
    tris.pop_back();
    mark_leaf(leaf);
}
void SurfaceMesh::mark_leaf(std::uint32_t leaf) {
    if (leaf_box_flag_.size() < leaves_.size())
        leaf_box_flag_.resize(leaves_.size(), 0);
    if (chunk_flag_.size() < leaves_.size())
        chunk_flag_.resize(leaves_.size(), 0);
    if (leaf_box_flag_[leaf] == 0U) {
        leaf_box_flag_[leaf] = 1;
        box_dirty_.push_back(leaf);
    }
    if (chunk_flag_[leaf] == 0U) {
        chunk_flag_[leaf] = 1;
        chunk_dirty_.push_back(leaf);
    }
}
void SurfaceMesh::mark_vertex(std::uint32_t v) {
    if (vert_normal_flag_[v] == 0U) {
        vert_normal_flag_[v] = 2;
        normal_dirty_.push_back(v);
    }
}

void SurfaceMesh::mark_pose_vertex(std::uint32_t v) {
    if (!vertex_alive(v))
        return;
    for_each_corner(v, [&](std::uint32_t c) {
        const std::uint32_t leaf = tleaf_[c / 3];
        if (chunk_flag_.size() < leaves_.size())
            chunk_flag_.resize(leaves_.size(), 0);
        if (chunk_flag_[leaf] == 0U) {
            chunk_flag_[leaf] = 1;
            chunk_dirty_.push_back(leaf);
        }
    });
}

void SurfaceMesh::split_leaf(std::uint32_t leaf) {
    std::vector<std::uint32_t> work{leaf};
    while (!work.empty()) {
        const std::uint32_t l = work.back();
        work.pop_back();
        if (leaves_[l].tris.size() <= kSurfaceLeafMax)
            continue;
        auto tris = leaves_[l].tris;
        std::vector<Vec3> centre(tris.size());
        Vec3 lo{std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()};
        Vec3 hi = mul(lo, -1.0F);
        for (std::size_t i = 0; i < tris.size(); ++i) {
            const auto t = tris[i];
            centre[i] = mul(add(add(pos_[V_[3 * t]], pos_[V_[3 * t + 1]]),
                                pos_[V_[3 * t + 2]]),
                            1.0F / 3.0F);
            lo = vmin(lo, centre[i]);
            hi = vmax(hi, centre[i]);
        }
        const Vec3 e = sub(hi, lo);
        const int axis = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
        std::vector<std::uint32_t> order(tris.size());
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(order.size());
             ++i)
            order[i] = i;
        const std::size_t mid = order.size() / 2;
        std::nth_element(order.begin(),
                         order.begin() + static_cast<std::ptrdiff_t>(mid),
                         order.end(), [&](std::uint32_t a, std::uint32_t b) {
                             const float ca = axis_of(centre[a], axis),
                                         cb = axis_of(centre[b], axis);
                             return ca < cb || (ca == cb && tris[a] < tris[b]);
                         });
        const auto fresh = static_cast<std::uint32_t>(leaves_.size());
        leaves_.emplace_back();
        std::vector<std::uint32_t> moving;
        moving.reserve(order.size() - mid);
        for (std::size_t i = mid; i < order.size(); ++i)
            moving.push_back(tris[order[i]]);
        std::sort(moving.begin(), moving.end());
        for (const auto t : moving) {
            leaf_erase(t);
            leaf_insert(fresh, t);
        }
        work.push_back(l);
        work.push_back(fresh);
    }
}

void SurfaceMesh::refit_tree() {
    // Children always come after their parent in nodes_ (the build appends a
    // node before recursing into its halves), so one backward pass sees every
    // child before its parent.
    for (std::size_t i = nodes_.size(); i-- > 0;) {
        Node &node = nodes_[i];
        if (node.leaf != kNone) {
            node.lo = leaves_[node.leaf].lo;
            node.hi = leaves_[node.leaf].hi;
        } else {
            node.lo = vmin(nodes_[node.left].lo, nodes_[node.right].lo);
            node.hi = vmax(nodes_[node.left].hi, nodes_[node.right].hi);
        }
    }
}

void SurfaceMesh::rebuild_tree() {
    nodes_.clear();
    root_ = kNone;
    tree_shape_dirty_ = false;
    std::vector<std::uint32_t> ids;
    for (std::uint32_t l = 0; l < static_cast<std::uint32_t>(leaves_.size());
         ++l)
        if (leaves_[l].exists && !leaves_[l].tris.empty())
            ids.push_back(l);
    if (ids.empty())
        return;
    nodes_.reserve(ids.size() * 2);
    const auto centre = [&](std::uint32_t l) {
        return midpoint(leaves_[l].lo, leaves_[l].hi);
    };
    // Recursive median build over leaf boxes; a few hundred leaves take
    // microseconds.
    const auto build = [&](auto &&self, std::size_t begin,
                           std::size_t end) -> std::uint32_t {
        const auto index = static_cast<std::uint32_t>(nodes_.size());
        nodes_.emplace_back();
        Vec3 lo = leaves_[ids[begin]].lo, hi = leaves_[ids[begin]].hi;
        for (std::size_t i = begin + 1; i < end; ++i) {
            lo = vmin(lo, leaves_[ids[i]].lo);
            hi = vmax(hi, leaves_[ids[i]].hi);
        }
        if (end - begin == 1) {
            nodes_[index] = {lo, hi, kNone, kNone, ids[begin]};
            return index;
        }
        const Vec3 e = sub(hi, lo);
        const int axis = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
        const std::size_t mid = begin + (end - begin) / 2;
        std::nth_element(ids.begin() + static_cast<std::ptrdiff_t>(begin),
                         ids.begin() + static_cast<std::ptrdiff_t>(mid),
                         ids.begin() + static_cast<std::ptrdiff_t>(end),
                         [&](std::uint32_t a, std::uint32_t b) {
                             const float ca = axis_of(centre(a), axis),
                                         cb = axis_of(centre(b), axis);
                             return ca < cb || (ca == cb && a < b);
                         });
        const std::uint32_t left = self(self, begin, mid);
        const std::uint32_t right = self(self, mid, end);
        nodes_[index] = {lo, hi, left, right, kNone};
        return index;
    };
    root_ = build(build, 0, ids.size());
}

void SurfaceMesh::leaves_touching(Vec3 lo, Vec3 hi,
                                  std::vector<std::uint32_t> &out) const {
    out.clear();
    if (root_ == kNone)
        return;
    std::uint32_t stack[64];
    int top = 0;
    stack[top++] = root_;
    while (top > 0) {
        const Node &n = nodes_[stack[--top]];
        if (!overlaps(n.lo, n.hi, lo, hi))
            continue;
        if (n.leaf != kNone) {
            out.push_back(n.leaf);
            continue;
        }
        stack[top++] = n.right;
        stack[top++] = n.left;
    }
}

std::size_t SurfaceMesh::leaf_count() const noexcept {
    std::size_t n = 0;
    for (const auto &l : leaves_)
        n += l.exists && !l.tris.empty() ? 1U : 0U;
    return n;
}

// --- queries
// ---------------------------------------------------------------------

std::optional<SurfaceHit> SurfaceMesh::raycast(Vec3 origin, Vec3 direction,
                                               bool original) const {
    const Vec3 d = unit(direction);
    if (length2(d) == 0.0F || root_ == kNone)
        return std::nullopt;
    const Vec3 inv{
        d.x != 0.0F ? 1.0F / d.x : std::numeric_limits<float>::max(),
        d.y != 0.0F ? 1.0F / d.y : std::numeric_limits<float>::max(),
        d.z != 0.0F ? 1.0F / d.z : std::numeric_limits<float>::max()};
    const bool past = original && recording_;
    // A vertex as it stood when the edit began.
    const auto old_position = [&](std::uint32_t v) {
        return vtouch_[v] == epoch_ ? edit_.vert_before[vslot_[v]].position
                                    : pos_[v];
    };
    float best = std::numeric_limits<float>::infinity();
    std::uint32_t best_tri = kNone;
    float bu = 0.0F, bv = 0.0F;
    std::uint32_t stack[64];
    int top = 0;
    stack[top++] = root_;
    while (top > 0) {
        const Node &n = nodes_[stack[--top]];
        if (ray_box(origin, inv, n.lo, n.hi, best) ==
            std::numeric_limits<float>::infinity())
            continue;
        if (n.leaf != kNone) {
            for (const auto t : leaves_[n.leaf].tris) {
                // Seen as the edit found it, a triangle it rewired or moved a
                // corner of is tested from the record below, not where it
                // stands now.
                if (past && (ttouch_[t] == epoch_ || tpast_[t] == epoch_))
                    continue;
                if (thidden_[t] != 0U)
                    continue;
                float u{}, v{};
                const float hit = ray_triangle(origin, d, pos_[V_[3 * t]],
                                               pos_[V_[3 * t + 1]],
                                               pos_[V_[3 * t + 2]], u, v);
                if (hit < best || (hit == best && t < best_tri)) {
                    best = hit;
                    best_tri = t;
                    bu = u;
                    bv = v;
                }
            }
            continue;
        }
        stack[top++] = n.right;
        stack[top++] = n.left;
    }
    SurfaceHit out;
    bool from_past = false;
    if (past) {
        // Triangles that kept their corners while some of those corners moved.
        for (const auto t : past_tris_) {
            if (ttouch_[t] == epoch_ || thidden_[t] != 0U)
                continue;
            float u{}, v{};
            const Vec3 a = old_position(V_[3 * t]),
                       b = old_position(V_[3 * t + 1]),
                       c = old_position(V_[3 * t + 2]);
            const float hit = ray_triangle(origin, d, a, b, c, u, v);
            if (hit < best) {
                best = hit;
                from_past = true;
                out.normal = unit(cross(sub(b, a), sub(c, a)));
                out.triangle = t;
            }
        }
        // The rewired triangles as they stood, at their vertices' old
        // positions.
        for (const auto &s : edit_.tri_before) {
            if (!s.alive || s.hidden)
                continue;
            float u{}, v{};
            const Vec3 a = old_position(s.v[0]), b = old_position(s.v[1]),
                       c = old_position(s.v[2]);
            const float hit = ray_triangle(origin, d, a, b, c, u, v);
            if (hit < best) {
                best = hit;
                from_past = true;
                out.normal = unit(cross(sub(b, a), sub(c, a)));
                out.triangle = s.id;
            }
        }
    }
    if (best == std::numeric_limits<float>::infinity())
        return std::nullopt;
    out.distance = best;
    out.point = add(origin, mul(d, best));
    if (!from_past) {
        out.triangle = best_tri;
        const Vec3 na = nrm_[V_[3 * best_tri]],
                   nb = nrm_[V_[3 * best_tri + 1]],
                   nc = nrm_[V_[3 * best_tri + 2]];
        out.normal =
            unit(add(add(mul(na, 1.0F - bu - bv), mul(nb, bu)), mul(nc, bv)));
        if (length2(out.normal) == 0.0F)
            out.normal = face_normal(best_tri);
    }
    return out;
}

void SurfaceMesh::vertices_in_sphere(Vec3 center, float radius,
                                     std::vector<std::uint32_t> &out) const {
    out.clear();
    std::vector<std::uint32_t> leaves;
    const Vec3 r{radius, radius, radius};
    leaves_touching(sub(center, r), add(center, r), leaves);
    const float r2 = radius * radius;
    std::vector<std::vector<std::uint32_t>> parts(leaves.size());
    // A vertex is reported by exactly one corner -- the one it names as its
    // own -- so leaves never report it twice and need no shared set.
    detail::parallel_for(
        leaves.size(), 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i)
                for (const auto t : leaves_[leaves[i]].tris)
                    for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
                        const std::uint32_t v = V_[k];
                        if (vcorner_[v] == k &&
                            length2(sub(pos_[v], center)) <= r2)
                            parts[i].push_back(v);
                    }
        });
    for (const auto &p : parts)
        out.insert(out.end(), p.begin(), p.end());
}

// Serial and without allocating, unlike vertices_in_sphere: a lookup reads
// a few leaves, and handing them to the thread pool (with a vector per
// leaf) cost far more than the search -- tens of microseconds a call, paid
// per voxel by a masked voxel stroke. Same answer: the closest vertex
// within reach, the lower index on a tie.
std::uint32_t SurfaceMesh::nearest_vertex(Vec3 point, float within) const {
    thread_local std::vector<std::uint32_t> leaves;
    const Vec3 r{within, within, within};
    leaves_touching(sub(point, r), add(point, r), leaves);
    const float r2 = within * within;
    std::uint32_t best = kNone;
    float best_d = std::numeric_limits<float>::max();
    for (const auto leaf : leaves)
        for (const auto t : leaves_[leaf].tris)
            for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
                const std::uint32_t v = V_[k];
                if (vcorner_[v] != k)
                    continue;
                const float d = length2(sub(pos_[v], point));
                if (d <= r2 && (d < best_d || (d == best_d && v < best))) {
                    best_d = d;
                    best = v;
                }
            }
    return best;
}

// --- quality
// -----------------------------------------------------------------------

SurfaceQuality SurfaceMesh::quality() const {
    SurfaceQuality q;
    q.vertices = live_verts_;
    q.triangles = live_tris_;
    float worst = -1.0F;
    std::vector<std::uint32_t> corner_count(pos_.size(), 0);
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(talive_.size());
         ++t) {
        if (talive_[t] == 0U)
            continue;
        const auto a = V_[3 * t], b = V_[3 * t + 1], c = V_[3 * t + 2];
        ++corner_count[a];
        ++corner_count[b];
        ++corner_count[c];
        const Vec3 pa = pos_[a], pb = pos_[b], pc = pos_[c];
        if (a == b || b == c || a == c ||
            !(length2(cross(sub(pb, pa), sub(pc, pa))) > 0.0F)) {
            ++q.degenerate;
            continue;
        }
        const float mc = max_cos(pa, pb, pc);
        worst = std::max(worst, mc);
        if (mc > kCosFloor)
            ++q.below_floor;
        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
            const std::uint32_t o = O_[k];
            if (o == kNone) {
                ++q.boundary_edges;
                continue;
            }
            if (o / 3 >= talive_.size() || talive_[o / 3] == 0U ||
                O_[o] != k || V_[nxt(o)] != V_[prv(k)] ||
                V_[prv(o)] != V_[nxt(k)])
                ++q.non_manifold_edges;
        }
        // Folded: facing against the mean of the triangles across its edges.
        const Vec3 n = face_normal(t);
        Vec3 around{};
        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k)
            if (O_[k] != kNone && talive_[O_[k] / 3] != 0U)
                around = add(around, face_normal(O_[k] / 3));
        if (length2(around) > 0.0F && dot(n, around) < 0.0F)
            ++q.folded;
    }
    if (worst >= -1.0F && q.triangles > q.degenerate)
        q.min_angle_deg = std::acos(std::clamp(worst, -1.0F, 1.0F)) * 180.0F /
                          std::numbers::pi_v<float>;
    for (std::uint32_t v = 0; v < static_cast<std::uint32_t>(pos_.size());
         ++v) {
        if (valive_[v] == 0U)
            continue;
        std::uint32_t fan = 0;
        try {
            for_each_corner(
                v, [&](std::uint32_t c) { fan += V_[c] == v ? 1U : 0U; });
        } catch (const std::logic_error &) {
            fan = 0;
        }
        if (fan != corner_count[v])
            ++q.non_manifold_vertices;
    }
    return q;
}

std::uint64_t SurfaceMesh::state_hash() const {
    std::uint64_t h = 1469598103934665603ULL;
    for (std::uint32_t v = 0; v < static_cast<std::uint32_t>(pos_.size());
         ++v) {
        if (valive_[v] == 0U)
            continue;
        h = fnv(h, v);
        h = fnv(h, bits(pos_[v].x));
        h = fnv(h, bits(pos_[v].y));
        h = fnv(h, bits(pos_[v].z));
        h = fnv(h, bits(nrm_[v].x));
        h = fnv(h, bits(nrm_[v].y));
        h = fnv(h, bits(nrm_[v].z));
        h = fnv(h, bits(mask_[v]));
    }
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(talive_.size());
         ++t) {
        if (talive_[t] == 0U)
            continue;
        h = fnv(h, t);
        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
            h = fnv(h, V_[k]);
            h = fnv(h, O_[k]);
        }
        // Only when set, so a surface without hidden parts or face sets
        // hashes as it did before either existed.
        if (tface_[t] != 0U)
            h = fnv(h, tface_[t]);
        if (thidden_[t] != 0U)
            h = fnv(h, 0x48494445U);
        if (thand_[t] != 0U)
            h = fnv(h, 0x48414E44U);
    }
    return h;
}

std::size_t SurfaceMesh::memory_bytes() const noexcept {
    std::size_t bytes =
        pos_.capacity() * sizeof(Vec3) * 2 +
        (mask_.capacity() + pose_weight_.capacity()) * sizeof(float) +
        vcorner_.capacity() * 4 + valive_.capacity() + V_.capacity() * 4 +
        O_.capacity() * 4 + talive_.capacity() + tleaf_.capacity() * 4 +
        tslot_.capacity() * 4 + tface_.capacity() * 4 + thidden_.capacity() +
        thand_.capacity();
    for (const auto &l : leaves_)
        bytes += l.tris.capacity() * 4;
    return bytes;
}

// --- recording
// ---------------------------------------------------------------------

void SurfaceMesh::begin_edit() {
    if (recording_)
        return;
    recording_ = true;
    if (++epoch_ == 0) {
        std::fill(ttouch_.begin(), ttouch_.end(), 0U);
        std::fill(vtouch_.begin(), vtouch_.end(), 0U);
        std::fill(tpast_.begin(), tpast_.end(), 0U);
        epoch_ = 1;
    }
    edit_ = {};
    past_tris_.clear();
}

void SurfaceMesh::note_moved(std::uint32_t v) {
    if (!recording_ || valive_[v] == 0U)
        return;
    for_each_corner(v, [&](std::uint32_t c) {
        const std::uint32_t t = c / 3;
        if (tpast_[t] != epoch_) {
            tpast_[t] = epoch_;
            past_tris_.push_back(t);
        }
    });
}

SurfaceEdit SurfaceMesh::end_edit() {
    if (!recording_)
        return {};
    finish();
    edit_.tri_after.reserve(edit_.tri_before.size());
    for (const auto &s : edit_.tri_before)
        edit_.tri_after.push_back(triangle_state(s.id));
    edit_.vert_after.reserve(edit_.vert_before.size());
    for (const auto &s : edit_.vert_before)
        edit_.vert_after.push_back(vertex_state(s.id));
    recording_ = false;
    SurfaceEdit out = std::move(edit_);
    edit_ = {};
    // A triangle made and destroyed inside the edit, or a vertex written back
    // to what it was, costs the record nothing.
    const auto same_tri = [](const SurfaceTriangleState &a,
                             const SurfaceTriangleState &b) {
        return a.alive == b.alive &&
               (!a.alive ||
                (a.v == b.v && a.o == b.o && a.hidden == b.hidden &&
                 a.face_set == b.face_set && a.hand == b.hand));
    };
    const auto same_vert = [](const SurfaceVertexState &a,
                              const SurfaceVertexState &b) {
        return a.alive == b.alive &&
               (!a.alive ||
                (bits(a.position.x) == bits(b.position.x) &&
                 bits(a.position.y) == bits(b.position.y) &&
                 bits(a.position.z) == bits(b.position.z) &&
                 bits(a.mask) == bits(b.mask) && a.corner == b.corner));
    };
    std::size_t w = 0;
    for (std::size_t i = 0; i < out.tri_before.size(); ++i)
        if (!same_tri(out.tri_before[i], out.tri_after[i])) {
            out.tri_before[w] = out.tri_before[i];
            out.tri_after[w] = out.tri_after[i];
            ++w;
        }
    out.tri_before.resize(w);
    out.tri_after.resize(w);
    w = 0;
    for (std::size_t i = 0; i < out.vert_before.size(); ++i)
        if (!same_vert(out.vert_before[i], out.vert_after[i])) {
            out.vert_before[w] = out.vert_before[i];
            out.vert_after[w] = out.vert_after[i];
            ++w;
        }
    out.vert_before.resize(w);
    out.vert_after.resize(w);
    out.tri_before.shrink_to_fit();
    out.tri_after.shrink_to_fit();
    out.vert_before.shrink_to_fit();
    out.vert_after.shrink_to_fit();
    return out;
}

SurfaceTriangleState SurfaceMesh::triangle_state(std::uint32_t t) const {
    return {t,
            {V_[3 * t], V_[3 * t + 1], V_[3 * t + 2]},
            {O_[3 * t], O_[3 * t + 1], O_[3 * t + 2]},
            tleaf_[t],
            talive_[t] != 0U,
            thidden_[t] != 0U,
            tface_[t],
            thand_[t] != 0U};
}
SurfaceVertexState SurfaceMesh::vertex_state(std::uint32_t v) const {
    return {v, pos_[v], mask_[v], vcorner_[v], valive_[v] != 0U};
}

void SurfaceMesh::touch_tri(std::uint32_t t) {
    if (talive_[t] != 0U)
        mark_leaf(tleaf_[t]);
    if (tracking_ops_)
        op_tris_.push_back(t);
    if (!recording_ || ttouch_[t] == epoch_)
        return;
    ttouch_[t] = epoch_;
    edit_.tri_before.push_back(triangle_state(t));
}
void SurfaceMesh::touch_vert(std::uint32_t v) {
    mark_vertex(v);
    if (tracking_ops_)
        op_verts_.push_back(v);
    if (!recording_ || vtouch_[v] == epoch_)
        return;
    vtouch_[v] = epoch_;
    vslot_[v] = static_cast<std::uint32_t>(edit_.vert_before.size());
    edit_.vert_before.push_back(vertex_state(v));
}
void SurfaceMesh::link(std::uint32_t a, std::uint32_t b) {
    touch_tri(a / 3);
    O_[a] = b;
    if (b != kNone) {
        touch_tri(b / 3);
        O_[b] = a;
    }
}
void SurfaceMesh::set_corner_vertex(std::uint32_t corner, std::uint32_t v) {
    touch_tri(corner / 3);
    V_[corner] = v;
    mark_vertex(v);
}
void SurfaceMesh::set_vcorner(std::uint32_t v, std::uint32_t corner) {
    touch_vert(v);
    vcorner_[v] = corner;
}

std::uint32_t SurfaceMesh::new_vertex(Vec3 p, float mask) {
    std::uint32_t v = kNone;
    while (!free_verts_.empty()) {
        const auto candidate = free_verts_.back();
        free_verts_.pop_back();
        if (valive_[candidate] == 0U) {
            v = candidate;
            break;
        }
    }
    if (v == kNone) {
        v = static_cast<std::uint32_t>(pos_.size());
        pos_.push_back({});
        nrm_.push_back({});
        mask_.push_back(0.0F);
        pose_weight_.push_back(0.0F);
        vcorner_.push_back(kNone);
        valive_.push_back(0);
        vtouch_.push_back(0);
        vslot_.push_back(0);
        vert_normal_flag_.push_back(0);
    }
    touch_vert(v);
    pos_[v] = p;
    mask_[v] = mask;
    pose_weight_[v] = 0.0F;
    valive_[v] = 1;
    ++live_verts_;
    return v;
}
std::uint32_t SurfaceMesh::new_triangle(std::uint32_t leaf) {
    std::uint32_t t = kNone;
    while (!free_tris_.empty()) {
        const auto candidate = free_tris_.back();
        free_tris_.pop_back();
        if (talive_[candidate] == 0U) {
            t = candidate;
            break;
        }
    }
    if (t == kNone) {
        t = static_cast<std::uint32_t>(talive_.size());
        V_.insert(V_.end(), {0U, 0U, 0U});
        O_.insert(O_.end(), {kNone, kNone, kNone});
        talive_.push_back(0);
        tleaf_.push_back(leaf);
        tslot_.push_back(0);
        tface_.push_back(0);
        thidden_.push_back(0);
        thand_.push_back(0);
        ttouch_.push_back(0);
        tpast_.push_back(0);
    }
    touch_tri(t);
    talive_[t] = 1;
    tface_[t] = 0;
    thidden_[t] = 0;
    thand_[t] = 0;
    ++live_tris_;
    leaf_insert(leaf, t);
    return t;
}
void SurfaceMesh::kill_triangle(std::uint32_t t) {
    touch_tri(t);
    leaf_erase(t);
    if (thidden_[t] != 0U) {
        thidden_[t] = 0;
        --hidden_tris_;
    }
    if (thand_[t] != 0U) {
        thand_[t] = 0;
        --hand_tris_;
    }
    talive_[t] = 0;
    --live_tris_;
    free_tris_.push_back(t);
}
void SurfaceMesh::kill_vertex(std::uint32_t v) {
    touch_vert(v);
    valive_[v] = 0;
    vcorner_[v] = kNone;
    --live_verts_;
    free_verts_.push_back(v);
}

void SurfaceMesh::write_triangle_state(const SurfaceTriangleState &s) {
    const std::uint32_t t = s.id;
    while (talive_.size() <= t) {
        V_.insert(V_.end(), {0U, 0U, 0U});
        O_.insert(O_.end(), {kNone, kNone, kNone});
        talive_.push_back(0);
        tleaf_.push_back(0);
        tslot_.push_back(0);
        tface_.push_back(0);
        thidden_.push_back(0);
        thand_.push_back(0);
        ttouch_.push_back(0);
        tpast_.push_back(0);
        free_tris_.push_back(static_cast<std::uint32_t>(talive_.size() - 1));
    }
    const bool was = talive_[t] != 0U;
    if (was)
        mark_leaf(tleaf_[t]);
    if (was && !s.alive) {
        leaf_erase(t);
        talive_[t] = 0;
        --live_tris_;
        free_tris_.push_back(t);
    } else if (!was && s.alive) {
        talive_[t] = 1;
        ++live_tris_;
        std::uint32_t leaf = s.leaf;
        if (leaves_.empty())
            leaves_.emplace_back();
        if (leaf >= leaves_.size())
            leaf = 0;
        leaf_insert(leaf, t);
    }
    for (std::uint32_t i = 0; i < 3; ++i) {
        V_[3 * t + i] = s.v[i];
        O_[3 * t + i] = s.o[i];
    }
    tface_[t] = s.face_set;
    const auto hidden = static_cast<std::uint8_t>(s.alive && s.hidden ? 1 : 0);
    if (thidden_[t] != hidden) {
        if (hidden != 0U)
            ++hidden_tris_;
        else
            --hidden_tris_;
        thidden_[t] = hidden;
    }
    const auto hand = static_cast<std::uint8_t>(s.alive && s.hand ? 1 : 0);
    if (thand_[t] != hand) {
        if (hand != 0U)
            ++hand_tris_;
        else
            --hand_tris_;
        thand_[t] = hand;
    }
    if (s.alive)
        mark_leaf(tleaf_[t]);
}
void SurfaceMesh::write_vertex_state(const SurfaceVertexState &s) {
    const std::uint32_t v = s.id;
    while (pos_.size() <= v) {
        pos_.push_back({});
        nrm_.push_back({});
        mask_.push_back(0.0F);
        pose_weight_.push_back(0.0F);
        vcorner_.push_back(kNone);
        valive_.push_back(0);
        vtouch_.push_back(0);
        vslot_.push_back(0);
        vert_normal_flag_.push_back(0);
        free_verts_.push_back(static_cast<std::uint32_t>(pos_.size() - 1));
    }
    const bool was = valive_[v] != 0U;
    if (was && !s.alive) {
        valive_[v] = 0;
        --live_verts_;
        free_verts_.push_back(v);
    } else if (!was && s.alive) {
        valive_[v] = 1;
        ++live_verts_;
    }
    pos_[v] = s.position;
    mask_[v] = s.mask;
    // A history replay may revive an id which transient pose state once
    // described. The session clears all pose weights before topology-changing
    // history is applied; keep a newly grown slot neutral as a second guard.
    if (!was && s.alive)
        pose_weight_[v] = 0.0F;
    vcorner_[v] = s.alive ? s.corner : kNone;
    if (s.alive)
        mark_vertex(v);
}

void SurfaceMesh::apply_edit(const SurfaceEdit &edit, bool forward) {
    if (recording_)
        throw std::logic_error("apply_edit inside an open edit");
    const auto &tris = forward ? edit.tri_after : edit.tri_before;
    const auto &verts = forward ? edit.vert_after : edit.vert_before;
    for (const auto &s : verts)
        write_vertex_state(s);
    for (const auto &s : tris)
        write_triangle_state(s);
    // Every vertex a rewritten triangle names needs its normal again.
    for (const auto &s : tris)
        if (s.alive)
            for (const auto v : s.v)
                if (v < valive_.size() && valive_[v] != 0U)
                    mark_vertex(v);
    finish();
}

// --- plain edits
// -----------------------------------------------------------------------

void SurfaceMesh::move_vertices(std::span<const std::uint32_t> ids,
                                std::span<const Vec3> positions) {
    if (ids.size() != positions.size())
        throw std::invalid_argument("move_vertices: size mismatch");
    if (guard_hand_ && hand_tris_ != 0) {
        // Whatever the brush, the hand's vertices stay where they are.
        std::vector<std::uint32_t> free_ids;
        std::vector<Vec3> free_positions;
        for (std::size_t i = 0; i < ids.size(); ++i)
            if (!touches_hand(ids[i])) {
                free_ids.push_back(ids[i]);
                free_positions.push_back(positions[i]);
            }
        if (free_ids.size() != ids.size()) {
            guard_hand_ = false;
            move_vertices(free_ids, free_positions);
            guard_hand_ = true;
            return;
        }
    }
    if (tracking_ops_) {
        // Inside a topology pass every touched vertex is tracked; keep the
        // plain path.
        for (const auto v : ids) {
            if (recording_ && vtouch_[v] != epoch_)
                note_moved(v);
            touch_vert(v);
        }
    } else {
        // A brush moves tens of thousands of vertices, most already recorded
        // by the stroke's earlier dabs. Which ones are new to the record, and
        // which still need their normals queued, is found in parallel against
        // flags nothing writes until the serial pass after -- which then does
        // exactly what touch_vert would, for those alone, in id order.
        constexpr std::size_t kGrain = 2048;
        const std::size_t blocks = (ids.size() + kGrain - 1) / kGrain;
        std::vector<std::vector<std::uint32_t>> fresh(blocks),
            unmarked(blocks);
        detail::parallel_for(
            blocks, 1, [&](std::size_t begin, std::size_t end) {
                for (std::size_t blk = begin; blk < end; ++blk)
                    for (std::size_t i = blk * kGrain;
                         i < std::min(ids.size(), (blk + 1) * kGrain); ++i) {
                        const std::uint32_t v = ids[i];
                        if (recording_ && vtouch_[v] != epoch_)
                            fresh[blk].push_back(v);
                        if (vert_normal_flag_[v] == 0U)
                            unmarked[blk].push_back(v);
                    }
            });
        for (std::size_t blk = 0; blk < blocks; ++blk) {
            for (const auto v : fresh[blk]) {
                note_moved(v);
                vtouch_[v] = epoch_;
                vslot_[v] =
                    static_cast<std::uint32_t>(edit_.vert_before.size());
                edit_.vert_before.push_back(vertex_state(v));
            }
            for (const auto v : unmarked[blk]) {
                vert_normal_flag_[v] = 2;
                normal_dirty_.push_back(v);
            }
        }
    }
    detail::parallel_for(ids.size(), 2048,
                         [&](std::size_t begin, std::size_t end) {
                             for (std::size_t i = begin; i < end; ++i)
                                 pos_[ids[i]] = positions[i];
                         });
    finish();
}
void SurfaceMesh::set_masks(std::span<const std::uint32_t> ids,
                            std::span<const float> masks) {
    if (ids.size() != masks.size())
        throw std::invalid_argument("set_masks: size mismatch");
    for (std::size_t i = 0; i < ids.size(); ++i) {
        touch_vert(ids[i]);
        mask_[ids[i]] = std::clamp(masks[i], 0.0F, 1.0F);
    }
    finish();
}

void SurfaceMesh::set_hidden(std::span<const std::uint32_t> triangles,
                             bool hidden) {
    const auto flag = static_cast<std::uint8_t>(hidden ? 1 : 0);
    for (const auto t : triangles) {
        if (talive_[t] == 0U || thidden_[t] == flag)
            continue;
        touch_tri(t);
        thidden_[t] = flag;
        if (hidden)
            ++hidden_tris_;
        else
            --hidden_tris_;
    }
    finish();
}

void SurfaceMesh::set_face_sets(std::span<const std::uint32_t> triangles,
                                std::uint32_t face_set) {
    if (face_set > kSurfaceFaceSetMax)
        throw std::invalid_argument("set_face_sets: id out of range");
    for (const auto t : triangles) {
        if (talive_[t] == 0U || tface_[t] == face_set)
            continue;
        touch_tri(t);
        tface_[t] = face_set;
    }
    finish();
}

void SurfaceMesh::set_hand(std::span<const std::uint32_t> triangles,
                           bool hand) {
    const auto flag = static_cast<std::uint8_t>(hand ? 1 : 0);
    for (const auto t : triangles) {
        if (talive_[t] == 0U || thand_[t] == flag)
            continue;
        touch_tri(t);
        thand_[t] = flag;
        if (hand)
            ++hand_tris_;
        else
            --hand_tris_;
    }
    finish();
}

std::size_t SurfaceMesh::mark_edit_as_hand() {
    if (!recording_)
        return 0;
    std::vector<std::uint32_t> tris;
    for (const auto &s : edit_.tri_before)
        if (talive_[s.id] != 0U)
            tris.push_back(s.id);
    for (const auto &s : edit_.vert_before) {
        const auto v = s.id;
        if (valive_[v] == 0U ||
            (s.alive && bits(s.position.x) == bits(pos_[v].x) &&
             bits(s.position.y) == bits(pos_[v].y) &&
             bits(s.position.z) == bits(pos_[v].z)))
            continue;
        for_each_corner(v, [&](std::uint32_t c) { tris.push_back(c / 3); });
    }
    std::sort(tris.begin(), tris.end());
    tris.erase(std::unique(tris.begin(), tris.end()), tris.end());
    const auto before = hand_tris_;
    set_hand(tris, true);
    return hand_tris_ - before;
}

bool SurfaceMesh::touches_hand(std::uint32_t v) const {
    if (hand_tris_ == 0 || valive_[v] == 0U)
        return false;
    bool any = false;
    for_each_corner(
        v, [&](std::uint32_t c) { any = any || thand_[c / 3] != 0U; });
    return any;
}

bool SurfaceMesh::vertex_hidden(std::uint32_t v) const {
    if (hidden_tris_ == 0 || valive_[v] == 0U)
        return false;
    bool any = false, all = true;
    for_each_corner(v, [&](std::uint32_t c) {
        any = true;
        all = all && thidden_[c / 3] != 0U;
    });
    return any && all;
}

bool SurfaceMesh::touches_hidden(std::uint32_t v) const {
    if (hidden_tris_ == 0 || valive_[v] == 0U)
        return false;
    bool any = false;
    for_each_corner(
        v, [&](std::uint32_t c) { any = any || thidden_[c / 3] != 0U; });
    return any;
}

void SurfaceMesh::set_pose_weights(std::span<const std::uint32_t> ids,
                                   std::span<const float> weights) {
    if (ids.size() != weights.size())
        throw std::invalid_argument("set_pose_weights: size mismatch");
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto v = ids[i];
        if (!vertex_alive(v))
            continue;
        const float next = std::clamp(weights[i], 0.0F, 1.0F);
        if (pose_weight_[v] == next)
            continue;
        pose_weight_[v] = next;
        mark_pose_vertex(v);
    }
}

bool SurfaceMesh::clear_pose_weights() {
    bool changed = false;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(pose_weight_.size()); ++v) {
        if (!vertex_alive(v) || pose_weight_[v] == 0.0F)
            continue;
        pose_weight_[v] = 0.0F;
        mark_pose_vertex(v);
        changed = true;
    }
    return changed;
}

// --- normals, boxes
// ------------------------------------------------------------------------

void SurfaceMesh::compute_normals(std::span<const std::uint32_t> vertices) {
    detail::parallel_for(
        vertices.size(), 1024, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                const std::uint32_t v = vertices[i];
                if (valive_[v] == 0U)
                    continue;
                Vec3 sum{};
                for_each_corner(v, [&](std::uint32_t c) {
                    const Vec3 p = pos_[v];
                    sum = add(sum, cross(sub(pos_[V_[nxt(c)]], p),
                                         sub(pos_[V_[prv(c)]], p)));
                });
                const Vec3 n = unit(sum);
                nrm_[v] = length2(n) > 0.0F ? n : Vec3{0.0F, 0.0F, 1.0F};
            }
        });
}

void SurfaceMesh::update_normals() {
    if (normal_dirty_.empty())
        return;
    // Moved vertices (flag 2) and their rings (flag 1): a vertex's normal
    // reads its neighbours' positions. Both passes read in parallel, against
    // flags nothing writes until the serial merge after, and merge in block
    // order: the same at any thread count.
    constexpr std::size_t kGrain = 1024;
    const auto blocks_of = [](std::size_t count) {
        return (count + kGrain - 1) / kGrain;
    };
    std::vector<std::vector<std::uint32_t>> found(
        blocks_of(normal_dirty_.size()));
    detail::parallel_for(
        found.size(), 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t blk = begin; blk < end; ++blk)
                for (std::size_t i = blk * kGrain;
                     i < std::min(normal_dirty_.size(), (blk + 1) * kGrain);
                     ++i) {
                    const std::uint32_t v = normal_dirty_[i];
                    if (valive_[v] == 0U)
                        continue;
                    for_each_corner(v, [&](std::uint32_t c) {
                        for (const auto w : {V_[nxt(c)], V_[prv(c)]})
                            if (vert_normal_flag_[w] == 0U)
                                found[blk].push_back(w);
                    });
                }
        });
    std::vector<std::uint32_t> all = normal_dirty_;
    for (const auto &f : found)
        for (const auto w : f)
            if (vert_normal_flag_[w] == 0U) {
                vert_normal_flag_[w] = 1;
                all.push_back(w);
            }
    compute_normals(all);
    // The leaves drawing these vertices re-upload; those holding a moved one
    // also need their boxes again. Each block marks a bitmap over the leaves
    // -- bit 0 drawn, bit 1 moved -- rather than sorting a list of them; the
    // merge walks blocks, then leaves, in order.
    const std::size_t leaf_count = leaves_.size();
    std::vector<std::vector<std::uint8_t>> touched(
        blocks_of(all.size()), std::vector<std::uint8_t>(leaf_count, 0));
    detail::parallel_for(
        touched.size(), 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t blk = begin; blk < end; ++blk) {
                auto &marks = touched[blk];
                for (std::size_t i = blk * kGrain;
                     i < std::min(all.size(), (blk + 1) * kGrain); ++i) {
                    const std::uint32_t v = all[i];
                    if (valive_[v] == 0U)
                        continue;
                    const std::uint8_t bit =
                        vert_normal_flag_[v] == 2U ? 3U : 1U;
                    for_each_corner(v, [&](std::uint32_t c) {
                        marks[tleaf_[c / 3]] |= bit;
                    });
                }
            }
        });
    for (const auto &marks : touched)
        for (std::uint32_t leaf = 0;
             leaf < static_cast<std::uint32_t>(leaf_count); ++leaf) {
            if (marks[leaf] == 0U)
                continue;
            if (chunk_flag_[leaf] == 0U) {
                chunk_flag_[leaf] = 1;
                chunk_dirty_.push_back(leaf);
            }
            if ((marks[leaf] & 2U) != 0U && leaf_box_flag_[leaf] == 0U) {
                leaf_box_flag_[leaf] = 1;
                box_dirty_.push_back(leaf);
            }
        }
    for (const auto v : all)
        vert_normal_flag_[v] = 0;
    normal_dirty_.clear();
}

void SurfaceMesh::finish() {
    if (chunk_flag_.size() < leaves_.size())
        chunk_flag_.resize(leaves_.size(), 0);
    if (leaf_box_flag_.size() < leaves_.size())
        leaf_box_flag_.resize(leaves_.size(), 0);
    update_normals();
    if (box_dirty_.empty())
        return;
    std::sort(box_dirty_.begin(), box_dirty_.end());
    // split_leaf marks the leaves it makes, appending to box_dirty_: walk a
    // copy.
    const std::vector<std::uint32_t> filled = box_dirty_;
    for (const auto l : filled)
        if (leaves_[l].tris.size() > kSurfaceLeafMax)
            split_leaf(l);
    // split_leaf marks what it makes; take the list again once it settles.
    std::sort(box_dirty_.begin(), box_dirty_.end());
    box_dirty_.erase(std::unique(box_dirty_.begin(), box_dirty_.end()),
                     box_dirty_.end());
    detail::parallel_for(
        box_dirty_.size(), 4, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                auto &leaf = leaves_[box_dirty_[i]];
                if (leaf.tris.empty()) {
                    leaf.exists = false;
                    continue;
                }
                Vec3 lo = pos_[V_[3 * leaf.tris.front()]], hi = lo;
                for (const auto t : leaf.tris)
                    for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
                        lo = vmin(lo, pos_[V_[k]]);
                        hi = vmax(hi, pos_[V_[k]]);
                    }
                leaf.lo = lo;
                leaf.hi = hi;
            }
        });
    for (const auto l : box_dirty_) {
        leaf_box_flag_[l] = 0;
        // A leaf the pass above found empty leaves the tree's shape.
        if (!leaves_[l].exists)
            tree_shape_dirty_ = true;
    }
    box_dirty_.clear();
    // The same leaves in new boxes need only their ancestors' boxes redone; a
    // leaf made, revived or emptied needs the tree built again.
    if (tree_shape_dirty_ || root_ == kNone)
        rebuild_tree();
    else
        refit_tree();
}

// --- chunks
// --------------------------------------------------------------------------

SurfaceChunkChanges SurfaceMesh::take_chunk_changes() const {
    SurfaceChunkChanges out;
    if (chunks_.size() < leaves_.size())
        chunks_.resize(leaves_.size());
    if (chunk_flag_.size() < leaves_.size())
        chunk_flag_.resize(leaves_.size(), 0);
    if (rebuilt_) {
        out.rebuilt = true;
        for (const auto l : chunk_dirty_)
            chunk_flag_[l] = 0;
        chunk_dirty_.clear();
        for (std::uint32_t l = 0;
             l < static_cast<std::uint32_t>(leaves_.size()); ++l)
            out.ids.push_back(l);
        rebuilt_ = false;
    } else {
        out.ids = chunk_dirty_;
        for (const auto l : chunk_dirty_)
            chunk_flag_[l] = 0;
        chunk_dirty_.clear();
        std::sort(out.ids.begin(), out.ids.end());
    }
    detail::parallel_for(
        out.ids.size(), 1, [&](std::size_t begin, std::size_t end) {
            std::vector<std::uint32_t> keys, values;
            for (std::size_t i = begin; i < end; ++i) {
                const std::uint32_t l = out.ids[i];
                auto &chunk = chunks_[l];
                chunk.vertices.clear();
                chunk.indices.clear();
                const auto &leaf = leaves_[l];
                if (!leaf.exists || leaf.tris.empty())
                    continue;
                // Open addressing from mesh vertex to chunk vertex.
                std::size_t cap = 16;
                while (cap < leaf.tris.size() * 4)
                    cap <<= 1U;
                keys.assign(cap, kNone);
                values.assign(cap, 0);
                chunk.vertices.reserve(leaf.tris.size() / 2 + 16);
                chunk.indices.reserve(leaf.tris.size() * 3);
                for (const auto t : leaf.tris) {
                    if (thidden_[t] != 0U)
                        continue;
                    for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
                        const std::uint32_t v = V_[k];
                        std::size_t slot =
                            (static_cast<std::size_t>(v) * 2654435761U) &
                            (cap - 1);
                        while (keys[slot] != kNone && keys[slot] != v)
                            slot = (slot + 1) & (cap - 1);
                        if (keys[slot] == kNone) {
                            keys[slot] = v;
                            values[slot] = static_cast<std::uint32_t>(
                                chunk.vertices.size());
                            chunk.vertices.push_back(
                                {pos_[v], nrm_[v], mask_[v], pose_weight_[v],
                                 tface_[t] |
                                     (thand_[t] != 0U ? kSurfaceHandTint
                                                      : 0U)});
                        }
                        chunk.indices.push_back(values[slot]);
                    }
                }
            }
        });
    if (out.rebuilt) {
        std::vector<std::uint32_t> live;
        for (const auto l : out.ids)
            if (!chunks_[l].empty())
                live.push_back(l);
        out.ids = std::move(live);
    }
    return out;
}
const SurfaceMeshChunk *SurfaceMesh::chunk(std::uint32_t leaf) const {
    if (leaf >= chunks_.size() || chunks_[leaf].empty())
        return nullptr;
    return &chunks_[leaf];
}
std::vector<std::uint32_t> SurfaceMesh::chunk_ids() const {
    rebuilt_ = true;
    return take_chunk_changes().ids;
}

// --- topology
// --------------------------------------------------------------------------

namespace {

// The point of triangle abc nearest p (Ericson, Real-Time Collision
// Detection).
Vec3 closest_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const auto along = [](Vec3 from, Vec3 dir, float t) {
        return Vec3{from.x + dir.x * t, from.y + dir.y * t,
                    from.z + dir.z * t};
    };
    const auto dotp = [](Vec3 l, Vec3 r) {
        return l.x * r.x + l.y * r.y + l.z * r.z;
    };
    const Vec3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const float d1 = dotp(ab, ap), d2 = dotp(ac, ap);
    if (d1 <= 0.F && d2 <= 0.F)
        return a;
    const Vec3 bp = sub(p, b);
    const float d3 = dotp(ab, bp), d4 = dotp(ac, bp);
    if (d3 >= 0.F && d4 <= d3)
        return b;
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.F && d1 >= 0.F && d3 <= 0.F)
        return along(a, ab, d1 / (d1 - d3));
    const Vec3 cp = sub(p, c);
    const float d5 = dotp(ab, cp), d6 = dotp(ac, cp);
    if (d6 >= 0.F && d5 <= d6)
        return c;
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.F && d2 >= 0.F && d6 <= 0.F)
        return along(a, ac, d2 / (d2 - d6));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.F && d4 - d3 >= 0.F && d5 - d6 >= 0.F)
        return along(b, sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const float denom = 1.F / (va + vb + vc);
    return along(along(a, ab, vb * denom), ac, vc * denom);
}
// The fold test on any configuration: `normal(t)` gives a triangle's unit
// normal, `across(k)` the triangle facing corner k's edge (or npos).
template <class Normal, class Across>
bool folded_in(std::uint32_t t, const Normal &normal, const Across &across) {
    Vec3 sum{};
    for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k)
        if (const std::uint32_t u = across(k); u != kNone)
            sum = add(sum, normal(u));
    return dot(sum, sum) > 0.0F && dot(normal(t), sum) < 0.0F;
}
} // namespace

bool SurfaceMesh::collapse_folds(std::uint32_t c, Vec3 target) const {
    const std::uint32_t c1 = nxt(c), c2 = prv(c), o = O_[c], d1 = nxt(o),
                        d2 = prv(o);
    const std::uint32_t a = V_[c1], b = V_[c2];
    const std::uint32_t e1 = O_[c1], e2 = O_[c2], f1 = O_[d1], f2 = O_[d2];
    const std::uint32_t t0 = c / 3, t1 = o / 3;
    const auto at = [&](std::uint32_t v) {
        return v == a || v == b ? target : pos_[v];
    };
    const auto after = [&](std::uint32_t t) {
        const Vec3 p0 = at(V_[3 * t]);
        return unit(
            cross(sub(at(V_[3 * t + 1]), p0), sub(at(V_[3 * t + 2]), p0)));
    };
    // The dying triangles' outer edges pair up: what faced one now faces the
    // other.
    const auto across_after = [&](std::uint32_t k) -> std::uint32_t {
        const std::uint32_t n = O_[k];
        if (n == kNone)
            return kNone;
        if (n == c1)
            return e2 / 3;
        if (n == c2)
            return e1 / 3;
        if (n == d1)
            return f2 / 3;
        if (n == d2)
            return f1 / 3;
        return n / 3;
    };
    const auto before = [&](std::uint32_t t) { return face_normal(t); };
    const auto across_before = [&](std::uint32_t k) {
        return O_[k] == kNone ? kNone : O_[k] / 3;
    };
    thread_local std::vector<std::uint32_t> near;
    near.clear();
    for (const auto v : {a, b})
        for_each_corner(v, [&](std::uint32_t k) {
            const std::uint32_t t = k / 3;
            if (t == t0 || t == t1)
                return;
            near.push_back(t);
            for (std::uint32_t kk = 3 * t; kk < 3 * t + 3; ++kk)
                if (const std::uint32_t u = across_after(kk);
                    u != kNone && u != t0 && u != t1)
                    near.push_back(u);
        });
    std::sort(near.begin(), near.end());
    near.erase(std::unique(near.begin(), near.end()), near.end());
    for (const auto t : near)
        if (folded_in(t, after, across_after) &&
            !folded_in(t, before, across_before))
            return true;
    return false;
}

bool SurfaceMesh::flip_folds(std::uint32_t c) const {
    // (x, a, b) + (y, b, a)  ->  (x, a, y) + (y, b, x); the corners keep their
    // triangles, so only the two normals and which outer edge faces which
    // change.
    const std::uint32_t c1 = nxt(c), c2 = prv(c), o = O_[c], d1 = nxt(o),
                        d2 = prv(o);
    const std::uint32_t t0 = c / 3, t1 = o / 3;
    const Vec3 px = pos_[V_[c]], pa = pos_[V_[c1]], pb = pos_[V_[c2]],
               py = pos_[V_[o]];
    const Vec3 n0 = unit(cross(sub(pa, px), sub(py, px)));
    const Vec3 n1 = unit(cross(sub(pb, py), sub(px, py)));
    const auto after = [&](std::uint32_t t) {
        return t == t0 ? n0 : t == t1 ? n1 : face_normal(t);
    };
    const auto across_after = [&](std::uint32_t k) -> std::uint32_t {
        if (k == c)
            return O_[d1] == kNone ? kNone : O_[d1] / 3; // (a, y)
        if (k == c1 || k == d1)
            return k == c1 ? t1 : t0; // (x, y)
        if (k == o)
            return O_[c1] == kNone ? kNone : O_[c1] / 3; // (b, x)
        const std::uint32_t n = O_[k];
        if (n == kNone)
            return kNone;
        if (n == d1)
            return t0; // the old (a, y) side now belongs to (x, a, y)
        if (n == c1)
            return t1; // the old (b, x) side now belongs to (y, b, x)
        return n / 3;
    };
    const auto before = [&](std::uint32_t t) { return face_normal(t); };
    const auto across_before = [&](std::uint32_t k) {
        return O_[k] == kNone ? kNone : O_[k] / 3;
    };
    std::uint32_t near[6] = {t0, t1, kNone, kNone, kNone, kNone};
    const std::uint32_t outer[4] = {O_[d1], O_[c1], O_[c2], O_[d2]};
    for (int i = 0; i < 4; ++i)
        near[2 + i] = outer[i] == kNone ? kNone : outer[i] / 3;
    for (const auto t : near)
        if (t != kNone && folded_in(t, after, across_after) &&
            !folded_in(t, before, across_before))
            return true;
    return false;
}

bool SurfaceMesh::move_folds(std::uint32_t v, Vec3 to) const {
    const auto at = [&](std::uint32_t w) { return w == v ? to : pos_[w]; };
    const auto after = [&](std::uint32_t t) {
        const Vec3 p0 = at(V_[3 * t]);
        return unit(
            cross(sub(at(V_[3 * t + 1]), p0), sub(at(V_[3 * t + 2]), p0)));
    };
    const auto before = [&](std::uint32_t t) { return face_normal(t); };
    const auto across = [&](std::uint32_t k) {
        return O_[k] == kNone ? kNone : O_[k] / 3;
    };
    thread_local std::vector<std::uint32_t> near;
    near.clear();
    for_each_corner(v, [&](std::uint32_t k) {
        const std::uint32_t t = k / 3;
        near.push_back(t);
        for (std::uint32_t kk = 3 * t; kk < 3 * t + 3; ++kk)
            if (O_[kk] != kNone)
                near.push_back(O_[kk] / 3);
    });
    std::sort(near.begin(), near.end());
    near.erase(std::unique(near.begin(), near.end()), near.end());
    for (const auto t : near)
        if (folded_in(t, after, across) && !folded_in(t, before, across))
            return true;
    return false;
}

bool SurfaceMesh::can_split(std::uint32_t corner) const {
    if (corner / 3 >= talive_.size() || talive_[corner / 3] == 0U ||
        edge_guarded(V_[nxt(corner)], V_[prv(corner)]))
        return false;
    // A split preserves the mathematical plane, but a float midpoint can
    // slightly change each half's normal. On a tight crease this can fold a
    // half or its neighbour. Judge the exact rounded halves before mutation,
    // just as collapse and flip judge their proposed triangles.
    const auto c1 = nxt(corner), c2 = prv(corner), o = O_[corner];
    const Vec3 x = pos_[V_[corner]], a = pos_[V_[c1]], b = pos_[V_[c2]];
    const Vec3 m = midpoint(a, b);
    if (m == a || m == b)
        return false;
    const auto half_normal = [&](std::uint32_t replaced) {
        const auto t = replaced / 3;
        std::array<Vec3, 3> p{pos_[V_[3 * t]], pos_[V_[3 * t + 1]],
                              pos_[V_[3 * t + 2]]};
        p[replaced % 3] = m;
        return unit(cross(sub(p[1], p[0]), sub(p[2], p[0])));
    };
    const Vec3 n0 = half_normal(c2);
    const Vec3 nA = unit(cross(sub(m, x), sub(b, x)));
    if (!(length2(n0) > 0.F) || !(length2(nA) > 0.F))
        return false;
    const auto normal_across = [&](std::uint32_t k) {
        return O_[k] == kNone ? Vec3{} : face_normal(O_[k] / 3);
    };
    const auto was_folded = [&](std::uint32_t t) {
        Vec3 sum{};
        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k)
            sum = add(sum, normal_across(k));
        return dot(face_normal(t), sum) < 0.F;
    };
    Vec3 n1{}, nB{};
    if (o != kNone) {
        const Vec3 y = pos_[V_[o]];
        n1 = half_normal(prv(o));
        nB = unit(cross(sub(m, y), sub(a, y)));
        if (!(length2(n1) > 0.F) || !(length2(nB) > 0.F))
            return false;
    }
    // Sum in stored corner order, matching quality() even at a crease where
    // the alignment is within a few floating-point ulps of zero.
    const auto half_sum = [&](std::uint32_t c, Vec3 first, Vec3 second) {
        std::array<Vec3, 3> n;
        n[c % 3] = first;
        n[nxt(c) % 3] = second;
        n[prv(c) % 3] = normal_across(prv(c));
        return add(add(n[0], n[1]), n[2]);
    };
    if (!was_folded(corner / 3) &&
        (dot(n0, half_sum(corner, nB, nA)) < 0.F ||
         dot(nA, add(add(n1, normal_across(c1)), n0)) < 0.F))
        return false;
    if (o != kNone && !was_folded(o / 3) &&
        (dot(n1, half_sum(o, nA, nB)) < 0.F ||
         dot(nB, add(add(n0, normal_across(nxt(o))), n1)) < 0.F))
        return false;
    // Only these four outer edges change which normal their neighbour sees.
    const std::array<std::uint32_t, 4> edges{
        c1, c2, o == kNone ? kNone : nxt(o), o == kNone ? kNone : prv(o)};
    const std::array<Vec3, 4> normals{nA, n0, nB, n1};
    for (const auto edge : edges) {
        if (edge == kNone || O_[edge] == kNone)
            continue;
        const auto t = O_[edge] / 3;
        Vec3 sum{};
        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
            Vec3 n = normal_across(k);
            for (std::size_t i = 0; i < edges.size(); ++i)
                if (edges[i] != kNone && O_[k] == edges[i])
                    n = normals[i];
            sum = add(sum, n);
        }
        if (dot(face_normal(t), sum) < 0.F && !was_folded(t))
            return false;
    }
    return true;
}

bool SurfaceMesh::edge_guarded(std::uint32_t a, std::uint32_t b) const {
    return guard_hand_ && hand_tris_ != 0 &&
           (touches_hand(a) || touches_hand(b));
}

std::uint32_t SurfaceMesh::split_edge(std::uint32_t c) {
    // t0 = (x, a, b) around corner c; t1 = (y, b, a) across the edge (a, b).
    const std::uint32_t c0 = c, c1 = nxt(c), c2 = prv(c);
    const std::uint32_t x = V_[c0], a = V_[c1], b = V_[c2];
    const std::uint32_t o = O_[c0];
    const std::uint32_t t0 = c0 / 3;
    touch_tri(t0);
    const std::uint32_t m =
        new_vertex(midpoint(pos_[a], pos_[b]), 0.5F * (mask_[a] + mask_[b]));
    if (tracking_ops_)
        op_moved_.push_back(m);
    const std::uint32_t outer_bx = O_[c1];
    // t0 becomes (x, a, m); tA = (x, m, b).
    const std::uint32_t tA = new_triangle(tleaf_[t0]);
    // Halves keep what they were split from.
    tface_[tA] = tface_[t0];
    if (thidden_[t0] != 0U) {
        thidden_[tA] = 1;
        ++hidden_tris_;
    }
    if (thand_[t0] != 0U) {
        thand_[tA] = 1;
        ++hand_tris_;
    }
    const std::uint32_t A0 = 3 * tA, A1 = A0 + 1, A2 = A0 + 2;
    set_corner_vertex(A0, x);
    set_corner_vertex(A1, m);
    set_corner_vertex(A2, b);
    set_corner_vertex(c2, m);
    link(c1, A2);
    link(A1, outer_bx);
    if (o != kNone) {
        // t1 becomes (y, b, m); tB = (y, m, a).
        const std::uint32_t d0 = o, d1 = nxt(o), d2 = prv(o);
        const std::uint32_t y = V_[d0];
        const std::uint32_t t1 = d0 / 3;
        touch_tri(t1);
        const std::uint32_t outer_ay = O_[d1];
        const std::uint32_t tB = new_triangle(tleaf_[t1]);
        tface_[tB] = tface_[t1];
        if (thidden_[t1] != 0U) {
            thidden_[tB] = 1;
            ++hidden_tris_;
        }
        if (thand_[t1] != 0U) {
            thand_[tB] = 1;
            ++hand_tris_;
        }
        const std::uint32_t B0 = 3 * tB, B1 = B0 + 1, B2 = B0 + 2;
        set_corner_vertex(B0, y);
        set_corner_vertex(B1, m);
        set_corner_vertex(B2, a);
        set_corner_vertex(d2, m);
        link(c0, B0);
        link(A0, d0);
        link(d1, B2);
        link(B1, outer_ay);
    } else {
        link(c0, kNone);
        link(A0, kNone);
    }
    set_vcorner(a, c1);
    set_vcorner(b, A2);
    set_vcorner(m, c2);
    set_vcorner(x, c0);
    mark_vertex(x);
    return m;
}

bool SurfaceMesh::can_collapse(std::uint32_t c, Vec3 target, float max_edge,
                               float worst_cos) const {
    const float cos_limit =
        worst_cos > 1.0F ? kCosGuard : std::max(kCosGuard, worst_cos);
    if (c / 3 >= talive_.size() || talive_[c / 3] == 0U)
        return false;
    const std::uint32_t o = O_[c];
    if (o == kNone)
        return false;
    const std::uint32_t x = V_[c], a = V_[nxt(c)], b = V_[prv(c)], y = V_[o];
    if (x == y || on_boundary(a) || on_boundary(b) || edge_guarded(a, b))
        return false;
    // The link condition: a and b may share exactly the two vertices across
    // the edge. Any other common neighbour would pinch the surface into a
    // non-manifold edge once they merge.
    ring(a, t_ring_a);
    ring(b, t_ring_b);
    std::size_t common = 0;
    for (const auto w : t_ring_a)
        if (std::find(t_ring_b.begin(), t_ring_b.end(), w) != t_ring_b.end()) {
            if (w != x && w != y)
                return false;
            ++common;
        }
    if (common != 2)
        return false;
    const std::uint32_t t0 = c / 3, t1 = o / 3;
    const float max2 = max_edge * max_edge;
    bool ok = true;
    const auto check = [&](std::uint32_t k) {
        if (!ok)
            return;
        const std::uint32_t t = k / 3;
        if (t == t0 || t == t1)
            return;
        Vec3 p[3], q[3];
        for (std::uint32_t i = 0; i < 3; ++i) {
            const std::uint32_t v = V_[3 * t + i];
            p[i] = pos_[v];
            q[i] = (v == a || v == b) ? target : p[i];
            if (v != a && v != b && length2(sub(q[i], target)) > max2) {
                ok = false;
                return;
            }
        }
        const Vec3 before = cross(sub(p[1], p[0]), sub(p[2], p[0]));
        const Vec3 after = cross(sub(q[1], q[0]), sub(q[2], q[0]));
        const float lb = std::sqrt(length2(before)),
                    la = std::sqrt(length2(after));
        if (!(la > 0.0F) || !(lb > 0.0F) ||
            dot(before, after) < 0.5F * la * lb) {
            ok = false;
            return;
        }
        if (max_cos(q[0], q[1], q[2]) > cos_limit)
            ok = false;
    };
    for_each_corner(a, check);
    if (ok)
        for_each_corner(b, check);
    return ok && !collapse_folds(c, target);
}

void SurfaceMesh::collapse_edge(std::uint32_t c, Vec3 target) {
    const std::uint32_t c0 = c, c1 = nxt(c), c2 = prv(c);
    const std::uint32_t a = V_[c1], b = V_[c2];
    const std::uint32_t o = O_[c0];
    const std::uint32_t d1 = nxt(o), d2 = prv(o);
    const std::uint32_t e1 = O_[c1], e2 = O_[c2], f1 = O_[d1], f2 = O_[d2];
    const std::uint32_t t0 = c0 / 3, t1 = o / 3;
    // a moves to the target, taking every triangle round it along.
    note_moved(a);
    note_moved(b);
    // Every corner of b outside the two dying triangles moves to a.
    std::vector<std::uint32_t> of_b;
    for_each_corner(b, [&](std::uint32_t k) {
        if (k / 3 != t0 && k / 3 != t1)
            of_b.push_back(k);
    });
    const float merged_mask = 0.5F * (mask_[a] + mask_[b]);
    kill_triangle(t0);
    kill_triangle(t1);
    // The two edges each dying triangle kept apart become one.
    link(e1, e2);
    link(f1, f2);
    for (const auto k : of_b)
        set_corner_vertex(k, a);
    touch_vert(a);
    pos_[a] = target;
    mask_[a] = merged_mask;
    if (tracking_ops_)
        op_moved_.push_back(a);
    // e2 faces (x, a) in its triangle: a follows it, x precedes it.
    set_vcorner(a, nxt(e2));
    set_vcorner(V_[prv(e2)], prv(e2));
    set_vcorner(V_[prv(f2)], prv(f2));
    kill_vertex(b);
}

bool SurfaceMesh::can_flip(std::uint32_t c, float min_planarity) const {
    if (c / 3 >= talive_.size() || talive_[c / 3] == 0U)
        return false;
    const std::uint32_t o = O_[c];
    if (o == kNone)
        return false;
    // An edge between two face sets, between hidden and shown, or around the
    // hand's work, is a boundary the artist drew; flipping it would move the
    // boundary. Guarded, the hand's triangles do not flip at all.
    if (tface_[c / 3] != tface_[o / 3] || thidden_[c / 3] != thidden_[o / 3] ||
        thand_[c / 3] != thand_[o / 3] || (guard_hand_ && thand_[c / 3] != 0U))
        return false;
    const std::uint32_t x = V_[c], a = V_[nxt(c)], b = V_[prv(c)], y = V_[o];
    if (x == y)
        return false;
    // Geometry first: most edges asked about would not improve, and that is
    // cheaper to see than the ring walks below.
    const Vec3 px = pos_[x], pa = pos_[a], pb = pos_[b], py = pos_[y];
    const Vec3 n0 = unit(cross(sub(pa, px), sub(pb, px)));
    const Vec3 n1 = unit(cross(sub(pb, py), sub(pa, py)));
    if (dot(n0, n1) < min_planarity)
        return false;
    const Vec3 m0 = unit(cross(sub(pa, px), sub(py, px)));
    const Vec3 m1 = unit(cross(sub(pb, py), sub(px, py)));
    const Vec3 mean = unit(add(n0, n1));
    if (dot(m0, mean) < 0.3F || dot(m1, mean) < 0.3F)
        return false;
    const float before = std::max(max_cos(px, pa, pb), max_cos(py, pb, pa));
    const float after = std::max(max_cos(px, pa, py), max_cos(py, pb, px));
    if (!(after < before - 1e-4F))
        return false;
    if (find_edge(x, y) != kNone || valence(a) <= 3 || valence(b) <= 3)
        return false;
    return !flip_folds(c);
}

void SurfaceMesh::flip_edge(std::uint32_t c) {
    // (x, a, b) + (y, b, a)  ->  (x, a, y) + (y, b, x)
    const std::uint32_t c0 = c, c1 = nxt(c), c2 = prv(c);
    const std::uint32_t o = O_[c0];
    const std::uint32_t d0 = o, d1 = nxt(o), d2 = prv(o);
    const std::uint32_t x = V_[c0], a = V_[c1], b = V_[c2], y = V_[d0];
    const std::uint32_t outer_ay = O_[d1], outer_bx = O_[c1];
    set_corner_vertex(c2, y);
    set_corner_vertex(d2, x);
    link(c0, outer_ay);
    link(d0, outer_bx);
    link(c1, d1);
    set_vcorner(a, c1);
    set_vcorner(b, d1);
    set_vcorner(x, c0);
    set_vcorner(y, d0);
    for (const auto v : {x, a, b, y})
        mark_vertex(v);
}

void SurfaceMesh::relax(std::span<const std::uint32_t> vertices) {
    // Tangential Laplacian, one Jacobi step: each vertex moves halfway to the
    // centroid of its ring, less the part of that move along its normal, so
    // triangles even out without the surface shrinking.
    std::vector<Vec3> next(vertices.size());
    std::vector<std::uint8_t> move(vertices.size(), 0);
    // Targets in parallel: each reads only where things stand.
    detail::parallel_for(
        vertices.size(), 64, [&](std::size_t begin, std::size_t end) {
            std::vector<std::uint32_t> ring_scratch;
            for (std::size_t i = begin; i < end; ++i) {
                const std::uint32_t v = vertices[i];
                if (valive_[v] == 0U || on_boundary(v) || vertex_guarded(v))
                    continue;
                ring(v, ring_scratch);
                if (ring_scratch.size() < 3)
                    continue;
                Vec3 centroid{};
                for (const auto w : ring_scratch)
                    centroid = add(centroid, pos_[w]);
                centroid = mul(centroid,
                               1.0F / static_cast<float>(ring_scratch.size()));
                Vec3 n{};
                for_each_corner(v, [&](std::uint32_t c) {
                    n = add(n, cross(sub(pos_[V_[nxt(c)]], pos_[v]),
                                     sub(pos_[V_[prv(c)]], pos_[v])));
                });
                n = unit(n);
                Vec3 d = sub(centroid, pos_[v]);
                d = sub(d, mul(n, dot(d, n)));
                next[i] = add(pos_[v], mul(d, 0.5F));
                move[i] = 1;
            }
        });
    // The targets are all taken from where the vertices stood; the moves are
    // made one at a time, in list order, each checked against the surface as
    // it is by then -- a move that swings a triangle round v by more than 60
    // degrees, thins one past the sliver floor (or a sliver further), or folds
    // anything against its neighbours is skipped. Checked together they could
    // not be: two neighbours' moves that are each harmless can fold together.
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        if (move[i] == 0U)
            continue;
        const std::uint32_t v = vertices[i];
        bool keeps = true;
        for_each_corner(v, [&](std::uint32_t c) {
            const Vec3 a = pos_[V_[nxt(c)]], b = pos_[V_[prv(c)]];
            const Vec3 was = cross(sub(a, pos_[v]), sub(b, pos_[v]));
            const Vec3 now = cross(sub(a, next[i]), sub(b, next[i]));
            if (dot(was, now) <=
                    0.5F * std::sqrt(length2(was) * length2(now)) ||
                max_cos(next[i], a, b) >
                    std::max(kCosGuard, max_cos(pos_[v], a, b)))
                keeps = false;
        });
        if (!keeps || move_folds(v, next[i]))
            continue;
        note_moved(v);
        touch_vert(v);
        pos_[v] = next[i];
    }
}

std::size_t SurfaceMesh::repair(std::span<const std::uint32_t> tris,
                                float max_edge, std::size_t budget,
                                RefineStats &stats) {
    std::size_t ops = 0;
    for (const auto t : tris) {
        if (ops >= budget)
            break;
        if (t >= talive_.size() || talive_[t] == 0U)
            continue;
        const Vec3 p[3] = {pos_[V_[3 * t]], pos_[V_[3 * t + 1]],
                           pos_[V_[3 * t + 2]]};
        if (max_cos(p[0], p[1], p[2]) <= kCosFloor)
            continue;
        // Corners ordered by the length of the edge facing them.
        std::array<std::uint32_t, 3> order{3 * t, 3 * t + 1, 3 * t + 2};
        const auto facing = [&](std::uint32_t k) {
            return length2(sub(pos_[V_[nxt(k)]], pos_[V_[prv(k)]]));
        };
        std::sort(order.begin(), order.end(),
                  [&](std::uint32_t l, std::uint32_t r) {
                      const float fl = facing(l), fr = facing(r);
                      return fl > fr || (fl == fr && l < r);
                  });
        // A cap (one huge angle) flips its longest edge away; a needle (one
        // tiny edge) collapses it. Either is tried before giving up on the
        // triangle.
        if (can_flip(order[0], 0.5F)) {
            flip_edge(order[0]);
            ++stats.flips;
            ++stats.repaired;
            ++ops;
            continue;
        }
        const std::uint32_t k = order[2];
        const Vec3 a = pos_[V_[nxt(k)]], b = pos_[V_[prv(k)]];
        // A needle where fine triangles meet coarse ones has coarse edges
        // around it; collapsing its short edge lengthens none of them past its
        // own longest.
        const float reach =
            std::max(max_edge, 1.5F * std::sqrt(facing(order[0])));
        // Worst angle already round the edge: a collapse no worse than that is
        // still progress, since it removes the sliver itself.
        float local = -1.0F;
        for (const auto v : {V_[nxt(k)], V_[prv(k)]})
            for_each_corner(v, [&](std::uint32_t corner) {
                const std::uint32_t tt = corner / 3;
                local = std::max(local, max_cos(pos_[V_[3 * tt]],
                                                pos_[V_[3 * tt + 1]],
                                                pos_[V_[3 * tt + 2]]));
            });
        bool done = false;
        for (const Vec3 target : {midpoint(a, b), a, b}) {
            if (can_collapse(k, target, reach, local - 1e-4F)) {
                collapse_edge(k, target);
                ++stats.collapses;
                ++stats.repaired;
                ++ops;
                done = true;
                break;
            }
        }
        if (done)
            continue;
        // Neither: even out the triangle's own corners in place. A cap's
        // obtuse corner moves off its long edge, a needle's crowded ones
        // apart; relax checks each move, so this never makes anything worse.
        const std::uint32_t corners[3] = {V_[3 * t], V_[3 * t + 1],
                                          V_[3 * t + 2]};
        relax(corners);
        ++ops;
    }
    return ops;
}

RefineStats SurfaceMesh::refine(Vec3 center, float radius, float max_edge,
                                RefineMode mode, std::size_t budget) {
    RefineStats stats;
    if (!(max_edge > 0.0F) || !(radius > 0.0F) || budget == 0 ||
        root_ == kNone)
        return stats;
    finish();
    const float L2 = max_edge * max_edge;
    const float min_edge = 0.4F * max_edge, min2 = min_edge * min_edge;
    const float r2 = radius * radius;
    tracking_ops_ = true;
    op_tris_.clear();
    op_verts_.clear();
    op_moved_.clear();
    // Splits and collapses each have the whole budget: a stroke that needs
    // both never spends one's share on the other.
    std::size_t splits = 0, collapses = 0;
    struct Candidate {
        float length2;
        std::uint32_t a, b;
    };
    std::vector<Candidate> longer, shorter;
    std::vector<std::uint32_t> leaves;
    // One pass over the brush's triangles fills whichever lists are asked for.
    // Collapse candidates are taken before any split: an edge a split replaces
    // no longer exists and is skipped, and a split's halves are never short.
    const auto collect = [&](bool want_longer, bool want_shorter) {
        if (want_longer)
            longer.clear();
        if (want_shorter)
            shorter.clear();
        const Vec3 r{radius, radius, radius};
        leaves_touching(sub(center, r), add(center, r), leaves);
        std::vector<std::vector<Candidate>> long_parts(leaves.size()),
            short_parts(leaves.size());
        detail::parallel_for(
            leaves.size(), 1, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i)
                    for (const auto t : leaves_[leaves[i]].tris) {
                        // A triangle far larger than the brush can hold it
                        // with every edge's midpoint out of reach. Its long
                        // edges still have to split, or the brush finds no
                        // vertex and does nothing at all.
                        // Most edges already meet the requested detail. Test
                        // length before midpoint, guards and triangle
                        // distance; the latter is needed only for a long edge
                        // whose midpoint misses a brush inside a coarse
                        // triangle.
                        int touched = -1;
                        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
                            const std::uint32_t o = O_[k];
                            const std::uint32_t a = V_[nxt(k)], b = V_[prv(k)];
                            const Vec3 pa = pos_[a], pb = pos_[b];
                            const float l2 = length2(sub(pa, pb));
                            const bool longer_edge = want_longer && l2 > L2;
                            const bool shorter_edge =
                                want_shorter && l2 < min2;
                            if (!longer_edge && !shorter_edge)
                                continue;
                            const bool near =
                                length2(sub(midpoint(pa, pb), center)) <= r2;
                            if (o != kNone && o < k && near)
                                continue;
                            if (!near) {
                                if (!longer_edge)
                                    continue;
                                if (touched < 0)
                                    touched = length2(sub(
                                                  closest_on_triangle(
                                                      center, pos_[V_[3 * t]],
                                                      pos_[V_[3 * t + 1]],
                                                      pos_[V_[3 * t + 2]]),
                                                  center)) <= r2
                                                  ? 1
                                                  : 0;
                                if (touched == 0)
                                    continue;
                            }
                            if (edge_guarded(a, b))
                                continue;
                            if (longer_edge)
                                long_parts[i].push_back(
                                    {l2, std::min(a, b), std::max(a, b)});
                            else if (near && shorter_edge)
                                short_parts[i].push_back(
                                    {l2, std::min(a, b), std::max(a, b)});
                        }
                    }
            });
        for (const auto &p : long_parts)
            longer.insert(longer.end(), p.begin(), p.end());
        for (const auto &p : short_parts)
            shorter.insert(shorter.end(), p.begin(), p.end());
        // A touched triangle's edge can come from both its sides.
        std::sort(longer.begin(), longer.end(),
                  [](const Candidate &lhs, const Candidate &rhs) {
                      return std::tie(lhs.a, lhs.b) < std::tie(rhs.a, rhs.b);
                  });
        longer.erase(
            std::unique(longer.begin(), longer.end(),
                        [](const Candidate &lhs, const Candidate &rhs) {
                            return lhs.a == rhs.a && lhs.b == rhs.b;
                        }),
            longer.end());
    };
    // Longest (or shortest) first, then vertex ids: a total order, so the same
    // edges win at any thread count.
    const auto order = [](std::vector<Candidate> &list, bool longest_first,
                          std::size_t keep) {
        const auto before = [longest_first](const Candidate &l,
                                            const Candidate &r) {
            if (l.length2 != r.length2)
                return longest_first ? l.length2 > r.length2
                                     : l.length2 < r.length2;
            return std::tie(l.a, l.b) < std::tie(r.a, r.b);
        };
        if (list.size() > keep) {
            std::nth_element(list.begin(),
                             list.begin() + static_cast<std::ptrdiff_t>(keep),
                             list.end(), before);
            list.resize(keep);
        }
        std::sort(list.begin(), list.end(), before);
    };
    const bool splitting = mode != RefineMode::collapse_only,
               collapsing = mode != RefineMode::split_only;
    collect(splitting, collapsing);
    if (splitting) {
        for (int round = 0; round < 4 && splits < budget; ++round) {
            if (round > 0)
                collect(true, false);
            if (longer.empty())
                break;
            order(longer, true, budget - splits);
            for (const auto &e : longer) {
                if (splits >= budget)
                    break;
                const std::uint32_t k = find_edge(e.a, e.b);
                if (k == kNone || length2(sub(pos_[e.a], pos_[e.b])) <= L2 ||
                    !can_split(k))
                    continue;
                split_edge(k);
                ++stats.splits;
                ++splits;
            }
        }
    }
    if (collapsing) {
        order(shorter, false, 2 * budget);
        for (const auto &e : shorter) {
            if (collapses >= budget)
                break;
            const std::uint32_t k = find_edge(e.a, e.b);
            if (k == kNone)
                continue;
            const Vec3 pa = pos_[e.a], pb = pos_[e.b];
            if (length2(sub(pa, pb)) >= min2)
                continue;
            const Vec3 target = midpoint(pa, pb);
            if (!can_collapse(k, target, max_edge))
                continue;
            collapse_edge(k, target);
            ++stats.collapses;
            ++collapses;
        }
    }
    if (splits + collapses > 0) {
        // Quality among what changed: even out the new vertices, flip toward
        // better angles, then repair any sliver left in the brush.
        std::sort(op_moved_.begin(), op_moved_.end());
        op_moved_.erase(std::unique(op_moved_.begin(), op_moved_.end()),
                        op_moved_.end());
        std::vector<std::uint32_t> verts;
        for (const auto v : op_moved_)
            if (valive_[v] != 0U)
                verts.push_back(v);
        relax(verts);
        std::sort(op_tris_.begin(), op_tris_.end());
        op_tris_.erase(std::unique(op_tris_.begin(), op_tris_.end()),
                       op_tris_.end());
        std::vector<std::uint32_t> tris;
        for (const auto t : op_tris_)
            if (talive_[t] != 0U)
                tris.push_back(t);
        for (const auto t : tris)
            for (std::uint32_t k = 3 * t;
                 k < 3 * t + 3 && stats.flips < budget; ++k)
                if (talive_[t] != 0U && can_flip(k, 0.95F)) {
                    flip_edge(k);
                    ++stats.flips;
                }
    }
    // Repair always has a quarter of the budget, whatever the splits and
    // collapses used.
    // Only among what this pass rewired: slivers the brush's own movement
    // makes are tidy()'s, which runs after it, over a wider reach.
    repair_slivers(center, radius, max_edge, budget / 4 + 1, false, stats);
    tracking_ops_ = false;
    op_tris_.clear();
    op_verts_.clear();
    finish();
    return stats;
}

RefineStats SurfaceMesh::tidy(Vec3 center, float radius, float max_edge,
                              std::size_t budget) {
    RefineStats stats;
    if (!(max_edge > 0.0F) || !(radius > 0.0F) || budget == 0 ||
        root_ == kNone)
        return stats;
    finish();
    tracking_ops_ = true;
    op_tris_.clear();
    op_verts_.clear();
    repair_slivers(center, radius, max_edge, budget, true, stats);
    tracking_ops_ = false;
    op_tris_.clear();
    op_verts_.clear();
    finish();
    return stats;
}

void SurfaceMesh::repair_slivers(Vec3 center, float radius, float max_edge,
                                 std::size_t room, bool scan_region,
                                 RefineStats &stats) {
    // Slivers anywhere in the brush -- made by the topology before this or by
    // a brush's displacement -- and among the triangles this pass already
    // rewired. "In the brush" is any triangle with a corner inside it: the
    // needles where refined triangles meet coarse ones have their short edge
    // inside and their apex out.
    const float r2 = radius * radius;
    std::vector<std::uint32_t> leaves, bad;
    const Vec3 r{radius, radius, radius};
    leaves_touching(sub(center, r), add(center, r), leaves);
    if (!scan_region)
        leaves.clear(); // the triangles this pass rewired only
    // In parallel, per leaf, concatenated in leaf order: the same list at any
    // thread count.
    std::vector<std::vector<std::uint32_t>> parts(leaves.size());
    detail::parallel_for(
        leaves.size(), 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i)
                for (const auto t : leaves_[leaves[i]].tris) {
                    const Vec3 a = pos_[V_[3 * t]], b = pos_[V_[3 * t + 1]],
                               c = pos_[V_[3 * t + 2]];
                    if (length2(sub(a, center)) > r2 &&
                        length2(sub(b, center)) > r2 &&
                        length2(sub(c, center)) > r2)
                        continue;
                    if (max_cos(a, b, c) > kCosFloor)
                        parts[i].push_back(t);
                }
        });
    for (const auto &p : parts)
        bad.insert(bad.end(), p.begin(), p.end());
    const auto still_bad = [&](std::vector<std::uint32_t> &out) {
        for (const auto t : op_tris_)
            if (t < talive_.size() && talive_[t] != 0U) {
                const Vec3 a = pos_[V_[3 * t]], b = pos_[V_[3 * t + 1]],
                           c = pos_[V_[3 * t + 2]];
                if (max_cos(a, b, c) > kCosFloor)
                    out.push_back(t);
            }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
    };
    still_bad(bad);
    for (int round = 0; round < 3 && !bad.empty(); ++round) {
        op_tris_.clear();
        repair(bad, max_edge * 1.5F, room, stats);
        bad.clear();
        still_bad(bad);
    }
}

} // namespace dcc
