// Field-aligned quads for Auto Retopo's "Follow forms" (retopo_internal.hpp),
// after Jakob, Tarini, Panozzo and Sorkine-Hornung, "Instant Field-Aligned
// Meshes" (2015), extrinsic 4-RoSy / 4-PoSy formulation:
//
//  1. A cross field: at each vertex a tangent direction q, meaningful up to
//     quarter turns, smoothed so neighbours agree, and pulled toward the
//     principal curvature direction where the surface bends clearly more
//     one way than the other -- which is what makes loops follow forms.
//  2. A position field: at each vertex the nearest point of a square
//     lattice `scale` apart, oriented by the cross field, smoothed so the
//     lattices of neighbours line up.
//  3. Extraction: vertices whose lattice points coincide merge into one
//     output vertex; neighbours one lattice step apart become an edge; faces
//     are traced around the edges in angular order. One subdivision makes
//     every face a quad.
#include "retopo_internal.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>
#include <utility>

namespace dcc::retopo::detail {
namespace {

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 normalize(Vec3 a) {
    const float l = std::sqrt(dot(a, a));
    return l > 1e-20F ? a * (1.F / l) : Vec3{1.F, 0.F, 0.F};
}
Vec3 tangent(Vec3 v, Vec3 n) { return normalize(v - n * dot(n, v)); }

// The quarter turns of q1 and q0 that agree best, q1's sign matched.
std::pair<Vec3, Vec3> compat_orientation(Vec3 q0, Vec3 n0, Vec3 q1, Vec3 n1) {
    const Vec3 a[2]{q0, cross(n0, q0)};
    const Vec3 b[2]{q1, cross(n1, q1)};
    float best = -1.F;
    int bi = 0, bj = 0;
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) {
            const float s = std::abs(dot(a[i], b[j]));
            if (s > best) {
                best = s;
                bi = i;
                bj = j;
            }
        }
    const float d = dot(a[bi], b[bj]);
    return {a[bi], b[bj] * (d < 0.F ? -1.F : 1.F)};
}

// The point between two surface samples that lies nearest both tangent
// planes.
Vec3 middle_point(Vec3 p0, Vec3 n0, Vec3 p1, Vec3 n1) {
    const float n0p0 = dot(n0, p0), n0p1 = dot(n0, p1);
    const float n1p0 = dot(n1, p0), n1p1 = dot(n1, p1);
    const float n0n1 = dot(n0, n1);
    const float denom = 1.F / (1.F - n0n1 * n0n1 + 1e-4F);
    const float l0 = 2.F * (n0p1 - n0p0 - n0n1 * (n1p0 - n1p1)) * denom;
    const float l1 = 2.F * (n1p0 - n1p1 - n0n1 * (n0p1 - n0p0)) * denom;
    return (p0 + p1) * 0.5F - (n0 * l0 + n1 * l1) * 0.25F;
}

Vec3 lattice_point(Vec3 o, Vec3 q, Vec3 n, Vec3 p, float scale, bool floor) {
    const Vec3 t = cross(n, q);
    const Vec3 d = p - o;
    const auto step = [&](float v) {
        return floor ? std::floor(v / scale) : std::round(v / scale);
    };
    return o + q * (step(dot(q, d)) * scale) + t * (step(dot(t, d)) * scale);
}

// The lattice points of two vertices that come closest, each moved only by
// whole lattice steps.
std::pair<Vec3, Vec3> compat_position(Vec3 p0, Vec3 n0, Vec3 q0, Vec3 o0,
                                      Vec3 p1, Vec3 n1, Vec3 q1, Vec3 o1,
                                      float scale) {
    const Vec3 t0 = cross(n0, q0), t1 = cross(n1, q1);
    const Vec3 mid = middle_point(p0, n0, p1, n1);
    const Vec3 a = lattice_point(o0, q0, n0, mid, scale, true);
    const Vec3 b = lattice_point(o1, q1, n1, mid, scale, true);
    float best = 1e30F;
    std::pair<Vec3, Vec3> out{a, b};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            const Vec3 x = a + (q0 * static_cast<float>(i & 1) +
                                t0 * static_cast<float>((i >> 1) & 1)) *
                                   scale;
            const Vec3 y = b + (q1 * static_cast<float>(j & 1) +
                                t1 * static_cast<float>((j >> 1) & 1)) *
                                   scale;
            const Vec3 d = x - y;
            const float cost = dot(d, d);
            if (cost < best) {
                best = cost;
                out = {x, y};
            }
        }
    return out;
}

