// Retopology: the reference queries, the editable quad mesh and the
// automatic all-quad start (include/dcc/retopo.hpp).
#include "dcc/retopo.hpp"
#include "retopo_internal.hpp"

#include "dcc/surface_mesh.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace dcc::retopo {
namespace {

// The corner after, or before, corner k of a face with n corners.
constexpr std::size_t after(std::size_t k, std::size_t n) {
    return (k + 1) % n;
}
constexpr std::size_t before(std::size_t k, std::size_t n) {
    return (k + n - 1) % n;
}

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
float length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 normalize(Vec3 a) {
    const float l = length(a);
    return l > 1e-20F ? a * (1.F / l) : Vec3{0.F, 0.F, 1.F};
}
Vec3 min3(Vec3 a, Vec3 b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}
Vec3 max3(Vec3 a, Vec3 b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

// Ericson, Real-Time Collision Detection 5.1.5.
Vec3 closest_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0.F && d2 <= 0.F)
        return a;
    const Vec3 bp = p - b;
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0.F && d4 <= d3)
        return b;
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.F && d1 >= 0.F && d3 <= 0.F)
        return a + ab * (d1 / (d1 - d3));
    const Vec3 cp = p - c;
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0.F && d5 <= d6)
        return c;
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.F && d2 >= 0.F && d6 <= 0.F)
        return a + ac * (d2 / (d2 - d6));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.F && (d4 - d3) >= 0.F && (d5 - d6) >= 0.F)
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const float denom = 1.F / (va + vb + vc);
    return a + ab * (vb * denom) + ac * (vc * denom);
}

float box_distance2(Vec3 p, Vec3 lo, Vec3 hi) {
    const auto axis = [](float v, float l, float h) {
        return v < l ? l - v : v > h ? v - h : 0.F;
    };
    const float x = axis(p.x, lo.x, hi.x), y = axis(p.y, lo.y, hi.y),
                z = axis(p.z, lo.z, hi.z);
    return x * x + y * y + z * z;
}

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    return (std::uint64_t{std::min(a, b)} << 32) | std::max(a, b);
}

} // namespace

// --- Reference ------------------------------------------------------------

Reference::Reference(std::span<const Vec3> positions,
                     std::span<const std::uint32_t> indices)
    : positions_(positions.begin(), positions.end()),
      indices_(indices.begin(), indices.end()) {
    indices_.resize(indices_.size() / 3 * 3);
    for (const auto i : indices_)
        if (i >= positions_.size())
            throw std::invalid_argument("retopo: index out of range");
    Vec3 lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
    for (const auto &p : positions_) {
        lo = min3(lo, p);
        hi = max3(hi, p);
    }
    size_ = positions_.empty() ? 0.F : length(hi - lo);
    // Closed is judged on positions, not indices: a mesh split along its UV
    // seams is still a closed surface.
    // Positions a millionth of the size apart are one (a seam's two copies
    // of a vertex rarely agree to the last bit).
    const double cell = std::max(static_cast<double>(size_) * 1e-6, 1e-12);
    std::map<std::array<std::int64_t, 3>, std::uint32_t> welded;
    std::vector<std::uint32_t> canonical(positions_.size());
    for (std::uint32_t v = 0; v < positions_.size(); ++v) {
        const auto &p = positions_[v];
        const std::array<std::int64_t, 3> key{std::llround(p.x / cell),
                                              std::llround(p.y / cell),
                                              std::llround(p.z / cell)};
        canonical[v] = welded.try_emplace(key, v).first->second;
    }
    std::unordered_map<std::uint64_t, int> edges;
    for (std::uint32_t t = 0; t < indices_.size() / 3; ++t) {
        const Vec3 a = positions_[indices_[t * 3]];
        const Vec3 b = positions_[indices_[t * 3 + 1]];
        const Vec3 c = positions_[indices_[t * 3 + 2]];
        const float twice = length(cross(b - a, c - a));
        if (!(twice > 0.F))
            continue;
        area_ += 0.5 * twice;
        tris_.push_back(t);
        for (std::size_t k = 0; k < 3; ++k) {
            const auto from = canonical[indices_[t * 3 + k]];
            const auto to = canonical[indices_[t * 3 + (k + 1) % 3]];
            if (from != to)
                ++edges[edge_key(from, to)];
        }
    }
    closed_ = !tris_.empty() && std::ranges::all_of(edges, [](const auto &e) {
        return e.second == 2;
    });
    if (!tris_.empty())
        build(0, static_cast<std::uint32_t>(tris_.size()), 0);
}

