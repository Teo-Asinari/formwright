#include "dcc/mesh_edit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

namespace dcc {
namespace {

constexpr std::uint32_t kNone = 0xFFFFFFFFU;

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 scale(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

float ray_triangle(Vec3 origin, Vec3 direction, Vec3 a, Vec3 b, Vec3 c,
                   float &u, float &v) {
    const Vec3 e1 = sub(b, a);
    const Vec3 e2 = sub(c, a);
    const Vec3 p = cross(direction, e2);
    const float det = dot(e1, p);
    if (std::abs(det) < 1.0e-20F)
        return std::numeric_limits<float>::infinity();
    const float inv = 1.0F / det;
    const Vec3 s = sub(origin, a);
    u = dot(s, p) * inv;
    if (u < 0.0F || u > 1.0F)
        return std::numeric_limits<float>::infinity();
    const Vec3 q = cross(s, e1);
    v = dot(direction, q) * inv;
    if (v < 0.0F || u + v > 1.0F)
        return std::numeric_limits<float>::infinity();
    const float t = dot(e2, q) * inv;
    return t >= 0.0F ? t : std::numeric_limits<float>::infinity();
}

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    if (a > b)
        std::swap(a, b);
    return (static_cast<std::uint64_t>(a) << 32U) | b;
}

void clear_active(MeshSelection &selection) {
    auto zero = [](std::vector<char> &flags) {
        std::fill(flags.begin(), flags.end(), '\0');
    };
    if (selection.mode == SelectMode::vertex)
        zero(selection.vertex);
    else if (selection.mode == SelectMode::edge)
        zero(selection.edge);
    else
        zero(selection.face);
}

bool face_edges_selected(const MeshSelection &selection, std::uint32_t face) {
    const std::uint32_t base = face * 3;
    if (base + 2 >= selection.face_edge.size())
        return false;
    for (int corner = 0; corner < 3; ++corner) {
        const auto edge =
            selection.face_edge[base + static_cast<std::uint32_t>(corner)];
        if (edge >= selection.edge.size() || selection.edge[edge] == 0)
            return false;
    }
    return true;
}

EditableMesh compact(const EditableMesh &mesh, const std::vector<char> &move) {
    EditableMesh out;
    std::vector<std::uint32_t> remap(mesh.vertices.size(), kNone);
    const auto faces = static_cast<std::uint32_t>(mesh.face_count());
    for (std::uint32_t face = 0; face < faces; ++face) {
        if (move[face] == 0)
            continue;
        for (int corner = 0; corner < 3; ++corner) {
            const auto corner_index = static_cast<std::uint32_t>(corner);
            const auto source = mesh.indices[face * 3 + corner_index];
            if (remap[source] != kNone)
                continue;
            remap[source] = static_cast<std::uint32_t>(out.vertices.size());
            out.vertices.push_back(mesh.vertices[source]);
        }
    }
    for (std::uint32_t face = 0; face < faces; ++face) {
        if (move[face] == 0)
            continue;
        for (int corner = 0; corner < 3; ++corner) {
            const auto corner_index = static_cast<std::uint32_t>(corner);
            const auto source = mesh.indices[face * 3 + corner_index];
            out.indices.push_back(remap[source]);
        }
        if (mesh.face_draw.size() == mesh.face_count())
            out.face_draw.push_back(mesh.face_draw[face]);
        if (mesh.face_source.size() == mesh.face_count())
            out.face_source.push_back(mesh.face_source[face]);
    }
    return out;
}

} // namespace

MeshSelection make_selection(const EditableMesh &mesh, SelectMode mode) {
    MeshSelection selection;
    selection.mode = mode;
    selection.vertex.assign(mesh.vertices.size(), 0);
    selection.face.assign(mesh.face_count(), 0);
    std::unordered_map<std::uint64_t, std::uint32_t> known;
    const auto faces = static_cast<std::uint32_t>(mesh.face_count());
    selection.face_edge.resize(static_cast<std::size_t>(faces) * 3, kNone);
    for (std::uint32_t face = 0; face < faces; ++face) {
        const std::uint32_t corner[3] = {mesh.indices[face * 3],
                                         mesh.indices[face * 3 + 1],
                                         mesh.indices[face * 3 + 2]};
        for (int edge = 0; edge < 3; ++edge) {
            const auto a = corner[edge];
            const auto b = corner[(edge + 1) % 3];
            const auto key = edge_key(a, b);
            const auto found = known.find(key);
            std::uint32_t id;
            if (found == known.end()) {
                id = static_cast<std::uint32_t>(selection.edge_a.size());
                known.emplace(key, id);
                selection.edge_a.push_back(std::min(a, b));
                selection.edge_b.push_back(std::max(a, b));
            } else {
                id = found->second;
            }
            selection.face_edge[face * 3 + static_cast<std::uint32_t>(edge)] =
                id;
        }
    }
    selection.edge.assign(selection.edge_a.size(), 0);
    return selection;
}

std::optional<MeshHit> pick_mesh_face(const EditableMesh &mesh, Vec3 origin,
                                      Vec3 direction) {
    if (dot(direction, direction) < 1.0e-12F)
        return std::nullopt;
    MeshHit best;
    best.t = std::numeric_limits<float>::infinity();
    const auto faces = static_cast<std::uint32_t>(mesh.face_count());
    for (std::uint32_t face = 0; face < faces; ++face) {
        const auto ia = mesh.indices[face * 3];
        const auto ib = mesh.indices[face * 3 + 1];
        const auto ic = mesh.indices[face * 3 + 2];
        float u = 0.F, v = 0.F;
        const float t = ray_triangle(
            origin, direction, mesh.vertices[ia].position,
            mesh.vertices[ib].position, mesh.vertices[ic].position, u, v);
        if (t < best.t) {
            best.t = t;
            best.face = face;
            best.u = u;
            best.v = v;
            best.point = add(origin, scale(direction, t));
        }
    }
    if (!std::isfinite(best.t))
        return std::nullopt;
    return best;
}

std::uint32_t hit_vertex(const EditableMesh &mesh, const MeshHit &hit) {
    const std::uint32_t ids[3] = {mesh.indices[hit.face * 3],
                                  mesh.indices[hit.face * 3 + 1],
                                  mesh.indices[hit.face * 3 + 2]};
    const float weight[3] = {1.0F - hit.u - hit.v, hit.u, hit.v};
    int best = 0;
    if (weight[1] > weight[best])
        best = 1;
    if (weight[2] > weight[best])
        best = 2;
    return ids[best];
}

std::uint32_t hit_edge(const MeshSelection &selection,
                       const EditableMesh &mesh, const MeshHit &hit) {
    const Vec3 corner[3] = {
        mesh.vertices[mesh.indices[hit.face * 3]].position,
        mesh.vertices[mesh.indices[hit.face * 3 + 1]].position,
        mesh.vertices[mesh.indices[hit.face * 3 + 2]].position};
    float best = std::numeric_limits<float>::infinity();
    std::uint32_t chosen = selection.face_edge[hit.face * 3];
    for (int edge = 0; edge < 3; ++edge) {
        const Vec3 a = corner[edge];
        const Vec3 b = corner[(edge + 1) % 3];
        const Vec3 ab = sub(b, a);
        const float denom = dot(ab, ab);
        const float t =
            denom > 1.0e-12F
                ? std::clamp(dot(sub(hit.point, a), ab) / denom, 0.F, 1.F)
                : 0.F;
        const Vec3 closest = add(a, scale(ab, t));
        const float dist =
            dot(sub(hit.point, closest), sub(hit.point, closest));
        if (dist < best) {
            best = dist;
            chosen = selection.face_edge[hit.face * 3 +
                                         static_cast<std::uint32_t>(edge)];
        }
    }
    return chosen;
}

void select_hit(const EditableMesh &mesh, MeshSelection &selection,
                const MeshHit &hit, SelectOp op) {
    if (op == SelectOp::replace)
        clear_active(selection);
    const char value = op == SelectOp::subtract ? 0 : 1;
    if (selection.mode == SelectMode::face) {
        if (hit.face < selection.face.size())
            selection.face[hit.face] = value;
    } else if (selection.mode == SelectMode::vertex) {
        const auto vertex = hit_vertex(mesh, hit);
        if (vertex < selection.vertex.size())
            selection.vertex[vertex] = value;
    } else {
        const auto edge = hit_edge(selection, mesh, hit);
        if (edge < selection.edge.size())
            selection.edge[edge] = value;
    }
}

void paint_select(const EditableMesh &mesh, MeshSelection &selection,
                  Vec3 center, float radius, bool subtract) {
    if (!(radius > 0.F) || !std::isfinite(radius))
        return;
    const float radius2 = radius * radius;
    const char value = subtract ? 0 : 1;
    if (selection.mode == SelectMode::vertex) {
        for (std::uint32_t v = 0; v < selection.vertex.size(); ++v) {
            const Vec3 delta = sub(mesh.vertices[v].position, center);
            if (dot(delta, delta) <= radius2)
                selection.vertex[v] = value;
        }
        return;
    }
    if (selection.mode == SelectMode::edge) {
        for (std::uint32_t e = 0; e < selection.edge.size(); ++e) {
            const Vec3 a = mesh.vertices[selection.edge_a[e]].position;
            const Vec3 b = mesh.vertices[selection.edge_b[e]].position;
            const Vec3 mid = scale(add(a, b), 0.5F);
            const Vec3 delta = sub(mid, center);
            if (dot(delta, delta) <= radius2)
                selection.edge[e] = value;
        }
        return;
    }
    const auto faces = static_cast<std::uint32_t>(mesh.face_count());
    for (std::uint32_t face = 0; face < faces; ++face) {
        Vec3 sum{};
        bool near = false;
        for (int corner = 0; corner < 3; ++corner) {
            const auto corner_index = static_cast<std::uint32_t>(corner);
            const Vec3 p =
                mesh.vertices[mesh.indices[face * 3 + corner_index]].position;
            sum = add(sum, p);
            const Vec3 delta = sub(p, center);
            if (dot(delta, delta) <= radius2)
                near = true;
        }
        const Vec3 centroid = scale(sum, 1.0F / 3.0F);
        const Vec3 delta = sub(centroid, center);
        if (near || dot(delta, delta) <= radius2)
            selection.face[face] = value;
    }
}

void select_all(MeshSelection &selection, bool on) {
    const char value = on ? 1 : 0;
    if (selection.mode == SelectMode::vertex)
        std::fill(selection.vertex.begin(), selection.vertex.end(), value);
    else if (selection.mode == SelectMode::edge)
        std::fill(selection.edge.begin(), selection.edge.end(), value);
    else
        std::fill(selection.face.begin(), selection.face.end(), value);
}

void invert_selection(MeshSelection &selection) {
    auto flip = [](std::vector<char> &flags) {
        for (char &flag : flags)
            flag = flag == 0 ? 1 : 0;
    };
    if (selection.mode == SelectMode::vertex)
        flip(selection.vertex);
    else if (selection.mode == SelectMode::edge)
        flip(selection.edge);
    else
        flip(selection.face);
}

void select_linked(const EditableMesh &mesh, MeshSelection &selection,
                   std::uint32_t seed_face, SelectOp op) {
    if (seed_face >= mesh.face_count())
        return;
    if (op == SelectOp::replace)
        clear_active(selection);
    const char value = op == SelectOp::subtract ? 0 : 1;
    std::vector<std::vector<std::uint32_t>> faces_at(mesh.vertices.size());
    const auto faces = static_cast<std::uint32_t>(mesh.face_count());
    for (std::uint32_t face = 0; face < faces; ++face)
        for (int corner = 0; corner < 3; ++corner)
            faces_at[mesh.indices[face * 3 +
                                  static_cast<std::uint32_t>(corner)]]
                .push_back(face);
    std::vector<char> seen(faces, 0);
    std::vector<std::uint32_t> stack{seed_face};
    seen[seed_face] = 1;
    while (!stack.empty()) {
        const auto face = stack.back();
        stack.pop_back();
        if (selection.mode == SelectMode::face)
            selection.face[face] = value;
        else if (selection.mode == SelectMode::vertex) {
            for (int corner = 0; corner < 3; ++corner) {
                const auto corner_index = static_cast<std::uint32_t>(corner);
                selection.vertex[mesh.indices[face * 3 + corner_index]] =
                    value;
            }
        } else {
            for (int corner = 0; corner < 3; ++corner) {
                const auto edge =
                    selection.face_edge[face * 3 +
                                        static_cast<std::uint32_t>(corner)];
                if (edge < selection.edge.size())
                    selection.edge[edge] = value;
            }
        }
        for (int corner = 0; corner < 3; ++corner) {
            const auto vertex =
                mesh.indices[face * 3 + static_cast<std::uint32_t>(corner)];
            for (const auto next : faces_at[vertex]) {
                if (seen[next] != 0)
                    continue;
                seen[next] = 1;
                stack.push_back(next);
            }
        }
    }
}

std::optional<SplitMeshes> split_selected(const EditableMesh &mesh,
                                          const MeshSelection &selection) {
    const auto faces = static_cast<std::uint32_t>(mesh.face_count());
    if (faces == 0)
        return std::nullopt;
    std::vector<char> move(faces, 0);
    std::uint32_t moved = 0;
    for (std::uint32_t face = 0; face < faces; ++face) {
        bool takes = false;
        if (selection.mode == SelectMode::face) {
            takes = face < selection.face.size() && selection.face[face] != 0;
        } else if (selection.mode == SelectMode::vertex) {
            takes = true;
            for (int corner = 0; corner < 3; ++corner) {
                const auto vertex =
                    mesh.indices[face * 3 +
                                 static_cast<std::uint32_t>(corner)];
                if (vertex >= selection.vertex.size() ||
                    selection.vertex[vertex] == 0)
                    takes = false;
            }
        } else {
            takes = face_edges_selected(selection, face);
        }
        if (!takes)
            continue;
        move[face] = 1;
        ++moved;
    }
    if (moved == 0 || moved == faces)
        return std::nullopt;
    std::vector<char> keep(faces, 0);
    for (std::uint32_t face = 0; face < faces; ++face)
        keep[face] = move[face] == 0 ? 1 : 0;
    SplitMeshes result;
    result.kept = compact(mesh, keep);
    result.moved = compact(mesh, move);
    if (result.kept.indices.empty() || result.moved.indices.empty())
        return std::nullopt;
    return result;
}

} // namespace dcc
