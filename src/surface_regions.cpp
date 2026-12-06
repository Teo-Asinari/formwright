// Surface regions: partial visibility and face sets, and the Face Sets
// brush.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace dcc {
namespace {

Vec3 centroid(const SurfaceMesh &mesh, std::uint32_t t) {
    const auto v = mesh.triangle(t);
    const Vec3 a = mesh.position(v[0]), b = mesh.position(v[1]),
               c = mesh.position(v[2]);
    return {(a.x + b.x + c.x) / 3.F, (a.y + b.y + c.y) / 3.F,
            (a.z + b.z + c.z) / 3.F};
}

float distance(Vec3 a, Vec3 b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

bool inside(SurfaceSculptSession::MaskGesturePoint p,
            std::span<const SurfaceSculptSession::MaskGesturePoint> polygon) {
    bool in = false;
    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size();
         j = i++) {
        const auto a = polygon[j];
        const auto b = polygon[i];
        if ((a.v > p.v) != (b.v > p.v) &&
            p.u < (b.u - a.u) * (p.v - a.v) / (b.v - a.v) + a.u)
            in = !in;
    }
    return in;
}

void check_polygon(
    std::span<const SurfaceSculptSession::MaskGesturePoint> polygon) {
    for (const auto point : polygon)
        if (!std::isfinite(point.u) || !std::isfinite(point.v))
            throw std::invalid_argument("invalid gesture point");
}

} // namespace

bool SurfaceSculptSession::hidden_near(Vec3 center, float radius) const {
    if (mesh_.hidden_count() == 0)
        return false;
    std::vector<std::uint32_t> ids;
    mesh_.vertices_in_sphere(center, radius, ids);
    return std::any_of(ids.begin(), ids.end(), [&](std::uint32_t v) {
        return mesh_.touches_hidden(v);
    });
}

bool SurfaceSculptSession::hide_triangles(std::vector<std::uint32_t> triangles,
                                          bool hidden) {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    std::erase_if(triangles, [&](std::uint32_t t) {
        return mesh_.triangle_hidden(t) == hidden;
    });
    if (triangles.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_hidden(triangles, hidden);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::hide_gesture(
    const SculptScreenProjection &screen,
    std::span<const MaskGesturePoint> polygon, bool show) {
    if (polygon.size() < 3)
        return false;
    check_polygon(polygon);
    std::vector<std::uint32_t> triangles;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t))
            continue;
        float u{}, v{};
        if (screen.project(centroid(mesh_, t), u, v) &&
            inside({u, v}, polygon))
            triangles.push_back(t);
    }
    return hide_triangles(std::move(triangles), !show);
}

bool SurfaceSculptSession::clear_hand() {
    if (open_ || pose_transform_open_ || filter_open_ ||
        mesh_.hand_count() == 0)
        return false;
    std::vector<std::uint32_t> triangles;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t)
        if (mesh_.triangle_alive(t) && mesh_.triangle_hand(t))
            triangles.push_back(t);
    mesh_.begin_edit();
    mesh_.set_hand(triangles, false);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::show_all() {
    std::vector<std::uint32_t> triangles;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t)
        if (mesh_.triangle_alive(t) && mesh_.triangle_hidden(t))
            triangles.push_back(t);
    return hide_triangles(std::move(triangles), false);
}

bool SurfaceSculptSession::invert_visibility() {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    std::vector<std::uint32_t> shown, hidden;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t))
            continue;
        (mesh_.triangle_hidden(t) ? hidden : shown).push_back(t);
    }
    // Hiding everything would leave nothing to sculpt or to click on.
    if (shown.empty() || hidden.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_hidden(shown, true);
    mesh_.set_hidden(hidden, false);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::isolate_face_set(std::uint32_t id) {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    std::vector<std::uint32_t> hide, show;
    bool found = false;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t))
            continue;
        const bool member = mesh_.face_set(t) == id;
        found |= member;
        if (member && mesh_.triangle_hidden(t))
            show.push_back(t);
        else if (!member && !mesh_.triangle_hidden(t))
            hide.push_back(t);
    }
    if (!found || (hide.empty() && show.empty()))
        return false;
    mesh_.begin_edit();
    mesh_.set_hidden(hide, true);
    mesh_.set_hidden(show, false);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::hide_face_set(std::uint32_t id) {
    std::vector<std::uint32_t> triangles;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t)
        if (mesh_.triangle_alive(t) && mesh_.face_set(t) == id)
            triangles.push_back(t);
    return hide_triangles(std::move(triangles), true);
}

