#pragma once
// A triangle mesh built to be sculpted with dynamic topology.
//
// Connectivity is a corner table: corner c belongs to triangle c / 3, names
// one vertex, and knows the corner facing it across the opposite edge. Split,
// collapse and flip are a handful of index writes each, every one of them goes
// through a recorder that keeps the state it overwrote, and nothing is ever
// reallocated in the middle of a stroke that a caller could be holding.
//
// Triangles are grouped into spatial leaves of a few thousand. A leaf is both
// the unit of the spatial tree -- raycasts and brush queries visit only the
// leaves whose boxes they touch -- and the unit of GPU upload: an edit marks
// the leaves it touched, and only those are rebuilt and re-sent.
#include "dcc/core.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dcc {

struct SurfaceVertex {
    Vec3 position{};
    Vec3 normal{};
    float mask{};
    float pose_weight{};
    // The face set of one of the vertex's triangles, for tinting; 0 is none.
    // kSurfaceHandTint is set when that triangle is the hand's.
    std::uint32_t face_set{};
};
inline constexpr std::uint32_t kSurfaceHandTint = 0x80000000U;
// One leaf's triangles as a self-contained draw: vertices shared with a
// neighbouring leaf are duplicated with identical bits, so leaves meet
// seamlessly.
struct SurfaceMeshChunk {
    std::vector<SurfaceVertex> vertices;
    std::vector<std::uint32_t> indices;
    [[nodiscard]] bool empty() const noexcept { return indices.empty(); }
};
// Leaves whose geometry changed since the last report. `rebuilt` means every
// buffer the caller holds is stale; `ids` then lists every live leaf.
struct SurfaceChunkChanges {
    bool rebuilt{};
    std::vector<std::uint32_t> ids;
};

struct SurfaceHit {
    Vec3 point{};
    Vec3 normal{}; // interpolated vertex normal, unit length
    std::uint32_t triangle{};
    float distance{};
};

// Triangles smaller than this in any angle are slivers: dynamic topology never
// makes one and repairs the ones a brush's displacement leaves in its region.
inline constexpr float kSurfaceMinAngleDeg = 12.0F;
// A leaf is split in two once it holds more than this many triangles.
inline constexpr std::size_t kSurfaceLeafMax = 4096;

// What `quality()` measures. A mesh is sound when it is manifold -- every edge
// shared by at most two consistently oriented triangles, every vertex a single
// fan -- has no degenerate triangles, and no triangle folds back over its
// neighbours.
struct SurfaceQuality {
    std::size_t vertices{}, triangles{};
    std::size_t boundary_edges{};
    std::size_t non_manifold_edges{};
    std::size_t non_manifold_vertices{};
    std::size_t degenerate{};
    std::size_t folded{};
    std::size_t
        below_floor{}; // triangles with an angle under kSurfaceMinAngleDeg
    float min_angle_deg{180.0F};
    [[nodiscard]] bool manifold() const noexcept {
        return non_manifold_edges == 0 && non_manifold_vertices == 0 &&
               degenerate == 0;
    }
};

// The exact state of one triangle or vertex, for undo and the journal.
struct SurfaceTriangleState {
    std::uint32_t id{};
    std::array<std::uint32_t, 3> v{};
    std::array<std::uint32_t, 3> o{};
    std::uint32_t leaf{};
    bool alive{};
    bool hidden{};
    std::uint32_t face_set{};
    bool hand{};
};
// Face set ids fit in 29 bits: the journal packs them beside three flags.
inline constexpr std::uint32_t kSurfaceFaceSetMax = 0x1FFFFFFFU;

