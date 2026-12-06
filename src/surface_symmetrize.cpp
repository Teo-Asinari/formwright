// Symmetrize: one half of a mesh mirrored over the other, cut where it
// crosses the plane so the halves meet exactly.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>

namespace dcc {
namespace {

float &coordinate(Vec3 &p, int axis) {
    return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
}

} // namespace

std::optional<Mesh> symmetrized_mesh(const Mesh &mesh, int axis,
                                     bool from_positive) {
    if (axis < 0 || axis > 2 || mesh.vertices.empty())
        return std::nullopt;
    const float side = from_positive ? 1.F : -1.F;
    // Points this close to the plane are on it: snapping them exactly
    // there means they weld with their mirror rather than leaving a
    // sliver of a gap.
    Vec3 lo = mesh.vertices.front().position, hi = lo;
    for (const auto &v : mesh.vertices) {
        lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y),
              std::min(lo.z, v.position.z)};
        hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y),
              std::max(hi.z, v.position.z)};
    }
    const float snap =
        1e-5F * std::hypot(hi.x - lo.x, hi.y - lo.y, hi.z - lo.z);
    std::vector<Vec3> points;
    points.reserve(mesh.vertices.size());
    std::vector<float> distance;
    distance.reserve(mesh.vertices.size());
    for (const auto &v : mesh.vertices) {
        Vec3 p = v.position;
        if (std::abs(coordinate(p, axis)) <= snap)
            coordinate(p, axis) = 0.F;
        distance.push_back(side * coordinate(p, axis));
        points.push_back(p);
    }

    // The kept half, with the triangles that cross the plane clipped to it.
    // A crossing edge's cut point is made once, from its two ends in index
    // order, so the two triangles on that edge share it.
    std::vector<Vec3> kept;
    std::vector<std::int64_t> kept_of(points.size(), -1);
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> cut;
    std::vector<std::uint32_t> triangles;
    const auto keep_vertex = [&](std::uint32_t v) {
        if (kept_of[v] < 0) {
            kept_of[v] = static_cast<std::int64_t>(kept.size());
            kept.push_back(points[v]);
        }
        return static_cast<std::uint32_t>(kept_of[v]);
    };
    const auto cut_vertex = [&](std::uint32_t a, std::uint32_t b) {
        const auto key = std::minmax(a, b);
        const auto found = cut.find(key);
        if (found != cut.end())
            return found->second;
        const Vec3 p = points[key.first], q = points[key.second];
        const float t =
            distance[key.first] / (distance[key.first] - distance[key.second]);
        Vec3 at{p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t,
                p.z + (q.z - p.z) * t};
        coordinate(at, axis) = 0.F;
        const auto index = static_cast<std::uint32_t>(kept.size());
        kept.push_back(at);
        cut.emplace(key, index);
        return index;
    };
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const std::uint32_t corner[3]{mesh.indices[i], mesh.indices[i + 1],
                                      mesh.indices[i + 2]};
        // Clip to distance >= 0 (Sutherland-Hodgman against one plane).
        std::vector<std::uint32_t> polygon;
        for (int k = 0; k < 3; ++k) {
            const auto a = corner[k];
            const auto b = corner[(k + 1) % 3];
            const float da = distance[a], db = distance[b];
            if (da >= 0.F)
                polygon.push_back(keep_vertex(a));
            if ((da > 0.F && db < 0.F) || (da < 0.F && db > 0.F))
                polygon.push_back(cut_vertex(a, b));
        }
        if (polygon.size() < 3)
            continue;
        // A triangle lying in the plane itself is its own mirror; keeping
        // it would double it.
        bool all_on_plane = true;
        for (const auto v : polygon)
            all_on_plane &= coordinate(kept[v], axis) == 0.F;
        if (all_on_plane)
            continue;
        for (std::size_t k = 1; k + 1 < polygon.size(); ++k)
            triangles.insert(triangles.end(),
                             {polygon[0], polygon[k], polygon[k + 1]});
    }
    if (triangles.empty())
        return std::nullopt;

    // The mirror: every kept vertex off the plane gets a twin, and every
    // triangle a twin wound the other way so it still faces out.
    Mesh out{mesh.id, mesh.name};
    out.vertices.reserve(kept.size() * 2);
    for (const auto p : kept)
        out.vertices.push_back({p, {}});
    std::vector<std::uint32_t> twin(kept.size());
    for (std::size_t v = 0; v < kept.size(); ++v) {
        Vec3 p = kept[v];
        if (coordinate(p, axis) == 0.F) {
            twin[v] = static_cast<std::uint32_t>(v);
            continue;
        }
        coordinate(p, axis) = -coordinate(p, axis);
        twin[v] = static_cast<std::uint32_t>(out.vertices.size());
        out.vertices.push_back({p, {}});
    }
    out.indices = triangles;
    for (std::size_t i = 0; i < triangles.size(); i += 3)
        out.indices.insert(out.indices.end(),
                           {twin[triangles[i]], twin[triangles[i + 2]],
                            twin[triangles[i + 1]]});
    return out;
}

