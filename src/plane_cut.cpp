// Plane clipping retains corner attributes; geometric contour welding joins
// UV seams only for triangulation. Cap corners have their own hard normals.
#include "dcc/mesh_edit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <earcut.hpp>
#include <limits>
#include <map>
#include <queue>
#include <tuple>
#include <utility>

namespace dcc {
namespace {
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(Vec3 a, double b) {
    return {static_cast<float>(a.x * b), static_cast<float>(a.y * b),
            static_cast<float>(a.z * b)};
}
double dot(Vec3 a, Vec3 b) {
    return double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z;
}
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 unit(Vec3 a) { return mul(a, 1 / std::sqrt(dot(a, a))); }
bool finite(Vec3 a) {
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
}
bool cancelled(const PlaneCutControl *control) {
    return control && control->cancel && control->cancel->load();
}
void report(const PlaneCutControl *control, const char *stage,
            float fraction) {
    if (control && control->progress)
        control->progress(stage, fraction);
}
constexpr auto none = std::numeric_limits<std::uint32_t>::max();
// Plane membership follows clipping provenance. Re-testing rounded float
// positions against a sub-ULP distance threshold falsely opens oblique cuts.
struct Corner {
    PreviewVertex v;
    double d;
};
void triangle(EditableMesh &out, const PreviewVertex &a,
              const PreviewVertex &b, const PreviewVertex &c,
              std::uint32_t draw, std::uint32_t source,
              std::vector<char> *on_plane = nullptr,
              std::array<bool, 3> boundary = {}) {
    if (dot(cross(sub(b.position, a.position), sub(c.position, a.position)),
            cross(sub(b.position, a.position), sub(c.position, a.position))) ==
        0)
        return;
    const auto base = static_cast<std::uint32_t>(out.vertices.size());
    if (on_plane)
        on_plane->insert(on_plane->end(), boundary.begin(), boundary.end());
    out.vertices.insert(out.vertices.end(), {a, b, c});
    out.indices.insert(out.indices.end(), {base, base + 1, base + 2});
    out.face_draw.push_back(draw);
    out.face_source.push_back(source);
}
Corner intersection(Corner a, Corner b) {
    // Canonical ordering produces identical intersections across UV seams.
    const auto key = [](Vec3 p) { return std::tuple{p.x, p.y, p.z}; };
    if (key(b.v.position) < key(a.v.position))
        std::swap(a, b);
    const double t = a.d / (a.d - b.d);
    PreviewVertex v;
    v.position = add(a.v.position, mul(sub(b.v.position, a.v.position), t));
    v.normal = add(a.v.normal, mul(sub(b.v.normal, a.v.normal), t));
    if (dot(v.normal, v.normal) > 0)
        v.normal = unit(v.normal);
    v.u = static_cast<float>(a.v.u + (b.v.u - a.v.u) * t);
    v.v = static_cast<float>(a.v.v + (b.v.v - a.v.v) * t);
    return {v, 0};
}
void clip(EditableMesh &out, std::vector<char> &on_plane,
          const std::array<Corner, 3> &corners, int side, std::uint32_t draw,
          std::uint32_t source) {
    std::vector<Corner> poly;
    for (int i = 0; i < 3; ++i) {
        const auto &a = corners[static_cast<std::size_t>(i)];
        const auto &b = corners[static_cast<std::size_t>((i + 1) % 3)];
        if (a.d * side >= 0)
            poly.push_back(a);
        if ((a.d < 0 && b.d > 0) || (a.d > 0 && b.d < 0))
            poly.push_back(intersection(a, b));
    }
    for (std::size_t i = 1; i + 1 < poly.size(); ++i)
        triangle(out, poly[0].v, poly[i].v, poly[i + 1].v, draw, source,
                 &on_plane,
                 {poly[0].d == 0, poly[i].d == 0, poly[i + 1].d == 0});
}
using P2 = std::array<double, 2>;
double orient(P2 a, P2 b, P2 c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}
bool inside(P2 p, const std::vector<std::uint32_t> &ring,
            const std::vector<P2> &points) {
    bool in = false;
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const auto a = points[ring[i]], b = points[ring[j]];
        if ((a[1] > p[1]) != (b[1] > p[1]) &&
            p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0])
            in = !in;
    }
    return in;
}
// Spatial hash welds coincident corners without merging their UVs/normals.
struct Weld {
    double eps;
    std::vector<Vec3> points;
    std::map<std::tuple<long long, long long, long long>,
             std::vector<std::uint32_t>>
        cells;
    Vec3 origin;
    std::uint32_t index(Vec3 p) {
        const auto q = sub(p, origin);
        const auto x = static_cast<long long>(std::floor(q.x / eps));
        const auto y = static_cast<long long>(std::floor(q.y / eps));
        const auto z = static_cast<long long>(std::floor(q.z / eps));
        for (int a = -1; a <= 1; ++a)
            for (int b = -1; b <= 1; ++b)
                for (int c = -1; c <= 1; ++c) {
                    auto it = cells.find({x + a, y + b, z + c});
                    if (it == cells.end())
                        continue;
                    for (auto id : it->second)
                        if (dot(sub(p, points[id]), sub(p, points[id])) <=
                            eps * eps)
                            return id;
                }
        auto id = static_cast<std::uint32_t>(points.size());
        points.push_back(p);
        cells[{x, y, z}].push_back(id);
        return id;
    }
};
// Remove numerically straight contour corners before triangulation, retaining
// their ordered chains for exact boundary reconstruction afterward. Each
// removal updates two neighbours; the heap bounds work and memory by O(n log
// n).
std::vector<std::uint32_t>
simplify_ring(const std::vector<std::uint32_t> &ring,
              const std::vector<P2> &points, double eps,
              const PlaneCutControl *control) {
    const auto n = ring.size();
    std::vector<std::size_t> previous(n), next(n), generation(n);
    std::vector<char> alive(n, 1);
    using Entry = std::tuple<double, std::size_t, std::size_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
    const auto update = [&](std::size_t i) {
        const auto a = points[ring[previous[i]]], b = points[ring[i]],
                   c = points[ring[next[i]]];
        const double dx = c[0] - a[0], dy = c[1] - a[1],
                     length2 = dx * dx + dy * dy;
        const double t =
            length2 > 0 ? ((b[0] - a[0]) * dx + (b[1] - a[1]) * dy) / length2
                        : -1;
        const double distance =
            t > 0 && t < 1 ? std::abs(orient(a, c, b)) / std::sqrt(length2)
                           : std::numeric_limits<double>::infinity();
        heap.emplace(distance, i, ++generation[i]);
    };
    for (std::size_t i = 0; i < n; ++i) {
        previous[i] = (i + n - 1) % n;
        next[i] = (i + 1) % n;
    }
    for (std::size_t i = 0; i < n; ++i)
        update(i);
    auto count = n;
    while (!heap.empty() && count > 3) {
        if (cancelled(control))
            return {};
        const auto [distance, i, version] = heap.top();
        heap.pop();
        if (!alive[i] || version != generation[i])
            continue;
        if (distance > eps * 4)
            break;
        alive[i] = 0;
        --count;
        const auto a = previous[i], b = next[i];
        next[a] = b;
        previous[b] = a;
        update(a);
        update(b);
    }
    std::vector<std::uint32_t> result;
    for (std::size_t i = 0; i < n; ++i)
        if (alive[i])
            result.push_back(ring[i]);
    return result;
}
enum class CapIssue {
    open_end,
    branch,
    overlap,
    triangulation,
    boundary,
    seam
};
const char *cap_message(CapIssue issue) {
    switch (issue) {
    case CapIssue::open_end:
        return "Cut boundary has open ends; C cuts without caps (mesh "
               "unchanged)";
    case CapIssue::branch:
        return "Cut boundary branches or touches itself; move the plane "
               "(mesh unchanged)";
    case CapIssue::overlap:
        return "Cut boundary contains overlapping edges; move the plane "
               "(mesh unchanged)";
    case CapIssue::triangulation:
        return "Cap triangulation failed for this plane; try moving it "
               "(mesh unchanged)";
    case CapIssue::boundary:
        return "Could not join the cap boundary reliably; try moving the "
               "plane "
               "(mesh unchanged)";
    case CapIssue::seam:
        return "Cap seam validation failed; try moving the plane "
               "(mesh unchanged)";
    }
    return "Could not cap this cut (mesh unchanged)";
}
bool caps(SplitMeshes &split, std::vector<char> &kept_plane,
          std::vector<char> &moved_plane, Vec3 point, Vec3 normal, double eps,
          const PlaneCutControl *control, CapIssue &issue) {
    issue = CapIssue::open_end;
    report(control, "Collecting cut contours", 0.55F);
    Weld weld{eps, {}, {}, point};
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> winding;
    const auto &mesh = split.kept;
    for (std::size_t f = 0; f < mesh.indices.size(); f += 3) {
        if (f % 12288 == 0 && cancelled(control))
            return false;
        for (std::size_t c = 0; c < 3; ++c) {
            const auto a = mesh.vertices[mesh.indices[f + c]].position;
            const auto b =
                mesh.vertices[mesh.indices[f + (c + 1) % 3]].position;
            if (!kept_plane[mesh.indices[f + c]] ||
                !kept_plane[mesh.indices[f + (c + 1) % 3]])
                continue;
            auto ia = weld.index(a), ib = weld.index(b);
            if (ia != ib) {
                ++edges[std::minmax(ia, ib)];
                winding[std::minmax(ia, ib)] += ia < ib ? 1 : -1;
            }
        }
    }
    std::vector<std::vector<std::uint32_t>> adjacent(weld.points.size());
    for (const auto &[edge, count] : edges) {
        if (count == 2)
            continue;
        if (count != 1) {
            issue = CapIssue::overlap;
            return false;
        }
        adjacent[edge.first].push_back(edge.second);
        adjacent[edge.second].push_back(edge.first);
    }
    std::vector<std::vector<std::uint32_t>> loops;
    std::vector<char> visited(adjacent.size());
    for (std::uint32_t start = 0; start < adjacent.size(); ++start) {
        if (visited[start] || adjacent[start].empty())
            continue;
        std::vector<std::uint32_t> ring;
        auto current = start, previous = none;
        do {
            if (adjacent[current].size() != 2 || visited[current]) {
                issue = adjacent[current].size() < 2 ? CapIssue::open_end
                                                     : CapIssue::branch;
                return false;
            }
            visited[current] = 1;
            ring.push_back(current);
            const auto next = adjacent[current][0] == previous
                                  ? adjacent[current][1]
                                  : adjacent[current][0];
            previous = current;
            current = next;
        } while (current != start);
        if (ring.size() < 3)
            return false;
        loops.push_back(std::move(ring));
    }
    const auto u = unit(cross(
        normal, std::abs(normal.x) < 0.8F ? Vec3{1, 0, 0} : Vec3{0, 1, 0}));
    const auto v = cross(normal, u);
    std::vector<P2> points;
    for (auto p : weld.points) {
        p = sub(p, point);
        points.push_back({dot(p, u), dot(p, v)});
    }
    std::vector<int> depth(loops.size());
    for (std::size_t i = 0; i < loops.size(); ++i)
        for (std::size_t j = 0; j < loops.size(); ++j)
            if (i != j && inside(points[loops[i][0]], loops[j], points))
                ++depth[i];
    for (std::size_t outer = 0; outer < loops.size(); ++outer) {
        issue = CapIssue::triangulation;
        if (cancelled(control))
            return false;
        report(control, "Triangulating cut caps", 0.65F);
        if (depth[outer] % 2 != 0)
            continue;
        std::vector<std::vector<P2>> polygon;
        std::vector<std::uint32_t> ids;
        using Edge = std::pair<std::uint32_t, std::uint32_t>;
        std::map<Edge, std::vector<std::uint32_t>> chains;
        bool valid = true;
        auto append = [&](std::size_t ring) {
            const auto &original = loops[ring];
            const auto reduced = simplify_ring(original, points, eps, control);
            if (reduced.size() < 3) {
                valid = false;
                return;
            }
            std::vector<char> retained(points.size());
            std::vector<P2> p;
            for (auto id : reduced) {
                retained[id] = 1;
                p.push_back(points[id]);
                ids.push_back(id);
            }
            polygon.push_back(std::move(p));
            const auto begin =
                std::find(original.begin(), original.end(), reduced.front());
            const auto first =
                static_cast<std::size_t>(begin - original.begin());
            std::vector<std::uint32_t> chain{original[first]};
            for (std::size_t step = 1; step <= original.size(); ++step) {
                const auto id = original[(first + step) % original.size()];
                chain.push_back(id);
                if (!retained[id])
                    continue;
                if (chain.size() > 2) {
                    const Edge key = std::minmax(chain.front(), id);
                    if (chain.front() != key.first)
                        std::reverse(chain.begin(), chain.end());
                    chains.emplace(key, std::move(chain));
                }
                chain = {id};
            }
        };
        double boundary_area = 0;
        const auto &outer_ring = loops[outer];
        for (std::size_t i = 0; i < outer_ring.size(); ++i) {
            const auto a = outer_ring[i];
            const auto b = outer_ring[(i + 1) % outer_ring.size()];
            const auto key = std::minmax(a, b);
            const auto pa = points[key.first], pb = points[key.second];
            boundary_area += winding[key] * (pa[0] * pb[1] - pa[1] * pb[0]);
        }
        const float cap_sign = boundary_area < 0 ? 1.F : -1.F;
        append(outer);
        for (std::size_t hole = 0; hole < loops.size(); ++hole)
            if (depth[hole] == depth[outer] + 1 &&
                inside(points[loops[hole][0]], loops[outer], points))
                append(hole);
        if (!valid)
            return false;
        const auto indices = mapbox::earcut<std::uint32_t>(polygon);
        if (cancelled(control))
            return false;
        report(control, "Restoring cap boundaries", 0.8F);
        if (indices.empty())
            return false;
        double expected = 0;
        for (std::size_t r = 0; r < polygon.size(); ++r) {
            double area = 0;
            for (std::size_t i = 0; i < polygon[r].size(); ++i) {
                const auto a = polygon[r][i];
                const auto b = polygon[r][(i + 1) % polygon[r].size()];
                area += a[0] * b[1] - a[1] * b[0];
            }
            expected += (r == 0 ? 1 : -1) * std::abs(area);
        }
        double actual = 0;
        std::vector<std::array<std::uint32_t, 3>> pending;
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            std::array<std::uint32_t, 3> t{
                ids[indices[i]], ids[indices[i + 1]], ids[indices[i + 2]]};
            actual +=
                std::abs(orient(points[t[0]], points[t[1]], points[t[2]]));
            pending.push_back(t);
        }
        if (std::abs(actual - expected) > std::max(eps * eps, expected * 1e-5))
            return false;
        issue = CapIssue::boundary;
        // The simplifier records each removed point on one boundary chain.
        // Restore those chains only; no scan or subdivision of interior edges.
        const auto &triangles = pending;
        const auto emit = [&](Vec3 a, Vec3 b, Vec3 c) {
            std::array<PreviewVertex, 3> corners;
            const std::array positions{a, b, c};
            for (std::size_t i = 0; i < 3; ++i) {
                const auto q = sub(positions[i], point);
                corners[i] = {positions[i], mul(normal, cap_sign),
                              static_cast<float>(dot(q, u)),
                              static_cast<float>(dot(q, v))};
            }
            triangle(split.kept, corners[0], corners[1], corners[2], 0, none,
                     &kept_plane, {true, true, true});
            for (auto &corner : corners)
                corner.normal = mul(normal, -cap_sign);
            triangle(split.moved, corners[0], corners[2], corners[1], 0, none,
                     &moved_plane, {true, true, true});
        };
        for (auto t : triangles) {
            if (cancelled(control))
                return false;
            if (orient(points[t[0]], points[t[1]], points[t[2]]) * cap_sign <
                0)
                std::swap(t[1], t[2]);
            std::size_t expanded = 0;
            std::vector<std::uint32_t> boundary;
            for (std::size_t e = 0; e < 3; ++e) {
                const auto a = t[e], b = t[(e + 1) % 3];
                boundary.push_back(a);
                const auto key = std::minmax(a, b);
                const auto found = chains.find(key);
                if (found == chains.end())
                    continue;
                ++expanded;
                const auto &chain = found->second;
                if (a == key.first)
                    boundary.insert(boundary.end(), chain.begin() + 1,
                                    chain.end() - 1);
                else
                    boundary.insert(boundary.end(), chain.rbegin() + 1,
                                    chain.rend() - 1);
            }
            if (expanded > 1) {
                const auto center =
                    mul(add(add(weld.points[t[0]], weld.points[t[1]]),
                            weld.points[t[2]]),
                        1.0 / 3.0);
                for (std::size_t i = 0; i < boundary.size(); ++i)
                    emit(center, weld.points[boundary[i]],
                         weld.points[boundary[(i + 1) % boundary.size()]]);
                continue;
            }
            std::vector<std::array<std::uint32_t, 3>> pieces{t};
            for (std::size_t edge = 0; edge < 3; ++edge) {
                const auto a = t[edge], b = t[(edge + 1) % 3];
                const auto key = std::minmax(a, b);
                const auto found = chains.find(key);
                if (found == chains.end())
                    continue;
                const auto &chain = found->second;
                bool divided = false;
                for (std::size_t piece = 0; piece < pieces.size() && !divided;
                     ++piece)
                    for (std::size_t e = 0; e < 3; ++e) {
                        const auto first = pieces[piece][e];
                        const auto second = pieces[piece][(e + 1) % 3];
                        if (first != a || second != b)
                            continue;
                        const auto opposite = pieces[piece][(e + 2) % 3];
                        pieces[piece] = pieces.back();
                        pieces.pop_back();
                        for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
                            const auto start =
                                a == key.first ? chain[i]
                                               : chain[chain.size() - 1 - i];
                            const auto end = a == key.first
                                                 ? chain[i + 1]
                                                 : chain[chain.size() - 2 - i];
                            pieces.push_back({opposite, start, end});
                        }
                        divided = true;
                        break;
                    }
                if (!divided)
                    return false;
            }
            for (auto piece : pieces)
                emit(weld.points[piece[0]], weld.points[piece[1]],
                     weld.points[piece[2]]);
        }
    }
    return true;
}
bool closed_cut(const EditableMesh &mesh, const std::vector<char> &on_plane,
                Vec3 point, double eps, const PlaneCutControl *control) {
    report(control, "Checking cap topology", 0.95F);
    Weld weld{eps, {}, {}, point};
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::pair<int, int>>
        edges;
    for (std::size_t f = 0; f < mesh.indices.size(); f += 3) {
        if (f % 12288 == 0 && cancelled(control))
            return false;
        for (std::size_t c = 0; c < 3; ++c) {
            const auto a = mesh.vertices[mesh.indices[f + c]].position;
            const auto b =
                mesh.vertices[mesh.indices[f + (c + 1) % 3]].position;
            if (!on_plane[mesh.indices[f + c]] ||
                !on_plane[mesh.indices[f + (c + 1) % 3]])
                continue;
            const auto ia = weld.index(a), ib = weld.index(b);
            if (ia == ib)
                continue;
            auto &count = edges[std::minmax(ia, ib)];
            ++count.first;
            count.second += ia < ib ? 1 : -1;
        }
    }
    for (const auto &[edge, count] : edges)
        if (count.first != 2 || count.second != 0) {
            return false;
        }
    return true;
}
} // namespace

