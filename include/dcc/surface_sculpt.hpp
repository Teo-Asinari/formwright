#pragma once
// Surface sculpting: brushes that move a triangle mesh's vertices directly,
// with dynamic topology adding and removing triangles under the brush so
// detail follows the brush instead of a fixed resolution. The counterpart to
// the voxel sculpt in voxel_sculpt.hpp -- the two convert into each other, and
// the brushes share its strength, falloff and pressure model, so a stroke at
// the same settings moves the surface the same distance in either.
#include "dcc/sculpt_tuning.hpp"
#include "dcc/surface_brush_modes.hpp"
#include "dcc/surface_mesh.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace dcc {

inline constexpr std::uint8_t kSurfaceRadialMax = 16;

// The Face Sets brush paints a new face set with each stroke, or with
// `invert` grows the face set under its first dab.
//
// Nudge pushes the surface along the stroke, and Thumb does that while
// flattening it. Rotate turns what was under the first dab about its normal
// as the pointer circles it. Elastic Deform grabs like Grab, but carries the
// surface around it as an elastic solid would (a regularised Kelvinlet, so a
// pull keeps volume and fades smoothly instead of stopping at the radius).
// Relax evens the spacing of the mesh without changing its shape. Multiplane
// Scrape cuts the surface down to two planes meeting in a ridge along the
// stroke; inverted, a valley.
//
// Plateau (`layer`) builds up to one plane, locked at the stroke's first
// dab, a fixed height off the surface: flat-topped on a curve. Layer
// (`layer_height`) raises every vertex a fixed height along its own normal
// as the stroke first found it, shaped by the falloff and never past it
// however often the stroke passes: an even skin that follows the form.
// Clay Thumb presses clay toward a plane that tilts up ahead of the stroke
// as it goes on, so material is pushed down behind the brush and banked up
// in front, as a thumb dragged through clay does.

// Strength, spacing, falloff and pressure mean exactly what they mean for
// SculptBrush: one pass at strength s moves the surface kSculptStrokeGain * s
// radii at the stroke's centre line. `invert` is the brush's opposite -- draw
// carves, clay digs, inflate deflates, crease raises a ridge, flatten pushes
// away from its plane, smooth sharpens, and the mask brush erases. Grab and
// snake hook have no opposite and ignore it.
struct SurfaceBrush {
    SurfaceBrushMode mode{SurfaceBrushMode::draw};
    float radius{0.5F};
    float strength{kSculptDefaultStrength};
    float spacing{0.2F};
    SculptFalloff falloff{SculptFalloff::smoothstep};
    bool symmetry_x{false};
    bool symmetry_y{false};
    bool symmetry_z{false};
    // The object's origin and axes, which mirror and radial symmetry act
    // about (see SymmetryFrame).
    SymmetryFrame symmetry_frame{};
    // Radial symmetry: `radial_count` copies of every dab spaced evenly
    // around the object's `radial_axis` (0 x, 1 y, 2 z), each also mirrored
    // on the axes above. 1 is off; at most kSurfaceRadialMax.
    std::uint8_t radial_count{1};
    std::uint8_t radial_axis{2};
    // Restrict a stroke to the connected surface component under its first
    // dab. Dynamic topology is suppressed for that stroke because refinement
    // currently has no component predicate.
    bool auto_mask_topology{false};
    // More auto-masking, each scaling a stroke's effect per vertex. Cavity
    // acts fully in hollows and fades toward peaks (inverted, the reverse);
    // boundary holds an open mesh's edge and the ring inside it still; front
    // faces fades vertices as they turn away from the view; occlusion leaves
    // out vertices another part of the surface hides from it. The last two
    // need the view (SurfaceSculptSession::set_view_direction) and do
    // nothing without one.
    bool auto_mask_cavity{false};
    bool auto_mask_cavity_invert{false};
    bool auto_mask_boundary{false};
    bool auto_mask_front_faces{false};
    bool auto_mask_occlusion{false};
    // Keep the stroke to the face set under its first dab; a vertex on the
    // set's edge moves half as far.
    bool auto_mask_face_set{false};
    bool invert{false};
    float pressure_gamma{1.0F};
    bool pressure_size{false};
    SculptAlpha alpha{};
    // Placed brushes only. Jitter moves each dab up to this fraction of the
    // radius off the stroke, across the surface; random rotation turns the
    // alpha of each dab by up to this fraction of a full turn. Both follow
    // from the dab's number in the stroke, so a replayed stroke lands the
    // same.
    float jitter{0.0F};
    float random_rotation{0.0F};
    // Mud: sculpt_noise_weight on every vertex a brush moves, sampled where
    // the vertex stood when the stroke began. `noise` is the amount (0 off),
    // `noise_scale` a lump's size in brush radii.
    float noise{0.0F};
    float noise_scale{0.5F};
};