// A mesh's face sets, hidden triangles and the hand's triangles outside a
// sculpt session, one entry per triangle of the Mesh they go with, in its
// index order. Any may be empty, meaning none.
struct SurfaceRegions {
    std::vector<std::uint32_t> face_sets;
    std::vector<std::uint8_t> hidden;
    std::vector<std::uint8_t> hand;
    [[nodiscard]] bool empty() const noexcept {
        return face_sets.empty() && hidden.empty() && hand.empty();
    }
    bool operator==(const SurfaceRegions &) const = default;
};
struct SurfaceVertexState {
    std::uint32_t id{};
    Vec3 position{};
    float mask{};
    std::uint32_t corner{};
    bool alive{};
};
// Everything one edit changed: each triangle and vertex it touched, as it was
// before the first write and as it was left. Undo writes the first half back,
// redo the second; neither re-runs any operation.
struct SurfaceEdit {
    std::vector<SurfaceTriangleState> tri_before, tri_after;
    std::vector<SurfaceVertexState> vert_before, vert_after;
    [[nodiscard]] bool empty() const noexcept {
        return tri_before.empty() && vert_before.empty();
    }
    [[nodiscard]] std::size_t bytes() const noexcept {
        return (tri_before.size() + tri_after.size()) *
                   sizeof(SurfaceTriangleState) +
               (vert_before.size() + vert_after.size()) *
                   sizeof(SurfaceVertexState);
    }
};

enum class RefineMode : std::uint8_t {
    split_and_collapse,
    split_only,
    collapse_only
};
struct RefineStats {
    std::size_t splits{}, collapses{}, flips{}, repaired{};
    [[nodiscard]] std::size_t total() const noexcept {
        return splits + collapses + flips;
    }
};

class SurfaceMesh {
  public:
    static constexpr std::uint32_t npos = 0xFFFFFFFFU;
    SurfaceMesh() = default;
    // Welds vertices at identical positions, drops degenerate and duplicate
    // triangles, and repairs what is left into a manifold: an edge that is not
    // used exactly once in each direction -- three or more triangles, or two
    // that disagree on orientation -- is cut open, and a vertex whose
    // triangles form several fans is split into one vertex per fan.
    // Deterministic for a given input.
    // With `regions`, each input triangle kept brings its face set and
    // hidden flag; entries past the end of either list read as none.
    static SurfaceMesh from_mesh(const Mesh &mesh,
                                 const SurfaceRegions *regions = nullptr);
    // Live vertices and triangles, compacted in id order, with vertex normals.
    [[nodiscard]] Mesh to_mesh(MeshId id, std::string name) const;
    // The face sets and hidden flags of to_mesh()'s triangles, in its order;
    // empty lists when there are none of either.
    [[nodiscard]] SurfaceRegions regions() const;

    [[nodiscard]] std::size_t vertex_count() const noexcept {
        return live_verts_;
    }
    [[nodiscard]] std::size_t triangle_count() const noexcept {
        return live_tris_;
    }
    [[nodiscard]] std::size_t vertex_capacity() const noexcept {
        return pos_.size();
    }
    [[nodiscard]] std::size_t triangle_capacity() const noexcept {
        return talive_.size();
    }
    [[nodiscard]] bool vertex_alive(std::uint32_t v) const noexcept {
        return v < valive_.size() && valive_[v] != 0;
    }
    [[nodiscard]] bool triangle_alive(std::uint32_t t) const noexcept {
        return t < talive_.size() && talive_[t] != 0;
    }
    [[nodiscard]] Vec3 position(std::uint32_t v) const noexcept {
        return pos_[v];
    }
    // Where v stood when the open edit began; its position when no edit is
    // open.
    [[nodiscard]] Vec3 original_position(std::uint32_t v) const noexcept;
    [[nodiscard]] Vec3 normal(std::uint32_t v) const noexcept {
        return nrm_[v];
    }
    [[nodiscard]] float mask(std::uint32_t v) const noexcept {
        return mask_[v];
    }
    [[nodiscard]] float pose_weight(std::uint32_t v) const noexcept {
        return pose_weight_[v];
    }
    // Hidden triangles are left out of drawing and raycasts, and a vertex
    // all of whose triangles are hidden is left out of every brush, as
    // Blender's partial visibility does.
    [[nodiscard]] bool triangle_hidden(std::uint32_t t) const noexcept {
        return thidden_[t] != 0U;
    }
    [[nodiscard]] bool vertex_hidden(std::uint32_t v) const;
    // Whether any triangle around v is hidden: the edge of a hidden region.
    [[nodiscard]] bool touches_hidden(std::uint32_t v) const;
    [[nodiscard]] std::size_t hidden_count() const noexcept {
        return hidden_tris_;
    }
    // A triangle's face set: a region id that survives dynamic topology, as
    // Blender's face sets do. 0 is none.
    [[nodiscard]] std::uint32_t face_set(std::uint32_t t) const noexcept {
        return tface_[t];
    }
    // The hand's triangles: what the user sculpted by hand, which the agent's
    // strokes leave alone (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4). A region
    // like a face set: recorded, inherited by split halves, kept in
    // regions().
    [[nodiscard]] bool triangle_hand(std::uint32_t t) const noexcept {
        return thand_[t] != 0U;
    }
    [[nodiscard]] std::size_t hand_count() const noexcept {
        return hand_tris_;
    }
    // Whether any triangle around v is the hand's.
    [[nodiscard]] bool touches_hand(std::uint32_t v) const;
    // While set, nothing the hand made changes: every vertex of a hand
    // triangle keeps its place, and no split, collapse, flip or relaxation
    // touches one. Not recorded; the caller sets it for one stroke.
    void set_guard_hand(bool on) noexcept { guard_hand_ = on; }
    [[nodiscard]] bool guard_hand() const noexcept { return guard_hand_; }
    [[nodiscard]] bool vertex_guarded(std::uint32_t v) const {
        return guard_hand_ && hand_tris_ != 0 && touches_hand(v);
    }
    [[nodiscard]] std::array<std::uint32_t, 3>
    triangle(std::uint32_t t) const noexcept {
        return {V_[3 * t], V_[3 * t + 1], V_[3 * t + 2]};
    }
    [[nodiscard]] std::uint32_t opposite(std::uint32_t corner) const noexcept {
        return O_[corner];
    }
    [[nodiscard]] Vec3 face_normal(std::uint32_t t) const noexcept;
    // The vertices sharing an edge with v, in fan order.
    void ring(std::uint32_t v, std::vector<std::uint32_t> &out) const;
    // The triangles with a corner at v, in fan order.
    void triangles_around(std::uint32_t v,
                          std::vector<std::uint32_t> &out) const;
    [[nodiscard]] bool on_boundary(std::uint32_t v) const;
    [[nodiscard]] std::optional<std::pair<Vec3, Vec3>> bounds() const;

