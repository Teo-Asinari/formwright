#pragma once
#include "dcc/detail/cell_index.hpp"
#include "dcc/paint_pattern.hpp"
#include "dcc/sculpt_shapes.hpp"
#include "dcc/surface_relief.hpp"
#include "dcc/voxel_material.hpp"
#include "dcc/voxel_sculpt.hpp"
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>

namespace dcc {
// Interactive bounds. A dab costs the bricks it moved -- extraction and upload
// are per chunk -- so the sculpt itself has no size limit: the workspace is
// wherever the content is. What a dab does cost grows with the cube of the
// brush radius in voxels, so brush size is bounded in voxels rather than world
// units.
inline constexpr float kSculptVoxelSize = 0.075F; // the starter sphere's
inline constexpr float kSculptBrushMinVoxels = 0.75F;
// The largest dab a frame affords: at 48 voxels a dab plus its chunk refresh
// measures about 14 ms on 16 threads (sculpt.frame_budget pins it under 16.7).
inline constexpr float kSculptBrushMaxVoxels = 48.0F;
// The clay a new sculpt starts as, and what the viewport draws unpainted
// clay with: a soft white (230 of 255), bright enough to read as white and
// short of pure white so lit forms keep their shading.
inline constexpr std::uint8_t kSculptClayGrey = 230;
inline constexpr float kSculptClayAlbedo = kSculptClayGrey / 255.0F;
// The furthest a shape stamp reaches from its centre, in voxels, and still
// previews live in the clay: twice the largest brush, a box at most 192
// voxels across (about 7 million cells, a few hundred ms to write). Past it
// the viewport shows only the stamp's outline, because a preview near the
// shape writer's own limit of 32 million cells took seconds and froze every
// drag of a live stamp; applying it still writes it, once.
inline constexpr float kSculptStampPreviewVoxels = 96.0F;
inline constexpr std::size_t kSculptStrokeDabs = 8192;
inline constexpr std::size_t kSculptUndoDepth = 64;

// Interactive sculpt session. One drag is one undo record.
//
// The grid sits in a rigid frame: an object's origin and orthonormal axes
// (frame()). Every position and direction a call takes or returns is in
// the world; the volume, its paint and its chunks are in the frame's own
// coordinates, so an object moved or turned between sessions keeps its
// voxels exactly. Lengths are the same in both. The default frame is the
// world's, where the two coincide.
class SculptSession {
  public:
    SculptSession();
    explicit SculptSession(SparseVoxelVolume volume);
    // Places the grid. Brush, stamp and mirror inputs are carried into it at
    // each call, the relief's frame (set_relief) is re-composed, and nothing
    // in the volume moves.
    void set_frame(const SymmetryFrame &frame);
    [[nodiscard]] const SymmetryFrame &frame() const noexcept {
        return frame_;
    }
    void begin();
    bool dab(Vec3 position, SculptBrush brush, float pressure = 1.0F);
    void set_stencil(const SculptStencil *stencil,
                     const SculptScreenProjection *screen);
    // Optional spatial protection shared with a surface mask while the object
    // is represented as voxels. One fully protects a sample; zero leaves it
    // unchanged. The caller owns any state captured by the sampler.
    void set_mask_sampler(std::function<float(Vec3)> sampler);
    void finish();
    bool undo();
    bool redo();
    // An explicit grid change is one undo record, including all spatial
    // paint. Prior strokes remain undoable on their original grids.
    // Refused during a stroke or live stamp, without changing the session.
    bool replace_volume(SparseVoxelVolume volume,
                        SparseVoxelMaterial material);
    // Incremental: only bricks the last dab touched are re-extracted. In the
    // world, placed by the frame.
    [[nodiscard]] Mesh mesh() const;
    // The same surface in the grid's own coordinates, where the volume, its
    // paint and its chunks are: what to revoxelize or look paint up on.
    [[nodiscard]] Mesh local_mesh() const;
    // The from-scratch surface, in the world. Kept as the oracle the
    // incremental path is pinned against; interactive code has no reason to
    // call it.
    [[nodiscard]] Mesh mesh_full() const;
    // Bumped whenever a dab, undo, or redo changes geometry, so a viewport can
    // skip an upload it does not owe.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    [[nodiscard]] const SparseVoxelVolume &volume() const noexcept {
        return volume_;
    }
    // Outward surface normal at a point: the negated gradient of the field the
    // extractor meshes. During a stroke, the clay's as it was before it, as
    // stroke_point reads it, so a row of stamps stands on the form and not on
    // the stamp laid just before.
    [[nodiscard]] Vec3 surface_normal(Vec3 point) const;
    // What the last dab, tube segment or stamp did -- cells it changed and the
    // furthest it moved the surface, in world units -- for the live readout.
    struct Effect {
        std::size_t cells{};
        float peak{};
    };
    [[nodiscard]] Effect last_effect() const noexcept { return last_effect_; }
    // Brush radius limits in world units, for this session's voxel size.
    [[nodiscard]] float brush_min() const noexcept {
        return kSculptBrushMinVoxels * volume_.voxel_size();
    }
    [[nodiscard]] float stamp_preview_max() const noexcept {
        return kSculptStampPreviewVoxels * volume_.voxel_size();
    }
    [[nodiscard]] float brush_max() const noexcept {
        return kSculptBrushMaxVoxels * volume_.voxel_size();
    }
    // Per-chunk surface for a renderer that keeps one GPU buffer per brick: a
    // dab then uploads the chunks it moved, never the whole sculpt.
    [[nodiscard]] ChunkChanges take_chunk_changes() const {
        auto changes = volume_.take_chunk_changes();
        if (grid_changed_) {
            changes.rebuilt = true;
            changes.keys = volume_.chunk_keys();
            grid_changed_ = false;
        }
        return changes;
    }
    [[nodiscard]] const SurfaceChunk *chunk(VoxelCoord key) const {
        return volume_.chunk(key);
    }
    [[nodiscard]] std::vector<VoxelCoord> chunk_keys() const {
        return volume_.chunk_keys();
    }
    [[nodiscard]] std::optional<Vec3> hit(Vec3 origin, Vec3 direction) const;
    // Raycast the pre-stroke surface so repeated dabs cannot chase their own
    // clay.
    [[nodiscard]] std::optional<Vec3> stroke_point(Vec3 origin, Vec3 direction,
                                                   float brush_radius);
    [[nodiscard]] bool stroke_open() const noexcept { return open_; }