// Whole-mesh filters: one operation over every vertex the mask leaves free,
// as Blender's Mesh Filter. The amount is signed and dimensionless, about -1
// to 1: smooth and relax run more passes as it grows (negative smooth
// enhances detail instead), inflate, random and sharpen move up to a tenth of
// the mesh's size, scale grows or shrinks by the amount, and sphere blends
// toward the mesh's mean sphere (negative pushes away from it).
enum class MeshFilter : std::uint8_t {
    smooth,
    inflate,
    scale,
    sphere,
    random,
    relax,
    sharpen
};
inline constexpr std::size_t kMeshFilterCount = 7;
inline constexpr const char *kMeshFilterNames[kMeshFilterCount]{
    "Smooth", "Inflate", "Scale", "Sphere", "Random", "Relax", "Sharpen"};

// Dynamic topology. Relative detail sets the longest edge a dab leaves as a
// fraction of its radius, so a big brush works coarse and a small one fine;
// constant detail sets it in world units; screen detail in pixels on screen,
// so zooming in refines, as Blender's Relative Detail does. Edges under 0.4
// of it collapse.
enum class DetailMode : std::uint8_t { relative, constant, screen, off };
inline constexpr float kSurfaceDefaultRelativeDetail = 0.5F;
// Splits one refinement pass may make, and separately collapses: a stroke
// that needs both never starves one for the other. A surface far from its
// target detail converges over later dabs. The post-move sliver repair has a
// separate, smaller budget.
inline constexpr std::size_t kSurfaceTopologyBudget = 600;
struct DetailSettings {
    DetailMode mode{DetailMode::relative};
    float relative{kSurfaceDefaultRelativeDetail};
    float constant{0.02F};
    // Screen detail: edge length in pixels (Blender's default is 12), and
    // world units per pixel where the stroke is, which the viewport supplies.
    float pixels{12.F};
    float world_per_pixel{};
    RefineMode refine{RefineMode::split_and_collapse};
    std::size_t budget{kSurfaceTopologyBudget};
    // The longest edge a dab of this radius leaves, or 0 with detail off.
    // Never finer than a hundredth of the radius, which bounds a dab's
    // triangle count.
    [[nodiscard]] float edge_length(float radius) const;
};

inline constexpr std::size_t kSurfaceUndoDepth = 64;
inline constexpr std::size_t kSurfaceStrokeDabs = 8192;

// An interactive surface sculpt. One drag is one undo record; with a journal,
// every record is appended as it is made and a crash loses at most the stroke
// that was open.
class SurfaceSculptSession {
  public:
    explicit SurfaceSculptSession(SurfaceMesh mesh,
                                  std::filesystem::path journal = {});
    // With `regions`, the mesh's face sets and hidden triangles come in with
    // it (a journal's base is the mesh alone, so a journalled session starts
    // without them).
    static SurfaceSculptSession
    from_mesh(const Mesh &mesh, std::filesystem::path journal = {},
              const SurfaceRegions *regions = nullptr);
    // The session a journal describes: `base` is the mesh the journal's
    // session began from; every complete record is replayed and a torn tail is
    // cut off, so later records append cleanly. Throws if the journal is for
    // another mesh.
    static SurfaceSculptSession recover(const Mesh &base,
                                        const std::filesystem::path &journal);

    [[nodiscard]] DetailSettings &detail() noexcept { return detail_; }
    [[nodiscard]] const DetailSettings &detail() const noexcept {
        return detail_;
    }