    [[nodiscard]] SurfaceQuality quality() const;
    // A hash of every live vertex's bits and every live triangle, for pinning
    // determinism and for checking a journal's base.
    [[nodiscard]] std::uint64_t state_hash() const;
    [[nodiscard]] std::size_t memory_bytes() const noexcept;

    // --- queries
    // -------------------------------------------------------------- Nearest
    // hit along the ray. With `original` set during an edit, the ray sees the
    // surface as it was when the edit began: triangles the edit touched are
    // tested as they were, at their vertices' old positions.
    [[nodiscard]] std::optional<SurfaceHit>
    raycast(Vec3 origin, Vec3 direction, bool original = false) const;
    // Live vertices within `radius` of `center`, in a deterministic order.
    void vertices_in_sphere(Vec3 center, float radius,
                            std::vector<std::uint32_t> &out) const;
    // The closest live vertex to a point, or npos for an empty mesh.
    [[nodiscard]] std::uint32_t nearest_vertex(Vec3 point, float within) const;

    // --- edits
    // ---------------------------------------------------------------- Opens a
    // record. Every write until end_edit() keeps the state it replaced.
    void begin_edit();
    [[nodiscard]] SurfaceEdit end_edit();
    [[nodiscard]] bool editing() const noexcept { return recording_; }
    // Writes one side of a record back. Normals, leaves and the spatial tree
    // are brought up to date; only the leaves the record names are
    // re-uploaded.
    void apply_edit(const SurfaceEdit &edit, bool forward);

    // Moves vertices, recorded, in parallel. `ids` must be distinct.
    void move_vertices(std::span<const std::uint32_t> ids,
                       std::span<const Vec3> positions);
    void set_masks(std::span<const std::uint32_t> ids,
                   std::span<const float> masks);
    // Recorded, like masks. Ids are triangles.
    void set_hidden(std::span<const std::uint32_t> triangles, bool hidden);
    void set_face_sets(std::span<const std::uint32_t> triangles,
                       std::uint32_t face_set);
    // Recorded, like face sets.
    void set_hand(std::span<const std::uint32_t> triangles, bool hand);
    // Inside an edit: marks as the hand's every triangle the edit made or
    // rewired, and every triangle around a vertex it moved. Returns how many
    // were newly marked.
    std::size_t mark_edit_as_hand();
    // Transient tool state: unlike the sculpt mask, pose weights are neither
    // captured by SurfaceEdit nor included in state_hash()/serialization.
    void set_pose_weights(std::span<const std::uint32_t> ids,
                          std::span<const float> weights);
    bool clear_pose_weights();

