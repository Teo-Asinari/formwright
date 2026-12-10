// Quadric error edge collapse: see dcc/mesh_decimate.hpp.
#include "dcc/mesh_decimate.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace dcc {
namespace {

struct D3 {
    double x{}, y{}, z{};
};
D3 operator+(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
D3 operator-(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
D3 operator*(D3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
D3 cross(D3 a, D3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
double length(D3 a) { return std::sqrt(dot(a, a)); }

// Sum of weighted squared distances to planes: x'Ax + 2b'x + c, with the
// weights' total kept so the error can be read back as a distance.
struct Quadric {
    double a00{}, a01{}, a02{}, a11{}, a12{}, a22{};
    double b0{}, b1{}, b2{}, c{}, w{};

    // The plane n.x + d = 0, n unit.
    void add_plane(D3 n, double d, double weight) {
        a00 += weight * n.x * n.x;
        a01 += weight * n.x * n.y;
        a02 += weight * n.x * n.z;
        a11 += weight * n.y * n.y;
        a12 += weight * n.y * n.z;
        a22 += weight * n.z * n.z;
        b0 += weight * d * n.x;
        b1 += weight * d * n.y;
        b2 += weight * d * n.z;
        c += weight * d * d;
        w += weight;
    }
    Quadric &operator+=(const Quadric &o) {
        a00 += o.a00;
        a01 += o.a01;
        a02 += o.a02;
        a11 += o.a11;
        a12 += o.a12;
        a22 += o.a22;
        b0 += o.b0;
        b1 += o.b1;
        b2 += o.b2;
        c += o.c;
        w += o.w;
        return *this;
    }
    [[nodiscard]] double eval(D3 p) const {
        const double ax = a00 * p.x + a01 * p.y + a02 * p.z,
                     ay = a01 * p.x + a11 * p.y + a12 * p.z,
                     az = a02 * p.x + a12 * p.y + a22 * p.z;
        return std::max(0.0, p.x * ax + p.y * ay + p.z * az +
                                 2.0 * (b0 * p.x + b1 * p.y + b2 * p.z) + c);
    }
    // The point of least error, where A is well enough conditioned to have
    // one: near-flat or crease-only neighbourhoods have a line or plane of
    // equally good points, and solving there lands anywhere along it.
    [[nodiscard]] bool optimum(D3 &out) const {
        const double c00 = a11 * a22 - a12 * a12, c01 = a02 * a12 - a01 * a22,
                     c02 = a01 * a12 - a02 * a11;
        const double det = a00 * c00 + a01 * c01 + a02 * c02;
        const double scale = (a00 + a11 + a22) / 3.0;
        if (!(std::abs(det) > 1e-6 * scale * scale * scale))
            return false;
        const double c11 = a00 * a22 - a02 * a02, c12 = a01 * a02 - a00 * a12,
                     c22 = a00 * a11 - a01 * a01;
        const double inv = -1.0 / det;
        out = {(c00 * b0 + c01 * b1 + c02 * b2) * inv,
               (c01 * b0 + c11 * b1 + c12 * b2) * inv,
               (c02 * b0 + c12 * b1 + c22 * b2) * inv};
        return std::isfinite(out.x) && std::isfinite(out.y) &&
               std::isfinite(out.z);
    }
};

// 1 for an equilateral triangle, 0 for a sliver; from twice its area.
double quality(D3 a, D3 b, D3 c) {
    const double lengths =
        dot(b - a, b - a) + dot(c - b, c - b) + dot(a - c, a - c);
    if (!(lengths > 0.0))
        return 0.0;
    return 2.0 * std::sqrt(3.0) * length(cross(b - a, c - a)) / lengths;
}

struct Candidate {
    double key{};   // what orders collapses: error, then edge length
    double error{}; // root-mean-square distance, model units
    D3 at{};
    std::uint32_t u{}, v{}, u_version{}, v_version{};
};
// What the queue holds: small, so the heap stays in cache. Where the
// collapse puts its vertex is worked out again when it comes up, from the
// same quadrics (the versions prove them unchanged), so it is the same.
struct Entry {
    double key{};
    std::uint32_t u{}, v{}, u_version{}, v_version{};
    explicit Entry(const Candidate &c)
        : key(c.key), u(c.u), v(c.v), u_version(c.u_version),
          v_version(c.v_version) {}
};
struct Later {
    bool operator()(const Entry &a, const Entry &b) const {
        if (a.key != b.key)
            return a.key > b.key;
        if (a.u != b.u)
            return a.u > b.u;
        return a.v > b.v;
    }
};

class Decimator {
  public:
    Decimator(const Mesh &mesh, const DecimateOptions &options)
        : options_(options) {
        const auto n = mesh.vertices.size();
        pos_.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            const auto &p = mesh.vertices[i].position;
            pos_[i] = {p.x, p.y, p.z};
        }
        tri_.reserve(mesh.indices.size() / 3);
        for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const std::array<std::uint32_t, 3> f{
                mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
            if (f[0] >= n || f[1] >= n || f[2] >= n || f[0] == f[1] ||
                f[1] == f[2] || f[2] == f[0])
                continue;
            tri_.push_back(f);
        }
        dead_.assign(tri_.size(), 0);
        faces_.resize(n);
        quadric_.resize(n);
        boundary_.assign(n, 0);
        locked_.assign(n, 0);
        removed_.assign(n, 0);
        version_.assign(n, 0);

        D3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
        for (std::uint32_t f = 0; f < tri_.size(); ++f)
            for (const auto c : tri_[f]) {
                faces_[c].push_back(f);
                lo = {std::min(lo.x, pos_[c].x), std::min(lo.y, pos_[c].y),
                      std::min(lo.z, pos_[c].z)};
                hi = {std::max(hi.x, pos_[c].x), std::max(hi.y, pos_[c].y),
                      std::max(hi.z, pos_[c].z)};
            }
        diagonal_ = tri_.empty() ? 0.0 : length(hi - lo);

        for (const auto &f : tri_) {
            const D3 face = face_cross(f);
            const double twice = length(face);
            if (!(twice > 0.0))
                continue;
            const D3 unit = face * (1.0 / twice);
            const double d = -dot(unit, pos_[f[0]]);
            for (const auto c : f)
                quadric_[c].add_plane(unit, d, 0.5 * twice);
        }

        // Edges, each with the faces along it: one is an open border, held
        // by a plane through it square to its face; more than two is a
        // non-manifold edge, which holds still.
        std::vector<std::pair<std::uint64_t, std::uint32_t>> along;
        along.reserve(tri_.size() * 3);
        for (std::uint32_t f = 0; f < tri_.size(); ++f)
            for (std::size_t e = 0; e < 3; ++e)
                along.emplace_back(key(tri_[f][e], tri_[f][(e + 1) % 3]), f);
        std::sort(along.begin(), along.end());
        edges_.reserve(along.size() / 2 + 1);
        for (std::size_t i = 0; i < along.size();) {
            std::size_t j = i;
            while (j < along.size() && along[j].first == along[i].first)
                ++j;
            const auto a = static_cast<std::uint32_t>(along[i].first >> 32),
                       b = static_cast<std::uint32_t>(along[i].first);
            if (j - i == 1) {
                boundary_[a] = boundary_[b] = 1;
                const D3 edge = pos_[b] - pos_[a];
                const D3 normal = face_cross(tri_[along[i].second]);
                D3 side = cross(edge, normal);
                const double s = length(side);
                if (s > 0.0) {
                    side = side * (1.0 / s);
                    const double weight =
                        options_.boundary_weight * dot(edge, edge);
                    const double d = -dot(side, pos_[a]);
                    quadric_[a].add_plane(side, d, weight);
                    quadric_[b].add_plane(side, d, weight);
                }
            } else if (j - i > 2) {
                locked_[a] = locked_[b] = 1;
            }
            edges_.emplace_back(a, b);
            i = j;
        }
        alive_ = tri_.size();
    }

    bool run(std::size_t target, DecimateStats &stats) {
        const double cos_turn =
            std::cos(std::clamp(static_cast<double>(options_.max_normal_turn),
                                0.0, 180.0) *
                     3.14159265358979323846 / 180.0);
        const double limit =
            options_.max_error > 0.F
                ? static_cast<double>(options_.max_error) * diagonal_
                : std::numeric_limits<double>::infinity();
        const std::size_t start = alive_;
        const double work =
            start > target ? static_cast<double>(start - target) : 1.0;
        std::size_t collapses = 0;
        bool held_by_error = false;
        // A collapse refused now may be fine once its neighbours have
        // moved, so a pass that ends short of the target starts another
        // over every edge left, until one makes no progress.
        for (bool first = true; alive_ > target; first = false) {
            std::priority_queue<Entry, std::vector<Entry>, Later> heap;
            {
                std::vector<Entry> all;
                all.reserve(first ? edges_.size() : alive_ * 3 / 2);
                if (first) {
                    for (const auto &[a, b] : edges_)
                        if (Candidate c; plan(a, b, c))
                            all.emplace_back(c);
                } else {
                    for (std::uint32_t a = 0; a < faces_.size(); ++a) {
                        if (removed_[a] != 0)
                            continue;
                        neighbours(a, ring_);
                        for (const auto b : ring_)
                            if (a < b)
                                if (Candidate c; plan(a, b, c))
                                    all.emplace_back(c);
                    }
                }
                heap = decltype(heap)(Later{}, std::move(all));
            }
            const std::size_t before = alive_;
            held_by_error = false;
            while (alive_ > target && !heap.empty()) {
                const Entry e = heap.top();
                heap.pop();
                if (removed_[e.u] != 0 || removed_[e.v] != 0 ||
                    version_[e.u] != e.u_version ||
                    version_[e.v] != e.v_version)
                    continue;
                Candidate c;
                (void)plan(e.u, e.v, c);
                if (c.error > limit) {
                    held_by_error = true;
                    continue;
                }
                if (!allowed(c.u, c.v, c.at, cos_turn))
                    continue;
                collapse(c.u, c.v, c.at);
                stats.max_error = std::max(
                    stats.max_error,
                    diagonal_ > 0.0 ? static_cast<float>(c.error / diagonal_)
                                    : 0.F);
                neighbours(c.v, ring_);
                for (const auto w : ring_)
                    if (Candidate next; plan(c.v, w, next))
                        heap.emplace(next);
                if (++collapses % 2048 == 0 && options_.progress &&
                    !options_.progress(static_cast<float>(
                        static_cast<double>(start - alive_) / work)))
                    return false;
            }
            if (alive_ == before)
                break;
        }
        stats.stopped_by_error = alive_ > target && held_by_error;
        return true;
    }

    [[nodiscard]] Mesh result(MeshId id, const std::string &name) const {
        Mesh out{id, name};
        std::vector<std::uint32_t> remap(
            pos_.size(), std::numeric_limits<std::uint32_t>::max());
        std::vector<D3> normal;
        for (std::uint32_t f = 0; f < tri_.size(); ++f) {
            if (dead_[f] != 0)
                continue;
            for (const auto c : tri_[f]) {
                if (remap[c] == std::numeric_limits<std::uint32_t>::max()) {
                    remap[c] = static_cast<std::uint32_t>(out.vertices.size());
                    out.vertices.push_back({{static_cast<float>(pos_[c].x),
                                             static_cast<float>(pos_[c].y),
                                             static_cast<float>(pos_[c].z)},
                                            {}});
                    normal.push_back({});
                }
                out.indices.push_back(remap[c]);
            }
            // Area-weighted: the cross product's length is twice the area.
            const D3 n = face_cross(tri_[f]);
            for (const auto c : tri_[f])
                normal[remap[c]] = normal[remap[c]] + n;
        }
        for (std::size_t i = 0; i < normal.size(); ++i) {
            const double l = length(normal[i]);
            if (l > 0.0)
                out.vertices[i].normal = {static_cast<float>(normal[i].x / l),
                                          static_cast<float>(normal[i].y / l),
                                          static_cast<float>(normal[i].z / l)};
        }
        return out;
    }

    [[nodiscard]] std::size_t alive() const noexcept { return alive_; }

  private:
    static std::uint64_t key(std::uint32_t a, std::uint32_t b) {
        return (static_cast<std::uint64_t>(std::min(a, b)) << 32) |
               std::max(a, b);
    }
    [[nodiscard]] D3 face_cross(const std::array<std::uint32_t, 3> &f) const {
        return cross(pos_[f[1]] - pos_[f[0]], pos_[f[2]] - pos_[f[0]]);
    }
    // The vertices sharing a triangle with v, sorted, into `out`.
    void neighbours(std::uint32_t v, std::vector<std::uint32_t> &out) const {
        out.clear();
        for (const auto f : faces_[v])
            for (const auto c : tri_[f])
                if (c != v)
                    out.push_back(c);
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
    }

    // Where collapsing a-b would put the merged vertex, and its cost.
    bool plan(std::uint32_t a, std::uint32_t b, Candidate &out) const {
        if (locked_[a] != 0 && locked_[b] != 0)
            return false;
        Quadric q = quadric_[a];
        q += quadric_[b];
        const D3 pa = pos_[a], pb = pos_[b], edge = pb - pa;
        const double len2 = dot(edge, edge);
        D3 at{};
        if (locked_[a] != 0) {
            at = pa;
        } else if (locked_[b] != 0) {
            at = pb;
        } else {
            const D3 mid = (pa + pb) * 0.5;
            bool solved = q.optimum(at);
            if (solved) {
                const D3 off = at - mid;
                solved = dot(off, off) <= len2;
            }
            if (!solved) {
                // The best point along the edge: the error is a parabola
                // in t from a (t = 0) to b (t = 1).
                const double e0 = q.eval(pa), e1 = q.eval(pb),
                             em = q.eval(mid);
                const double curve = 2.0 * (e0 + e1 - 2.0 * em);
                double t = 0.5;
                if (curve > 0.0)
                    t = std::clamp(0.5 - (e1 - e0) / (2.0 * curve), 0.0, 1.0);
                at = pa + edge * t;
                double best = q.eval(at);
                if (e0 < best) {
                    at = pa;
                    best = e0;
                }
                if (e1 < best)
                    at = pb;
            }
        }
        const double cost = q.eval(at);
        out.u = a;
        out.v = b;
        out.at = at;
        out.u_version = version_[a];
        out.v_version = version_[b];
        out.error = q.w > 0.0 ? std::sqrt(cost / q.w) : 0.0;
        // Among equal errors -- a flat area's are all zero -- the shortest
        // edge goes first, so flat areas thin out evenly.
        out.key = cost + 1e-6 * len2 * len2;
        return true;
    }

    bool allowed(std::uint32_t u, std::uint32_t v, D3 at, double cos_turn) {
        std::array<std::uint32_t, 2> shared{};
        std::size_t count = 0;
        for (const auto f : faces_[u]) {
            const auto &t = tri_[f];
            if (t[0] == v || t[1] == v || t[2] == v) {
                if (count == 2)
                    return false; // non-manifold edge
                shared[count++] = f;
            }
        }
        if (count == 0)
            return false;
        // An inner edge between two border vertices: collapsing it would
        // pinch the surface where the borders meet.
        if (count == 2 && boundary_[u] != 0 && boundary_[v] != 0)
            return false;
        // The link condition: the two ends share exactly the vertices
        // opposite the edge, or the collapse changes the topology.
        auto &nu = ring_u_, &nv = ring_v_;
        neighbours(u, nu);
        neighbours(v, nv);
        std::size_t common = 0;
        for (std::size_t i = 0, j = 0; i < nu.size() && j < nv.size();) {
            if (nu[i] < nv[j])
                ++i;
            else if (nv[j] < nu[i])
                ++j;
            else {
                common += nu[i] != u && nu[i] != v ? 1U : 0U;
                ++i;
                ++j;
            }
        }
        if (common != count)
            return false;

        const double min_quality = options_.min_quality;
        auto &after = after_;
        after.clear();
        for (const auto *list : {&faces_[u], &faces_[v]}) {
            for (const auto f : *list) {
                if (f == shared[0] || (count == 2 && f == shared[1]))
                    continue;
                const auto &t = tri_[f];
                std::array<D3, 3> old{}, now{};
                std::array<std::uint32_t, 3> ids{};
                for (std::size_t k = 0; k < 3; ++k) {
                    old[k] = pos_[t[k]];
                    const bool moves = t[k] == u || t[k] == v;
                    now[k] = moves ? at : old[k];
                    ids[k] = moves ? v : t[k];
                }
                const D3 n0 = cross(old[1] - old[0], old[2] - old[0]),
                         n1 = cross(now[1] - now[0], now[2] - now[0]);
                const double l0 = length(n0), l1 = length(n1);
                if (!(l1 > 0.0))
                    return false;
                if (l0 > 0.0 && dot(n0, n1) < cos_turn * l0 * l1)
                    return false;
                const double q1 = quality(now[0], now[1], now[2]);
                if (q1 < min_quality && q1 < quality(old[0], old[1], old[2]))
                    return false;
                std::sort(ids.begin(), ids.end());
                after.push_back(ids);
            }
        }
        // Two triangles over the same three vertices: a tetrahedron, or
        // something like it, folding flat.
        std::sort(after.begin(), after.end());
        return std::adjacent_find(after.begin(), after.end()) == after.end();
    }

    void collapse(std::uint32_t u, std::uint32_t v, D3 at) {
        const auto erase = [](std::vector<std::uint32_t> &list,
                              std::uint32_t f) {
            list.erase(std::remove(list.begin(), list.end(), f), list.end());
        };
        for (const auto f : faces_[u]) {
            auto &t = tri_[f];
            if (t[0] == v || t[1] == v || t[2] == v) {
                dead_[f] = 1;
                --alive_;
                for (const auto c : t)
                    if (c != u)
                        erase(faces_[c], f);
            }
        }
        for (const auto f : faces_[u]) {
            if (dead_[f] != 0)
                continue;
            for (auto &c : tri_[f])
                if (c == u)
                    c = v;
            faces_[v].push_back(f);
        }
        faces_[u].clear();
        faces_[u].shrink_to_fit();
        pos_[v] = at;
        quadric_[v] += quadric_[u];
        boundary_[v] = static_cast<char>(boundary_[v] | boundary_[u]);
        locked_[v] = static_cast<char>(locked_[v] | locked_[u]);
        removed_[u] = 1;
        ++version_[u];
        ++version_[v];
    }

    const DecimateOptions &options_;
    std::vector<D3> pos_;
    std::vector<std::array<std::uint32_t, 3>> tri_;
    std::vector<char> dead_;
    std::vector<std::vector<std::uint32_t>> faces_;
    std::vector<Quadric> quadric_;
    std::vector<char> boundary_, locked_, removed_;
    std::vector<std::uint32_t> version_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges_;
    std::size_t alive_{};
    double diagonal_{};
    // Scratch, kept to spare an allocation per collapse.
    std::vector<std::uint32_t> ring_, ring_u_, ring_v_;
    std::vector<std::array<std::uint32_t, 3>> after_;
};

} // namespace

Mesh decimate_mesh(const Mesh &mesh, const DecimateOptions &options,
                   DecimateStats *stats_out) {
    DecimateStats stats;
    Decimator decimator(mesh, options);
    stats.triangles_in = decimator.alive();
    const double ratio =
        std::clamp(static_cast<double>(options.ratio), 0.0, 1.0);
    const std::size_t target =
        options.target_triangles != 0
            ? options.target_triangles
            : static_cast<std::size_t>(std::llround(
                  ratio * static_cast<double>(stats.triangles_in)));
    Mesh out{mesh.id, mesh.name};
    const bool ran = decimator.run(target, stats);
    if (!ran) {
        stats.cancelled = true;
    } else {
        out = decimator.result(mesh.id, mesh.name);
        stats.triangles_out = out.indices.size() / 3;
    }
    if (stats_out != nullptr)
        *stats_out = stats;
    return out;
}

} // namespace dcc
