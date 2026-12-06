#pragma once
// Component selection on one triangle mesh, and splitting that selection
// into its own mesh. Positions are in the mesh's local space. The viewport
// transforms rays and the brush into that space before calling in.

#include "dcc/preview_io.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dcc {

enum class SelectMode : std::uint8_t { vertex, edge, face };

enum class SelectOp : std::uint8_t { replace, add, subtract };

struct EditableMesh {
    std::vector<PreviewVertex> vertices;
    std::vector<std::uint32_t> indices;
    // Original draw slot and triangle for preserving materials and regions.
    std::vector<std::uint32_t> face_draw;
    std::vector<std::uint32_t> face_source;
    [[nodiscard]] std::size_t face_count() const noexcept {
        return indices.size() / 3;
    }
};

struct MeshHit {
    std::uint32_t face{};
    float t{};
    float u{};
    float v{};
    Vec3 point{};
};

// Edges are unique undirected pairs. `face_edge` holds three edge ids per
// face, in corner order (0,1), (1,2), (2,0).
struct MeshSelection {
    SelectMode mode{SelectMode::face};
    std::vector<char> vertex;
    std::vector<char> face;
    std::vector<char> edge;
    std::vector<std::uint32_t> edge_a;
    std::vector<std::uint32_t> edge_b;
    std::vector<std::uint32_t> face_edge;
};

struct SplitMeshes {
    EditableMesh kept;
    EditableMesh moved;
};

[[nodiscard]] MeshSelection make_selection(const EditableMesh &mesh,
                                           SelectMode mode);

[[nodiscard]] std::optional<MeshHit>
pick_mesh_face(const EditableMesh &mesh, Vec3 origin, Vec3 direction);

[[nodiscard]] std::uint32_t hit_vertex(const EditableMesh &mesh,
                                       const MeshHit &hit);
[[nodiscard]] std::uint32_t hit_edge(const MeshSelection &selection,
                                     const EditableMesh &mesh,
                                     const MeshHit &hit);

void select_hit(const EditableMesh &mesh, MeshSelection &selection,
                const MeshHit &hit, SelectOp op);

// Marks every component of the active mode within `radius` of `center`.
// Add and subtract do not clear the rest of the selection.
void paint_select(const EditableMesh &mesh, MeshSelection &selection,
                  Vec3 center, float radius, bool subtract);

void select_all(MeshSelection &selection, bool on);
void invert_selection(MeshSelection &selection);

// The connected shell touching `seed_face`, across shared vertices.
void select_linked(const EditableMesh &mesh, MeshSelection &selection,
                   std::uint32_t seed_face, SelectOp op);

// A face moves when it is selected, or when every vertex or every edge of
// it is selected. Boundary vertices are copied so the piece left behind
// keeps its shape. Empty when the selection is all or nothing.
[[nodiscard]] std::optional<SplitMeshes>
split_selected(const EditableMesh &mesh, const MeshSelection &selection);

struct PlaneCutControl {
    const std::atomic<bool> *cancel{};
    std::function<void(const char *, float)> progress;
};

// Negative half stays; positive half becomes the new object. No mutation on
// failure. Capping rejects open or branched cut contours.
[[nodiscard]] std::optional<SplitMeshes>
split_by_plane(const EditableMesh &mesh, Vec3 point, Vec3 normal,
               bool cap = true, std::string *error = nullptr,
               const PlaneCutControl *control = nullptr);

} // namespace dcc
