// The export unwrap for sculpts (dcc::unwrap_merged): xatlas's charts merged
// into large curved ones. xatlas refuses any face more than about 73 degrees
// off its chart's plane, so a lumpy surface comes out in hundreds of
// near-flat charts (docs/UV_UNWRAP_BASELINE.md). Two neighbouring charts
// whose union is still a disk can usually be flattened together with little
// stretch -- a conformal map bends a patch around a limb or a knuckle -- so
// they are merged, longest shared border first (the most seam removed per
// merge), each merge kept only if unwrap_seams_strict flattens the union
// without folds and within the stretch limits. The few large charts that
// are left then pack well, brute force included.
#include "dcc/detail/flatten.hpp"
#include "dcc/detail/weld.hpp"
#include "dcc/texture_paint.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <numeric>
#include <optional>
#include <queue>
#include <span>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dcc {
namespace {

using Index = std::uint32_t;

double length3(Vec3 a, Vec3 b) {
    return std::hypot(static_cast<double>(a.x) - b.x,
                      static_cast<double>(a.y) - b.y,
                      static_cast<double>(a.z) - b.z);
}

// One chart's flattening: a UV per corner of each of its triangles, at one
// texel per unit of surface, and how much it stretches.
struct Flat {
    std::vector<std::array<float, 2>> corners; // 3 per face, in face order
    double mean_stretch{}, p95_stretch{}, max_stretch{}, density_spread{};
};
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}

// A flattening measured: `flat` is each face's three corners in turn, its
// position and UV. Nothing when it has no area.
std::optional<Flat> measured(std::vector<SeamVertex> flat) {
    std::vector<Index> order(flat.size());
    std::iota(order.begin(), order.end(), Index{0});
    const auto metrics = measure_uv_triangles(flat, order);
    double surface = 0, uv = 0, weighted = 0, log_density = 0;
    std::vector<std::pair<double, double>> stretch;
    for (const auto &m : metrics) {
        if (!m.valid())
            continue;
        surface += m.surface_area;
        uv += m.uv_area;
        weighted += m.stretch * m.surface_area;
        log_density += std::log2(m.density()) * m.surface_area;
        stretch.emplace_back(m.stretch, m.surface_area);
    }
    if (!(surface > 0) || !(uv > 0))
        return std::nullopt;
    Flat out;
    out.mean_stretch = weighted / surface;
    const double mean_log = log_density / surface;
    double spread = 0;
    for (const auto &m : metrics)
        if (m.valid()) {
            const double d = std::log2(m.density()) - mean_log;
            spread += d * d * m.surface_area;
        }
    out.density_spread = std::sqrt(spread / surface);
    std::sort(stretch.begin(), stretch.end());
    double run = 0;
    out.p95_stretch = stretch.empty() ? 1 : stretch.back().first;
    // The worst triangle, among those not tiny (a hundredth of the mean
    // area): a speck's stretch is noise and shows on no texel.
    const double speck = 0.01 * surface / static_cast<double>(stretch.size());
    for (const auto &m : metrics)
        if (m.valid() && m.surface_area >= speck)
            out.max_stretch = std::max(out.max_stretch, m.stretch);
    for (const auto &[s, w] : stretch) {
        run += w;
        if (run >= 0.95 * surface) {
            out.p95_stretch = s;
            break;
        }
    }
    // One texel per unit of surface.
    const double scale = std::sqrt(surface / uv);
    out.corners.reserve(flat.size());
    for (const auto &v : flat)
        out.corners.push_back({static_cast<float>(v.u * scale),
                               static_cast<float>(v.v * scale)});
    return out;
}

// Flattens the patch `faces` on its own, or says it cannot be. `guess`, a
// UV per corner in face order or empty, starts the solve.
std::optional<Flat> flatten(std::span<const SeamVertex> vertices,
                            std::span<const Index> indices,
                            std::span<const Index> faces,
                            std::span<const std::array<float, 2>> guess,
                            double tolerance) {
    std::vector<SeamVertex> local;
    std::vector<Index> local_indices;
    std::unordered_map<Index, Index> remap;
    local_indices.reserve(faces.size() * 3);
    for (const auto f : faces)
        for (Index c = 0; c < 3; ++c) {
            const auto v = indices[f * 3 + c];
            const auto [it, added] =
                remap.try_emplace(v, static_cast<Index>(local.size()));
            if (added)
                local.push_back(vertices[v]);
            local_indices.push_back(it->second);
        }
    const auto corners =
        detail::flatten_disk(local, local_indices, guess, tolerance);
    if (!corners)
        return std::nullopt;
    std::vector<SeamVertex> flat(local_indices.size());
    for (std::size_t h = 0; h < local_indices.size(); ++h)
        flat[h] = {local[local_indices[h]].position, (*corners)[h][0],
                   (*corners)[h][1]};
    return measured(std::move(flat));
}

