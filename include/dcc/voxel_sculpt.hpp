#pragma once

#include "dcc/core.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <vector>

namespace dcc {

struct VoxelCoord {
    std::int32_t x{}, y{}, z{};
    auto operator<=>(const VoxelCoord &) const = default;
};

// The surface of one 8^3 brick, meshed on its own: vertices carry their final
// position and normal, triangles index them locally, and `cells` names the
// dual cell each vertex belongs to. A vertex is a pure function of that cell's
// eight samples, so every brick that needs it computes identical bits -- which
// is what lets a brick be drawn as its own GPU buffer with no seam, and lets
// assembly weld by cell rather than by position.
struct SurfaceChunk {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<VoxelCoord> cells;
    [[nodiscard]] bool empty() const noexcept { return indices.empty(); }
};
// Which chunks changed since the caller last asked. `rebuilt` means the whole
// cache was regenerated (first use, or a new isovalue) and every chunk should
// be treated as new; `keys` then lists all of them.
struct ChunkChanges {
    bool rebuilt{};
    std::vector<VoxelCoord> keys;
};

// Worker threads the sculpt hot paths -- brush dabs and chunk extraction --
// may use: 1 up to the hardware's count, at most 16, which is the default.
// Results are bit-identical at any count; this exists for measuring and for
// tests.
void set_sculpt_threads(unsigned threads);
[[nodiscard]] unsigned sculpt_threads();

// Dependency-free sparse scalar field. Missing cells are empty (density 0).
class SparseVoxelVolume {
  public:
    explicit SparseVoxelVolume(float voxel_size = 0.1F);
    [[nodiscard]] float voxel_size() const noexcept { return voxel_size_; }
    [[nodiscard]] float density(VoxelCoord cell) const noexcept;
    // Read-only x-fastest 8^3 brick samples, or an empty span for empty space.
    // Valid until the next volume mutation; callers must not retain it across
    // edits.
    [[nodiscard]] std::span<const float>
    density_brick(VoxelCoord key) const noexcept;
    void set_density(VoxelCoord cell, float density);
    // Many writes at once, applied in order with set_density's exact
    // semantics. Consecutive cells in one brick share a single lookup, which
    // is most of a brush's write cost once its dab covers tens of thousands of
    // cells.
    struct CellWrite {
        VoxelCoord cell;
        float density{};
    };
    void set_densities(std::span<const CellWrite> writes);
    [[nodiscard]] std::size_t active_voxel_count() const noexcept {
        return active_voxels_;
    }
    // Explicit ordered snapshot for diagnostics/interchange; editing uses
    // bricks directly.
    [[nodiscard]] std::map<VoxelCoord, float> cells() const;
    // The whole field as bytes and back: version, voxel size, then each
    // brick (in coordinate order) as its key and 512 densities at 16 bits.
    // What a project keeps of a voxel sculpt.
    [[nodiscard]] std::vector<std::uint8_t> encode() const;
    [[nodiscard]] static SparseVoxelVolume
    decode(std::span<const std::uint8_t> bytes);
    // The separate pieces of material: samples at or above `iso`, grouped by
    // face-adjacent neighbours (the surface's own connectivity), largest
    // first and, between equals, by their lowest cell. Each lists its cells
    // in order.
    [[nodiscard]] std::vector<std::vector<VoxelCoord>>
    pieces(float iso = 0.5F) const;
    [[nodiscard]] std::size_t active_brick_count() const noexcept {
        return bricks_.size();
    }
    // The bricks' storage, not counting the hash table's own buckets.
    [[nodiscard]] std::size_t memory_bytes() const noexcept;