std::uint32_t Reference::build(std::uint32_t first, std::uint32_t count,
                               int depth) {
    Node node;
    node.lo = {1e30F, 1e30F, 1e30F};
    node.hi = {-1e30F, -1e30F, -1e30F};
    Vec3 clo = node.lo, chi = node.hi;
    for (std::uint32_t i = first; i < first + count; ++i)
        for (std::size_t k = 0; k < 3; ++k) {
            const auto &p = positions_[indices_[tris_[i] * 3 + k]];
            node.lo = min3(node.lo, p);
            node.hi = max3(node.hi, p);
        }
    const auto centroid = [this](std::uint32_t t) {
        return (positions_[indices_[t * 3]] + positions_[indices_[t * 3 + 1]] +
                positions_[indices_[t * 3 + 2]]) *
               (1.F / 3.F);
    };
    for (std::uint32_t i = first; i < first + count; ++i) {
        clo = min3(clo, centroid(tris_[i]));
        chi = max3(chi, centroid(tris_[i]));
    }
    const auto at = static_cast<std::uint32_t>(nodes_.size());
    nodes_.push_back(node);
    if (count <= 4 || depth > 48) {
        nodes_[at].first = first;
        nodes_[at].count = count;
        return at;
    }
    const Vec3 extent = chi - clo;
    const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0
                     : extent.y >= extent.z                       ? 1
                                                                  : 2;
    const auto coord = [&](std::uint32_t t) {
        const Vec3 c = centroid(t);
        return axis == 0 ? c.x : axis == 1 ? c.y : c.z;
    };
    const auto mid = first + count / 2;
    std::nth_element(
        tris_.begin() + first, tris_.begin() + mid,
        tris_.begin() + first + count,
        [&](std::uint32_t a, std::uint32_t b) { return coord(a) < coord(b); });
    const auto left = build(first, mid - first, depth + 1);
    const auto right = build(mid, first + count - mid, depth + 1);
    nodes_[at].left = left;
    nodes_[at].right = right;
    return at;
}

std::optional<Reference::Hit> Reference::raycast(Vec3 origin,
                                                 Vec3 direction) const {
    if (nodes_.empty())
        return std::nullopt;
    const Vec3 d = normalize(direction);
    const Vec3 inv{1.F / (std::abs(d.x) > 1e-20F ? d.x : 1e-20F),
                   1.F / (std::abs(d.y) > 1e-20F ? d.y : 1e-20F),
                   1.F / (std::abs(d.z) > 1e-20F ? d.z : 1e-20F)};
    float best = 1e30F;
    std::uint32_t best_tri = npos;
    std::vector<std::uint32_t> stack{0};
    while (!stack.empty()) {
        const auto &node = nodes_[stack.back()];
        stack.pop_back();
        const float t1x = (node.lo.x - origin.x) * inv.x,
                    t2x = (node.hi.x - origin.x) * inv.x;
        const float t1y = (node.lo.y - origin.y) * inv.y,
                    t2y = (node.hi.y - origin.y) * inv.y;
        const float t1z = (node.lo.z - origin.z) * inv.z,
                    t2z = (node.hi.z - origin.z) * inv.z;
        const float near = std::max(
            {std::min(t1x, t2x), std::min(t1y, t2y), std::min(t1z, t2z)});
        const float far = std::min(
            {std::max(t1x, t2x), std::max(t1y, t2y), std::max(t1z, t2z)});
        if (far < std::max(near, 0.F) || near > best)
            continue;
        if (node.left == npos) {
            for (std::uint32_t i = node.first; i < node.first + node.count;
                 ++i) {
                const auto t = tris_[i];
                const Vec3 a = positions_[indices_[t * 3]];
                const Vec3 e1 = positions_[indices_[t * 3 + 1]] - a;
                const Vec3 e2 = positions_[indices_[t * 3 + 2]] - a;
                const Vec3 pv = cross(d, e2);
                const float det = dot(e1, pv);
                if (std::abs(det) < 1e-20F)
                    continue;
                const float inv_det = 1.F / det;
                const Vec3 tv = origin - a;
                const float u = dot(tv, pv) * inv_det;
                if (u < 0.F || u > 1.F)
                    continue;
                const Vec3 qv = cross(tv, e1);
                const float v = dot(d, qv) * inv_det;
                if (v < 0.F || u + v > 1.F)
                    continue;
                const float hit = dot(e2, qv) * inv_det;
                if (hit > 0.F && hit < best) {
                    best = hit;
                    best_tri = t;
                }
            }
            continue;
        }
        stack.push_back(node.left);
        stack.push_back(node.right);
    }
    if (best_tri == npos)
        return std::nullopt;
    const Vec3 a = positions_[indices_[best_tri * 3]];
    Vec3 n = normalize(cross(positions_[indices_[best_tri * 3 + 1]] - a,
                             positions_[indices_[best_tri * 3 + 2]] - a));
    if (dot(n, d) > 0.F)
        n = n * -1.F;
    return Hit{origin + d * best, n, best};
}

Reference::Hit Reference::closest(Vec3 point) const {
    Hit out{point, {0.F, 0.F, 1.F}, 1e30F};
    if (nodes_.empty())
        return out;
    float best2 = 1e30F;
    std::uint32_t best_tri = npos;
    std::vector<std::uint32_t> stack{0};
    while (!stack.empty()) {
        const auto index = stack.back();
        stack.pop_back();
        const auto &node = nodes_[index];
        if (box_distance2(point, node.lo, node.hi) >= best2)
            continue;
        if (node.left == npos) {
            for (std::uint32_t i = node.first; i < node.first + node.count;
                 ++i) {
                const auto t = tris_[i];
                const Vec3 c =
                    closest_on_triangle(point, positions_[indices_[t * 3]],
                                        positions_[indices_[t * 3 + 1]],
                                        positions_[indices_[t * 3 + 2]]);
                const Vec3 delta = c - point;
                const float d2 = dot(delta, delta);
                if (d2 < best2) {
                    best2 = d2;
                    best_tri = t;
                    out.point = c;
                }
            }
            continue;
        }
        // Nearer child last, so it is searched first.
        const auto &l = nodes_[node.left];
        const auto &r = nodes_[node.right];
        const bool left_first = box_distance2(point, l.lo, l.hi) <
                                box_distance2(point, r.lo, r.hi);
        stack.push_back(left_first ? node.right : node.left);
        stack.push_back(left_first ? node.left : node.right);
    }
    const Vec3 a = positions_[indices_[best_tri * 3]];
    out.normal = normalize(cross(positions_[indices_[best_tri * 3 + 1]] - a,
                                 positions_[indices_[best_tri * 3 + 2]] - a));
    out.distance = std::sqrt(best2);
    return out;
}