// The union of two flattened charts, without solving it whole: b's
// flattening turned, scaled and moved onto a's by the least-squares
// similarity over the vertices they share, then the vertices within `rings`
// edges of that seam relaxed by the same conformal energy
// unwrap_seams_strict minimises, every other vertex held where it is. A
// merge only changes the surface near its seam, so this costs the seam, not
// the patch. A UV per corner, a's faces then b's; nothing when the two share
// fewer than two vertices or the result folds or crosses its own boundary.
std::optional<Flat> relax_merge(
    std::span<const SeamVertex> vertices, std::span<const Index> indices,
    std::span<const Index> weld, std::span<const Index> faces_a,
    std::span<const std::array<float, 2>> uv_a, std::span<const Index> faces_b,
    std::span<const std::array<float, 2>> uv_b, int rings, double tolerance) {
    std::unordered_map<Index, Index> local;
    std::vector<std::array<double, 2>> uv;
    std::vector<Vec3> position;
    std::vector<char> seam;
    std::vector<Index> corner; // local vertex of each corner, a then b
    corner.reserve((faces_a.size() + faces_b.size()) * 3);
    for (std::size_t k = 0; k < faces_a.size() * 3; ++k) {
        const auto v = indices[faces_a[k / 3] * 3 + k % 3];
        const auto [it, added] =
            local.try_emplace(weld[v], static_cast<Index>(uv.size()));
        if (added) {
            uv.push_back({uv_a[k][0], uv_a[k][1]});
            position.push_back(vertices[v].position);
        }
        corner.push_back(it->second);
    }
    const auto a_count = uv.size();
    // The similarity taking b's UVs at shared vertices onto a's.
    std::vector<std::pair<std::array<double, 2>, std::array<double, 2>>> pairs;
    for (std::size_t k = 0; k < faces_b.size() * 3; ++k)
        if (const auto it =
                local.find(weld[indices[faces_b[k / 3] * 3 + k % 3]]);
            it != local.end())
            pairs.push_back({{uv_b[k][0], uv_b[k][1]}, uv[it->second]});
    if (pairs.size() < 2)
        return std::nullopt;
    std::array<double, 2> cb{}, ca{};
    for (const auto &[p, q] : pairs) {
        cb = {cb[0] + p[0], cb[1] + p[1]};
        ca = {ca[0] + q[0], ca[1] + q[1]};
    }
    const auto n = static_cast<double>(pairs.size());
    cb = {cb[0] / n, cb[1] / n};
    ca = {ca[0] / n, ca[1] / n};
    double sr = 0, si = 0, norm = 0;
    for (const auto &[p, q] : pairs) {
        const double bx = p[0] - cb[0], by = p[1] - cb[1];
        const double ax = q[0] - ca[0], ay = q[1] - ca[1];
        sr += bx * ax + by * ay;
        si += bx * ay - by * ax;
        norm += bx * bx + by * by;
    }
    if (!(norm > 0))
        return std::nullopt;
    sr /= norm;
    si /= norm;
    seam.assign(uv.size(), 0);
    for (std::size_t k = 0; k < faces_b.size() * 3; ++k) {
        const auto v = indices[faces_b[k / 3] * 3 + k % 3];
        const auto [it, added] =
            local.try_emplace(weld[v], static_cast<Index>(uv.size()));
        if (added) {
            const double x = uv_b[k][0] - cb[0], y = uv_b[k][1] - cb[1];
            uv.push_back({ca[0] + sr * x - si * y, ca[1] + sr * y + si * x});
            position.push_back(vertices[v].position);
            seam.push_back(0);
        } else if (it->second < a_count) {
            seam[it->second] = 1;
        }
        corner.push_back(it->second);
    }
    const std::size_t count = uv.size(), faces = corner.size() / 3;
    // The band: within `rings` edges of the seam.
    std::vector<std::vector<Index>> around(count);
    for (std::size_t f = 0; f < faces; ++f)
        for (Index c = 0; c < 3; ++c) {
            const auto p = corner[f * 3 + c], q = corner[f * 3 + (c + 1) % 3];
            around[p].push_back(q);
            around[q].push_back(p);
        }
    std::vector<int> depth(count, -1);
    std::vector<Index> frontier;
    for (Index v = 0; v < count; ++v)
        if (seam[v]) {
            depth[v] = 0;
            frontier.push_back(v);
        }
    for (int r = 0; r < rings && !frontier.empty(); ++r) {
        std::vector<Index> next;
        for (const auto v : frontier)
            for (const auto w : around[v])
                if (depth[w] < 0) {
                    depth[w] = r + 1;
                    next.push_back(w);
                }
        frontier = std::move(next);
    }
    // The conformal energy over every face touching the band, as
    // unwrap_seams_strict writes it: two rows a face, held vertices moved
    // to the right-hand side. Unknowns are the band's u and v.
    struct Row {
        std::array<Index, 6> dof;
        std::array<double, 6> coefficient;
    };
    std::vector<Row> rows;
    const auto free = [&](Index v) { return depth[v] >= 0; };
    for (std::size_t f = 0; f < faces; ++f) {
        const std::array<Index, 3> ids{corner[f * 3], corner[f * 3 + 1],
                                       corner[f * 3 + 2]};
        if (!free(ids[0]) && !free(ids[1]) && !free(ids[2]))
            continue;
        const auto &p0 = position[ids[0]], &p1 = position[ids[1]],
                   &p2 = position[ids[2]];
        const double ab[3]{static_cast<double>(p1.x) - p0.x,
                           static_cast<double>(p1.y) - p0.y,
                           static_cast<double>(p1.z) - p0.z};
        const double ac[3]{static_cast<double>(p2.x) - p0.x,
                           static_cast<double>(p2.y) - p0.y,
                           static_cast<double>(p2.z) - p0.z};
        const double length =
            std::sqrt(ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2]);
        const double cross[3]{ab[1] * ac[2] - ab[2] * ac[1],
                              ab[2] * ac[0] - ab[0] * ac[2],
                              ab[0] * ac[1] - ab[1] * ac[0]};
        const double area2 = std::sqrt(
            cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
        if (!(length > 0) || !(area2 > 0) || !std::isfinite(area2))
            continue; // a degenerate face pulls on nothing
        const double cx = (ab[0] * ac[0] + ab[1] * ac[1] + ab[2] * ac[2]) /
                          length,
                     cy = area2 / length, weight = 1 / std::sqrt(area2);
        const std::array<double, 3> real{cx - length, -cx, length};
        const std::array<double, 3> imaginary{cy, -cy, 0};
        Row r{}, im{};
        for (std::size_t k = 0; k < 3; ++k) {
            r.dof[k * 2] = im.dof[k * 2] = ids[k] * 2;
            r.dof[k * 2 + 1] = im.dof[k * 2 + 1] = ids[k] * 2 + 1;
            r.coefficient[k * 2] = im.coefficient[k * 2 + 1] =
                real[k] * weight;
            r.coefficient[k * 2 + 1] = -imaginary[k] * weight;
            im.coefficient[k * 2] = imaginary[k] * weight;
        }
        rows.push_back(r);
        rows.push_back(im);
    }
    // Conjugate gradients on the normal equations, from where the band is.
    std::vector<double> x(count * 2);
    for (std::size_t v = 0; v < count; ++v) {
        x[v * 2] = uv[v][0];
        x[v * 2 + 1] = uv[v][1];
    }
    const auto is_free = [&](Index dof) { return free(dof / 2); };
    // Residual of the free unknowns: -A^T (A x) over free dofs.
    const auto gradient = [&](const std::vector<double> &at,
                              std::vector<double> &out) {
        std::fill(out.begin(), out.end(), 0.0);
        for (const auto &row : rows) {
            double value = 0;
            for (std::size_t k = 0; k < 6; ++k)
                value += row.coefficient[k] * at[row.dof[k]];
            for (std::size_t k = 0; k < 6; ++k)
                if (is_free(row.dof[k]))
                    out[row.dof[k]] += row.coefficient[k] * value;
        }
    };
    const auto apply = [&](const std::vector<double> &p,
                           std::vector<double> &out) {
        std::fill(out.begin(), out.end(), 0.0);
        for (const auto &row : rows) {
            double value = 0;
            for (std::size_t k = 0; k < 6; ++k)
                if (is_free(row.dof[k]))
                    value += row.coefficient[k] * p[row.dof[k]];
            for (std::size_t k = 0; k < 6; ++k)
                if (is_free(row.dof[k]))
                    out[row.dof[k]] += row.coefficient[k] * value;
        }
    };
    std::vector<double> diagonal(count * 2, 0.0);
    for (const auto &row : rows)
        for (std::size_t k = 0; k < 6; ++k)
            if (is_free(row.dof[k]))
                diagonal[row.dof[k]] +=
                    row.coefficient[k] * row.coefficient[k];
    std::vector<double> r(count * 2), z(count * 2), p(count * 2),
        ap(count * 2);
    gradient(x, r);
    for (auto &value : r)
        value = -value;
    const auto dot = [&](const std::vector<double> &a,
                         const std::vector<double> &b) {
        double sum = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (is_free(static_cast<Index>(i)))
                sum += a[i] * b[i];
        return sum;
    };
    for (std::size_t i = 0; i < r.size(); ++i)
        z[i] = is_free(static_cast<Index>(i)) && diagonal[i] > 0
                   ? r[i] / diagonal[i]
                   : 0.0;
    p = z;
    double rz = dot(r, z);
    const double start = dot(r, r);
    if (start > 0)
        for (int iteration = 0; iteration < 4000; ++iteration) {
            apply(p, ap);
            const double denominator = dot(p, ap);
            if (!(denominator > 0))
                break;
            const double alpha = rz / denominator;
            for (std::size_t i = 0; i < x.size(); ++i)
                if (is_free(static_cast<Index>(i))) {
                    x[i] += alpha * p[i];
                    r[i] -= alpha * ap[i];
                }
            if (dot(r, r) < tolerance * start)
                break;
            for (std::size_t i = 0; i < r.size(); ++i)
                z[i] = is_free(static_cast<Index>(i)) && diagonal[i] > 0
                           ? r[i] / diagonal[i]
                           : 0.0;
            const double next = dot(r, z);
            const double beta = next / rz;
            rz = next;
            for (std::size_t i = 0; i < p.size(); ++i)
                p[i] = z[i] + beta * p[i];
        }
    // No fold (a sliver may round either way, as in unwrap_seams_strict).
    for (std::size_t f = 0; f < faces; ++f) {
        const auto a = corner[f * 3], b = corner[f * 3 + 1],
                   c = corner[f * 3 + 2];
        const double area =
            (x[b * 2] - x[a * 2]) * (x[c * 2 + 1] - x[a * 2 + 1]) -
            (x[b * 2 + 1] - x[a * 2 + 1]) * (x[c * 2] - x[a * 2]);
        if (area > 0)
            continue;
        const auto &p0 = position[a], &p1 = position[b], &p2 = position[c];
        const double e0 = length3(p0, p1), e1 = length3(p1, p2),
                     e2 = length3(p2, p0);
        const double ux = p1.x - p0.x, uy = p1.y - p0.y, uz = p1.z - p0.z;
        const double vx = p2.x - p0.x, vy = p2.y - p0.y, vz = p2.z - p0.z;
        const double cross =
            std::sqrt((uy * vz - uz * vy) * (uy * vz - uz * vy) +
                      (uz * vx - ux * vz) * (uz * vx - ux * vz) +
                      (ux * vy - uy * vx) * (ux * vy - uy * vx));
        const double shape =
            3.4641016 * cross / std::max(e0 * e0 + e1 * e1 + e2 * e2, 1e-300);
        if (shape >= 0.01)
            return std::nullopt;
    }
    // No crossing of its own boundary: edges used by one face.
    std::map<std::pair<Index, Index>, int> uses;
    for (std::size_t f = 0; f < faces; ++f)
        for (Index c = 0; c < 3; ++c) {
            auto a = corner[f * 3 + c], b = corner[f * 3 + (c + 1) % 3];
            ++uses[{std::min(a, b), std::max(a, b)}];
        }
    struct Segment {
        Index a, b;
        double lo_u, lo_v, hi_u, hi_v;
    };
    std::vector<Segment> boundary;
    for (const auto &[e, used] : uses)
        if (used == 1)
            boundary.push_back(
                {e.first, e.second, std::min(x[e.first * 2], x[e.second * 2]),
                 std::min(x[e.first * 2 + 1], x[e.second * 2 + 1]),
                 std::max(x[e.first * 2], x[e.second * 2]),
                 std::max(x[e.first * 2 + 1], x[e.second * 2 + 1])});
    std::sort(boundary.begin(), boundary.end(),
              [](const Segment &lhs, const Segment &rhs) {
                  return lhs.lo_u < rhs.lo_u;
              });
    const auto orient = [&](Index a, Index b, Index c) {
        return (x[b * 2] - x[a * 2]) * (x[c * 2 + 1] - x[a * 2 + 1]) -
               (x[b * 2 + 1] - x[a * 2 + 1]) * (x[c * 2] - x[a * 2]);
    };
    for (std::size_t i = 0; i < boundary.size(); ++i)
        for (std::size_t j = i + 1; j < boundary.size(); ++j) {
            const auto &s0 = boundary[i], &s1 = boundary[j];
            if (s1.lo_u > s0.hi_u)
                break;
            if (s0.a == s1.a || s0.a == s1.b || s0.b == s1.a || s0.b == s1.b ||
                s1.lo_v > s0.hi_v || s1.hi_v < s0.lo_v)
                continue;
            const double d0 = orient(s0.a, s0.b, s1.a),
                         d1 = orient(s0.a, s0.b, s1.b),
                         d2 = orient(s1.a, s1.b, s0.a),
                         d3 = orient(s1.a, s1.b, s0.b);
            if (((d0 <= 0 && d1 >= 0) || (d0 >= 0 && d1 <= 0)) &&
                ((d2 <= 0 && d3 >= 0) || (d2 >= 0 && d3 <= 0)))
                return std::nullopt;
        }
    std::vector<SeamVertex> flat(corner.size());
    for (std::size_t h = 0; h < corner.size(); ++h)
        flat[h] = {position[corner[h]], static_cast<float>(x[corner[h] * 2]),
                   static_cast<float>(x[corner[h] * 2 + 1])};
    return measured(std::move(flat));
}