    // Shape stamps. A stamp is live while the pointer sizes and turns it: each
    // preview reverts the last one and applies the new, so what is on screen
    // is exactly what committing keeps. Commit makes it one undo record;
    // cancel leaves the volume as it was.
    // `symmetry`, when given, mirrors the stamp (and each tube segment) by its
    // mirror axes about its frame, as brush strokes are.
    bool stamp_preview(const ShapeStamp &stamp,
                       const SculptBrush *symmetry = nullptr);
    // A Height Stamp sized by dragging: one dab of `brush` (its mode taken
    // as height_stamp) at `at`, live in the same way, so stamp_commit keeps
    // it as one undo record and stamp_cancel takes it back. The alpha is
    // turned by its own rotation only; it does not follow a stroke.
    bool height_stamp_preview(Vec3 at, SculptBrush brush,
                              float pressure = 1.0F);
    bool stamp_commit();
    void stamp_cancel();
    // A stamp laid into the open stroke (begin/finish) as a dab is, so a row
    // of them along one drag is one undo record. Mirrored as stamp_preview
    // mirrors it.
    bool stamp_in_stroke(const ShapeStamp &stamp,
                         const SculptBrush *symmetry = nullptr);
    [[nodiscard]] bool stamp_open() const noexcept {
        return stamp_.has_value();
    }
    // Tube: inside a stroke (begin/finish), each call extends a tube from the
    // last point to this one, its radius following pressure; one drag, one
    // undo record.
    bool tube_to(Vec3 point, float radius, bool subtract,
                 float pressure = 1.0F, const SculptBrush *symmetry = nullptr);
    // The same radius calculation used by tube_to and its viewport preview.
    // Pressure cannot shrink below 35%, or change radius by more than 0.35
    // world units per unit of stroke travel. Stationary pressure changes do
    // not leave a bulb. Callers pass 1 when pressure sizing is disabled.
    [[nodiscard]] float tube_radius(Vec3 point, float radius,
                                    float pressure = 1.0F) const;
    // Grab: the clay within `radius` of `anchor` follows the pointer. Inside
    // a stroke (begin/finish), grab_begin takes hold and each grab_to moves
    // the held clay so the anchor lands on `point`. Every call rebuilds from
    // the clay as it was before the stroke, so the result depends on where
    // the pointer is, never on the path it took, and dragging back undoes
    // the pull. Long pulls are taken in steps along the straight line, so
    // the clay stretches out rather than folding into itself. Voxel paint
    // travels with the clay. Mirrored as brush strokes are.
    bool grab_begin(Vec3 anchor, float radius,
                    const SculptBrush *symmetry = nullptr);
    bool grab_to(Vec3 point);
    [[nodiscard]] bool grab_open() const noexcept { return grab_.has_value(); }
    // The longest pull, in grab radii: a pointer further away pulls this far.
    static constexpr float kGrabReach = 6.F;
    [[nodiscard]] std::optional<std::pair<Vec3, float>> tube_tip() const {
        if (!tube_last_)
            return std::nullopt;
        return std::pair{frame_.world_point(tube_last_->first),
                         tube_last_->second};
    }