std::optional<SplitMeshes> split_by_plane(const EditableMesh &mesh, Vec3 point,
                                          Vec3 normal, bool cap,
                                          std::string *error,
                                          const PlaneCutControl *control) {
    const auto fail = [&](const char *message) -> std::optional<SplitMeshes> {
        if (error)
            *error = message;
        return std::nullopt;
    };
    if (error)
        error->clear();
    if (cancelled(control))
        return fail("Cut cancelled; mesh unchanged");
    report(control, "Validating mesh", 0.F);
    if (!finite(point) || !finite(normal) || dot(normal, normal) < 1e-30 ||
        mesh.indices.empty() || mesh.indices.size() % 3 != 0)
        return fail("Invalid plane or mesh");
    normal = unit(normal);
    Vec3 low{}, high{};
    bool first = true;
    for (auto id : mesh.indices) {
        if (id >= mesh.vertices.size() || !finite(mesh.vertices[id].position))
            return fail("Invalid mesh vertices or indices");
        const auto p = mesh.vertices[id].position;
        if (first) {
            low = high = p;
            first = false;
        }
        low = {std::min(low.x, p.x), std::min(low.y, p.y),
               std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y),
                std::max(high.z, p.z)};
    }
    const double span = std::sqrt(dot(sub(high, low), sub(high, low)));
    if (!(span > 0))
        return fail("Mesh has no extent");
    const double eps = span * 1e-7;
    SplitMeshes result;
    std::vector<char> kept_plane, moved_plane;
    bool positive = false, negative = false;
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        if (f % 4096 == 0) {
            if (cancelled(control))
                return fail("Cut cancelled; mesh unchanged");
            report(control, "Clipping mesh",
                   0.05F + 0.45F * static_cast<float>(f) /
                               static_cast<float>(mesh.face_count()));
        }
        std::array<Corner, 3> corners;
        bool coplanar = true;
        for (std::size_t i = 0; i < 3; ++i) {
            auto vertex = mesh.vertices[mesh.indices[3 * f + i]];
            double d = dot(sub(vertex.position, point), normal);
            if (std::abs(d) <= eps) {
                vertex.position = sub(vertex.position, mul(normal, d));
                d = 0;
            }
            positive |= d > 0;
            negative |= d < 0;
            coplanar &= d == 0;
            corners[i] = {vertex, d};
        }
        const auto draw = f < mesh.face_draw.size() ? mesh.face_draw[f] : 0;
        const auto source = f < mesh.face_source.size()
                                ? mesh.face_source[f]
                                : static_cast<std::uint32_t>(f);
        if (coplanar) {
            const auto n =
                cross(sub(corners[1].v.position, corners[0].v.position),
                      sub(corners[2].v.position, corners[0].v.position));
            auto &out = dot(n, normal) > 0 ? result.kept : result.moved;
            triangle(out, corners[0].v, corners[1].v, corners[2].v, draw,
                     source, dot(n, normal) > 0 ? &kept_plane : &moved_plane,
                     {true, true, true});
        } else {
            clip(result.kept, kept_plane, corners, -1, draw, source);
            clip(result.moved, moved_plane, corners, 1, draw, source);
        }
    }
    if (!positive || !negative || result.kept.indices.empty() ||
        result.moved.indices.empty())
        return fail("Plane must cross the mesh");
    if (cap) {
        CapIssue issue{};
        if (!caps(result, kept_plane, moved_plane, point, normal, eps, control,
                  issue))
            return fail(cancelled(control) ? "Cut cancelled; mesh unchanged"
                                           : cap_message(issue));
        if (!closed_cut(result.kept, kept_plane, point, eps, control) ||
            !closed_cut(result.moved, moved_plane, point, eps, control))
            return fail(cancelled(control) ? "Cut cancelled; mesh unchanged"
                                           : cap_message(CapIssue::seam));
    }
    if (cancelled(control))
        return fail("Cut cancelled; mesh unchanged");
    report(control, "Cut ready", 1.F);
    return result;
}
} // namespace dcc