// Whether the patch `faces` is a topological disk -- one boundary loop, no
// handle -- which is all a conformal flattening can take; cheap, so a merge
// that would make a ring or a closed shell is refused before solving.
bool is_disk(std::span<const Index> faces, std::span<const Index> indices,
             std::span<const Index> weld) {
    std::unordered_map<std::uint64_t, int> edges;
    std::unordered_map<Index, Index> vertices;
    for (const auto f : faces)
        for (Index c = 0; c < 3; ++c) {
            auto a = weld[indices[f * 3 + c]],
                 b = weld[indices[f * 3 + (c + 1) % 3]];
            vertices.try_emplace(a, a);
            if (a > b)
                std::swap(a, b);
            ++edges[(static_cast<std::uint64_t>(a) << 32) | b];
        }
    // Boundary edges are used once; their loops, by union-find.
    const auto find = [&](Index v) {
        while (vertices.at(v) != v) {
            vertices.at(v) = vertices.at(vertices.at(v));
            v = vertices.at(v);
        }
        return v;
    };
    std::size_t boundary = 0;
    for (const auto &[key, uses] : edges) {
        if (uses > 2)
            return false; // non-manifold
        if (uses != 1)
            continue;
        ++boundary;
        const auto a = find(static_cast<Index>(key >> 32)),
                   b = find(static_cast<Index>(key & 0xFFFFFFFFU));
        if (a != b)
            vertices.at(std::max(a, b)) = std::min(a, b);
    }
    if (boundary < 3)
        return false;
    std::unordered_map<Index, bool> roots;
    for (const auto &[key, uses] : edges)
        if (uses == 1)
            roots[find(static_cast<Index>(key >> 32))] = true;
    const auto chi = static_cast<long long>(vertices.size()) -
                     static_cast<long long>(edges.size()) +
                     static_cast<long long>(faces.size());
    return roots.size() == 1 && chi == 1;
}

} // namespace