    // Loose pieces: scrap a stroke or a part-applied subtract stamp left
    // floating. Each removal is one undo record and takes the piece's thin
    // shell of sub-iso density with it, so a later Add cannot bring it back;
    // samples that shape a remaining piece are left alone.
    struct PieceRemoval {
        std::size_t pieces{};  // how many there were
        std::size_t removed{}; // how many went
        std::size_t cells{};   // inside samples removed
        std::size_t kept{};    // inside samples kept
    };
    // Every piece smaller than `fraction` of the largest goes.
    PieceRemoval remove_small_pieces(float fraction);

    // --- volumetric paint ------------------------------------------------
    // Colour, roughness and metallic held in the volume itself, so carving
    // reveals what was painted inside. A cell without a sample is the
    // object's own material, `base_material`.
    [[nodiscard]] const SparseVoxelMaterial &material() const noexcept {
        return material_;
    }
    void set_base_material(VoxelPbr base) noexcept { base_material_ = base; }
    // Replaces the volume paint wholesale (a saved sculpt's, on opening).
    void set_material(SparseVoxelMaterial material) {
        material_ = std::move(material);
        ++material_revision_;
        for (const auto key : volume_.chunk_keys())
            material_chunks_.insert(key);
    }
    [[nodiscard]] VoxelPbr base_material() const noexcept {
        return base_material_;
    }
    // The material a surface point shows.
    [[nodiscard]] VoxelPbr material_at(Vec3 point) const {
        return material_.at(frame_.local_point(point), volume_.voxel_size(),
                            base_material_);
    }
    // Inside a stroke: paint dabs every quarter radius along the path from
    // the last call to this one. `depth` is how far below the surface the
    // paint soaks in, in world units. Mirrored as brush strokes are.
    // `toward` (optional) is the direction paint soaks in from: pointing out
    // of the surface, toward the viewer. Without it, the surface normal.
    // `mask` picks the material's bytes a stroke writes (the armed paint
    // channels); the rest of each sample is left as it was. `surface_only`
    // uses just surface interpolation samples, ignoring penetration depth.
    // `image_alpha` scales each cell's paint by the brush's alpha
    // (`symmetry->alpha`, laid across the dab as a sculpt dab lays it,
    // following the stroke when asked); `image_stencil` by the set stencil.
    bool paint_to(Vec3 point, float radius, float depth, VoxelPbr material,
                  float opacity, const SculptBrush *symmetry = nullptr,
                  std::optional<Vec3> toward = std::nullopt,
                  VoxelPbrMask mask = kVoxelPbrAll, bool surface_only = false,
                  bool image_alpha = false, bool image_stencil = false);
    // Writes each cell's material as one undo step: a smart material laid
    // over the sculpt (dcc/voxel_smart_material.hpp). Refused during a
    // stroke or live stamp; false when nothing changed.
    // With `relief`, also lays a height over the whole surface as relief, in
    // the same step: `target` answers at a point in grid units the signed
    // height (-1..1 of `depth`, grid units) and how much it covers (0 leaves
    // what relief is there).
    struct SurfaceReliefLay {
        std::function<std::optional<std::pair<float, float>>(Vec3)> target;
        float depth{};
    };
    bool write_material(std::span<const std::pair<VoxelCoord, VoxelPbr>> cells,
                        const SurfaceReliefLay *relief = nullptr);
    // While set, clay a brush, stamp or tube adds carries this material.
    void set_clay_material(std::optional<VoxelPbr> material,
                           VoxelPbrMask mask = kVoxelPbrAll) {
        clay_material_ = material;
        clay_mask_ = mask;
    }
    // Chunks whose surface colours changed with no change of shape since
    // the caller last asked (shape changes come through take_chunk_changes).
    [[nodiscard]] std::vector<VoxelCoord> take_material_chunks();
    // Bumped by every material change, as revision() is by shape changes.
    [[nodiscard]] std::uint64_t material_revision() const noexcept {
        return material_revision_;
    }
    // --- surface relief --------------------------------------------------
    // Custom relief painted from brush images (dcc/surface_relief.hpp). It
    // lives in the object's own space, which `frame` carries this sculpt's
    // space into, so it keeps its place through remeshing and transforms.
    // Setting it starts from that state; it is not an undo step. Refused
    // during a stroke or live stamp.
    // `frame` carries the world into the relief's space; the session joins
    // its own frame to it.
    bool set_relief(SurfaceRelief relief, const ReliefFrame &frame);
    [[nodiscard]] const SurfaceRelief &relief() const noexcept {
        return relief_;
    }
    // From the grid's coordinates into the relief's space.
    [[nodiscard]] const ReliefFrame &relief_frame() const noexcept {
        return relief_frame_;
    }
    // While set, paint_to also stamps the relief: raise or lower by the
    // stroke's image (the alpha or stencil its image flags pick) up to
    // `depth`, in this sculpt's units, at the paint's opacity; or erase
    // within the round brush. Raising or lowering without an image does
    // nothing. Relief goes in the stroke's one undo record.
    struct ReliefBrush {
        ReliefStamp::Mode mode{ReliefStamp::Mode::raise};
        float depth{};
        // Whether the image also masks the armed material channels; off,
        // they take the plain round brush.
        bool mask_material{true};
        // Raise the set paint pattern's height (set_paint_pattern) under the
        // round brush, rather than a brush image.
        bool pattern{false};
    };
    // While set, paint_to paints `pattern`'s colour, roughness and metallic,
    // read triplanar in the object's own space (the relief's frame) with one
    // tile `tile` of those units across, in place of the flat material, for
    // the armed channels; a relief brush with `pattern` set raises its
    // height. Empty paints the flat material.
    void set_paint_pattern(std::shared_ptr<const PaintPattern> pattern,
                           float tile) {
        pattern_ = std::move(pattern);
        pattern_tile_ = tile;
    }
    void set_relief_brush(std::optional<ReliefBrush> brush) {
        relief_brush_ = brush;
    }
    // Relief cells changed since last asked (strokes, undo, redo, set).
    [[nodiscard]] std::vector<VoxelCoord> take_relief_changes() {
        return relief_.take_changed();
    }
    [[nodiscard]] std::uint64_t relief_revision() const noexcept {
        return relief_revision_;
    }
    // Bumped when the relief is replaced wholesale rather than edited: a
    // renderer's copy must be rebuilt, not patched.
    [[nodiscard]] std::uint64_t relief_generation() const noexcept {
        return relief_generation_;
    }
    // The piece with material nearest `point`, within `reach` of it.
    PieceRemoval remove_piece_near(Vec3 point, float reach);