    // Dynamic topology inside a sphere: splits edges longer than `max_edge`,
    // collapses those shorter than 0.4 * max_edge, then flips, relaxes and
    // repairs slivers among the triangles it made. At most `budget`
    // operations, taken in a fixed order, so a dab's cost is bounded and its
    // result does not depend on the thread count.
    RefineStats refine(Vec3 center, float radius, float max_edge,
                       RefineMode mode, std::size_t budget);
    // Only the sliver repair refine ends with: for after a brush has moved the
    // surface it refined, so no dab leaves a sliver behind it.
    RefineStats tidy(Vec3 center, float radius, float max_edge,
                     std::size_t budget);

    // Brings normals, leaf boxes and the spatial tree up to date after edits.
    // Called by every edit entry point; exposed for callers composing edits.
    void finish();

    // --- the renderer's view
    // --------------------------------------------------
    [[nodiscard]] SurfaceChunkChanges take_chunk_changes() const;
    [[nodiscard]] const SurfaceMeshChunk *chunk(std::uint32_t leaf) const;
    [[nodiscard]] std::vector<std::uint32_t> chunk_ids() const;
    [[nodiscard]] std::size_t leaf_count() const noexcept;

    // --- low-level operations, public for tests
    // ---------------------------------- Each takes a corner and acts on the
    // edge opposite it.
    [[nodiscard]] bool can_split(std::uint32_t corner) const;
    std::uint32_t split_edge(std::uint32_t corner); // returns the new vertex
    // New triangles must clear kSurfaceMinAngleDeg -- or, given `worst_cos`
    // (the largest angle cosine already around the edge), merely not be worse
    // than that, which is what lets repair make progress in a region already
    // poor.
    [[nodiscard]] bool can_collapse(std::uint32_t corner, Vec3 target,
                                    float max_edge,
                                    float worst_cos = 2.0F) const;
    void collapse_edge(std::uint32_t corner, Vec3 target);
    [[nodiscard]] bool can_flip(std::uint32_t corner,
                                float min_planarity) const;
    void flip_edge(std::uint32_t corner);
    // A corner whose opposite edge joins a and b, or npos.
    [[nodiscard]] std::uint32_t find_edge(std::uint32_t a,
                                          std::uint32_t b) const;

  private:
    [[nodiscard]] std::vector<std::uint32_t>
    weld_input_vertices(const Mesh &mesh);
    // Returns, for each triangle kept, which input triangle it was.
    std::vector<std::uint32_t>
    add_input_triangles(const Mesh &mesh,
                        std::span<const std::uint32_t> remap);
    void pair_input_edges();
    void split_input_fans();
    void finish_input_mesh();

    struct Leaf {
        std::vector<std::uint32_t> tris;
        Vec3 lo{}, hi{};
        bool exists{};
    };
    struct Node {
        Vec3 lo{}, hi{};
        std::uint32_t left{npos}, right{npos}, leaf{npos};
    };

    template <class F> bool for_each_corner(std::uint32_t v, F &&f) const;
    // Whether an operation would leave a triangle facing against the triangles
    // across its edges (what quality() calls folded) that did not before --
    // judged on the configuration the operation would leave, rewired
    // neighbours included.
    [[nodiscard]] bool collapse_folds(std::uint32_t corner, Vec3 target) const;
    [[nodiscard]] bool flip_folds(std::uint32_t corner) const;
    // An edge with an end on the hand's triangles, while guarded.
    [[nodiscard]] bool edge_guarded(std::uint32_t a, std::uint32_t b) const;
    [[nodiscard]] bool move_folds(std::uint32_t v, Vec3 to) const;
    [[nodiscard]] std::uint32_t valence(std::uint32_t v) const;
    [[nodiscard]] float triangle_min_cos(Vec3 a, Vec3 b, Vec3 c) const;
    void leaves_touching(Vec3 lo, Vec3 hi,
                         std::vector<std::uint32_t> &out) const;

