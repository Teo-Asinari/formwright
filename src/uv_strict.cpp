// Strict seam cuts, conformal flattening, and packing without chart growth.
#include "dcc/detail/flatten.hpp"
#include "dcc/detail/weld.hpp"
#include "dcc/texture_paint.hpp"
#include "xatlas.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace dcc {
namespace {
using Index = std::uint32_t;
constexpr auto kNone = std::numeric_limits<Index>::max();

void require(bool ok, const char *message) {
    if (!ok)
        throw std::invalid_argument(message);
}
struct Cancelled {};
struct Progress {
    const std::function<bool(float)> &callback;
    float previous{};
    void report(float value) {
        previous = std::max(previous, value);
        if (callback && !callback(previous))
            throw Cancelled{};
    }
};
struct Sets {
    std::vector<Index> parent;
    explicit Sets(std::size_t count) : parent(count) {
        std::iota(parent.begin(), parent.end(), Index{0});
    }
    Index root(Index i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    }
    void join(Index a, Index b) {
        a = root(a);
        b = root(b);
        parent[std::max(a, b)] = std::min(a, b);
    }
};
std::uint64_t edge(Index a, Index b) {
    return (static_cast<std::uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
}
Index next_corner(Index h) { return h / 3 * 3 + (h + 1) % 3; }
struct EdgeUsers {
    Index first{kNone}, second{kNone};
};
struct Chart {
    std::vector<Index> vertices, faces;
    std::vector<std::array<Index, 2>> boundary;
};
struct CutMesh {
    ChartUnwrap output;
    std::vector<Chart> charts;
};

std::array<double, 3> difference(Vec3 a, Vec3 b) {
    return {static_cast<double>(a.x) - b.x, static_cast<double>(a.y) - b.y,
            static_cast<double>(a.z) - b.z};
}
double dot3(const std::array<double, 3> &a, const std::array<double, 3> &b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

CutMesh cut_mesh(std::span<const SeamVertex> vertices,
                 std::span<const Index> indices,
                 std::span<const std::array<Vec3, 2>> cuts, float tolerance,
                 Progress &progress) {
    require(indices.size() % 3 == 0 && indices.size() < kNone,
            "Strict unwrap needs whole triangles within the index limit");
    std::vector<Vec3> positions;
    positions.reserve(vertices.size() + 2 * cuts.size());
    for (const auto &v : vertices) {
        require(std::isfinite(v.position.x) && std::isfinite(v.position.y) &&
                    std::isfinite(v.position.z),
                "Strict unwrap needs finite vertex positions");
        positions.push_back(v.position);
    }
    for (const auto &cut : cuts)
        for (const auto p : cut) {
            require(std::isfinite(p.x) && std::isfinite(p.y) &&
                        std::isfinite(p.z),
                    "Strict unwrap needs finite seam positions");
            positions.push_back(p);
        }
    const auto weld = detail::weld_points(positions, tolerance);
    std::unordered_set<std::uint64_t> marked;
    for (std::size_t c = 0; c < cuts.size(); ++c)
        marked.insert(edge(weld[vertices.size() + c * 2],
                           weld[vertices.size() + c * 2 + 1]));
    for (Index h = 0; h < indices.size(); ++h) {
        require(indices[h] < vertices.size(),
                "Strict unwrap index is out of range");
    }
    // Every corner that runs along each edge. Two make an ordinary edge;
    // more are surfaces that touch along it (surface nets makes these where
    // two sheets meet in one voxel), paired below into two-sided edges.
    std::unordered_map<std::uint64_t, std::vector<Index>> along;
    along.reserve(indices.size());
    for (Index h = 0; h < indices.size(); ++h) {
        const auto a = weld[indices[h]], b = weld[indices[next_corner(h)]];
        require(a != b, "Strict unwrap cannot flatten degenerate triangles");
        along[edge(a, b)].push_back(h);
        if (h % 8192 == 0)
            progress.report(0.05F);
    }
    // One entry per two-sided join or boundary side; an edge touched by
    // more than two triangles has one per pair.
    std::vector<std::pair<std::uint64_t, EdgeUsers>> edges;
    edges.reserve(along.size());
    for (auto &[key, users] : along) {
        if (users.size() <= 2) {
            edges.push_back(
                {key, {users[0], users.size() > 1 ? users[1] : kNone}});
            continue;
        }
        // Sort the triangles round the edge by the angle of their third
        // corner, then pair neighbours that run the edge in opposite
        // directions -- a two-sided join each, so the charts stay manifold.
        const auto lo = static_cast<Index>(key >> 32);
        const auto first_h = users[0];
        const auto from = weld[indices[first_h]] == lo
                              ? positions[indices[first_h]]
                              : positions[indices[next_corner(first_h)]];
        const auto to = weld[indices[first_h]] == lo
                            ? positions[indices[next_corner(first_h)]]
                            : positions[indices[first_h]];
        const auto axis = difference(to, from);
        const double axis2 = std::max(dot3(axis, axis), 1e-300);
        const auto across = [&](Index h) {
            const auto c = positions[indices[next_corner(next_corner(h))]];
            auto w = difference(c, from);
            const double along_axis = dot3(w, axis) / axis2;
            for (std::size_t k = 0; k < 3; ++k)
                w[k] -= along_axis * axis[k];
            return w;
        };
        const auto u0 = across(first_h);
        std::vector<std::pair<double, Index>> round;
        for (const auto h : users) {
            const auto w = across(h);
            const std::array<double, 3> c{u0[1] * w[2] - u0[2] * w[1],
                                          u0[2] * w[0] - u0[0] * w[2],
                                          u0[0] * w[1] - u0[1] * w[0]};
            round.emplace_back(
                std::atan2(dot3(c, axis) / std::sqrt(axis2), dot3(u0, w)), h);
        }
        std::ranges::sort(round);
        const auto forward = [&](Index h) { return weld[indices[h]] == lo; };
        const auto n = round.size();
        bool paired = false;
        for (std::size_t start = 0; start < 2 && !paired && n % 2 == 0;
             ++start) {
            bool ok = true;
            for (std::size_t i = 0; i < n && ok; i += 2)
                ok = forward(round[(start + i) % n].second) !=
                     forward(round[(start + i + 1) % n].second);
            if (!ok)
                continue;
            paired = true;
            for (std::size_t i = 0; i < n; i += 2)
                edges.push_back({key,
                                 {round[(start + i) % n].second,
                                  round[(start + i + 1) % n].second}});
        }
        // Not pairable (odd, or one-sided): each side is cut open there.
        if (!paired)
            for (const auto h : users)
                edges.push_back({key, {h, kNone}});
    }
    Sets corners(indices.size()), faces(indices.size() / 3);
    for (const auto &[key, users] : edges) {
        if (users.second == kNone || marked.contains(key))
            continue;
        const auto a = users.first, b = users.second;
        require(weld[indices[a]] == weld[indices[next_corner(b)]],
                "Strict unwrap needs consistently oriented faces");
        corners.join(a, next_corner(b));
        corners.join(next_corner(a), b);
        faces.join(a / 3, b / 3);
    }
    CutMesh mesh;
    auto &out = mesh.output;
    std::vector<Index> vertex_map(indices.size(), kNone);
    std::vector<Index> chart_map(indices.size() / 3, kNone);
    out.indices.resize(indices.size());
    out.triangle_charts.resize(indices.size() / 3);
    for (Index t = 0; t < indices.size() / 3; ++t) {
        const auto root = faces.root(t);
        if (chart_map[root] == kNone) {
            chart_map[root] = static_cast<Index>(mesh.charts.size());
            mesh.charts.emplace_back();
        }
        const auto chart_id = chart_map[root];
        auto &chart = mesh.charts[chart_id];
        chart.faces.push_back(t);
        out.triangle_charts[t] = chart_id;
        for (Index k = 0; k < 3; ++k) {
            const auto h = t * 3 + k, v = corners.root(h);
            if (vertex_map[v] == kNone) {
                vertex_map[v] = static_cast<Index>(out.vertices.size());
                out.vertices.push_back(vertices[indices[h]]);
                out.source.push_back(indices[h]);
                chart.vertices.push_back(vertex_map[v]);
            }
            out.indices[h] = vertex_map[v];
        }
    }
    for (const auto &[key, users] : edges) {
        if (users.second != kNone && !marked.contains(key))
            continue;
        for (const auto h : {users.first, users.second}) {
            if (h == kNone)
                continue;
            mesh.charts[out.triangle_charts[h / 3]].boundary.push_back(
                {out.indices[h], out.indices[next_corner(h)]});
        }
    }
    out.charts = mesh.charts.size();
    progress.report(0.1F);
    return mesh;
}

struct Equation {
    std::array<Index, 6> dof;
    std::array<double, 6> coefficient;
};
struct ConformalSystem {
    std::vector<Equation> rows;
    std::vector<double> values, rhs, diagonal;
    std::vector<bool> fixed;
    explicit ConformalSystem(std::size_t count)
        : values(count), rhs(count), diagonal(count), fixed(count) {}
    void add(const Equation &row) {
        double pinned = 0;
        for (std::size_t k = 0; k < 6; ++k)
            if (fixed[row.dof[k]])
                pinned += row.coefficient[k] * values[row.dof[k]];
        for (std::size_t k = 0; k < 6; ++k) {
            const auto i = row.dof[k];
            if (!fixed[i]) {
                rhs[i] -= row.coefficient[k] * pinned;
                diagonal[i] += row.coefficient[k] * row.coefficient[k];
            }
        }
        rows.push_back(row);
    }
    std::vector<double> multiply(const std::vector<double> &x) const {
        std::vector<double> out(x.size());
        for (const auto &row : rows) {
            double value = 0;
            for (std::size_t k = 0; k < 6; ++k)
                if (!fixed[row.dof[k]])
                    value += row.coefficient[k] * x[row.dof[k]];
            for (std::size_t k = 0; k < 6; ++k)
                if (!fixed[row.dof[k]])
                    out[row.dof[k]] += row.coefficient[k] * value;
        }
        return out;
    }
    // From `values` as they stand (zero, or a guess) to a relative residual
    // of `target`.
    void solve(const std::function<void(float)> &progress,
               double target = 1e-16) {
        const auto dot = [](const auto &a, const auto &b) {
            return std::inner_product(a.begin(), a.end(), b.begin(), 0.0);
        };
        auto r = rhs;
        {
            const auto start = multiply(values);
            for (std::size_t i = 0; i < r.size(); ++i)
                if (!fixed[i])
                    r[i] -= start[i];
        }
        std::vector<double> z(r.size());
        for (std::size_t i = 0; i < r.size(); ++i) {
            require(fixed[i] || diagonal[i] > 0,
                    "Strict unwrap has an unconstrained vertex");
            if (!fixed[i])
                z[i] = r[i] / diagonal[i];
        }
        auto p = z;
        double rz = dot(r, z), norm = dot(rhs, rhs);
        require(norm > 0 && std::isfinite(norm),
                "Strict unwrap needs more usable boundary vertices");
        const auto limit =
            std::clamp(values.size(), std::size_t{200}, std::size_t{6000});
        double relative = 1;
        for (std::size_t iteration = 0; iteration < limit; ++iteration) {
            if (iteration % 8 == 0)
                progress(static_cast<float>(iteration) /
                         static_cast<float>(limit));
            const auto ap = multiply(p);
            const double denominator = dot(p, ap);
            require(denominator > 0 && std::isfinite(denominator),
                    "Strict unwrap solver failed; add seams to this patch");
            const double alpha = rz / denominator;
            for (std::size_t i = 0; i < r.size(); ++i) {
                values[i] += alpha * p[i];
                r[i] -= alpha * ap[i];
            }
            relative = dot(r, r) / norm;
            if (relative < target)
                break;
            for (std::size_t i = 0; i < r.size(); ++i)
                z[i] = fixed[i] ? 0 : r[i] / diagonal[i];
            const double next_rz = dot(r, z), beta = next_rz / rz;
            for (std::size_t i = 0; i < r.size(); ++i)
                p[i] = z[i] + beta * p[i];
            rz = next_rz;
        }
        require(relative < std::max(1e-10, target),
                "Strict unwrap did not converge; add seams or simplify");
    }
};

// A positive local Jacobian plus a simple boundary gives an injective disk.
// Reject overlaps rather than silently repairing them with additional cuts.
void check_boundary(const ChartUnwrap &out, const Chart &chart,
                    const std::function<void(float)> &progress) {
    struct Segment {
        Index a{}, b{};
        std::array<double, 4> box{};
    };
    std::vector<Segment> segments;
    for (const auto &e : chart.boundary) {
        const auto &a = out.vertices[e[0]], &b = out.vertices[e[1]];
        segments.push_back({e[0],
                            e[1],
                            {std::min(a.u, b.u), std::min(a.v, b.v),
                             std::max(a.u, b.u), std::max(a.v, b.v)}});
    }
    std::sort(
        segments.begin(), segments.end(),
        [](const auto &a, const auto &b) { return a.box[0] < b.box[0]; });
    const auto orientation = [&](Index a, Index b, Index c) {
        const auto &p = out.vertices[a], &q = out.vertices[b],
                   &r = out.vertices[c];
        return (static_cast<double>(q.u) - p.u) * (r.v - p.v) -
               (static_cast<double>(q.v) - p.v) * (r.u - p.u);
    };
    std::size_t comparisons = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (i % 64 == 0)
            progress(1.F);
        const auto &a = segments[i];
        for (std::size_t j = i + 1; j < segments.size(); ++j) {
            const auto &b = segments[j];
            if (b.box[0] > a.box[2])
                break;
            require(++comparisons < 16000000,
                    "Strict unwrap boundary is too complex; add more seams");
            if (a.a == b.a || a.a == b.b || a.b == b.a || a.b == b.b ||
                b.box[1] > a.box[3] || b.box[3] < a.box[1])
                continue;
            const double p = orientation(a.a, a.b, b.a),
                         q = orientation(a.a, a.b, b.b),
                         r = orientation(b.a, b.b, a.a),
                         t = orientation(b.a, b.b, a.b);
            const bool crosses = ((p <= 0 && q >= 0) || (p >= 0 && q <= 0)) &&
                                 ((r <= 0 && t >= 0) || (r >= 0 && t <= 0));
            require(!crosses,
                    "Strict unwrap overlaps its boundary; add more seams");
        }
    }
}

// `guess`, when not empty, is a UV per output vertex the solve starts from;
// `target` the relative residual it stops at.
void flatten_chart(ChartUnwrap &out, const Chart &chart,
                   const std::function<void(float)> &progress,
                   std::span<const std::array<double, 2>> guess = {},
                   double target = 1e-16) {
    const auto boundary = chart.boundary.size(),
               face_count = chart.faces.size();
    const auto edge_count = boundary + (face_count * 3 - boundary) / 2;
    if (boundary < 3 || chart.vertices.size() + face_count != edge_count + 1) {
        // Say what is wrong with the patch, so the seam to add is clear:
        // V - E + F = 2 - 2 handles - holes, holes being boundary loops.
        std::unordered_map<Index, Index> up;
        const auto find = [&](Index v) {
            auto it = up.try_emplace(v, v).first;
            while (it->second != it->first) {
                const auto parent = up.at(it->second);
                it->second = parent;
                it = up.find(parent);
            }
            return it->first;
        };
        for (const auto &e : chart.boundary) {
            const auto a = find(e[0]), b = find(e[1]);
            if (a != b)
                up[std::max(a, b)] = std::min(a, b);
        }
        std::unordered_set<Index> loops;
        for (const auto &e : chart.boundary)
            loops.insert(find(e[0]));
        const auto chi = static_cast<long long>(chart.vertices.size()) -
                         static_cast<long long>(edge_count) +
                         static_cast<long long>(face_count);
        const auto holes = static_cast<long long>(loops.size());
        const auto handles = (2 - holes - chi) / 2;
        const std::string what =
            holes == 0 ? "is closed: mark a seam that opens it"
            : handles > 0
                ? "has " + std::to_string(handles) +
                      " handle(s): mark a seam across each"
                : "has " + std::to_string(holes) +
                      " boundary loops: mark seams joining them into one";
        throw std::invalid_argument(
            "Strict unwrap needs disk-shaped patches: a patch of " +
            std::to_string(face_count) + " triangles " + what);
    }
    std::unordered_map<Index, Index> local;
    for (Index i = 0; i < chart.vertices.size(); ++i)
        local.emplace(chart.vertices[i], i);
    std::vector<int> degree(chart.vertices.size());
    for (const auto &e : chart.boundary) {
        ++degree[local.at(e[0])];
        ++degree[local.at(e[1])];
    }
    for (const auto d : degree)
        require(
            d == 0 || d == 2,
            "Strict unwrap needs a manifold boundary; repair seam junctions");
    const auto position = [&](Index i) { return out.vertices[i].position; };
    const auto farthest = [&](Index from) {
        auto best = from;
        double distance = -1;
        for (const auto &e : chart.boundary) {
            const auto delta = difference(position(e[0]), position(from));
            if (const double d = dot3(delta, delta); d > distance) {
                distance = d;
                best = e[0];
            }
        }
        return best;
    };
    const auto a = farthest(chart.boundary[0][0]), b = farthest(a);
    const auto span = difference(position(a), position(b));
    ConformalSystem system(chart.vertices.size() * 2);
    for (const auto v : {local.at(a), local.at(b)})
        system.fixed[v * 2] = system.fixed[v * 2 + 1] = true;
    const double pinned = std::sqrt(dot3(span, span));
    system.values[local.at(b) * 2] = pinned;
    if (!guess.empty()) {
        // The guess, turned, scaled and moved so its two pinned vertices
        // land where the solve pins them: (0, 0) and (pinned, 0).
        const auto ga = guess[a], gb = guess[b];
        const double dx = gb[0] - ga[0], dy = gb[1] - ga[1];
        const double d2 = dx * dx + dy * dy;
        if (d2 > 0 && std::isfinite(d2)) {
            // pinned / (gb - ga), as a complex number.
            const double sr = pinned * dx / d2, si = -pinned * dy / d2;
            for (std::size_t i = 0; i < chart.vertices.size(); ++i) {
                if (system.fixed[i * 2])
                    continue;
                const auto &g = guess[chart.vertices[i]];
                const double x = g[0] - ga[0], y = g[1] - ga[1];
                if (!std::isfinite(x) || !std::isfinite(y))
                    continue;
                system.values[i * 2] = sr * x - si * y;
                system.values[i * 2 + 1] = sr * y + si * x;
            }
        }
    }
    double surface_area2 = 0;
    for (const auto t : chart.faces) {
        const auto i0 = out.indices[t * 3], i1 = out.indices[t * 3 + 1],
                   i2 = out.indices[t * 3 + 2];
        const auto ab = difference(position(i1), position(i0));
        const auto ac = difference(position(i2), position(i0));
        const double length = std::sqrt(dot3(ab, ab));
        const double cx = dot3(ab, ac) / length;
        const std::array<double, 3> cross{ab[1] * ac[2] - ab[2] * ac[1],
                                          ab[2] * ac[0] - ab[0] * ac[2],
                                          ab[0] * ac[1] - ab[1] * ac[0]};
        const double area2 = std::sqrt(dot3(cross, cross));
        require(area2 > 0 && std::isfinite(area2),
                "Strict unwrap cannot flatten degenerate triangles");
        surface_area2 += area2;
        const double cy = area2 / length, weight = 1 / std::sqrt(area2);
        const std::array<double, 3> real{cx - length, -cx, length};
        const std::array<double, 3> imaginary{cy, -cy, 0};
        Equation r{}, im{};
        const std::array<Index, 3> ids{local.at(i0), local.at(i1),
                                       local.at(i2)};
        for (std::size_t k = 0; k < 3; ++k) {
            r.dof[k * 2] = im.dof[k * 2] = ids[k] * 2;
            r.dof[k * 2 + 1] = im.dof[k * 2 + 1] = ids[k] * 2 + 1;
            r.coefficient[k * 2] = im.coefficient[k * 2 + 1] =
                real[k] * weight;
            r.coefficient[k * 2 + 1] = -imaginary[k] * weight;
            im.coefficient[k * 2] = imaginary[k] * weight;
        }
        system.add(r);
        system.add(im);
    }
    system.solve(progress, target);
    for (std::size_t i = 0; i < chart.vertices.size(); ++i) {
        auto &v = out.vertices[chart.vertices[i]];
        v.u = static_cast<float>(system.values[i * 2]);
        v.v = static_cast<float>(system.values[i * 2 + 1]);
        require(std::isfinite(v.u) && std::isfinite(v.v),
                "Strict unwrap produced non-finite coordinates");
    }
    double area = 0;
    for (const auto t : chart.faces) {
        const auto &v0 = out.vertices[out.indices[t * 3]];
        const auto &v1 = out.vertices[out.indices[t * 3 + 1]];
        const auto &v2 = out.vertices[out.indices[t * 3 + 2]];
        const double signed_area =
            (static_cast<double>(v1.u) - v0.u) * (v2.v - v0.v) -
            (static_cast<double>(v1.v) - v0.v) * (v2.u - v0.u);
        // A sliver -- nearly no area for its edges, as remeshing leaves --
        // may land a rounding error the wrong way round; a real triangle
        // may not.
        const auto e0 = difference(v1.position, v0.position);
        const auto e1 = difference(v2.position, v0.position);
        const auto e2 = difference(v2.position, v1.position);
        const std::array<double, 3> n{e0[1] * e1[2] - e0[2] * e1[1],
                                      e0[2] * e1[0] - e0[0] * e1[2],
                                      e0[0] * e1[1] - e0[1] * e1[0]};
        const double shape =
            3.4641016 * std::sqrt(dot3(n, n)) /
            std::max(dot3(e0, e0) + dot3(e1, e1) + dot3(e2, e2), 1e-300);
        require(signed_area > 0 || shape < 0.01,
                "Strict unwrap folds this patch; add seams to flatten it");
        area += std::max(signed_area, 0.0);
    }
    require(area > 0, "Strict unwrap needs a nonzero-area patch");
    check_boundary(out, chart, progress);
    const double scale = std::sqrt(surface_area2 / area);
    for (const auto i : chart.vertices) {
        out.vertices[i].u = static_cast<float>(out.vertices[i].u * scale);
        out.vertices[i].v = static_cast<float>(out.vertices[i].v * scale);
    }
}

void pack(ChartUnwrap &out, std::uint32_t resolution, Progress &progress) {
    // The packer works to fixed tolerances, so the charts reach it at a
    // common scale where their total area is about one: a small sculpt's
    // charts are as small as it is. Relative sizes are all packing keeps.
    double area = 0;
    for (std::size_t t = 0; t + 2 < out.indices.size(); t += 3) {
        const auto &a = out.vertices[out.indices[t]];
        const auto &b = out.vertices[out.indices[t + 1]];
        const auto &c = out.vertices[out.indices[t + 2]];
        area += std::abs((static_cast<double>(b.u) - a.u) * (c.v - a.v) -
                         (static_cast<double>(b.v) - a.v) * (c.u - a.u));
    }
    const double unit = area > 0 ? 1.0 / std::sqrt(area * 0.5) : 1.0;
    std::vector<std::array<float, 2>> uvs;
    for (const auto &v : out.vertices)
        uvs.push_back(
            {static_cast<float>(v.u * unit), static_cast<float>(v.v * unit)});
    const auto destroy = [](xatlas::Atlas *a) { xatlas::Destroy(a); };
    std::unique_ptr<xatlas::Atlas, decltype(destroy)> atlas(xatlas::Create(),
                                                            destroy);
    xatlas::UvMeshDecl decl;
    decl.vertexUvData = uvs.data();
    decl.vertexCount = static_cast<Index>(uvs.size());
    decl.vertexStride = sizeof(uvs[0]);
    decl.indexData = out.indices.data();
    decl.indexCount = static_cast<Index>(out.indices.size());
    decl.indexFormat = xatlas::IndexFormat::UInt32;
    decl.faceMaterialData = out.triangle_charts.data();
    require(xatlas::AddUvMesh(atlas.get(), decl) ==
                xatlas::AddMeshError::Success,
            "Strict unwrap could not prepare chart packing");
    struct PackingProgress {
        Progress &progress;
        bool cancelled{};
    } report{progress};
    xatlas::SetProgressCallback(
        atlas.get(),
        [](xatlas::ProgressCategory, int percent, void *user) {
            auto &state = *static_cast<PackingProgress *>(user);
            try {
                state.progress.report(
                    0.9F + 0.09F * static_cast<float>(percent) / 100.F);
            } catch (const Cancelled &) {
                state.cancelled = true;
            }
            return !state.cancelled;
        },
        &report);
    xatlas::ComputeCharts(
        atlas.get()); // UV connectivity only, no chart growth.
    if (report.cancelled)
        throw Cancelled{};
    xatlas::PackOptions options;
    options.resolution = std::max(resolution, 64U);
    options.padding = 2;
    options.rotateCharts = false;
    xatlas::PackCharts(atlas.get(), options);
    if (report.cancelled)
        throw Cancelled{};
    require(atlas->meshCount == 1 && atlas->atlasCount == 1 &&
                atlas->chartCount == out.charts,
            "Strict unwrap packing could not preserve the seam patches");
    const auto &mesh = atlas->meshes[0];
    const float side =
        static_cast<float>(std::max(atlas->width, atlas->height));
    ChartUnwrap packed;
    packed.charts = out.charts;
    packed.triangle_charts = out.triangle_charts;
    for (Index i = 0; i < mesh.vertexCount; ++i) {
        const auto &v = mesh.vertexArray[i];
        auto copy = out.vertices[v.xref];
        copy.u = v.uv[0] / side;
        copy.v = v.uv[1] / side;
        packed.vertices.push_back(copy);
        packed.source.push_back(out.source[v.xref]);
    }
    packed.indices.assign(mesh.indexArray, mesh.indexArray + mesh.indexCount);
    out = std::move(packed);
}
// The median edge's hundredth: the weld every strict flattening uses.
float weld_tolerance(std::span<const SeamVertex> vertices,
                     std::span<const Index> indices) {
    std::vector<float> lengths;
    lengths.reserve(indices.size());
    for (std::size_t h = 0; h < indices.size(); ++h) {
        const auto d =
            difference(vertices[indices[h]].position,
                       vertices[indices[h / 3 * 3 + (h + 1) % 3]].position);
        const auto l = static_cast<float>(std::sqrt(dot3(d, d)));
        if (l > 0.F && std::isfinite(l))
            lengths.push_back(l);
    }
    if (lengths.empty())
        return 1e-7F;
    auto middle =
        lengths.begin() + static_cast<std::ptrdiff_t>(lengths.size() / 2);
    std::nth_element(lengths.begin(), middle, lengths.end());
    return std::max(*middle * 0.01F, 1e-9F);
}
} // namespace

std::optional<std::vector<std::array<float, 2>>> detail::flatten_disk(
    std::span<const SeamVertex> vertices, std::span<const Index> indices,
    std::span<const std::array<float, 2>> guess, double tolerance) {
    if (indices.empty() || indices.size() % 3 != 0)
        return std::nullopt;
    for (const auto i : indices)
        if (i >= vertices.size())
            return std::nullopt;
    const std::function<bool(float)> none;
    Progress progress{none};
    const float weld_eps = weld_tolerance(vertices, indices);
    std::vector<Vec3> points;
    points.reserve(vertices.size());
    for (const auto &v : vertices)
        points.push_back(v.position);
    const auto weld = detail::weld_points(points, weld_eps);
    // Degenerate triangles ride along, as in unwrap_seams_strict.
    std::vector<Index> kept_indices, kept;
    for (Index t = 0; t < indices.size() / 3; ++t) {
        const auto i0 = indices[t * 3], i1 = indices[t * 3 + 1],
                   i2 = indices[t * 3 + 2];
        const auto ab =
            difference(vertices[i1].position, vertices[i0].position);
        const auto ac =
            difference(vertices[i2].position, vertices[i0].position);
        const std::array<double, 3> cross{ab[1] * ac[2] - ab[2] * ac[1],
                                          ab[2] * ac[0] - ab[0] * ac[2],
                                          ab[0] * ac[1] - ab[1] * ac[0]};
        if (!(dot3(cross, cross) > 0) || weld[i0] == weld[i1] ||
            weld[i1] == weld[i2] || weld[i2] == weld[i0])
            continue;
        kept.push_back(t);
        kept_indices.insert(kept_indices.end(), {i0, i1, i2});
    }
    if (kept.empty())
        return std::nullopt;
    try {
        auto mesh = cut_mesh(vertices, kept_indices, {}, weld_eps, progress);
        if (mesh.charts.size() != 1)
            return std::nullopt;
        std::vector<std::array<double, 2>> start;
        if (guess.size() == indices.size()) {
            const double nan = std::numeric_limits<double>::quiet_NaN();
            start.assign(mesh.output.vertices.size(), {nan, nan});
            for (std::size_t k = 0; k < kept.size(); ++k)
                for (Index c = 0; c < 3; ++c)
                    start[mesh.output.indices[k * 3 + c]] = {
                        guess[kept[k] * 3 + c][0], guess[kept[k] * 3 + c][1]};
        }
        flatten_chart(
            mesh.output, mesh.charts[0], [](float) {}, start, tolerance);
        std::vector<std::array<float, 2>> out(indices.size());
        std::vector<bool> set(indices.size(), false);
        std::unordered_map<Index, std::array<float, 2>> at_weld;
        for (std::size_t k = 0; k < kept.size(); ++k)
            for (Index c = 0; c < 3; ++c) {
                const auto &v =
                    mesh.output.vertices[mesh.output.indices[k * 3 + c]];
                const auto h = kept[k] * 3 + c;
                out[h] = {v.u, v.v};
                set[h] = true;
                at_weld.emplace(weld[indices[h]], out[h]);
            }
        // A degenerate triangle's corner takes the UV of a solved corner at
        // the same place, else one of its own triangle's, else any: never
        // a stray point that would stretch the chart's bounds.
        for (std::size_t h = 0; h < indices.size(); ++h)
            if (!set[h])
                if (const auto it = at_weld.find(weld[indices[h]]);
                    it != at_weld.end()) {
                    out[h] = it->second;
                    set[h] = true;
                }
        const auto any = at_weld.begin()->second;
        for (std::size_t h = 0; h < indices.size(); ++h) {
            if (set[h])
                continue;
            out[h] = any;
            for (std::size_t k = h / 3 * 3; k < h / 3 * 3 + 3; ++k)
                if (set[k]) {
                    out[h] = out[k];
                    break;
                }
        }
        return out;
    } catch (const std::invalid_argument &) {
        return std::nullopt;
    }
}

ChartUnwrap unwrap_seams_strict(std::span<const SeamVertex> vertices,
                                std::span<const Index> indices,
                                std::span<const std::array<Vec3, 2>> cuts,
                                std::uint32_t resolution,
                                const std::function<bool(float)> &callback) {
    Progress progress{callback};
    try {
        progress.report(0);
        if (indices.empty())
            return {};
        // Welding scales with the mesh: 1% of its median edge, where a
        // fixed 1e-4 was 5% of an edge on a small sculpt and merged real
        // vertices.
        require(indices.size() % 3 == 0 && indices.size() < kNone,
                "Strict unwrap needs whole triangles within the index limit");
        std::vector<float> lengths;
        lengths.reserve(indices.size());
        for (std::size_t h = 0; h < indices.size(); ++h) {
            require(indices[h] < vertices.size(),
                    "Strict unwrap index is out of range");
            const auto d = difference(
                vertices[indices[h]].position,
                vertices[indices[h / 3 * 3 + (h + 1) % 3]].position);
            const auto l = static_cast<float>(std::sqrt(dot3(d, d)));
            if (l > 0.F && std::isfinite(l))
                lengths.push_back(l);
        }
        float tolerance = 1e-7F;
        if (!lengths.empty()) {
            auto middle = lengths.begin() +
                          static_cast<std::ptrdiff_t>(lengths.size() / 2);
            std::nth_element(lengths.begin(), middle, lengths.end());
            tolerance = std::max(*middle * 0.01F, 1e-9F);
        }
        std::vector<Vec3> points;
        points.reserve(vertices.size());
        for (const auto &v : vertices)
            points.push_back(v.position);
        const auto weld = detail::weld_points(points, tolerance);
        // Triangles with no area -- two corners in one place (remeshing
        // makes these) or all three on a line -- cannot be flattened and
        // need not be: they are left out, then take their corners' UVs,
        // which keeps them at no area in UV as in space.
        std::vector<Index> kept_indices, kept;
        std::vector<bool> passenger(indices.size() / 3);
        for (Index t = 0; t < indices.size() / 3; ++t) {
            const auto i0 = indices[t * 3], i1 = indices[t * 3 + 1],
                       i2 = indices[t * 3 + 2];
            const auto ab =
                difference(vertices[i1].position, vertices[i0].position);
            const auto ac =
                difference(vertices[i2].position, vertices[i0].position);
            const std::array<double, 3> cross{ab[1] * ac[2] - ab[2] * ac[1],
                                              ab[2] * ac[0] - ab[0] * ac[2],
                                              ab[0] * ac[1] - ab[1] * ac[0]};
            const bool flat = !(dot3(cross, cross) > 0);
            if (flat || weld[i0] == weld[i1] || weld[i1] == weld[i2] ||
                weld[i2] == weld[i0]) {
                passenger[t] = true;
                continue;
            }
            kept.push_back(t);
            kept_indices.insert(kept_indices.end(), {i0, i1, i2});
        }
        require(!kept.empty(), "Strict unwrap found no triangle with area");
        auto mesh =
            cut_mesh(vertices, kept_indices, cuts, tolerance, progress);
        for (std::size_t c = 0; c < mesh.charts.size(); ++c) {
            flatten_chart(mesh.output, mesh.charts[c], [&](float fraction) {
                progress.report(0.1F +
                                0.75F * (static_cast<float>(c) + fraction) /
                                    static_cast<float>(mesh.charts.size()));
            });
        }
        progress.report(0.9F);
        pack(mesh.output, resolution, progress);
        // Keep distinct original corners (sharp normals, material boundaries)
        // even when they share a conformal unknown. UV edits change no
        // shading.
        // Every input corner's packed vertex: a kept triangle's own, a
        // passenger's borrowed from a kept corner at the same welded place
        // (or another corner of its own triangle).
        std::vector<Index> packed_of(indices.size(), kNone);
        std::vector<Index> chart_of(indices.size() / 3, 0);
        std::unordered_map<Index, std::pair<Index, Index>> at_weld;
        for (std::size_t k = 0; k < kept.size(); ++k) {
            const auto t = kept[k];
            chart_of[t] = mesh.output.triangle_charts[k];
            for (Index c = 0; c < 3; ++c) {
                const auto packed = mesh.output.indices[k * 3 + c];
                packed_of[t * 3 + c] = packed;
                at_weld.emplace(weld[indices[t * 3 + c]],
                                std::pair{packed, chart_of[t]});
            }
        }
        for (Index t = 0; t < indices.size() / 3; ++t) {
            if (!passenger[t])
                continue;
            Index donor = kNone, chart = 0;
            for (Index c = 0; c < 3; ++c)
                if (const auto it = at_weld.find(weld[indices[t * 3 + c]]);
                    it != at_weld.end()) {
                    packed_of[t * 3 + c] = it->second.first;
                    if (donor == kNone) {
                        donor = it->second.first;
                        chart = it->second.second;
                    }
                }
            if (donor == kNone)
                donor = 0; // floating on its own: one point of the atlas
            for (Index c = 0; c < 3; ++c)
                if (packed_of[t * 3 + c] == kNone)
                    packed_of[t * 3 + c] = donor;
            chart_of[t] = chart;
        }
        ChartUnwrap expanded;
        expanded.charts = mesh.output.charts;
        expanded.triangle_charts = std::move(chart_of);
        std::unordered_map<std::uint64_t, Index> copies;
        for (std::size_t h = 0; h < indices.size(); ++h) {
            const auto packed = packed_of[h], original = indices[h];
            const auto key =
                (static_cast<std::uint64_t>(packed) << 32) | original;
            const auto [it, inserted] = copies.emplace(
                key, static_cast<Index>(expanded.vertices.size()));
            if (inserted) {
                auto v = mesh.output.vertices[packed];
                v.position = vertices[original].position;
                expanded.vertices.push_back(v);
                expanded.source.push_back(original);
            }
            expanded.indices.push_back(it->second);
        }
        mesh.output = std::move(expanded);
        progress.report(1);
        return std::move(mesh.output);
    } catch (const Cancelled &) {
        return {};
    }
}
} // namespace dcc