  private:
    PieceRemoval remove_pieces(const std::vector<std::vector<VoxelCoord>> &all,
                               const std::vector<std::size_t> &doomed);
    void apply(const SculptTransaction &, bool forward);
    [[nodiscard]] float sample(Vec3 point, bool original) const;
    [[nodiscard]] std::optional<Vec3> hit_surface(Vec3 origin, Vec3 direction,
                                                  bool original) const;
    SparseVoxelVolume volume_{kSculptVoxelSize};
    // The open stroke's record: every cell it touched, in first-touched order,
    // and a flat index from cell to entry.
    std::vector<VoxelChange> stroke_;
    detail::CellIndex stroke_index_;
    [[nodiscard]] const VoxelChange *stroke_change(VoxelCoord cell) const;
    struct GridState {
        SparseVoxelVolume volume;
        SparseVoxelMaterial material;
    };
    struct Record {
        SculptTransaction shape;
        std::vector<VoxelPbrChange> material;
        std::unique_ptr<GridState> grid;
        std::vector<ReliefChange> relief{};
    };
    std::vector<Record> undo_, redo_;
    mutable bool grid_changed_{};
    void apply_record(Record &record, bool forward);
    void push_record(SculptTransaction tx,
                     std::vector<VoxelPbrChange> material,
                     std::vector<ReliefChange> relief = {});
    SparseVoxelMaterial material_;
    VoxelPbr base_material_{
        {kSculptClayGrey, kSculptClayGrey, kSculptClayGrey, 255}, 0, 158};
    std::optional<VoxelPbr> clay_material_;
    VoxelPbrMask clay_mask_{kVoxelPbrAll};
    // The open stroke's material changes: first before, last after.
    std::vector<VoxelPbrChange> stroke_material_;
    std::map<VoxelCoord, std::size_t> stroke_material_index_;
    void merge_material(const std::vector<VoxelPbrChange> &changes);
    void apply_material(const std::vector<VoxelPbrChange> &changes,
                        bool forward);
    // Clay just added by a shape edit takes clay_material_.
    void carry_clay(const SculptTransaction &tx);
    std::set<VoxelCoord> material_chunks_;
    std::uint64_t material_revision_{};
    std::optional<Vec3> paint_last_;
    SurfaceRelief relief_;
    ReliefFrame relief_frame_, relief_unframe_;
    std::optional<ReliefBrush> relief_brush_;
    std::shared_ptr<const PaintPattern> pattern_;
    float pattern_tile_{1.F};
    // A sculpt-space direction as a unit normal in the relief's space.
    [[nodiscard]] Vec3 local_normal(Vec3 n) const noexcept;
    std::uint64_t relief_revision_{};
    std::uint64_t relief_generation_{};
    // The open stroke's relief changes: first before, last after.
    ReliefRecord stroke_relief_;
    // Where a stroke has moved the surface more than about three quarters of
    // a voxel since it began, the relief there (heights and paint) no longer
    // sits on it: those cells are cleared, so stale detail never floats over
    // new or carved clay and the voxel paint beneath shows. Light smoothing
    // keeps it.
    void shed_relief(const SculptTransaction &tx, ReliefRecord &record);
    // One stamp of the relief for a paint dab at `at` along `axis`: the
    // relief brush's height, and with `paint` the dab's material as relief
    // paint (finer than the voxels) for the armed channels in `mask` --
    // where a pattern or a brush image shapes it, or the layer already
    // holds paint a flat coat must cover.
    void stamp_relief(Vec3 at, Vec3 axis, float radius, float opacity,
                      const SculptAlpha *alpha, Vec3 along, Vec3 across,
                      const SculptStencil *stencil,
                      const VoxelPbr *paint = nullptr,
                      VoxelPbrMask mask = kVoxelPbrAll);
    bool open_{};
    std::uint64_t revision_{};
    std::size_t dabs_{};
    // The pointer's last position and pressure, and the path length since the
    // last dab, so dabs land every `spacing` along the stroke.
    std::optional<Vec3> previous_;
    float previous_pressure_{1.F};
    float travelled_{};
    void merge_into_stroke(const SculptTransaction &tx);
    void apply_mask(SculptTransaction &tx);
    void note_effect(const SculptTransaction &tx);
    Effect last_effect_{};
    std::optional<SculptTransaction> stamp_;
    std::vector<VoxelPbrChange> stamp_material_;
    std::optional<std::pair<Vec3, float>> tube_last_;
    // The open grab, in the grid: where it took hold, how wide, its mirror
    // copies, and the cell box every pull so far has written, which the next
    // pull rewrites whole so clay it no longer pulls goes back.
    struct Grab {
        Vec3 anchor{};
        float radius{};
        std::vector<unsigned> bits; // mirror copies, as mirror_point takes
        SymmetryFrame frame{};
        VoxelCoord lo{}, hi{};
        bool written{};
    };
    std::optional<Grab> grab_;
    // The open tube stroke's own shape, which it joins with a fillet to the
    // clay as it was before the stroke.
    TubeBlend tube_blend_;
    const SculptStencil *stencil_{};
    // The caller's world-to-screen projection, and the same from the grid,
    // which brushes read. Refreshed at each dab: the caller's moves with the
    // view.
    const SculptScreenProjection *screen_world_{};
    SculptScreenProjection screen_local_{};
    const SculptScreenProjection *screen_{};
    void refresh_screen();
    std::function<float(Vec3)> mask_sampler_;
    SymmetryFrame frame_{};
    // What set_relief was given (world to relief), before frame_ is joined.
    ReliefFrame relief_world_;
    // World inputs carried into the grid.
    [[nodiscard]] SymmetryFrame local_frame(const SymmetryFrame &f) const;
    [[nodiscard]] SculptBrush local_brush(SculptBrush brush) const;
    // surface_normal in the grid's coordinates, of the clay before the open
    // stroke when `original`.
    [[nodiscard]] Vec3 grid_normal(Vec3 point, bool original = false) const;
    // Whether the relief's cells are the voxels' own (an untransformed
    // object at its voxel size), and then the offset between them.
    [[nodiscard]] bool relief_aligned(VoxelCoord &shift) const;
    // A relief cell's surface: a point on it and its normal, in the relief's
    // space; nothing where the density band does not reach the cell, or the
    // surface faces away from `facing` when one is given.
    [[nodiscard]] std::optional<ReliefPlane>
    relief_plane(VoxelCoord cell, bool aligned, VoxelCoord shift,
                 const Vec3 *facing) const;
    std::vector<ReliefChange> lay_surface_relief(const SurfaceReliefLay &lay);
    // A stamp in world terms, written into the grid with its mirror copies;
    // whatever it wrote is undone if one copy throws.
    [[nodiscard]] SculptTransaction write_stamp(const ShapeStamp &placed,
                                                const SculptBrush *mirrored);
};
} // namespace dcc