// --- Mesh -----------------------------------------------------------------

std::uint32_t Mesh::add_vertex(const Reference &ref, Vec3 p) {
    positions.push_back(ref.empty() ? p : ref.closest(p).point);
    return static_cast<std::uint32_t>(positions.size() - 1);
}

std::uint32_t Mesh::add_face(const Reference &ref,
                             std::span<const std::uint32_t> verts) {
    if (verts.size() != 3 && verts.size() != 4)
        return npos;
    for (std::size_t i = 0; i < verts.size(); ++i) {
        if (verts[i] >= positions.size())
            return npos;
        for (std::size_t j = i + 1; j < verts.size(); ++j)
            if (verts[i] == verts[j])
                return npos;
    }
    Face face;
    face.n = static_cast<std::uint8_t>(verts.size());
    std::copy(verts.begin(), verts.end(), face.v.begin());
    // Directed edges in use, and how many faces each undirected edge has.
    std::set<std::pair<std::uint32_t, std::uint32_t>> directed;
    std::map<std::uint64_t, int> uses;
    for (const auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k) {
            const auto a = f.v[k], b = f.v[after(k, f.n)];
            directed.emplace(a, b);
            ++uses[edge_key(a, b)];
        }
    std::vector<std::uint32_t> sorted(verts.begin(), verts.end());
    std::ranges::sort(sorted);
    for (const auto &f : faces) {
        std::vector<std::uint32_t> other(f.v.begin(), f.v.begin() + f.n);
        std::ranges::sort(other);
        if (other == sorted)
            return npos;
    }
    bool agree = false, disagree = false;
    for (std::uint8_t k = 0; k < face.n; ++k) {
        const auto a = face.v[k], b = face.v[after(k, face.n)];
        const auto used = uses.find(edge_key(a, b));
        if (used != uses.end() && used->second >= 2)
            return npos;
        // A neighbour running the edge the same way means this face is
        // turned against it.
        if (directed.contains({a, b}))
            disagree = true;
        if (directed.contains({b, a}))
            agree = true;
    }
    bool flip = disagree && !agree;
    if (!agree && !disagree && !ref.empty()) {
        // Alone: face out of the reference.
        Vec3 centre{}, normal{};
        for (std::uint8_t k = 0; k < face.n; ++k) {
            const Vec3 p = positions[face.v[k]];
            const Vec3 q = positions[face.v[after(k, face.n)]];
            centre = centre + p * (1.F / face.n);
            normal = normal + cross(p, q);
        }
        flip = dot(normal, ref.closest(centre).normal) < 0.F;
    }
    if (flip)
        std::reverse(face.v.begin(), face.v.begin() + face.n);
    faces.push_back(face);
    return static_cast<std::uint32_t>(faces.size() - 1);
}

std::uint32_t Mesh::extend_edge(const Reference &ref, std::uint32_t a,
                                std::uint32_t b, Vec3 to_a, Vec3 to_b) {
    const auto na = add_vertex(ref, to_a);
    const auto nb = add_vertex(ref, to_b);
    const std::array<std::uint32_t, 4> quad{a, b, nb, na};
    const auto f = add_face(ref, quad);
    if (f == npos) {
        positions.resize(positions.size() - 2);
        return npos;
    }
    return f;
}

void Mesh::move_vertex(const Reference &ref, std::uint32_t v, Vec3 to) {
    if (v < positions.size())
        positions[v] = ref.empty() ? to : ref.closest(to).point;
}

std::vector<std::uint32_t> Mesh::vertex_faces(std::uint32_t v) const {
    std::vector<std::uint32_t> out;
    for (std::uint32_t f = 0; f < faces.size(); ++f)
        for (std::uint8_t k = 0; k < faces[f].n; ++k)
            if (faces[f].v[k] == v) {
                out.push_back(f);
                break;
            }
    return out;
}