    void begin();
    // One pointer event. Draw, clay and the other placed brushes lay dabs
    // every `spacing` along the pointer's path. Grab and snake hook follow the
    // pointer: the caller hands them the pointer on the plane through the
    // stroke's anchor.
    bool dab(Vec3 point, const SurfaceBrush &brush, float pressure = 1.0F);
    void set_stencil(const SculptStencil *stencil,
                     const SculptScreenProjection *screen);
    // The direction the view looks along, for the front-face and occlusion
    // auto-masks; none turns both off.
    void set_view_direction(std::optional<Vec3> direction);
    void finish();
    // Who the next stroke is by, set before it begins and reset when it
    // finishes (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4). A hand stroke marks
    // the triangles it changes as the hand's, in its own undo record; a
    // protected one leaves the hand's triangles exactly as they are.
    void set_stroke_author(bool hand, bool protect_hand) noexcept {
        mark_hand_ = hand;
        mesh_.set_guard_hand(protect_hand);
    }
    // Unmarks every triangle, one undo record.
    bool clear_hand();
    [[nodiscard]] bool stroke_open() const noexcept { return open_; }
    // Where the open stroke began, for callers mapping the pointer onto a
    // plane.
    [[nodiscard]] std::optional<Vec3> stroke_anchor() const noexcept {
        return anchor_;
    }
    bool undo();
    bool redo();
    [[nodiscard]] bool can_undo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_.empty(); }
    // Whole-mesh mask operations, each one undo record.
    bool invert_mask();
    bool clear_mask();
    bool smooth_mask();
    struct MaskGesturePoint {
        float u{};
        float v{};
    };
    // Sets every vertex whose screen projection lies inside the polygon.
    // The gesture passes through the mesh, matching an X-ray mask operation;
    // callers that want visible-only masking can supply a depth-filtered
    // polygon operation later without changing mask undo semantics.
    bool apply_mask_gesture(const SculptScreenProjection &screen,
                            std::span<const MaskGesturePoint> polygon,
                            bool erase = false);
    // Visibility, each one undo record. A gesture hides the triangles whose
    // centres project inside it, or with `show` reveals them; hidden
    // triangles are left out of drawing, raycasts and brushes, and dynamic
    // topology pauses beside them.
    bool hide_gesture(const SculptScreenProjection &screen,
                      std::span<const MaskGesturePoint> polygon,
                      bool show = false);
    bool show_all();
    bool invert_visibility();
    // Hides every triangle outside face set `id`, or only that face set.
    bool isolate_face_set(std::uint32_t id);
    bool hide_face_set(std::uint32_t id);

    // Face sets: region ids painted on triangles. A gesture gives the
    // visible triangles whose centres project inside it a new face set.
    bool face_set_gesture(const SculptScreenProjection &screen,
                          std::span<const MaskGesturePoint> polygon);
    // Line Project: every visible vertex whose screen projection lies inside
    // the polygon and on the positive side of the plane is moved onto the
    // plane, partly as far as the mask leaves it free; one undo record. The
    // plane is the one a screen line sweeps along the view.
    bool project_gesture(const SculptScreenProjection &screen,
                         std::span<const MaskGesturePoint> polygon,
                         Vec3 plane_point, Vec3 plane_normal);
    // Masks the vertices of face set `id` (or with `erase`, unmasks them).
    bool mask_face_set(std::uint32_t id, bool erase = false);
    // Grows face set `id` by the ring of triangles sharing an edge with it,
    // or shrinks it by its own edge ring, which goes to the set across.
    bool grow_face_set(std::uint32_t id);
    bool shrink_face_set(std::uint32_t id);
    // A new face set of the visible triangles whose corners are all more
    // than half masked.
    bool face_set_from_mask();
    // One face set per connected part of the surface.
    bool face_sets_from_parts();
    // One more than the largest face set in use.
    [[nodiscard]] std::uint32_t next_face_set() const;
    // The face set of the visible triangle nearest `point` within `radius`,
    // or 0.
    [[nodiscard]] std::uint32_t face_set_near(Vec3 point, float radius) const;

    // Seed a newly remeshed session from the old surface's spatial mask.
    // This is initial state, not an extra undo step.
    void reproject_mask_from(const SurfaceMesh &source, float radius);
    // Seed a converted surface from the previous representation's spatial
    // selection. The sculpt mask and transient Pose weights travel together;
    // this is initial tool state, not an undo record.
    void reproject_selection_from(const SurfaceMesh &source, float radius);
    // Swap in a finished surface as one undo record, shared with strokes.
    // A later edit drops redo, including redo of this replacement. Mask
    // reprojection, when requested, is part of the new surface rather than
    // its own record. Refuses an open stroke or a journalled session: the
    // surface journal stores brush edits, not whole-mesh replacements.
    bool replace_mesh(SurfaceMesh next,
                      const SurfaceMesh *mask_source = nullptr,
                      float mask_radius = 0.F);
    // Detail flood fill: the whole surface retessellated to `edge_length` --
    // every edge longer split, every edge under 0.4 of it collapsed -- until
    // nothing is left to do or `max_passes` run out. One undo record.
    // Refuses an open stroke, or hidden parts, which it would retessellate
    // unseen.
    bool flood_fill_detail(float edge_length, std::size_t max_passes = 64);
    // Mirrors the half of the surface on the positive side of `axis` (0 x, 1
    // y, 2 z) over the other half, or the negative half with `from_positive`
    // false, as one replacement record. The mask is taken from wherever each
    // new vertex stands on the old surface. Refuses what replace_mesh does.
    // About `frame`'s plane, the object's own for an off-centre object.
    bool symmetrize(int axis, bool from_positive = true,
                    const SymmetryFrame &frame = {});
    // Pose marking is transient tool state, deliberately outside undo and the
    // journal. The pose brush uses SurfaceBrush's strength/falloff/pressure.
    bool invert_pose();
    bool clear_pose();
    bool smooth_pose();
    [[nodiscard]] std::size_t pose_vertex_count() const noexcept;
    [[nodiscard]] std::optional<Vec3> pose_centroid() const noexcept;

    // A modal pose transform. Every update is evaluated from the positions at
    // begin, never from the previous pointer event. Keeping it commits one
    // ordinary SurfaceEdit; cancelling restores those positions exactly.
    bool begin_pose_transform();
    bool update_pose_translation(Vec3 offset);
    bool update_pose_rotation(Vec3 axis, float radians);
    bool update_pose_scale(float scale);
    // Bend, twist and warp: the non-linear cousins, which act along the
    // marked region's own length. It runs from the base, where the marking
    // meets unmarked surface, out to the tip farthest from it; past the
    // base nothing moves. Bend curls that length into an arc of `radians`,
    // curving toward `toward`. Twist turns each cross-section about the
    // length, by none at the base up to `radians` at the tip. Warp tapers
    // it, scaling each cross-section by 1 at the base up to `tip_scale`.
    bool update_pose_bend(Vec3 toward, float radians);
    bool update_pose_twist(float radians);
    bool update_pose_warp(float tip_scale);
    struct PoseFrame {
        Vec3 base{}, axis{};
        float length{};
    };
    // The length those three work along, while a transform is open.
    [[nodiscard]] std::optional<PoseFrame> pose_frame() const noexcept {
        if (!pose_transform_open_)
            return std::nullopt;
        return pose_frame_;
    }
    bool finish_pose_transform(bool keep);
    [[nodiscard]] bool pose_transform_open() const noexcept {
        return pose_transform_open_;
    }

    // A modal mesh filter, like the pose transform: every update is evaluated
    // from the positions at begin, keeping it commits one undo record and
    // cancelling restores the surface exactly. Masked vertices stay put,
    // partly masked ones move partly.
    bool begin_filter(MeshFilter filter);
    bool update_filter(float amount);
    bool finish_filter(bool keep);
    [[nodiscard]] bool filter_open() const noexcept { return filter_open_; }
    // One filter applied at once: begin, update, keep.
    bool apply_filter(MeshFilter filter, float amount);

    // The surface under a ray as it stands.
    [[nodiscard]] std::optional<SurfaceHit> hit(Vec3 origin,
                                                Vec3 direction) const;
    // The surface as it was when the open stroke began, so dabs cannot climb
    // the clay the stroke itself is laying down.
    [[nodiscard]] std::optional<SurfaceHit> stroke_point(Vec3 origin,
                                                         Vec3 direction) const;

    struct Effect {
        std::size_t vertices{};
        float peak{};
        RefineStats topology;
    };
    [[nodiscard]] Effect last_effect() const noexcept { return last_effect_; }
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    [[nodiscard]] const SurfaceMesh &surface() const noexcept { return mesh_; }
    [[nodiscard]] Mesh mesh(MeshId id = MeshId{1},
                            std::string name = "Surface sculpt") const;
    // mesh()'s face sets and hidden triangles, triangle for triangle.
    [[nodiscard]] SurfaceRegions regions() const { return mesh_.regions(); }

    [[nodiscard]] SurfaceChunkChanges take_chunk_changes() const {
        return mesh_.take_chunk_changes();
    }
    [[nodiscard]] const SurfaceMeshChunk *chunk(std::uint32_t leaf) const {
        return mesh_.chunk(leaf);
    }
    [[nodiscard]] std::vector<std::uint32_t> chunk_ids() const {
        return mesh_.chunk_ids();
    }

    // Bytes the undo history holds, and what the last record added to it.
    [[nodiscard]] std::size_t history_bytes() const noexcept;
    [[nodiscard]] std::size_t last_record_bytes() const noexcept {
        return last_record_bytes_;
    }

  private:
    struct Grip {
        std::vector<std::uint32_t> ids;
        std::vector<Vec3> start;
        std::vector<float> weight;
        // Which symmetry copy of the stroke the grip belongs to.
        std::uint32_t copy{};
    };
    struct DabFrame {
        SurfaceBrush brush;
        Vec3 center{};
        Vec3 direction{};
        Vec3 normal{};
        Vec3 plane{};
        Vec3 along{};
        Vec3 across{};
        Vec3 alpha_along{};
        Vec3 alpha_across{};
        float press{};
        float radius{};
        float advance{};
        float rate{};
        float sign{};
        std::vector<std::uint32_t> ids;
        std::vector<Vec3> next;
        Effect effect;
    };
    struct SnakeStep {
        SurfaceBrush brush;
        Vec3 offset{};
        float curve{};
        Effect effect;
    };
    void apply_dab(Vec3 center, float pressure, const SurfaceBrush &brush,
                   Vec3 direction, unsigned symmetry_copy = 0);
    bool grab_dab(Vec3 point, const SurfaceBrush &brush, float curve);
    void capture_grip(Vec3 point, const SurfaceBrush &brush);
    bool snake_hook_dab(Vec3 point, const SurfaceBrush &brush, float curve);
    void move_snake_tip(SnakeStep &step, unsigned copy);
    bool placed_dab(Vec3 point, const SurfaceBrush &brush, float pressure);
    void paint_mask(DabFrame &dab);
    void paint_face_set(DabFrame &dab);
    [[nodiscard]] bool hidden_near(Vec3 center, float radius) const;
    bool hide_triangles(std::vector<std::uint32_t> triangles, bool hidden);
    void paint_pose(DabFrame &dab);
    void sample_brush_plane(DabFrame &dab);
    void move_regular(DabFrame &dab);
    void move_smooth(DabFrame &dab);
    void commit_dab(DabFrame &dab);
    // Scales each proposed move back -- halving, then dropping it -- until
    // none turns a triangle over, thins one into a sliver, or folds one
    // against its neighbours. `next` holds each vertex's proposed position, in
    // `ids` order.
    void guard_moves(std::span<const std::uint32_t> ids,
                     std::vector<Vec3> &next);
    // A brush edit, or a whole-mesh replacement. The snapshot is the other
    // surface: undo and redo swap it with the live mesh.
    struct SurfaceRecord {
        enum class Kind : std::uint8_t { edit, replace };
        Kind kind{Kind::edit};
        SurfaceEdit edit{};
        std::unique_ptr<SurfaceMesh> snapshot{};
        [[nodiscard]] static SurfaceRecord from_edit(SurfaceEdit value) {
            SurfaceRecord record;
            record.kind = Kind::edit;
            record.edit = std::move(value);
            return record;
        }
        [[nodiscard]] std::size_t bytes() const noexcept {
            if (kind == Kind::edit)
                return edit.bytes();
            if (snapshot == nullptr)
                return 0;
            return snapshot->vertex_count() * sizeof(SurfaceVertexState) +
                   snapshot->triangle_count() * sizeof(SurfaceTriangleState);
        }
    };
    void push_record(SurfaceEdit edit);
    void journal_append(std::uint32_t kind, const SurfaceEdit *edit) const;
    void apply_record(SurfaceRecord &record, bool forward);
    bool mask_all(bool invert);
    void filter_smooth(float amount, bool tangential,
                       std::vector<Vec3> &next) const;
    bool pose_all(bool invert);
    bool apply_pose_transform(Vec3 translation, Vec3 axis, float radians,
                              float scale);
    void clear_pose_after_topology(const RefineStats &topology);
    void begin_topology_component(Vec3 center, float radius, unsigned copy);
    // The product of the brush's cavity, boundary, front-face and occlusion
    // auto-masks at v: 1 where none is on.
    [[nodiscard]] float auto_mask_factor(std::uint32_t v,
                                         const SurfaceBrush &brush) const;
    [[nodiscard]] bool in_topology_component(std::uint32_t vertex,
                                             unsigned copy) const;

    SurfaceMesh mesh_;
    DetailSettings detail_;
    std::filesystem::path journal_;
    std::vector<SurfaceRecord> undo_, redo_;
    bool open_{};
    bool mark_hand_{};
    std::uint64_t revision_{};
    std::size_t dabs_{};
    std::optional<Vec3> previous_;
    float previous_pressure_{1.0F};
    float travelled_{};
    std::optional<Vec3> anchor_;
    std::optional<Vec3> last_dab_;
    std::vector<Grip> grips_;
    Grip pose_grip_;
    Vec3 pose_pivot_{};
    PoseFrame pose_frame_{};
    void find_pose_frame();
    bool apply_pose_targets(std::vector<Vec3> &next);
    bool pose_transform_open_{};
    // The open filter: every free vertex, where it began, its normal there
    // and how free it is (1 - mask); neighbours as offsets into `ids`.
    struct FilterState {
        MeshFilter filter{};
        std::vector<std::uint32_t> ids;
        std::vector<Vec3> start, normal;
        std::vector<float> freedom;
        std::vector<std::uint32_t> ring_begin, ring;
        Vec3 center{};
        float radius{};
        float extent{};
    };
    FilterState filter_;
    bool filter_open_{};
    // Per symmetry copy of the open stroke.
    std::vector<Vec3> tips_;
    // Rotate: the axis at the first dab, and the direction the pointer first
    // left it in, from which its turn is measured.
    Vec3 grab_axis_{};
    std::optional<Vec3> rotate_reference_;
    std::vector<Vec3> layer_planes_;
    std::vector<Vec3> layer_normals_;
    std::vector<std::uint8_t> layer_plane_valid_;
    // Layer: each vertex the stroke has touched, where it was and its normal
    // there when first touched.
    struct LayerOrigin {
        Vec3 position, normal;
    };
    std::unordered_map<std::uint32_t, LayerOrigin> layer_origins_;
    std::vector<std::vector<std::uint8_t>> topology_components_;
    Effect last_effect_{};
    std::size_t last_record_bytes_{};
    // Mesh vertex -> slot in the current dab's region, -1 elsewhere; reset
    // after each dab so it costs the region, not the mesh.
    std::vector<std::int32_t> region_slot_;
    // Triangle -> slot in the current guard's affected region.
    std::vector<std::int32_t> region_triangle_slot_;
    std::optional<Vec3> view_;
    // The open stroke's face sets: the one the Face Sets brush paints, and
    // the one face-set auto-masking keeps it to; chosen at the first dab.
    bool face_sets_chosen_{};
    std::uint32_t paint_face_set_{};
    std::uint32_t mask_face_set_{};
    const SculptStencil *stencil_{};
    const SculptScreenProjection *screen_{};
};