    void touch_tri(std::uint32_t t);
    void touch_vert(std::uint32_t v);
    // Before a vertex moves inside an edit: its triangles no longer stand
    // where the edit found them, so the past-surface raycast tests them from
    // the record.
    void note_moved(std::uint32_t v);
    void link(std::uint32_t a, std::uint32_t b);
    void set_corner_vertex(std::uint32_t corner, std::uint32_t v);
    void set_vcorner(std::uint32_t v, std::uint32_t corner);
    std::uint32_t new_vertex(Vec3 p, float mask);
    std::uint32_t new_triangle(std::uint32_t leaf);
    void kill_triangle(std::uint32_t t);
    void kill_vertex(std::uint32_t v);
    void leaf_insert(std::uint32_t leaf, std::uint32_t t);
    void leaf_erase(std::uint32_t t);
    void mark_leaf(std::uint32_t leaf);
    void mark_vertex(std::uint32_t v);
    void mark_pose_vertex(std::uint32_t v);
    void write_triangle_state(const SurfaceTriangleState &s);
    void write_vertex_state(const SurfaceVertexState &s);
    [[nodiscard]] SurfaceTriangleState triangle_state(std::uint32_t t) const;
    [[nodiscard]] SurfaceVertexState vertex_state(std::uint32_t v) const;

    void relax(std::span<const std::uint32_t> vertices);
    std::size_t repair(std::span<const std::uint32_t> tris, float max_edge,
                       std::size_t budget, RefineStats &stats);
    // Repairs slivers among the triangles this pass rewired and, with
    // `scan_region`, every sliver with a corner in the sphere.
    void repair_slivers(Vec3 center, float radius, float max_edge,
                        std::size_t room, bool scan_region,
                        RefineStats &stats);
    void build_leaves();
    void split_leaf(std::uint32_t leaf);
    void rebuild_tree();
    // Recomputes every node's box from the leaves', keeping the tree's shape;
    // valid while no leaf has been made, revived or emptied since the build.
    void refit_tree();
    void update_normals();
    void compute_normals(std::span<const std::uint32_t> vertices);

    // Vertices.
    std::vector<Vec3> pos_, nrm_;
    std::vector<float> mask_, pose_weight_;
    std::vector<std::uint32_t> vcorner_;
    std::vector<std::uint8_t> valive_;
    // Triangles: three corners each.
    std::vector<std::uint32_t> V_, O_;
    std::vector<std::uint8_t> talive_;
    std::vector<std::uint32_t> tleaf_, tslot_, tface_;
    std::vector<std::uint8_t> thidden_;
    std::size_t hidden_tris_{};
    std::vector<std::uint8_t> thand_;
    std::size_t hand_tris_{};
    bool guard_hand_{};
    std::vector<std::uint32_t> free_tris_, free_verts_;
    std::size_t live_tris_{}, live_verts_{};

    // Spatial leaves and the tree over them.
    std::vector<Leaf> leaves_;
    std::vector<Node> nodes_;
    std::uint32_t root_{npos};
    // Set when a leaf is made, revived or emptied: the next finish() rebuilds
    // the tree rather than refitting it.
    bool tree_shape_dirty_{true};
    // Leaves whose boxes, and vertices whose normals, an edit has invalidated.
    std::vector<std::uint32_t> box_dirty_, normal_dirty_;
    std::vector<std::uint8_t> leaf_box_flag_, vert_normal_flag_;

    // Renderer state: a leaf's chunk is rebuilt on the first report after it
    // changed.
    mutable std::vector<SurfaceMeshChunk> chunks_;
    mutable std::vector<std::uint8_t> chunk_flag_;
    mutable std::vector<std::uint32_t> chunk_dirty_;
    mutable bool rebuilt_{true};

    // The open record.
    bool recording_{};
    std::uint32_t epoch_{1};
    std::vector<std::uint32_t> ttouch_, vtouch_, vslot_;
    std::vector<std::uint32_t> tpast_, past_tris_;
    SurfaceEdit edit_;
    // Triangles and vertices the current topology pass created or rewired, and
    // the vertices it placed -- split midpoints, collapse targets -- which are
    // the ones worth evening out.
    std::vector<std::uint32_t> op_tris_, op_verts_, op_moved_;
    bool tracking_ops_{};
};

} // namespace dcc