ChartUnwrap unwrap_merged(std::span<const SeamVertex> vertices,
                          std::span<const Index> indices,
                          std::span<const std::array<Vec3, 2>> cuts,
                          std::uint32_t resolution,
                          const std::function<bool(float)> &progress,
                          const MergedUnwrapOptions &options) {
    const auto report = [&](float fraction) {
        return !progress || progress(fraction);
    };
    MergedUnwrapOptions::Stats ignored;
    auto &stats = options.stats ? *options.stats : ignored;
    stats = {};
    // The seed charts: each face's, and each corner's seed UV, which a
    // chart that will not flatten on its own keeps.
    const auto xatlas_start = Clock::now();
    const bool axis = options.seeds == MergedUnwrapOptions::Seeds::axis;
    const auto base =
        axis ? unwrap_charts(vertices, indices, cuts)
             : unwrap_xatlas(vertices, indices, cuts, resolution,
                             progress
                                 ? [&](float f) { return report(0.3F * f); }
                                 : std::function<bool(float)>{});
    stats.xatlas_ms = ms_since(xatlas_start);
    stats.start_charts = base.charts;
    const std::size_t faces = indices.size() / 3;
    if (base.charts == 0 || base.triangle_charts.size() != faces)
        return {};
    std::vector<Index> seed_chart(base.triangle_charts.begin(),
                                  base.triangle_charts.end());
    std::vector<std::array<float, 2>> seed_uv(indices.size());
    for (std::size_t h = 0; h < indices.size(); ++h)
        seed_uv[h] = {base.vertices[base.indices[h]].u,
                      base.vertices[base.indices[h]].v};

    // Surface adjacency over welded positions, as the unwraps weld.
    std::vector<Vec3> points;
    points.reserve(vertices.size());
    for (const auto &v : vertices)
        points.push_back(v.position);
    const auto weld = detail::weld_points(points, 1e-4F);
    // Marked seams stay cut: an edge on one is no border to merge across.
    std::vector<std::pair<Index, Index>> marked;
    if (!cuts.empty()) {
        std::map<std::tuple<float, float, float>, Index> at;
        for (Index i = 0; i < vertices.size(); ++i)
            at.try_emplace({points[i].x, points[i].y, points[i].z}, weld[i]);
        for (const auto &cut : cuts) {
            const auto a = at.find({cut[0].x, cut[0].y, cut[0].z});
            const auto b = at.find({cut[1].x, cut[1].y, cut[1].z});
            if (a != at.end() && b != at.end())
                marked.emplace_back(std::min(a->second, b->second),
                                    std::max(a->second, b->second));
        }
        std::sort(marked.begin(), marked.end());
    }

    // Charts: their faces, and their flattening (empty: the seed UVs).
    std::size_t count = base.charts;
    std::vector<std::vector<Index>> members(count);
    for (Index f = 0; f < faces; ++f)
        members[seed_chart[f]].push_back(f);
    std::vector<std::optional<Flat>> flats(count);
    std::vector<bool> alive(count, true);
    for (std::size_t c = 0; c < count; ++c)
        alive[c] = !members[c].empty();
    // Each chart in [from, count) flattened on its own, its seed UVs
    // starting it; in parallel, each writing only its own entry.
    const auto flatten_seeds = [&](std::size_t from) {
        const auto start = Clock::now();
        detail::parallel_for(
            count - from, 1, [&](std::size_t lo, std::size_t hi) {
                for (std::size_t c = from + lo; c < from + hi; ++c) {
                    if (members[c].empty())
                        continue;
                    std::vector<std::array<float, 2>> guess;
                    guess.reserve(members[c].size() * 3);
                    for (const auto f : members[c])
                        for (Index k = 0; k < 3; ++k)
                            guess.push_back(seed_uv[f * 3 + k]);
                    flats[c] = flatten(vertices, indices, members[c], guess,
                                       options.solve_tolerance);
                    // A chart with a near-fold keeps its seed UVs instead.
                    if (flats[c] &&
                        flats[c]->max_stretch > options.max_triangle_stretch)
                        flats[c].reset();
                }
            });
        stats.flatten_ms += ms_since(start);
        stats.flattens += count - from;
        for (std::size_t c = from; c < count; ++c)
            stats.flattened_triangles += members[c].size();
    };
    flatten_seeds(0);
    // An axis chart that will not flatten can overlap itself, so it may not
    // keep its seed UVs: xatlas charts those faces afresh.
    if (axis) {
        std::vector<Index> failed;
        for (std::size_t c = 0; c < count; ++c)
            if (alive[c] && !flats[c]) {
                failed.insert(failed.end(), members[c].begin(),
                              members[c].end());
                members[c].clear();
                alive[c] = false;
            }
        if (!failed.empty()) {
            std::vector<SeamVertex> local;
            std::vector<Index> local_indices;
            std::unordered_map<Index, Index> remap;
            for (const auto f : failed)
                for (Index k = 0; k < 3; ++k) {
                    const auto v = indices[f * 3 + k];
                    const auto [it, added] =
                        remap.try_emplace(v, static_cast<Index>(local.size()));
                    if (added)
                        local.push_back(vertices[v]);
                    local_indices.push_back(it->second);
                }
            const auto redo =
                unwrap_xatlas(local, local_indices, {}, resolution);
            if (redo.charts == 0)
                return {};
            const auto from = count;
            count += redo.charts;
            members.resize(count);
            flats.resize(count);
            alive.resize(count, true);
            for (std::size_t k = 0; k < failed.size(); ++k) {
                const auto f = failed[k];
                seed_chart[f] =
                    static_cast<Index>(from) + redo.triangle_charts[k];
                members[seed_chart[f]].push_back(f);
                for (Index c = 0; c < 3; ++c) {
                    const auto &v = redo.vertices[redo.indices[k * 3 + c]];
                    seed_uv[f * 3 + c] = {v.u, v.v};
                }
            }
            for (std::size_t c = from; c < count; ++c)
                alive[c] = !members[c].empty();
            flatten_seeds(from);
        }
    }
    if (!report(0.4F))
        return {};

    // Shared border lengths between charts.
    std::map<std::pair<Index, Index>, std::vector<Index>> edge_faces;
    for (Index f = 0; f < faces; ++f)
        for (Index c = 0; c < 3; ++c) {
            auto a = weld[indices[f * 3 + c]],
                 b = weld[indices[f * 3 + (c + 1) % 3]];
            if (a > b)
                std::swap(a, b);
            edge_faces[{a, b}].push_back(f);
        }
    std::vector<std::map<Index, double>> border(count);
    for (const auto &[edge, list] : edge_faces) {
        if (list.size() != 2 ||
            std::binary_search(marked.begin(), marked.end(), edge))
            continue;
        const auto a = seed_chart[list[0]], b = seed_chart[list[1]];
        if (a == b)
            continue;
        const double l = length3(points[edge.first], points[edge.second]);
        border[a][b] += l;
        border[b][a] += l;
    }

    // Merge, longest shared border first. An entry is stale once either
    // chart has changed since it was queued.
    std::vector<std::uint32_t> version(count, 0);
    struct Pair {
        double length;
        Index a, b;
        std::uint32_t va, vb;
        bool operator<(const Pair &o) const { return length < o.length; }
    };
    std::priority_queue<Pair> queue;
    std::vector<char> merged(count, 0);
    for (Index a = 0; a < count; ++a)
        for (const auto &[b, l] : border[a])
            if (a < b && flats[a] && flats[b])
                queue.push({l, a, b, 0, 0});
    // Trial merges in batches of pairwise-disjoint candidates, best first,
    // flattened in parallel and then applied in order. A disjoint pair's
    // outcome cannot depend on another merge in its batch, so the result is
    // what one-at-a-time merging in this order gives.
    constexpr std::size_t kBatch = 16;
    std::size_t tried = 0;
    const std::size_t total = std::max<std::size_t>(queue.size(), 1);
    while (!queue.empty()) {
        std::vector<Pair> batch, deferred;
        std::vector<std::vector<Index>> joins;
        std::vector<char> taken(count, 0);
        while (!queue.empty() && batch.size() < kBatch) {
            const auto top = queue.top();
            queue.pop();
            if (!alive[top.a] || !alive[top.b] || version[top.a] != top.va ||
                version[top.b] != top.vb)
                continue;
            if (taken[top.a] || taken[top.b]) {
                deferred.push_back(top);
                continue;
            }
            std::vector<Index> joined = members[top.a];
            joined.insert(joined.end(), members[top.b].begin(),
                          members[top.b].end());
            if (!is_disk(joined, indices, weld)) {
                ++stats.not_disks;
                continue;
            }
            taken[top.a] = taken[top.b] = 1;
            batch.push_back(top);
            joins.push_back(std::move(joined));
        }
        for (const auto &d : deferred)
            queue.push(d);
        if (batch.empty())
            continue;
        std::vector<std::optional<Flat>> results(batch.size());
        const auto start = Clock::now();
        detail::parallel_for(
            batch.size(), 1, [&](std::size_t lo, std::size_t hi) {
                for (std::size_t i = lo; i < hi; ++i)
                    results[i] = relax_merge(
                        vertices, indices, weld, members[batch[i].a],
                        flats[batch[i].a]->corners, members[batch[i].b],
                        flats[batch[i].b]->corners, options.seam_rings,
                        options.solve_tolerance);
            });
        stats.relax_ms += ms_since(start);
        stats.relaxes += batch.size();
        tried += batch.size();
        if (!report(0.4F +
                    0.5F * std::min(1.F, static_cast<float>(tried) /
                                             static_cast<float>(total))))
            return {};
        for (std::size_t i = 0; i < batch.size(); ++i) {
            const auto &top = batch[i];
            auto &flat = results[i];
            const bool kept =
                flat && flat->mean_stretch <= options.max_mean_stretch &&
                flat->p95_stretch <= options.max_p95_stretch &&
                flat->max_stretch <= options.max_triangle_stretch &&
                flat->density_spread <= options.max_density_spread;
            if (!flat)
                ++stats.folds;
            else if (flat->mean_stretch > options.max_mean_stretch ||
                     flat->p95_stretch > options.max_p95_stretch ||
                     flat->max_stretch > options.max_triangle_stretch)
                ++stats.stretched;
            else if (!kept)
                ++stats.uneven;
            if (!kept)
                continue;
            ++stats.merges;
            merged[top.a] = 1;
            // b joins a.
            members[top.a] = std::move(joins[i]);
            members[top.b].clear();
            flats[top.a] = std::move(flat);
            flats[top.b].reset();
            alive[top.b] = false;
            ++version[top.a];
            for (const auto &[n, l] : border[top.b]) {
                if (n == top.a)
                    continue;
                border[top.a][n] += l;
                border[n][top.a] += l;
                border[n].erase(top.b);
            }
            border[top.a].erase(top.b);
            border[top.b].clear();
            for (const auto &[n, l] : border[top.a])
                if (alive[n] && flats[n])
                    queue.push({l, std::min(top.a, n), std::max(top.a, n),
                                version[std::min(top.a, n)],
                                version[std::max(top.a, n)]});
        }
    }

    // Each merged chart solved whole once, from its relaxed layout; kept
    // where it still meets every limit (the relaxed layout already does).
    {
        std::vector<std::size_t> polish;
        for (std::size_t c = 0; c < count; ++c)
            if (alive[c] && merged[c] && flats[c])
                polish.push_back(c);
        std::vector<std::optional<Flat>> solved(polish.size());
        const auto start = Clock::now();
        detail::parallel_for(
            polish.size(), 1, [&](std::size_t lo, std::size_t hi) {
                for (std::size_t i = lo; i < hi; ++i) {
                    const auto c = polish[i];
                    solved[i] =
                        flatten(vertices, indices, members[c],
                                flats[c]->corners, options.solve_tolerance);
                }
            });
        stats.flatten_ms += ms_since(start);
        stats.flattens += polish.size();
        for (std::size_t i = 0; i < polish.size(); ++i) {
            stats.flattened_triangles += members[polish[i]].size();
            auto &flat = solved[i];
            if (flat && flat->mean_stretch <= options.max_mean_stretch &&
                flat->p95_stretch <= options.max_p95_stretch &&
                flat->max_stretch <= options.max_triangle_stretch &&
                flat->density_spread <= options.max_density_spread) {
                flats[polish[i]] = std::move(flat);
                ++stats.polished;
            }
        }
    }

    // The charts left, their UVs at a common texel density, then packed.
    // Charts that kept their seed UVs are brought to the same density.
    std::vector<Index> renumber(count, 0);
    std::size_t kept = 0;
    for (std::size_t c = 0; c < count; ++c)
        if (alive[c])
            renumber[c] = static_cast<Index>(kept++);
    ChartUnwrap out;
    out.charts = kept;
    out.triangle_charts.resize(faces);
    out.indices.resize(indices.size());
    for (std::size_t c = 0; c < count; ++c) {
        if (!alive[c])
            continue;
        const auto &faces_of = members[c];
        double seed_scale = 1;
        if (!flats[c]) {
            double surface = 0, uv = 0;
            for (const auto f : faces_of) {
                std::array<SeamVertex, 3> t;
                for (Index k = 0; k < 3; ++k)
                    t[k] = {vertices[indices[f * 3 + k]].position,
                            seed_uv[f * 3 + k][0], seed_uv[f * 3 + k][1]};
                const auto m =
                    measure_uv_triangles(t, std::array<Index, 3>{0, 1, 2});
                if (!m.empty() && m[0].valid()) {
                    surface += m[0].surface_area;
                    uv += m[0].uv_area;
                }
            }
            seed_scale = surface > 0 && uv > 0 ? std::sqrt(surface / uv) : 1;
        }
        if (options.stats) {
            MergedUnwrapOptions::Stats::Chart info{!flats[c], faces_of.size(),
                                                   0.0};
            for (std::size_t h = 0; h < faces_of.size(); ++h) {
                const auto f = faces_of[h];
                std::array<SeamVertex, 3> t;
                for (Index k = 0; k < 3; ++k) {
                    std::array<float, 2> at{};
                    if (flats[c])
                        at = flats[c]->corners[h * 3 + k];
                    else
                        at = {static_cast<float>(seed_uv[f * 3 + k][0] *
                                                 seed_scale),
                              static_cast<float>(seed_uv[f * 3 + k][1] *
                                                 seed_scale)};
                    t[k] = {vertices[indices[f * 3 + k]].position, at[0],
                            at[1]};
                }
                const auto m =
                    measure_uv_triangles(t, std::array<Index, 3>{0, 1, 2});
                if (!m.empty() && m[0].valid())
                    info.worst = std::max(info.worst, m[0].stretch);
            }
            stats.charts.push_back(info);
        }
        // One output vertex per (chart, input vertex, UV).
        std::map<std::tuple<Index, float, float>, Index> made;
        for (std::size_t k = 0; k < faces_of.size(); ++k) {
            const auto f = faces_of[k];
            out.triangle_charts[f] = renumber[c];
            for (Index corner = 0; corner < 3; ++corner) {
                const auto source = indices[f * 3 + corner];
                float u{}, v{};
                if (flats[c]) {
                    u = flats[c]->corners[k * 3 + corner][0];
                    v = flats[c]->corners[k * 3 + corner][1];
                } else {
                    u = static_cast<float>(seed_uv[f * 3 + corner][0] *
                                           seed_scale);
                    v = static_cast<float>(seed_uv[f * 3 + corner][1] *
                                           seed_scale);
                }
                const auto [it, added] = made.try_emplace(
                    {source, u, v}, static_cast<Index>(out.vertices.size()));
                if (added) {
                    out.vertices.push_back({vertices[source].position, u, v});
                    out.source.push_back(source);
                }
                out.indices[f * 3 + corner] = it->second;
            }
        }
    }
    if (!report(0.92F))
        return {};
    XatlasOptions pack;
    const auto grid = options.pack_resolution > 0
                          ? std::min(options.pack_resolution, resolution)
                          : resolution;
    pack.padding = std::max<std::uint32_t>(
        1, static_cast<std::uint32_t>(std::lround(
               static_cast<double>(options.padding) * grid / resolution)));
    pack.brute_force = options.brute_force;
    pack.rotate = options.rotate;
    const auto pack_start = Clock::now();
    auto packed = options.skyline
                      ? pack_charts_skyline(out, resolution, options.padding)
                      : pack_chart_unwrap(out, grid, pack);
    stats.pack_ms = ms_since(pack_start);
    if (packed.charts == 0)
        return {};
    report(1.F);
    return packed;
}

} // namespace dcc