    static SparseVoxelVolume voxelize(const Mesh &mesh, float voxel_size);
    void boolean_union(const SparseVoxelVolume &other);
    void boolean_subtract(const SparseVoxelVolume &other);
    void boolean_intersect(const SparseVoxelVolume &other);
    // Re-extracts every brick. This is the reference definition of the surface
    // and the oracle the incremental path is tested against; interactive
    // callers want remesh() instead.
    [[nodiscard]] Mesh extract_surface(MeshId id,
                                       std::string name = "Voxel surface",
                                       float iso = 0.5F) const;
    // Same surface as extract_surface, but only bricks whose samples moved
    // since the last call are re-extracted. Changing iso discards the cache,
    // so a caller that alternates isovalues pays the full price each time.
    [[nodiscard]] Mesh remesh(MeshId id, std::string name = "Voxel surface",
                              float iso = 0.5F) const;
    // Diagnostics for the incremental path: how much work the next remesh
    // owes, and how many bricks currently hold cached geometry.
    [[nodiscard]] std::size_t dirty_brick_count() const noexcept {
        return dirty_.size();
    }
    [[nodiscard]] std::size_t cached_brick_count() const noexcept {
        return cache_.size();
    }

    // Per-chunk access for a renderer that keeps one buffer per brick. Brings
    // the cache up to date and reports every chunk that changed or vanished
    // since the previous call, so a dab costs the chunks it touched and
    // nothing else -- no pass over the whole surface, no upload of it.
    // remesh() shares the cache but does not consume the report, so an export
    // between frames cannot hide a change from the renderer.
    [[nodiscard]] ChunkChanges take_chunk_changes(float iso = 0.5F) const;
    // The cached chunk for `key`, or nullptr when that brick has no surface.
    // Valid until the next non-const call or refresh.
    [[nodiscard]] const SurfaceChunk *chunk(VoxelCoord key) const;
    // Every chunk that currently has a surface, brought up to date first. For
    // a renderer that lost its buffers and has to upload everything once.
    [[nodiscard]] std::vector<VoxelCoord> chunk_keys(float iso = 0.5F) const;
    // Density samples needed to shade the current surface within an inclusive
    // cell box. A lazy index of surface chunks skips solid interiors; edits
    // update only changed chunks. Nonzero `toward` selects front-facing
    // vertices. Returns unique cells in brick order for write locality.
    // Does not consume the renderer's report.
    [[nodiscard]] std::vector<VoxelCoord>
    surface_samples(VoxelCoord lo, VoxelCoord hi, Vec3 toward = {}) const;
    // Inclusive cell bounds of everything stored, rounded out to whole bricks,
    // or nullopt for an empty volume. Bounds raycasts and dabs to the content
    // itself.
    [[nodiscard]] std::optional<std::pair<VoxelCoord, VoxelCoord>>
    cell_bounds() const;
    // Copies the densities of the box [lo, lo + size) into `out`, x fastest,
    // one brick at a time. A brush reads its whole neighbourhood this way
    // instead of paying a hash lookup per cell and per neighbour.
    void gather(VoxelCoord lo, int nx, int ny, int nz,
                std::vector<float> &out) const;
    // What gather found in each brick it read, over the part of the brick
    // inside the box: every sample exactly 0 (an absent brick, or zeros),
    // every sample exactly 1, or anything else. Brushes use it to skip the
    // solid and empty space far from the surface without reading it.
    struct BrickClasses {
        enum : std::uint8_t { kMixed = 0, kEmpty = 1, kSolid = 2 };
        VoxelCoord first{};           // the lowest brick key of the box
        int nx{}, ny{}, nz{};         // bricks along each axis
        std::vector<std::uint8_t> of; // x fastest
        [[nodiscard]] std::uint8_t at(VoxelCoord key) const noexcept {
            const int x = key.x - first.x, y = key.y - first.y,
                      z = key.z - first.z;
            if (x < 0 || y < 0 || z < 0 || x >= nx || y >= ny || z >= nz)
                return kMixed;
            return of[static_cast<std::size_t>(x) +
                      static_cast<std::size_t>(nx) *
                          (static_cast<std::size_t>(y) +
                           static_cast<std::size_t>(ny) *
                               static_cast<std::size_t>(z))];
        }
    };
    void gather(VoxelCoord lo, int nx, int ny, int nz, std::vector<float> &out,
                BrickClasses &classes) const;