struct UnionFind {
    std::vector<std::uint32_t> parent;
    explicit UnionFind(std::size_t n) : parent(n) {
        std::iota(parent.begin(), parent.end(), 0U);
    }
    std::uint32_t find(std::uint32_t v) {
        while (parent[v] != v)
            v = parent[v] = parent[parent[v]];
        return v;
    }
    void join(std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a != b)
            parent[std::max(a, b)] = std::min(a, b);
    }
};

} // namespace

// NOLINTNEXTLINE(readability-function-size)
Mesh flow_quads(const std::vector<Vec3> &P,
                const std::vector<std::uint32_t> &I, float scale,
                float feature_weight, bool half, float on_plane,
                const AutoOptions &options) {
    const std::size_t n = P.size();
    if (n == 0 || I.size() < 3 || !(scale > 0.F))
        return {};
    // Neighbours, normals, and which vertices are on an open edge.
    std::vector<std::vector<std::uint32_t>> ring(n);
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> uses;
    std::vector<Vec3> N(n, Vec3{});
    for (std::size_t t = 0; t + 2 < I.size(); t += 3) {
        const auto a = I[t], b = I[t + 1], c = I[t + 2];
        const Vec3 face = cross(P[b] - P[a], P[c] - P[a]);
        for (const auto v : {a, b, c})
            N[v] = N[v] + face;
        for (const auto &[u, w] : {std::pair{a, b}, {b, c}, {c, a}}) {
            ++uses[{std::min(u, w), std::max(u, w)}];
            ring[u].push_back(w);
            ring[w].push_back(u);
        }
    }
    std::vector<char> boundary(n, 0);
    for (const auto &[e, count] : uses)
        if (count == 1)
            boundary[e.first] = boundary[e.second] = 1;
    for (auto &r : ring) {
        std::ranges::sort(r);
        r.erase(std::unique(r.begin(), r.end()), r.end());
    }
    for (auto &v : N)
        v = normalize(v);
    const auto on_cut = [&](std::uint32_t v) {
        return half && boundary[v] && std::abs(P[v].x) <= on_plane;
    };

    // Principal curvature direction and how much it matters, from how the
    // normal turns along each edge (a least-squares shape operator).
    std::vector<Vec3> principal(n);
    std::vector<float> anisotropy(n, 0.F);
    for (std::uint32_t v = 0; v < n; ++v) {
        const Vec3 b1 = tangent(
            std::abs(N[v].x) < 0.9F ? Vec3{1, 0, 0} : Vec3{0, 1, 0}, N[v]);
        const Vec3 b2 = cross(N[v], b1);
        double m[3][3]{}, r[3]{};
        for (const auto u : ring[v]) {
            const Vec3 e = P[u] - P[v];
            const float len2 = dot(e, e);
            const Vec3 et = e - N[v] * dot(N[v], e);
            const float tl = std::sqrt(dot(et, et));
            if (len2 < 1e-24F || tl < 1e-12F)
                continue;
            const float k = dot(N[u] - N[v], e) / len2;
            const double x = dot(et, b1) / tl, y = dot(et, b2) / tl;
            const double row[3]{x * x, 2 * x * y, y * y};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j)
                    m[i][j] += row[i] * row[j];
                r[i] += row[i] * k;
            }
        }
        for (int i = 0; i < 3; ++i)
            m[i][i] += 1e-6;
        // Solve the 3x3 normal equations (Cramer's rule).
        const auto det3 = [](const double a[3][3]) {
            return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                   a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                   a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        };
        const double d = det3(m);
        double sol[3]{};
        if (std::abs(d) > 1e-18)
            for (int c = 0; c < 3; ++c) {
                double mc[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        mc[i][j] = j == c ? r[i] : m[i][j];
                sol[c] = det3(mc) / d;
            }
        const double a = sol[0], b = sol[1], c = sol[2];
        const double theta = 0.5 * std::atan2(2.0 * b, a - c);
        principal[v] = normalize(b1 * static_cast<float>(std::cos(theta)) +
                                 b2 * static_cast<float>(std::sin(theta)));
        const double mean = 0.5 * (a + c);
        const double radius = std::sqrt(0.25 * (a - c) * (a - c) + b * b);
        const double k1 = mean + radius, k2 = mean - radius;
        anisotropy[v] = static_cast<float>(std::clamp(
            (k1 - k2) / (std::abs(k1) + std::abs(k2) + 1e-12), 0.0, 1.0));
    }
    // The curvature estimate is noisy per vertex; a few rounds of
    // averaging steady it (as a cross field, so opposite and quarter-turned
    // neighbours count the same).
    for (int round = 0; round < 3; ++round) {
        auto next = principal;
        auto next_a = anisotropy;
        for (std::uint32_t v = 0; v < n; ++v) {
            Vec3 q = principal[v] * (anisotropy[v] + 1e-3F);
            float a = anisotropy[v], w = 1.F;
            for (const auto u : ring[v]) {
                const auto [mine, theirs] =
                    compat_orientation(principal[v], N[v], principal[u], N[u]);
                static_cast<void>(mine);
                q = q + theirs * (anisotropy[u] + 1e-3F);
                a += anisotropy[u];
                w += 1.F;
            }
            next[v] = tangent(q, N[v]);
            next_a[v] = a / w;
        }
        principal = std::move(next);
        anisotropy = std::move(next_a);
    }

    // 1. The cross field: Gauss-Seidel in a fixed order (deterministic),
    // every neighbour pulling, and curvature pulling as one more
    // neighbour weighted by how anisotropic the surface is there. On the
    // mirror cut the field runs along the cut, so loops meet the plane
    // square.
    std::vector<Vec3> Q = principal;
    const Vec3 across{1.F, 0.F, 0.F};
    for (int it = 0; it < 120; ++it) {
        if (it % 10 == 0)
            report(options, 0.4F + 0.25F * static_cast<float>(it) / 120.F);
        for (std::uint32_t v = 0; v < n; ++v) {
            Vec3 q = Q[v];
            float sum = 0.F;
            const auto pull = [&](Vec3 other, Vec3 other_n, float w) {
                if (!(w > 0.F))
                    return;
                const auto [a, b] =
                    compat_orientation(q, N[v], other, other_n);
                q = tangent(a * sum + b * w, N[v]);
                sum += w;
            };
            for (const auto u : ring[v])
                pull(Q[u], N[u], 1.F);
            pull(principal[v], N[v],
                 feature_weight * anisotropy[v] *
                     static_cast<float>(ring[v].size()) * 0.5F);
            if (on_cut(v))
                pull(tangent(cross(N[v], across), N[v]), N[v],
                     10.F * static_cast<float>(ring[v].size()));
            Q[v] = q;
        }
    }

    // 2. The position field: each vertex's lattice point, pulled into line
    // with its neighbours', then put back on the vertex's tangent plane and
    // on the lattice cell nearest the vertex.
    std::vector<Vec3> O = P;
    for (int it = 0; it < 120; ++it) {
        if (it % 10 == 0)
            report(options, 0.65F + 0.25F * static_cast<float>(it) / 120.F);
        for (std::uint32_t v = 0; v < n; ++v) {
            Vec3 o = O[v];
            float sum = 0.F;
            for (const auto u : ring[v]) {
                const auto [qv, qu] =
                    compat_orientation(Q[v], N[v], Q[u], N[u]);
                const auto [a, b] = compat_position(P[v], N[v], qv, o, P[u],
                                                    N[u], qu, O[u], scale);
                o = (a * sum + b) * (1.F / (sum + 1.F));
                sum += 1.F;
            }
            o = o - N[v] * dot(N[v], o - P[v]);
            o = lattice_point(o, Q[v], N[v], P[v], scale, false);
            if (on_cut(v))
                o.x = 0.F;
            O[v] = o;
        }
    }

    // 3. Extraction. Neighbours whose lattice points coincide are one output
    // vertex; one lattice step apart, an edge.
    UnionFind sets(n);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> steps;
    for (const auto &[e, count] : uses) {
        static_cast<void>(count);
        const auto [v, u] = e;
        // Each vertex's own lattice point is the one nearest it; how many
        // whole steps apart the two are, in v's frame, says what the edge
        // is: none (one vertex), one (an edge), or more (skipped).
        const Vec3 qv = Q[v];
        const Vec3 d = O[u] - O[v];
        const int du = static_cast<int>(std::lround(dot(d, qv) / scale));
        const int dv =
            static_cast<int>(std::lround(dot(d, cross(N[v], qv)) / scale));
        if (du == 0 && dv == 0)
            sets.join(v, u);
        else if (std::abs(du) + std::abs(dv) == 1)
            steps.emplace_back(v, u);
    }
    std::vector<std::uint32_t> id(n, npos);
    std::vector<Vec3> pos, nrm;
    std::vector<float> count;
    std::vector<char> cut;
    for (std::uint32_t v = 0; v < n; ++v) {
        const auto root = sets.find(v);
        if (id[root] == npos) {
            id[root] = static_cast<std::uint32_t>(pos.size());
            pos.push_back({});
            nrm.push_back({});
            count.push_back(0.F);
            cut.push_back(0);
        }
        const auto c = id[root];
        id[v] = c;
        pos[c] = pos[c] + O[v];
        nrm[c] = nrm[c] + N[v];
        count[c] += 1.F;
        cut[c] = static_cast<char>(cut[c] || on_cut(v));
    }
    for (std::size_t c = 0; c < pos.size(); ++c) {
        pos[c] = pos[c] * (1.F / count[c]);
        nrm[c] = normalize(nrm[c]);
        if (cut[c])
            pos[c].x = 0.F;
    }
    std::set<std::pair<std::uint32_t, std::uint32_t>> links;
    for (const auto &[v, u] : steps) {
        const auto a = id[v], b = id[u];
        if (a != b)
            links.emplace(std::min(a, b), std::max(a, b));
    }
    const std::size_t m = pos.size();
    std::vector<std::vector<std::uint32_t>> around(m);
    for (const auto &[a, b] : links) {
        around[a].push_back(b);
        around[b].push_back(a);
    }
    // Neighbours in counter-clockwise order about each vertex's normal.
    for (std::uint32_t c = 0; c < m; ++c) {
        const Vec3 x = tangent(
            std::abs(nrm[c].x) < 0.9F ? Vec3{1, 0, 0} : Vec3{0, 1, 0}, nrm[c]);
        const Vec3 y = cross(nrm[c], x);
        auto &r = around[c];
        std::ranges::sort(r, [&](std::uint32_t a, std::uint32_t b) {
            const Vec3 da = pos[a] - pos[c], db = pos[b] - pos[c];
            return std::atan2(dot(da, y), dot(da, x)) <
                   std::atan2(dot(db, y), dot(db, x));
        });
    }
    // Faces: the walk that keeps each face on the left of its edges. Kept as
    // polygons of any size up to eight: one subdivision turns an n-sided
    // face into n quads about one centre, which is cleaner than any
    // triangle fan.
    using Poly = std::vector<std::uint32_t>;
    std::vector<Poly> polys;
    std::vector<Vec3> points = pos;
    std::set<std::pair<std::uint32_t, std::uint32_t>> used;
    const auto next_of = [&](std::uint32_t from, std::uint32_t at) {
        const auto &r = around[at];
        const auto it = std::ranges::find(r, from);
        if (it == r.end() || r.size() < 2)
            return npos;
        const auto i = static_cast<std::size_t>(it - r.begin());
        return r[(i + r.size() - 1) % r.size()];
    };
    for (std::uint32_t a = 0; a < m; ++a)
        for (const auto b : around[a]) {
            if (used.contains({a, b}))
                continue;
            Poly loop{a};
            std::uint32_t from = a, at = b;
            bool closed = false;
            while (loop.size() <= 8) {
                if (at == a) {
                    closed = true;
                    break;
                }
                if (std::ranges::find(loop, at) != loop.end())
                    break;
                loop.push_back(at);
                const auto next = next_of(from, at);
                if (next == npos)
                    break;
                from = at;
                at = next;
            }
            if (!closed || loop.size() < 3)
                continue;
            bool fresh = true;
            for (std::size_t k = 0; k < loop.size(); ++k)
                fresh = fresh &&
                        !used.contains({loop[k], loop[(k + 1) % loop.size()]});
            if (!fresh)
                continue;
            for (std::size_t k = 0; k < loop.size(); ++k)
                used.emplace(loop[k], loop[(k + 1) % loop.size()]);
            polys.push_back(std::move(loop));
        }
    // Where the lattice graph crossed itself an edge can end up with three
    // faces: those faces go, and every small hole left (or never closed) is
    // filled with one polygon, so the result is manifold and closed where
    // the surface is.
    const auto key = [](std::uint32_t a, std::uint32_t b) {
        return std::pair{std::min(a, b), std::max(a, b)};
    };
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> face_uses;
    const auto count_uses = [&] {
        face_uses.clear();
        for (const auto &f : polys)
            for (std::size_t k = 0; k < f.size(); ++k)
                ++face_uses[key(f[k], f[(k + 1) % f.size()])];
    };
    count_uses();
    std::erase_if(polys, [&](const Poly &f) {
        for (std::size_t k = 0; k < f.size(); ++k)
            if (face_uses[key(f[k], f[(k + 1) % f.size()])] > 2)
                return true;
        return false;
    });
    count_uses();
    // A hole runs each open edge backwards: for a face's open edge a -> b,
    // the hole goes b -> a.
    std::map<std::uint32_t, std::uint32_t> hole;
    std::set<std::uint32_t> forked;
    for (const auto &f : polys)
        for (std::size_t k = 0; k < f.size(); ++k) {
            const auto a = f[k], b = f[(k + 1) % f.size()];
            if (face_uses[key(a, b)] != 1)
                continue;
            if (!hole.emplace(b, a).second)
                forked.insert(b);
        }
    std::set<std::uint32_t> filled;
    for (const auto &[start, unused] : hole) {
        static_cast<void>(unused);
        if (filled.contains(start) || forked.contains(start))
            continue;
        Poly loop{start};
        std::uint32_t at = hole[start];
        bool ok = true;
        while (at != start && loop.size() <= 10) {
            if (forked.contains(at) || !hole.contains(at) ||
                std::ranges::find(loop, at) != loop.end()) {
                ok = false;
                break;
            }
            loop.push_back(at);
            at = hole[at];
        }
        // Mirror cuts stay open: they are closed by the other half.
        const bool on_cut_loop =
            half && std::ranges::all_of(loop, [&](std::uint32_t v) {
                return points[v].x == 0.F;
            });
        if (!ok || at != start || loop.size() < 3 || loop.size() > 10 ||
            on_cut_loop)
            continue;
        for (const auto v : loop)
            filled.insert(v);
        polys.push_back(std::move(loop));
    }
    // Mirrored: whatever is left open near the cut goes onto the plane, so
    // the other half meets it vertex for vertex.
    if (half) {
        count_uses();
        for (const auto &[e, uses_count] : face_uses)
            if (uses_count == 1)
                for (const auto v : {e.first, e.second})
                    if (std::abs(points[v].x) <= scale * 0.6F)
                        points[v].x = 0.F;
    }
    // Divided once (Catmull-Clark's topology, positions linear): each n-gon
    // becomes n quads about its centre, the lattice's loops kept.
    Mesh out;
    out.positions = points;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> mids;
    const auto midpoint = [&](std::uint32_t a, std::uint32_t b) {
        const auto k = key(a, b);
        if (const auto it = mids.find(k); it != mids.end())
            return it->second;
        out.positions.push_back((points[a] + points[b]) * 0.5F);
        const auto at = static_cast<std::uint32_t>(out.positions.size() - 1);
        mids.emplace(k, at);
        return at;
    };
    for (const auto &f : polys) {
        Vec3 centre{};
        for (const auto v : f)
            centre = centre + points[v] * (1.F / static_cast<float>(f.size()));
        out.positions.push_back(centre);
        const auto c = static_cast<std::uint32_t>(out.positions.size() - 1);
        for (std::size_t k = 0; k < f.size(); ++k) {
            const auto prev = f[(k + f.size() - 1) % f.size()];
            const auto v = f[k];
            const auto next = f[(k + 1) % f.size()];
            out.faces.push_back(
                {{v, midpoint(v, next), c, midpoint(prev, v)}, 4});
        }
    }
    out.compact();
    return out;
}

void report(const AutoOptions &options, float done) {
    if (options.cancel != nullptr && options.cancel->load())
        throw Cancelled();
    if (options.progress != nullptr)
        options.progress->store(done);
}

} // namespace dcc::retopo::detail