void Mesh::relax(const Reference &ref, Vec3 center, float radius,
                 float strength, int iterations, const Mirror &mirror,
                 const std::vector<char> *only) {
    const std::size_t n = positions.size();
    // Neighbours along edges, and which edges are open.
    std::vector<std::vector<std::uint32_t>> ring(n), open_ring(n);
    std::map<std::uint64_t, int> uses;
    for (const auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k)
            ++uses[edge_key(f.v[k], f.v[after(k, f.n)])];
    for (const auto &[key, count] : uses) {
        const auto a = static_cast<std::uint32_t>(key >> 32);
        const auto b = static_cast<std::uint32_t>(key & 0xFFFFFFFFU);
        ring[a].push_back(b);
        ring[b].push_back(a);
        if (count == 1) {
            open_ring[a].push_back(b);
            open_ring[b].push_back(a);
        }
    }
    const float plane = mirror.weld * ref.size();
    for (int it = 0; it < iterations; ++it) {
        std::vector<Vec3> next = positions;
        for (std::uint32_t v = 0; v < n; ++v) {
            if (ring[v].empty() ||
                (only != nullptr && (v >= only->size() || !(*only)[v])))
                continue;
            const Vec3 p = positions[v];
            float weight = strength;
            if (radius >= 0.F) {
                const float d = length(p - center);
                if (d > radius)
                    continue;
                weight *= 1.F - d / std::max(radius, 1e-20F);
            }
            // Boundary vertices average along the boundary only, so an
            // open edge keeps its line instead of shrinking inward.
            const auto &from = open_ring[v].empty() ? ring[v] : open_ring[v];
            Vec3 average{};
            for (const auto u : from)
                average = average + positions[u];
            average = average * (1.F / static_cast<float>(from.size()));
            Vec3 moved = p + (average - p) * weight;
            if (!ref.empty()) {
                const auto hit = ref.closest(moved);
                moved = hit.point;
            }
            if (mirror.on && std::abs(p.x) <= plane)
                moved.x = 0.F;
            next[v] = moved;
        }
        positions = std::move(next);
    }
}

void Mesh::remove_face(std::uint32_t f) {
    if (f < faces.size())
        faces.erase(faces.begin() + f);
}

void Mesh::remove_vertex(std::uint32_t v) {
    std::erase_if(faces, [v](const Face &f) {
        return std::find(f.v.begin(), f.v.begin() + f.n, v) !=
               f.v.begin() + f.n;
    });
}

void Mesh::merge_vertices(std::uint32_t keep, std::uint32_t drop) {
    if (keep == drop || keep >= positions.size() || drop >= positions.size())
        return;
    for (auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k)
            if (f.v[k] == drop)
                f.v[k] = keep;
    // A face that now repeats a vertex loses it: a quad becomes a triangle,
    // a triangle disappears.
    std::vector<Face> kept;
    for (auto f : faces) {
        Face g;
        g.n = 0;
        for (std::uint8_t k = 0; k < f.n; ++k) {
            const auto v = f.v[k];
            if (std::find(g.v.begin(), g.v.begin() + g.n, v) ==
                g.v.begin() + g.n)
                g.v[g.n++] = v;
        }
        if (g.n >= 3)
            kept.push_back(g);
    }
    faces = std::move(kept);
}

void Mesh::compact() {
    std::vector<std::uint32_t> remap(positions.size(), npos);
    std::vector<Vec3> kept;
    for (auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k) {
            auto &v = f.v[k];
            if (remap[v] == npos) {
                remap[v] = static_cast<std::uint32_t>(kept.size());
                kept.push_back(positions[v]);
            }
            v = remap[v];
        }
    positions = std::move(kept);
}

std::uint32_t Mesh::mirror_vertex(const Reference &ref, std::uint32_t v,
                                  const Mirror &mirror) {
    const float weld = mirror.weld * std::max(ref.size(), 1e-6F);
    const Vec3 p = positions[v];
    if (std::abs(p.x) <= weld)
        return v;
    const Vec3 target{-p.x, p.y, p.z};
    std::uint32_t best = npos;
    float best_d = weld;
    for (std::uint32_t u = 0; u < positions.size(); ++u) {
        const float d = length(positions[u] - target);
        if (d <= best_d) {
            best = u;
            best_d = d;
        }
    }
    if (best != npos)
        return best;
    positions.push_back(target);
    return static_cast<std::uint32_t>(positions.size() - 1);
}

std::uint32_t Mesh::mirror_partner(const Reference &ref, std::uint32_t v,
                                   const Mirror &mirror) const {
    const float weld = mirror.weld * std::max(ref.size(), 1e-6F);
    if (v >= positions.size())
        return npos;
    const Vec3 p = positions[v];
    if (std::abs(p.x) <= weld)
        return v;
    const Vec3 target{-p.x, p.y, p.z};
    std::uint32_t best = npos;
    float best_d = weld;
    for (std::uint32_t u = 0; u < positions.size(); ++u) {
        const float d = length(positions[u] - target);
        if (d <= best_d) {
            best = u;
            best_d = d;
        }
    }
    return best;
}

std::uint32_t Mesh::mirror_face(const Reference &ref, std::uint32_t f,
                                const Mirror &mirror) {
    if (f >= faces.size())
        return npos;
    const Face face = faces[f];
    std::array<std::uint32_t, 4> verts{};
    bool same = true;
    for (std::uint8_t k = 0; k < face.n; ++k) {
        verts[k] = mirror_vertex(ref, face.v[k], mirror);
        same = same && verts[k] == face.v[k];
    }
    if (same)
        return npos; // the face lies on the plane
    return add_face(ref, std::span(verts.data(), face.n));
}

void Mesh::weld_to_plane(const Reference &ref, const Mirror &mirror) {
    const float weld = mirror.weld * std::max(ref.size(), 1e-6F);
    for (auto &p : positions)
        if (std::abs(p.x) <= weld)
            p.x = 0.F;
}