// The mesh with one side of the plane through the origin across `axis`
// replaced by the mirror of the other (see SurfaceSculptSession::symmetrize).
// Triangles crossing the plane are cut at it and points within a hair of it
// snapped onto it, so the halves share their seam vertices. Nullopt when no
// triangle lies on the kept side.
[[nodiscard]] std::optional<Mesh> symmetrized_mesh(const Mesh &mesh, int axis,
                                                   bool from_positive);

// The brush's readout -- radius, half-falloff radius, per-stroke displacement
// -- from the same arithmetic the voxel reticle uses. Grab, snake hook and the
// mask brush do not displace along the normal and report zero.
[[nodiscard]] BrushReticle surface_brush_reticle(const SurfaceBrush &brush,
                                                 float pressure = 1.0F);

// One straight stroke of `passes` passes, four radii long, across a flat sheet
// meshed `edges_per_radius` edges to the radius, measured across the stroke at
// its midpoint -- the surface counterpart of measure_stroke, in brush radii.
// Smooth and flatten are measured on a ridge three draw passes raise first.
[[nodiscard]] StrokeResponse
measure_surface_stroke(SurfaceBrush brush, int edges_per_radius,
                       float pressure, int passes, DetailSettings detail = {});

// Test and benchmark meshes: an icosphere (20 * 4^subdivisions triangles) and
// a flat sheet of equilateral triangles facing +z.
[[nodiscard]] Mesh make_surface_icosphere(float radius, int subdivisions);
[[nodiscard]] Mesh make_surface_sheet(float half_x, float half_y,
                                      float spacing);

} // namespace dcc