bool SurfaceSculptSession::flood_fill_detail(float edge_length,
                                             std::size_t max_passes) {
    if (open_ || pose_transform_open_ || filter_open_ ||
        mesh_.hidden_count() > 0 || !(edge_length > 0.F) ||
        !std::isfinite(edge_length))
        return false;
    const auto box = mesh_.bounds();
    if (!box)
        return false;
    const Vec3 centre{(box->first.x + box->second.x) * 0.5F,
                      (box->first.y + box->second.y) * 0.5F,
                      (box->first.z + box->second.z) * 0.5F};
    // A sphere past every corner, so the whole surface is the brush.
    const float reach =
        std::hypot(box->second.x - box->first.x, box->second.y - box->first.y,
                   box->second.z - box->first.z);
    mesh_.begin_edit();
    RefineStats total;
    for (std::size_t pass = 0; pass < max_passes; ++pass) {
        const auto stats =
            mesh_.refine(centre, reach, edge_length,
                         RefineMode::split_and_collapse, 1U << 20U);
        total.splits += stats.splits;
        total.collapses += stats.collapses;
        total.flips += stats.flips;
        total.repaired += stats.repaired;
        if (stats.total() == 0)
            break;
    }
    clear_pose_after_topology(total);
    auto edit = mesh_.end_edit();
    last_effect_ = {0, 0.F, total};
    if (edit.empty())
        return false;
    push_record(std::move(edit));
    ++revision_;
    return true;
}

bool SurfaceSculptSession::symmetrize(int axis, bool from_positive,
                                      const SymmetryFrame &frame) {
    if (open_ || pose_transform_open_ || filter_open_ || !journal_.empty())
        return false;
    // Cut and mirrored in the frame's coordinates, then put back.
    auto local = mesh();
    for (auto &v : local.vertices) {
        v.position = frame.local_point(v.position);
        v.normal = frame.local_vector(v.normal);
    }
    auto mirrored = symmetrized_mesh(local, axis, from_positive);
    if (!mirrored)
        return false;
    for (auto &v : mirrored->vertices) {
        v.position = frame.world_point(v.position);
        v.normal = frame.world_vector(v.normal);
    }
    auto next = SurfaceMesh::from_mesh(*mirrored);
    // The mask comes across from wherever each new vertex stands on the old
    // surface; about two edges' reach finds it on both halves.
    float edge = 0.F;
    if (const auto box = mesh_.bounds())
        edge = std::hypot(box->second.x - box->first.x,
                          box->second.y - box->first.y,
                          box->second.z - box->first.z) /
               std::sqrt(static_cast<float>(
                   std::max<std::size_t>(mesh_.vertex_count(), 1)));
    return replace_mesh(std::move(next), &mesh_, 4.F * edge);
}

} // namespace dcc