std::vector<char> Mesh::near_poles(int rings) const {
    std::vector<std::uint32_t> valence(positions.size(), 0);
    std::map<std::uint64_t, int> uses;
    std::vector<std::vector<std::uint32_t>> next(positions.size());
    for (const auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k) {
            const auto a = f.v[k], b = f.v[after(k, f.n)];
            ++valence[a];
            ++uses[edge_key(a, b)];
            next[a].push_back(b);
            next[b].push_back(a);
        }
    std::vector<char> open(positions.size(), 0);
    for (const auto &[key, count] : uses)
        if (count == 1)
            open[key >> 32] = open[key & 0xFFFFFFFFU] = 1;
    std::vector<char> mark(positions.size(), 0);
    for (std::size_t v = 0; v < positions.size(); ++v)
        mark[v] = valence[v] != 0 && valence[v] != 4 && !open[v] ? 1 : 0;
    for (int r = 0; r < rings; ++r) {
        auto grown = mark;
        for (std::size_t v = 0; v < positions.size(); ++v)
            if (mark[v])
                for (const auto u : next[v])
                    grown[u] = 1;
        mark = std::move(grown);
    }
    return mark;
}

Stats Mesh::stats() const {
    Stats s;
    std::vector<char> used(positions.size(), 0);
    std::vector<std::uint32_t> valence(positions.size(), 0);
    std::map<std::uint64_t, int> uses;
    for (const auto &f : faces) {
        (f.n == 4 ? s.quads : s.triangles)++;
        for (std::uint8_t k = 0; k < f.n; ++k) {
            used[f.v[k]] = 1;
            ++valence[f.v[k]];
            ++uses[edge_key(f.v[k], f.v[after(k, f.n)])];
        }
    }
    std::vector<char> boundary(positions.size(), 0);
    for (const auto &[key, count] : uses) {
        if (count == 1) {
            ++s.boundary_edges;
            boundary[key >> 32] = boundary[key & 0xFFFFFFFFU] = 1;
        } else if (count > 2) {
            ++s.nonmanifold_edges;
        }
    }
    for (std::size_t v = 0; v < positions.size(); ++v) {
        if (!used[v])
            continue;
        ++s.vertices;
        if (!boundary[v] && valence[v] != 4)
            ++s.poles;
    }
    return s;
}

std::vector<std::array<std::uint32_t, 2>> Mesh::boundary_edges() const {
    std::map<std::uint64_t, int> uses;
    for (const auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k)
            ++uses[edge_key(f.v[k], f.v[after(k, f.n)])];
    std::vector<std::array<std::uint32_t, 2>> out;
    for (const auto &f : faces)
        for (std::uint8_t k = 0; k < f.n; ++k) {
            const auto a = f.v[k], b = f.v[after(k, f.n)];
            if (uses[edge_key(a, b)] == 1)
                out.push_back({a, b});
        }
    return out;
}

void Mesh::triangulate(std::vector<std::uint32_t> &indices,
                       std::vector<std::uint8_t> &quad_second) const {
    indices.clear();
    quad_second.clear();
    for (const auto &f : faces) {
        if (f.n == 3) {
            indices.insert(indices.end(), {f.v[0], f.v[1], f.v[2]});
            quad_second.push_back(0);
            continue;
        }
        const bool across = length(positions[f.v[0]] - positions[f.v[2]]) <=
                            length(positions[f.v[1]] - positions[f.v[3]]);
        if (across)
            indices.insert(indices.end(),
                           {f.v[0], f.v[1], f.v[2], f.v[0], f.v[2], f.v[3]});
        else
            indices.insert(indices.end(),
                           {f.v[1], f.v[2], f.v[3], f.v[1], f.v[3], f.v[0]});
        quad_second.push_back(0);
        quad_second.push_back(1);
    }
}

Mesh Mesh::from_triangles(std::span<const Vec3> positions,
                          std::span<const std::uint32_t> indices,
                          std::span<const std::uint8_t> quad_second) {
    Mesh m;
    m.positions.assign(positions.begin(), positions.end());
    const std::size_t count = indices.size() / 3;
    for (std::size_t t = 0; t < count; ++t) {
        const std::array<std::uint32_t, 3> a{
            indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2]};
        const bool paired = t + 1 < count && t + 1 < quad_second.size() &&
                            quad_second[t + 1] != 0;
        if (!paired) {
            m.faces.push_back({{a[0], a[1], a[2], npos}, 3});
            continue;
        }
        const std::array<std::uint32_t, 3> b{
            indices[t * 3 + 3], indices[t * 3 + 4], indices[t * 3 + 5]};
        // The vertex of b that a lacks goes between the shared pair.
        std::uint32_t extra = npos;
        for (const auto v : b)
            if (std::ranges::find(a, v) == a.end())
                extra = v;
        Face quad;
        quad.n = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            quad.v[quad.n++] = a[k];
            const auto next = a[(k + 1) % 3];
            // a's edge (a[k], next) is the diagonal when b runs next -> a[k].
            for (std::size_t j = 0; j < 3; ++j)
                if (b[j] == next && b[(j + 1) % 3] == a[k] && extra != npos &&
                    quad.n < 4)
                    quad.v[quad.n++] = extra;
        }
        if (quad.n == 4)
            m.faces.push_back(quad);
        else {
            m.faces.push_back({{a[0], a[1], a[2], npos}, 3});
            m.faces.push_back({{b[0], b[1], b[2], npos}, 3});
        }
        ++t;
    }
    return m;
}