  private:
    struct Brick {
        std::array<float, 512> values{};
        std::size_t active{};
    };
    // Brick keys are looked up per sample on the extraction hot path, so they
    // are hashed rather than ordered; every ordered guarantee is restored
    // explicitly.
    struct BrickHash {
        std::size_t operator()(const VoxelCoord &cell) const noexcept;
    };
    void touch(VoxelCoord cell);
    void brick_added(VoxelCoord key) noexcept;
    bool set_densities_by_layer(std::span<const CellWrite> writes);
    void brick_removed(VoxelCoord key) noexcept;
    void invalidate_cache() noexcept;
    void refresh(float iso) const;
    void clear_surface_index() const;
    void update_surface_index(VoxelCoord key) const;
    [[nodiscard]] std::vector<VoxelCoord>
    surface_sample_keys(VoxelCoord lo, VoxelCoord hi) const;
    [[nodiscard]] SurfaceChunk extract_brick(VoxelCoord key, float iso) const;
    [[nodiscard]] std::map<VoxelCoord, SurfaceChunk>
    build_all(float iso) const;
    [[nodiscard]] Mesh
    assemble(MeshId id, std::string name,
             const std::map<VoxelCoord, SurfaceChunk> &geometry) const;
    float voxel_size_;
    std::unordered_map<VoxelCoord, Brick, BrickHash> bricks_;
    std::size_t active_voxels_{};
    // Pointer picking and every dab ask for bounds; only brick membership
    // changes invalidate them, not edits within an existing brick.
    mutable bool bounds_ready_ = false;
    mutable std::optional<std::pair<VoxelCoord, VoxelCoord>> bounds_cache_;
    // Extraction state. It is a pure function of the samples, so const
    // remesh() may rebuild it; ordered containers keep assembly order
    // independent of hashing.
    mutable std::map<VoxelCoord, SurfaceChunk> cache_;
    mutable std::set<VoxelCoord> dirty_;
    // Chunks refreshed since the renderer last took the report.
    mutable std::set<VoxelCoord> changed_;
    mutable bool rebuilt_{};
    // The brick range the last touched sample dirtied; a stroke walks one
    // region at a time, so this keeps the dirty set off the per-sample hot
    // path.
    mutable std::optional<std::pair<VoxelCoord, VoxelCoord>> touched_;
    mutable float cache_iso_{};
    mutable bool cache_ready_{};
    using SurfaceColumns = std::map<std::pair<std::int32_t, std::int32_t>,
                                    std::set<std::int32_t>>;
    mutable std::array<SurfaceColumns, 3> surface_columns_;
    struct SurfaceFootprint {
        VoxelCoord cell;
        std::uint32_t first{}, count{};
    };
    struct SurfaceSamples {
        std::vector<SurfaceFootprint> cells;
        std::vector<Vec3> normals;
    };
    [[nodiscard]] const SurfaceSamples &
    surface_footprints(VoxelCoord key) const;
    mutable std::map<VoxelCoord, SurfaceSamples> surface_samples_;
    mutable bool surface_index_ready_{};
};

// Half-width of the signed-distance band the field stores, in voxels. Density
// is `0.5 + d / (2 * kSculptBand)` clamped to 0..1, where `d` is the distance
// inside the surface measured in voxels, so 0.5 is the isosurface and the
// field saturates kSculptBand voxels either side of it.
//
// This is what makes displacement brushes possible at all. A binary occupancy
// field -- 1 inside, 0 outside, what voxelize() once wrote -- carries no
// distance, and a brush written as "lerp the scalar" can then only move the
// isosurface when a cell happens to cross 0.5. voxelize() now writes this band
// from the exact distance to the mesh. Measured, that left flatten at exactly
// zero effect over twenty dabs and clay/inflate at about one voxel. Brushes
// reconstruct the distance locally (see apply_sculpt_stroke) and write band
// values back, so the field becomes a real band wherever a brush has been.
inline constexpr float kSculptBand = 3.0F;
[[nodiscard]] constexpr float sculpt_distance_of(float density) {
    return (density - 0.5F) * (2.0F * kSculptBand);
}
[[nodiscard]] constexpr float sculpt_density_of(float distance) {
    const float d = 0.5F + distance / (2.0F * kSculptBand);
    return d < 0.0F ? 0.0F : (d > 1.0F ? 1.0F : d);
}

enum class SculptBrushMode : std::uint8_t {
    add,
    subtract,
    smooth,
    flatten,
    inflate,
    crease,
    clay_add,
    clay_strips,
    // Hard-surface three. Scrape and fill are the two halves of flatten -- one
    // only cuts down to the fitted plane, the other only fills up to it -- and
    // they invert into each other. Pinch is the odd one in this list: it moves
    // the surface sideways rather than along its normal, which is why it reads
    // the field somewhere other than the cell it writes.
    pinch,
    scrape,
    fill,
    // The alpha as true height: one stamp a press raises the surface by the
    // image's grey times the depth (strength times the radius) along its own
    // normal -- black leaves it where it is, white lifts it the whole depth --
    // or, inverted, sinks it. With no alpha the footprint is a smooth dome.
    height_stamp
};
// Appended, never reordered: the mode crosses the C API and the host bridge as
// its own number.
inline constexpr std::size_t kSculptBrushModeCount = 12;
enum class SculptFalloff : std::uint8_t { linear, smoothstep, constant };

// Greyscale (or RGB averaged to luma) image sampled in the dab plane as a
// multiplier on the existing falloff. Empty means identity: the radial
// footprint is unchanged. `scale` of 1 maps the image to the dab diameter;
// `follow_stroke` turns the U axis to the pointer step.
struct SculptAlpha {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> luma;
    float rotation{0.F};
    float scale{1.F};
    bool follow_stroke{false};
    [[nodiscard]] bool empty() const noexcept {
        return width == 0 || height == 0 ||
               luma.size() < static_cast<std::size_t>(width) * height;
    }
};

[[nodiscard]] SculptAlpha
sculpt_alpha_from_luma(std::uint32_t width, std::uint32_t height,
                       std::vector<std::uint8_t> luma, float rotation = 0.F,
                       float scale = 1.F, bool follow_stroke = false);
[[nodiscard]] SculptAlpha
sculpt_alpha_from_rgba8(std::uint32_t width, std::uint32_t height,
                        std::span<const std::uint8_t> rgba,
                        float rotation = 0.F, float scale = 1.F,
                        bool follow_stroke = false);
void sculpt_alpha_axes(Vec3 normal, Vec3 stroke, bool follow_stroke,
                       float rotation, Vec3 &along, Vec3 &across);
[[nodiscard]] float sculpt_alpha_weight(const SculptAlpha &alpha, Vec3 offset,
                                        Vec3 along, Vec3 across, float radius);

// Brush noise ("mud"): a strength multiplier from fractal value noise fixed in
// space, so passes over the same place agree and build a lumpy, broken-up
// surface. `amount` 0 is identity and 1 lets the noise reach zero; `feature`
// is the size of a lump in world units. Deterministic.
[[nodiscard]] float sculpt_noise(Vec3 p) noexcept; // 0..1
[[nodiscard]] float sculpt_noise_weight(Vec3 p, float amount,
                                        float feature) noexcept;

// Screen-space stencil: an image placed in the view, independent of the brush
// alpha. Empty or hidden is identity. Outside the image quad is also identity,
// so only the projected region darkens a stroke.
struct SculptStencil {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> luma;
    float center_x{0.5F};
    float center_y{0.5F};
    float scale{0.5F};
    float rotation{0.F};
    bool visible{true};
    [[nodiscard]] bool empty() const noexcept {
        return width == 0 || height == 0 ||
               luma.size() < static_cast<std::size_t>(width) * height;
    }
};

// Affine world-to-screen UV. `project` writes u,v typically in [0,1]; it
// fails when the point is behind the camera (w <= 0).
struct SculptScreenProjection {
    float m[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    [[nodiscard]] bool project(Vec3 world, float &u, float &v) const;
};

[[nodiscard]] SculptScreenProjection sculpt_ortho_xy(float min_x, float max_x,
                                                     float min_y, float max_y);
[[nodiscard]] SculptStencil
sculpt_stencil_from_luma(std::uint32_t width, std::uint32_t height,
                         std::vector<std::uint8_t> luma, float center_x = 0.5F,
                         float center_y = 0.5F, float scale = 0.5F,
                         float rotation = 0.F);
[[nodiscard]] float sculpt_stencil_weight(const SculptStencil &stencil,
                                          float u, float v);
[[nodiscard]] float
sculpt_stencil_weight(const SculptStencil &stencil, Vec3 world,
                      const SculptScreenProjection &screen);
// The stencil's image value (0..1) where `world` falls inside its quad;
// nothing outside it, behind the camera, or for an empty or hidden stencil.
[[nodiscard]] std::optional<float>
sculpt_stencil_sample(const SculptStencil &stencil, Vec3 world,
                      const SculptScreenProjection &screen);

// Strength is displacement per stroke: one pass at strength s moves the
// surface kSculptStrokeGain * s brush radii at the stroke's centre line,
// independent of spacing, voxel size and falloff. The default raises a visible
// ridge in one stroke -- about a seventh of the radius -- and a full bead in
// several.
inline constexpr float kSculptStrokeGain = 0.5F;
// The widest dab spacing, in brush radii. Past 2 the dabs stop touching, so
// an alpha (a scale, a rivet) is laid down as a row of separate prints.
inline constexpr float kSculptMaxSpacing = 3.0F;
inline constexpr float kSculptDefaultStrength = 0.3F;
// A rigid frame: an origin and orthonormal axes. As a brush's symmetry
// frame it is where mirror and radial symmetry act -- the sculpted object's
// origin and axes, in the world, since mirroring across world x = 0 put an
// off-centre object's mirrored dabs beside it, not on it. A SculptSession
// also keeps its grid in one (SculptSession::set_frame). The default is the
// world frame, for which local and world coordinates are identical.
struct SymmetryFrame {
    Vec3 origin{};
    std::array<Vec3, 3> axes{Vec3{1.F, 0.F, 0.F}, Vec3{0.F, 1.F, 0.F},
                             Vec3{0.F, 0.F, 1.F}};
    [[nodiscard]] Vec3 local_vector(Vec3 v) const noexcept {
        return {v.x * axes[0].x + v.y * axes[0].y + v.z * axes[0].z,
                v.x * axes[1].x + v.y * axes[1].y + v.z * axes[1].z,
                v.x * axes[2].x + v.y * axes[2].y + v.z * axes[2].z};
    }
    [[nodiscard]] Vec3 world_vector(Vec3 l) const noexcept {
        return {l.x * axes[0].x + l.y * axes[1].x + l.z * axes[2].x,
                l.x * axes[0].y + l.y * axes[1].y + l.z * axes[2].y,
                l.x * axes[0].z + l.y * axes[1].z + l.z * axes[2].z};
    }
    [[nodiscard]] Vec3 local_point(Vec3 p) const noexcept {
        return local_vector({p.x - origin.x, p.y - origin.y, p.z - origin.z});
    }
    [[nodiscard]] Vec3 world_point(Vec3 l) const noexcept {
        const Vec3 v = world_vector(l);
        return {v.x + origin.x, v.y + origin.y, v.z + origin.z};
    }
    // Mirrored across the frame's planes: bit 0 x, bit 1 y, bit 2 z.
    [[nodiscard]] static Vec3 flip(Vec3 l, unsigned axes_bits) noexcept {
        if ((axes_bits & 1U) != 0U)
            l.x = -l.x;
        if ((axes_bits & 2U) != 0U)
            l.y = -l.y;
        if ((axes_bits & 4U) != 0U)
            l.z = -l.z;
        return l;
    }
    [[nodiscard]] Vec3 mirror_point(Vec3 p,
                                    unsigned axes_bits) const noexcept {
        return axes_bits == 0U ? p
                               : world_point(flip(local_point(p), axes_bits));
    }
    [[nodiscard]] Vec3 mirror_vector(Vec3 v,
                                     unsigned axes_bits) const noexcept {
        return axes_bits == 0U
                   ? v
                   : world_vector(flip(local_vector(v), axes_bits));
    }
};

struct SculptBrush {
    SculptBrushMode mode{SculptBrushMode::add};
    float radius{0.5F};
    float strength{kSculptDefaultStrength};
    float spacing{0.2F}; // fraction of radius, up to kSculptMaxSpacing
    SculptFalloff falloff{SculptFalloff::smoothstep};
    // Inverted, a brush does its own opposite: add carves, subtract builds,
    // clay digs toward a plane below the surface instead of filling to one
    // above it, crease raises a ridge, inflate deflates, flatten pushes away
    // from its plane and smooth sharpens. The same inversion the surface
    // brushes carry, so Ctrl means the same thing in both sculpt modes.
    bool invert{false};
    bool symmetry_x{false};
    bool symmetry_y{false};
    bool symmetry_z{false};
    SymmetryFrame symmetry_frame{};
    // Pen response: effect scales with pressure^pressure_gamma. 1 is linear;
    // higher asks for a firmer press, lower for a lighter one.
    float pressure_gamma{1.0F};
    // When set, pressure also sizes the dab, from a fifth of the radius to all
    // of it.
    bool pressure_size{false};
    SculptAlpha alpha{};
};
struct SculptSample {
    Vec3 position;
    float pressure{1.0F};
};
struct VoxelChange {
    VoxelCoord cell;
    float before{};
    float after{};
};
struct SculptTransaction {
    std::vector<VoxelChange> changes;
};

[[nodiscard]] std::vector<SculptSample>
sample_sculpt_stroke(std::span<const SculptSample> control_points,
                     float spacing);
// `lead_in` is the way the stroke was heading before its first control
// point: a live stroke hands over a dab or two at a time, and without it a
// follow-stroke alpha on a call's first dab had no direction to turn to.
[[nodiscard]] SculptTransaction apply_sculpt_stroke(
    SparseVoxelVolume &volume, std::span<const SculptSample> control_points,
    const SculptBrush &brush, const SculptStencil *stencil = nullptr,
    const SculptScreenProjection *screen = nullptr, Vec3 lead_in = {});

namespace detail {
// Where apply_sculpt_stroke's dabs spend their time, summed per thread since
// the last reset: for dcc_sculpt_bench's phase breakdown, read on the thread
// that sculpted. A few clock reads a dab.
struct SculptPhaseTimes {
    double gather_ms{}, distance_ms{}, blur_ms{}, plane_ms{}, decide_ms{},
        write_ms{};
    // distance_ms split: seeding the cube, listing the band's edge, growing
    // the region, settling it, or (far propagation) the raster sweeps.
    double seed_ms{}, frontier_ms{}, grow_ms{}, settle_ms{}, sweep_ms{};
    std::uint64_t region_cells{};
    std::uint64_t dabs{}, cube_cells{}, writes{};
    // SculptSession::dab around the brush work: the whole stroke step
    // (apply_sculpt_stroke), then masking, clay, folding into the stroke's
    // undo record, and the effect note.
    double stroke_ms{}, mask_ms{}, clay_ms{}, merge_ms{}, note_ms{};
    double prologue_ms{}; // before the stroke step: screen, brush, bounds
};
[[nodiscard]] SculptPhaseTimes &sculpt_phase_times() noexcept;
// Whether dabs skip the uniformly empty or solid parts of their cube (on by
// default). The output is identical either way; the switch exists so a
// benchmark can time and compare both paths in one binary.
void set_sculpt_constant_tiles(bool on) noexcept;
// Whether a wide smooth blurs at half resolution (on by default). Off, it
// finds distances and blurs at full resolution, as it used to: the switch
// lets tests and benchmarks compare the two.
void set_sculpt_coarse_smooth(bool on) noexcept;
} // namespace detail

// Undoable sculpt edits with an optional append-only, crash-tolerant journal.
class VoxelSculptHistory {
  public:
    explicit VoxelSculptHistory(SparseVoxelVolume volume = SparseVoxelVolume{},
                                std::filesystem::path journal = {});
    void commit(std::span<const SculptSample> points,
                const SculptBrush &brush);
    [[nodiscard]] bool undo();
    [[nodiscard]] bool redo();
    [[nodiscard]] const SparseVoxelVolume &volume() const noexcept {
        return volume_;
    }
    [[nodiscard]] Mesh remesh(MeshId id, std::string name = "Sculpt") const;
    static VoxelSculptHistory recover(float voxel_size,
                                      const std::filesystem::path &journal);

  private:
    void apply_changes(const SculptTransaction &, bool forward);
    void append_journal(const SculptTransaction &) const;
    SparseVoxelVolume volume_;
    std::filesystem::path journal_;
    std::vector<SculptTransaction> undo_, redo_;
};

} // namespace dcc