bool SurfaceSculptSession::face_set_gesture(
    const SculptScreenProjection &screen,
    std::span<const MaskGesturePoint> polygon) {
    if (open_ || pose_transform_open_ || filter_open_ || polygon.size() < 3)
        return false;
    check_polygon(polygon);
    std::vector<std::uint32_t> triangles;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t) || mesh_.triangle_hidden(t))
            continue;
        float u{}, v{};
        if (screen.project(centroid(mesh_, t), u, v) &&
            inside({u, v}, polygon))
            triangles.push_back(t);
    }
    if (triangles.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_face_sets(triangles, next_face_set());
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::project_gesture(
    const SculptScreenProjection &screen,
    std::span<const MaskGesturePoint> polygon, Vec3 plane_point,
    Vec3 plane_normal) {
    if (open_ || pose_transform_open_ || filter_open_ || polygon.size() < 3)
        return false;
    check_polygon(polygon);
    const float length =
        std::hypot(plane_normal.x, plane_normal.y, plane_normal.z);
    if (!(length > 0.F) || !std::isfinite(length))
        return false;
    const Vec3 n{plane_normal.x / length, plane_normal.y / length,
                 plane_normal.z / length};
    std::vector<std::uint32_t> ids;
    std::vector<Vec3> next;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v) || mesh_.vertex_hidden(v))
            continue;
        const Vec3 p = mesh_.position(v);
        const float height = (p.x - plane_point.x) * n.x +
                             (p.y - plane_point.y) * n.y +
                             (p.z - plane_point.z) * n.z;
        const float free = 1.F - std::clamp(mesh_.mask(v), 0.F, 1.F);
        if (!(height > 0.F) || !(free > 0.F))
            continue;
        float u{}, w{};
        if (!screen.project(p, u, w) || !inside({u, w}, polygon))
            continue;
        const float drop = height * free;
        ids.push_back(v);
        next.push_back({p.x - n.x * drop, p.y - n.y * drop, p.z - n.z * drop});
    }
    if (ids.empty())
        return false;
    mesh_.begin_edit();
    guard_moves(ids, next);
    mesh_.move_vertices(ids, next);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::mask_face_set(std::uint32_t id, bool erase) {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    const float target = erase ? 0.F : 1.F;
    std::vector<std::uint32_t> ids;
    std::vector<float> values;
    std::vector<std::uint32_t> around;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v) || mesh_.mask(v) == target ||
            mesh_.vertex_hidden(v))
            continue;
        mesh_.triangles_around(v, around);
        if (std::any_of(around.begin(), around.end(), [&](std::uint32_t t) {
                return mesh_.face_set(t) == id;
            })) {
            ids.push_back(v);
            values.push_back(target);
        }
    }
    if (ids.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_masks(ids, values);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

namespace {

// The triangle across each edge of t, or npos.
std::array<std::uint32_t, 3> neighbours(const SurfaceMesh &mesh,
                                        std::uint32_t t) {
    std::array<std::uint32_t, 3> out{};
    for (std::uint32_t k = 0; k < 3; ++k) {
        const auto o = mesh.opposite(3 * t + k);
        out[k] = o == SurfaceMesh::npos ? SurfaceMesh::npos : o / 3;
    }
    return out;
}

} // namespace

bool SurfaceSculptSession::grow_face_set(std::uint32_t id) {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    std::vector<std::uint32_t> ring;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t) || mesh_.face_set(t) == id ||
            mesh_.triangle_hidden(t))
            continue;
        for (const auto n : neighbours(mesh_, t))
            if (n != SurfaceMesh::npos && mesh_.face_set(n) == id) {
                ring.push_back(t);
                break;
            }
    }
    if (ring.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_face_sets(ring, id);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::shrink_face_set(std::uint32_t id) {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    // Each edge triangle goes to the first other set across one of its
    // edges; the ring is found first so the shrink is one step, not a run.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> moves;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t) || mesh_.face_set(t) != id ||
            mesh_.triangle_hidden(t))
            continue;
        for (const auto n : neighbours(mesh_, t))
            if (n != SurfaceMesh::npos && mesh_.face_set(n) != id) {
                moves.emplace_back(t, mesh_.face_set(n));
                break;
            }
    }
    if (moves.empty())
        return false;
    // One write per destination set, not per triangle.
    std::sort(moves.begin(), moves.end(), [](const auto &x, const auto &y) {
        return x.second != y.second ? x.second < y.second : x.first < y.first;
    });
    mesh_.begin_edit();
    std::vector<std::uint32_t> group;
    for (std::size_t i = 0; i < moves.size(); ++i) {
        group.push_back(moves[i].first);
        if (i + 1 == moves.size() || moves[i + 1].second != moves[i].second) {
            mesh_.set_face_sets(group, moves[i].second);
            group.clear();
        }
    }
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::face_set_from_mask() {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    std::vector<std::uint32_t> triangles;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t) {
        if (!mesh_.triangle_alive(t) || mesh_.triangle_hidden(t))
            continue;
        const auto v = mesh_.triangle(t);
        if (mesh_.mask(v[0]) > 0.5F && mesh_.mask(v[1]) > 0.5F &&
            mesh_.mask(v[2]) > 0.5F)
            triangles.push_back(t);
    }
    if (triangles.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_face_sets(triangles, next_face_set());
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::face_sets_from_parts() {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    // Flood each part across shared edges, numbering parts in the order
    // their lowest triangle comes.
    const auto capacity = mesh_.triangle_capacity();
    std::vector<std::uint32_t> part(capacity, 0);
    std::vector<std::vector<std::uint32_t>> parts;
    std::vector<std::uint32_t> queue;
    for (std::uint32_t seed = 0; seed < static_cast<std::uint32_t>(capacity);
         ++seed) {
        if (!mesh_.triangle_alive(seed) || part[seed] != 0U)
            continue;
        parts.emplace_back();
        const auto number = static_cast<std::uint32_t>(parts.size());
        queue.assign(1, seed);
        part[seed] = number;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const auto t = queue[head];
            parts.back().push_back(t);
            for (const auto n : neighbours(mesh_, t))
                if (n != SurfaceMesh::npos && part[n] == 0U) {
                    part[n] = number;
                    queue.push_back(n);
                }
        }
    }
    if (parts.size() < 2)
        return false;
    mesh_.begin_edit();
    const std::uint32_t first = next_face_set();
    for (std::size_t i = 0; i < parts.size(); ++i)
        mesh_.set_face_sets(
            parts[i],
            std::min<std::uint32_t>(first + static_cast<std::uint32_t>(i),
                                    kSurfaceFaceSetMax));
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

std::uint32_t SurfaceSculptSession::next_face_set() const {
    std::uint32_t most = 0;
    for (std::uint32_t t = 0;
         t < static_cast<std::uint32_t>(mesh_.triangle_capacity()); ++t)
        if (mesh_.triangle_alive(t))
            most = std::max(most, mesh_.face_set(t));
    return std::min(most + 1, kSurfaceFaceSetMax);
}

std::uint32_t SurfaceSculptSession::face_set_near(Vec3 point,
                                                  float radius) const {
    std::vector<std::uint32_t> ids, around;
    mesh_.vertices_in_sphere(point, radius, ids);
    float best = std::numeric_limits<float>::infinity();
    std::uint32_t best_triangle = SurfaceMesh::npos;
    for (const auto v : ids) {
        mesh_.triangles_around(v, around);
        for (const auto t : around) {
            if (mesh_.triangle_hidden(t))
                continue;
            const float d = distance(centroid(mesh_, t), point);
            if (d < best || (d == best && t < best_triangle)) {
                best = d;
                best_triangle = t;
            }
        }
    }
    return best_triangle == SurfaceMesh::npos ? 0U
                                              : mesh_.face_set(best_triangle);
}

// The Face Sets brush: every visible triangle whose centre the dab covers,
// where the auto-masks leave a corner free, takes the stroke's face set.
void SurfaceSculptSession::paint_face_set(DabFrame &dab) {
    const auto &b = dab.brush;
    std::vector<std::uint32_t> triangles, around;
    for (const auto v : dab.ids) {
        if (!(auto_mask_factor(v, b) > 0.F))
            continue;
        mesh_.triangles_around(v, around);
        for (const auto t : around)
            if (!mesh_.triangle_hidden(t) &&
                mesh_.face_set(t) != paint_face_set_ &&
                distance(centroid(mesh_, t), dab.center) <= dab.radius)
                triangles.push_back(t);
    }
    std::sort(triangles.begin(), triangles.end());
    triangles.erase(std::unique(triangles.begin(), triangles.end()),
                    triangles.end());
    last_effect_ = {triangles.size(), 0.F, {}};
    if (triangles.empty())
        return;
    mesh_.set_face_sets(triangles, paint_face_set_);
    ++revision_;
}

} // namespace dcc