// --- auto_retopo ----------------------------------------------------------

namespace {

// Joins pairs of triangles into quads, best-shaped pairs first: a quad is
// good when its corners are near right angles and its two halves near
// coplanar.
Mesh pair_into_quads(const std::vector<Vec3> &positions,
                     const std::vector<std::uint32_t> &indices) {
    const std::size_t count = indices.size() / 3;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> by_edge;
    for (std::uint32_t t = 0; t < count; ++t)
        for (std::size_t k = 0; k < 3; ++k)
            by_edge[edge_key(indices[t * 3 + k], indices[t * 3 + (k + 1) % 3])]
                .push_back(t);
    struct Candidate {
        float cost;
        std::uint32_t a, b;
        Face quad;
    };
    std::vector<Candidate> candidates;
    for (const auto &[key, tris] : by_edge) {
        if (tris.size() != 2)
            continue;
        const auto ta = tris[0], tb = tris[1];
        const auto s0 = static_cast<std::uint32_t>(key >> 32);
        const auto s1 = static_cast<std::uint32_t>(key & 0xFFFFFFFFU);
        // The quad: around triangle a, with b's far vertex inserted at the
        // shared edge.
        std::uint32_t far = npos;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto v = indices[tb * 3 + k];
            if (v != s0 && v != s1)
                far = v;
        }
        Face quad;
        quad.n = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto v = indices[ta * 3 + k];
            const auto next = indices[ta * 3 + (k + 1) % 3];
            quad.v[quad.n++] = v;
            if (edge_key(v, next) == key)
                quad.v[quad.n++] = far;
        }
        float cost = 0.F;
        for (std::size_t k = 0; k < 4; ++k) {
            const Vec3 p = positions[quad.v[k]];
            const Vec3 e0 = normalize(positions[quad.v[(k + 1) % 4]] - p);
            const Vec3 e1 = normalize(positions[quad.v[(k + 3) % 4]] - p);
            cost += std::abs(dot(e0, e1)); // 0 at a right angle
        }
        const auto tri_normal = [&](std::uint32_t t) {
            return normalize(cross(
                positions[indices[t * 3 + 1]] - positions[indices[t * 3]],
                positions[indices[t * 3 + 2]] - positions[indices[t * 3]]));
        };
        cost += 2.F * (1.F - dot(tri_normal(ta), tri_normal(tb)));
        candidates.push_back({cost, ta, tb, quad});
    }
    std::ranges::sort(candidates, [](const Candidate &x, const Candidate &y) {
        return x.cost != y.cost ? x.cost < y.cost
                                : std::tie(x.a, x.b) < std::tie(y.a, y.b);
    });
    std::vector<char> used(count, 0);
    Mesh m;
    m.positions = positions;
    for (const auto &c : candidates) {
        if (used[c.a] || used[c.b] || c.cost > 2.5F)
            continue;
        used[c.a] = used[c.b] = 1;
        m.faces.push_back(c.quad);
    }
    for (std::uint32_t t = 0; t < count; ++t)
        if (!used[t])
            m.faces.push_back({{indices[t * 3], indices[t * 3 + 1],
                                indices[t * 3 + 2], npos},
                               3});
    return m;
}

} // namespace

// One Catmull-Clark step of topology (positions linear): every face becomes
// quads around its centre, so the result is all quads.
Mesh detail::subdivide(const Mesh &in) {
    Mesh out;
    out.positions = in.positions;
    std::unordered_map<std::uint64_t, std::uint32_t> edge_point;
    const auto midpoint = [&](std::uint32_t a, std::uint32_t b) {
        const auto key = edge_key(a, b);
        if (const auto it = edge_point.find(key); it != edge_point.end())
            return it->second;
        out.positions.push_back((in.positions[a] + in.positions[b]) * 0.5F);
        const auto at = static_cast<std::uint32_t>(out.positions.size() - 1);
        edge_point.emplace(key, at);
        return at;
    };
    for (const auto &f : in.faces) {
        Vec3 centre{};
        for (std::uint8_t k = 0; k < f.n; ++k)
            centre = centre + in.positions[f.v[k]] * (1.F / f.n);
        out.positions.push_back(centre);
        const auto c = static_cast<std::uint32_t>(out.positions.size() - 1);
        for (std::uint8_t k = 0; k < f.n; ++k) {
            const auto prev = f.v[before(k, f.n)];
            const auto v = f.v[k];
            const auto next = f.v[after(k, f.n)];
            out.faces.push_back(
                {{v, midpoint(v, next), c, midpoint(prev, v)}, 4});
        }
    }
    return out;
}

namespace {
using detail::subdivide;

// The x >= 0 half of a triangle mesh, cut exactly on the plane: triangles
// that cross it are clipped, and each crossing edge gets one shared new
// vertex at x = 0, so the cut is a clean open boundary on the plane.
dcc::Mesh clip_positive_x(const dcc::Mesh &in) {
    dcc::Mesh out(in.id, in.name);
    std::vector<std::uint32_t> kept(in.vertices.size(), npos);
    const auto keep = [&](std::uint32_t v) {
        if (kept[v] == npos) {
            kept[v] = static_cast<std::uint32_t>(out.vertices.size());
            out.vertices.push_back(in.vertices[v]);
        }
        return kept[v];
    };
    std::unordered_map<std::uint64_t, std::uint32_t> cut;
    const auto crossing = [&](std::uint32_t a, std::uint32_t b) {
        const auto key = edge_key(a, b);
        if (const auto it = cut.find(key); it != cut.end())
            return it->second;
        const Vec3 pa = in.vertices[a].position, pb = in.vertices[b].position;
        const float t = pa.x / (pa.x - pb.x);
        Vertex v{pa + (pb - pa) * t, {}};
        v.position.x = 0.F;
        out.vertices.push_back(v);
        const auto at = static_cast<std::uint32_t>(out.vertices.size() - 1);
        cut.emplace(key, at);
        return at;
    };
    for (std::size_t t = 0; t + 2 < in.indices.size(); t += 3) {
        const std::array<std::uint32_t, 3> tri{
            in.indices[t], in.indices[t + 1], in.indices[t + 2]};
        std::vector<std::uint32_t> poly;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto a = tri[static_cast<std::size_t>(k)];
            const auto b = tri[static_cast<std::size_t>((k + 1) % 3)];
            const bool a_in = in.vertices[a].position.x >= 0.F;
            const bool b_in = in.vertices[b].position.x >= 0.F;
            if (a_in)
                poly.push_back(keep(a));
            if (a_in != b_in && in.vertices[a].position.x != 0.F &&
                in.vertices[b].position.x != 0.F)
                poly.push_back(crossing(a, b));
        }
        for (std::size_t k = 1; k + 1 < poly.size(); ++k)
            out.indices.insert(out.indices.end(),
                               {poly[0], poly[k], poly[k + 1]});
    }
    return out;
}

} // namespace

Mesh Mesh::from_triangles_paired(std::span<const Vec3> positions,
                                 std::span<const std::uint32_t> indices) {
    return pair_into_quads({positions.begin(), positions.end()},
                           {indices.begin(), indices.end()});
}

Mesh auto_retopo(const Reference &ref, const AutoOptions &options) {
    if (ref.empty())
        return {};
    detail::report(options, 0.F);
    const double target = std::max<double>(options.target_faces, 24.0);
    // Faces before the final division: a quarter as many, as quads, so
    // about half the target in triangles. Their edge, for equilateral
    // triangles of that area. Following forms, the remesh is instead a fine
    // one the lattice is traced over: its quads (a quarter of the target)
    // are `lattice` across, and the triangles a few times finer.
    const bool follow = options.follow_forms;
    // (Extraction merges a little across cells, so the lattice is set a
    // little finer than the bare area count says.)
    const auto lattice = static_cast<float>(
        0.9 * std::sqrt(ref.area() / std::max(target / 4.0, 1.0)));
    const double triangles =
        follow ? ref.area() / (std::sqrt(3.0) / 4.0 *
                               std::pow(static_cast<double>(lattice) / 3.0, 2))
               : target / 2.0;
    const double area = ref.area() / triangles;
    const auto edge =
        static_cast<float>(std::sqrt(4.0 * area / std::sqrt(3.0)));

    // Start: the reference as a manifold surface. A closed one is voxelised
    // first -- fast, even, and free of the dense mesh's flaws.
    dcc::Mesh start;
    {
        std::vector<Vertex> vertices;
        for (const auto &p : ref.positions())
            vertices.push_back({p, {}});
        dcc::Mesh source(MeshId{1}, "reference", std::move(vertices),
                         {ref.indices().begin(), ref.indices().end()});
        if (ref.closed()) {
            const auto volume =
                SparseVoxelVolume::voxelize(source, edge * 0.5F);
            start = volume.extract_surface(MeshId{1}, "retopo");
        }
        if (start.indices.empty())
            start = std::move(source);
    }
    // Mirrored: only the +X half is remeshed, its cut pinned to the plane,
    // and mirrored across at the end, so the two halves match exactly.
    const bool half = options.mirror.on;
    if (half)
        start = clip_positive_x(start);
    const double wanted = half ? triangles / 2.0 : triangles;
    const float on_plane = edge * 0.05F;
    auto surface = SurfaceMesh::from_mesh(start);
    const auto bounds = surface.bounds();
    if (!bounds)
        return {};
    const Vec3 centre = (bounds->first + bounds->second) * 0.5F;
    const float reach = length(bounds->second - bounds->first);
    // Even triangles at `max_edge`: refine splits above it and collapses
    // below 0.4 of it, so edges settle near 0.7 of it.
    const float max_edge = edge / 0.6F;
    const auto project = [&] {
        std::vector<std::uint32_t> ids;
        std::vector<Vec3> to;
        for (std::uint32_t v = 0; v < surface.vertex_capacity(); ++v)
            if (surface.vertex_alive(v)) {
                ids.push_back(v);
                const Vec3 p = surface.position(v);
                Vec3 q = ref.closest(p).point;
                // The cut stays on the plane: it slides along it only.
                if (half && std::abs(p.x) <= on_plane &&
                    surface.on_boundary(v))
                    q.x = 0.F;
                to.push_back(q);
            }
        surface.move_vertices(ids, to);
        surface.finish();
    };
    // Remesh, then measure: where the surface resists (open edges, thin
    // parts) the count drifts, so the edge is rescaled toward the target
    // and the remesh runs again, a few times at most.
    float edge_now = max_edge;
    for (int round = 0; round < 4; ++round) {
        detail::report(options,
                       (follow ? 0.1F : 0.2F) * static_cast<float>(round + 1));
        for (int pass = 0; pass < 12; ++pass) {
            const auto stats = surface.refine(centre, reach, edge_now,
                                              RefineMode::split_and_collapse,
                                              std::size_t{1} << 26);
            project();
            if (stats.total() == 0 && pass >= 3)
                break;
        }
        const double have = static_cast<double>(surface.triangle_count());
        const double ratio = have / wanted;
        if (ratio > 0.8 && ratio < 1.25)
            break;
        edge_now *= static_cast<float>(std::sqrt(ratio));
    }
    const auto remeshed = surface.to_mesh(MeshId{1}, "retopo");
    std::vector<Vec3> positions;
    positions.reserve(remeshed.vertices.size());
    for (const auto &v : remeshed.vertices)
        positions.push_back(v.position);

    detail::report(options, follow ? 0.4F : 0.85F);
    Mesh m = follow ? detail::flow_quads(positions, remeshed.indices, lattice,
                                         options.feature_weight, half,
                                         on_plane, options)
                    : subdivide(pair_into_quads(positions, remeshed.indices));
    for (auto &p : m.positions) {
        const bool plane = half && std::abs(p.x) <= on_plane;
        p = ref.closest(p).point;
        if (plane)
            p.x = 0.F;
    }
    // Relax with the plane held: what is on it stays on it.
    Mirror hold = options.mirror;
    hold.weld = std::max(hold.weld, on_plane / std::max(ref.size(), 1e-6F));
    // Lightly when following forms: relaxing evens spacing but also pulls
    // loops off the directions the field chose.
    m.relax(ref, {}, -1.F, follow ? 0.25F : 0.5F, follow ? 1 : 3, hold);
    // Following forms, the field's singularities leave knots of uneven
    // quads about the poles; those, and only those, are evened out, so the
    // aligned loops elsewhere stay as they are.
    if (follow) {
        const auto knots = m.near_poles(2);
        m.relax(ref, {}, -1.F, 0.5F, 4, hold, &knots);
    }
    detail::report(options, 0.98F);
    if (!half)
        return m;
    for (auto &p : m.positions)
        if (std::abs(p.x) <= on_plane)
            p.x = 0.F;
    // The half's open edges should all be the cut: whatever of them strayed
    // from the plane (within a cell of it) goes back on, so the two halves
    // share the whole seam.
    const float seam = follow ? lattice : edge * 2.F;
    std::map<std::uint32_t, float> snapped; // vertex -> the x it had
    for (const auto &e : m.boundary_edges())
        for (const auto v : e)
            if (m.positions[v].x != 0.F &&
                std::abs(m.positions[v].x) <= seam) {
                snapped.emplace(v, m.positions[v].x);
                m.positions[v].x = 0.F;
            }
    // But not where it would lay an inner edge -- one with faces on both
    // sides -- along the plane: the mirror would give that edge four faces.
    for (bool again = true; again;) {
        again = false;
        std::map<std::uint64_t, int> uses;
        for (const auto &f : m.faces)
            for (std::uint8_t k = 0; k < f.n; ++k)
                ++uses[edge_key(f.v[k], f.v[after(k, f.n)])];
        for (const auto &[key, count] : uses) {
            const auto a = static_cast<std::uint32_t>(key >> 32);
            const auto b = static_cast<std::uint32_t>(key & 0xFFFFFFFFU);
            if (count < 2 || m.positions[a].x != 0.F ||
                m.positions[b].x != 0.F)
                continue;
            for (const auto v : {a, b})
                if (const auto it = snapped.find(v); it != snapped.end()) {
                    m.positions[v].x = it->second;
                    snapped.erase(it);
                    again = true;
                    break;
                }
        }
    }
    // Only the seam belongs on the plane. A vertex inside the half that
    // landed on it would be shared with its own mirror and fold the mesh,
    // so it steps just off.
    {
        std::vector<char> seam_vertex(m.positions.size(), 0);
        for (const auto &e : m.boundary_edges())
            seam_vertex[e[0]] = seam_vertex[e[1]] = 1;
        for (std::size_t v = 0; v < m.positions.size(); ++v)
            if (!seam_vertex[v] && m.positions[v].x == 0.F)
                m.positions[v].x = std::max(edge * 1e-3F, 1e-7F);
    }
    // The other half: every vertex off the plane gets its twin, and every
    // face its mirror image, turned to face out.
    const auto count = static_cast<std::uint32_t>(m.positions.size());
    std::vector<std::uint32_t> twin(count);
    for (std::uint32_t v = 0; v < count; ++v) {
        const Vec3 p = m.positions[v];
        if (p.x == 0.F) {
            twin[v] = v;
            continue;
        }
        twin[v] = static_cast<std::uint32_t>(m.positions.size());
        m.positions.push_back({-p.x, p.y, p.z});
    }
    const auto faces = m.faces.size();
    for (std::size_t f = 0; f < faces; ++f) {
        Face g = m.faces[f];
        for (std::uint8_t k = 0; k < g.n; ++k)
            g.v[k] = twin[g.v[k]];
        std::reverse(g.v.begin(), g.v.begin() + g.n);
        m.faces.push_back(g);
    }
    return m;
}

} // namespace dcc::retopo
