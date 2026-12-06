#pragma once
// Custom surface relief painted from brush images onto a voxel sculpt, with
// no UVs: a sparse height field in the object's own space, finer than the
// voxels and independent of their grid, so it survives remeshing, moving the
// object and reopening the project.
//
// The field is cut into cubic cells. A cell the surface passes through holds
// three small height patches, one per axis, each the heights seen looking
// down that axis across the cell (kReliefTexels square, plus a border of
// kReliefPad copied from the neighbouring cells). The surface reads them as
// the built-in detail patterns are read (dcc/detail_maps.hpp): triplanar,
// each projection's slope weighted by the normal's fourth power, along the
// surface. Height only bends the shading normal; it never moves geometry.
//
// Renderers read a packed copy (ReliefPack): an open-addressed table from
// cell to tile, and per tile each projection's slopes as two signed 16-bit
// values a word. relief_glsl() and ReliefSampler evaluate it identically.
//
// A cell may also carry paint: per texel, in the heights' layout and with
// the same borders, a colour, roughness and metallic and how much of the
// surface it covers. It is the sharp surface finish over the voxel paint
// (which carving reveals), so paint detail does not need a dense voxel
// grid. Cells without paint store none.
#include "dcc/core.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace dcc {

inline constexpr int kReliefTexels = 8;
inline constexpr int kReliefPad = 2;
inline constexpr int kReliefSide = kReliefTexels + 2 * kReliefPad;
inline constexpr std::size_t kReliefAxisTexels =
    static_cast<std::size_t>(kReliefSide) * kReliefSide;
inline constexpr std::size_t kReliefPatchTexels = 3 * kReliefAxisTexels;
// Stored heights are whole quanta of a cell: cell / kReliefQuanta each.
inline constexpr float kReliefQuanta = 2048.F;
// Slopes in the packed form are whole units of 1 / kReliefSlopeScale.
inline constexpr float kReliefSlopeScale = 4096.F;
// The packed form keeps slopes for the core plus one texel either side.
inline constexpr int kReliefSlopeSide = kReliefTexels + 2;
inline constexpr std::size_t kReliefSlopeWords =
    3 * static_cast<std::size_t>(kReliefSlopeSide) * kReliefSlopeSide;
// A packed tile: its slopes, then one word linking its paint block (a word
// offset from the layer's first tile word, kReliefNoTile for none).
inline constexpr std::size_t kReliefTileWords = kReliefSlopeWords + 1;
// A packed paint block: per projection, the same texels as the slopes, two
// words each -- R, G, B and coverage a byte each, then roughness and
// metallic.
inline constexpr std::size_t kReliefPaintWords = 2 * kReliefSlopeWords;
inline constexpr std::uint32_t kReliefNoTile = 0xFFFFFFFFU;

using ReliefHeights = std::array<std::int16_t, kReliefPatchTexels>;

// One texel of relief paint. Colour is sRGB, as VoxelPbr's; it is straight
// (not multiplied by coverage), so a texel nothing covers has no colour to
// speak of and readers weigh texels by coverage when filtering.
struct ReliefPaintTexel {
    std::array<std::uint8_t, 3> color{};
    std::uint8_t coverage{};
    std::uint8_t roughness{};
    std::uint8_t metallic{};
    auto operator<=>(const ReliefPaintTexel &) const = default;
};

// Relief paint as a renderer reads it at a point: sRGB colour 0..1,
// roughness and metallic, and how much of the surface it covers.
struct ReliefPaintRead {
    Vec3 color{};
    float roughness{};
    float metallic{};
    float coverage{};
};

struct ReliefPatch {
    ReliefHeights height{};
    // Empty, or kReliefPatchTexels texels laid out as `height` is.
    std::vector<ReliefPaintTexel> paint;
    [[nodiscard]] bool painted() const noexcept { return !paint.empty(); }
    bool operator==(const ReliefPatch &) const = default;
};

// An affine map, row-major 3x4: from a sculpt's space into the relief's
// (the object's own space).
struct ReliefFrame {
    std::array<float, 12> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    [[nodiscard]] Vec3 point(Vec3 p) const noexcept;
    [[nodiscard]] Vec3 vector(Vec3 v) const noexcept;
    // A normal carried across (the inverse transpose), unit length.
    [[nodiscard]] Vec3 normal(Vec3 n) const noexcept;
    // The other way; the identity for a singular map.
    [[nodiscard]] ReliefFrame inverse() const noexcept;
    // How much it scales lengths on average (the cube root of the
    // determinant's size).
    [[nodiscard]] float scale() const noexcept;
};

// A cell's surface, estimated by the caller: a point on it and its outward
// unit normal, both in the relief's space.
struct ReliefPlane {
    Vec3 point;
    Vec3 normal;
};

// One stamp. `profile` reads the brush image at a point in the relief's
// space: nothing where the point is outside the image, else 0..1. Raise
// moves each height up toward profile * depth, lower down toward
// -profile * depth, never past what is there (overlapping stamps unite
// instead of erasing each other); both by `opacity`, and a profile of
// zero changes nothing. Erase pulls heights toward flat by opacity times
// the profile, which is then the brush's falloff.
//
// Lay sets a height rather than adding one: `profile` is then a signed
// target, -1..1 of `depth`, and `weight` (0..1, the brush's falloff) how far
// toward it each height moves, by `opacity`. A pattern's relief is laid
// this way, centred on the surface, so it fades into unpainted surface at
// the rim with no step.
struct ReliefStamp {
    enum class Mode : std::uint8_t { raise, lower, erase, lay };
    Mode mode{Mode::raise};
    float opacity{1.F};
    float depth{}; // in the relief's units
    std::function<std::optional<float>(Vec3)> profile;
    std::function<float(Vec3)> weight; // lay only
};

// One paint stamp. `sample` reads the brush at a point in the relief's
// space: nothing where it does not reach, else the paint there and its
// weight 0..1 (the brush image and falloff). Paint lays the sample over
// what is there by opacity times weight (coverage rises toward full, the
// armed channels toward the sample's); a channel not armed keeps what the
// texel holds, or where nothing covered it yet takes the sample's, so a
// caller arming only some channels samples the rest from beneath. Erase
// lowers coverage by opacity times weight and leaves the channels.
//
// Tint moves paint the layer already holds as the paint beneath it moves:
// each armed channel shifts by opacity times weight times the sample's
// value less its `base` (what the voxels beneath hold there), clamped. A
// pattern's detail over the voxels rides on them through a flat coat,
// instead of being painted out. Coverage stays; texels nothing covers are
// left, the voxels showing there already.
struct ReliefPaintSample {
    std::array<std::uint8_t, 3> color{255, 255, 255};
    std::uint8_t roughness{128};
    std::uint8_t metallic{};
    float weight{1.F};
    // Tint only: the paint beneath, which the sample is the new value of.
    std::array<std::uint8_t, 3> base_color{};
    std::uint8_t base_roughness{};
    std::uint8_t base_metallic{};
};
struct ReliefPaintStamp {
    enum class Mode : std::uint8_t { paint, erase, tint };
    Mode mode{Mode::paint};
    float opacity{1.F};
    bool color{true};
    bool roughness{true};
    bool metallic{true};
    std::function<std::optional<ReliefPaintSample>(Vec3)> sample;
};

struct ReliefChange {
    VoxelCoord cell;
    std::optional<ReliefPatch> before;
    std::optional<ReliefPatch> after;
};

struct ReliefCellHash {
    [[nodiscard]] std::size_t operator()(VoxelCoord c) const noexcept {
        return static_cast<std::size_t>(
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) *
                0x9E3779B97F4A7C15ULL ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.y)) *
                0xC2B2AE3D27D4EB4FULL ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.z)) *
                0x165667B19E3779F9ULL);
    }
};
class SurfaceRelief;
// What stamps changed since it was cleared: each patch as it first was. A
// stroke keeps one across its dabs, so a patch is copied once a stroke, not
// once a dab; changes() then pairs each with the relief as it stands.
struct ReliefRecord {
    std::unordered_map<VoxelCoord, std::optional<ReliefPatch>, ReliefCellHash>
        before;
    [[nodiscard]] std::vector<ReliefChange>
    changes(const SurfaceRelief &relief) const;
    [[nodiscard]] bool empty() const noexcept { return before.empty(); }
};

class SurfaceRelief {
  public:
    SurfaceRelief() = default;
    explicit SurfaceRelief(float cell);
    [[nodiscard]] float cell() const noexcept { return cell_; }
    [[nodiscard]] bool empty() const noexcept { return patches_.empty(); }
    [[nodiscard]] std::size_t patch_count() const noexcept {
        return patches_.size();
    }
    [[nodiscard]] const ReliefPatch *patch(VoxelCoord cell) const;
    // The cells around `point` a surface there can read: the cell holding
    // it and those whose border reaches it.
    [[nodiscard]] VoxelCoord cell_of(Vec3 point) const noexcept;

    // Writes one stamp into `cells` (created as needed), each cell's texels
    // placed on the surface `plane` reports for it. Cells it reports none
    // for, or whose cube that surface does not cross, are skipped, as are
    // projections the surface hardly faces (they read nearly nothing).
    // Borders are copied from the neighbouring cells, or extend the cell's
    // own edge where there is none. Cells are worked on in parallel, so
    // `plane` and `stamp.profile` must be safe to call concurrently.
    // Returns an undo record: each patch that changed, before and after.
    [[nodiscard]] std::vector<ReliefChange>
    stamp(std::span<const VoxelCoord> cells,
          const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
          const ReliefStamp &stamp);
    // The same, adding to `record` each patch's state before its first
    // change there; returns whether anything changed.
    bool
    stamp(std::span<const VoxelCoord> cells,
          const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
          const ReliefStamp &stamp, ReliefRecord &record);
    // The same for paint: texels are placed as a relief stamp places them,
    // and cells it paints take paint (and their neighbours borders of it).
    // A cell whose paint is erased everywhere stores none again.
    bool
    paint(std::span<const VoxelCoord> cells,
          const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
          const ReliefPaintStamp &stamp, ReliefRecord &record);
    [[nodiscard]] std::vector<ReliefChange>
    paint(std::span<const VoxelCoord> cells,
          const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
          const ReliefPaintStamp &stamp);
    // Removes `cells`' patches, heights and paint, and rewrites the borders
    // their neighbours copied from them; adds each patch's state before its
    // first change to `record`. Returns whether anything was removed.
    bool erase_cells(std::span<const VoxelCoord> cells, ReliefRecord &record);
    void undo(std::span<const ReliefChange> changes);
    void redo(std::span<const ReliefChange> changes);

    // A stored height in the relief's units: axis 0 x (patch over y, z),
    // 1 y (over x, z), 2 z (over x, y); `i`, `j` include the border.
    [[nodiscard]] float height(VoxelCoord cell, int axis, int i, int j) const;
    // A stored paint texel, indexed as height(); nothing covers it (a zero
    // texel) where the cell has no paint.
    [[nodiscard]] ReliefPaintTexel paint_texel(VoxelCoord cell, int axis,
                                               int i, int j) const;
    // Whether any cell carries paint.
    [[nodiscard]] bool painted() const;
    // The paint there, as the renderers read it (from the packed form).
    [[nodiscard]] ReliefPaintRead paint_at(Vec3 point, Vec3 normal) const;
    // The normal bent by the relief at `point` (unit `normal` there), both in
    // the relief's space; the normal itself where there is none. As the
    // renderers compute it (from the packed slopes).
    [[nodiscard]] Vec3 bend(Vec3 point, Vec3 normal) const;

    // Cells whose patches changed since the last call (any cause).
    [[nodiscard]] std::vector<VoxelCoord> take_changed();
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    // Whether any patch may carry paint (cheap; never wrongly false).
    [[nodiscard]] bool maybe_painted() const noexcept {
        return maybe_painted_;
    }

    // Every patch, in no particular order.
    template <class F> void each(F &&visit) const {
        for (const auto &[cell, patch] : patches_)
            visit(cell, patch);
    }

    // Versioned, deterministic; decode throws on malformed input.
    [[nodiscard]] std::vector<std::uint8_t> encode() const;
    [[nodiscard]] static SurfaceRelief
    decode(std::span<const std::uint8_t> bytes);

  private:
    // Places each texel of a stamp; `write(point, texel, current, edit)`
    // reads the patch as it stands and calls `edit()` for a writable copy
    // only when it changes something.
    template <class Write>
    bool stamp_texels(
        std::span<const VoxelCoord> cells,
        const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
        ReliefRecord &record, Write &&write);
    void put(VoxelCoord cell, const std::optional<ReliefPatch> &value);
    void refresh_border(VoxelCoord cell, ReliefPatch &patch) const;
    float cell_{};
    std::unordered_map<VoxelCoord, ReliefPatch, ReliefCellHash> patches_;
    std::vector<VoxelCoord> changed_;
    std::uint64_t revision_{};
    // Whether any patch may carry paint: once set, stamps keep paint
    // borders up to date; until then they skip that work.
    bool maybe_painted_{};
};

// A patch's packed tile: its slopes, its paint link left as none (the
// packer fills it in).
[[nodiscard]] std::array<std::uint32_t, kReliefTileWords>
relief_tile_words(const ReliefPatch &patch);
// A painted patch's packed paint block.
[[nodiscard]] std::array<std::uint32_t, kReliefPaintWords>
relief_paint_words(const ReliefPatch &patch);
[[nodiscard]] std::uint32_t relief_hash(VoxelCoord cell) noexcept;

// Every layer's tables and tiles. `table` begins with the layer count, then
// four words a layer -- its first table entry (a word index into `table`),
// its table mask, its first tile word (into `tiles`) and its cell size's
// float bits -- then the tables: four words an entry, x, y, z and the
// tile's word offset from the layer's first tile word (kReliefNoTile when
// empty). A painted tile's paint block sits in `tiles` too, wherever its
// link says. Layers are numbered from 1, as a vertex's
// relief byte names them (0 none). A missing layer packs as empty.
struct ReliefPack {
    std::vector<std::uint32_t> table;
    std::vector<std::uint32_t> tiles;
    [[nodiscard]] bool empty() const noexcept {
        return table.empty() || table[0] == 0;
    }
};
[[nodiscard]] ReliefPack
pack_reliefs(std::span<const SurfaceRelief *const> layers);
// One layer's open-addressed table entries (the part after the header):
// `tiles` pairs each cell with its tile's word offset.
[[nodiscard]] std::vector<std::uint32_t> relief_table_entries(
    std::span<const std::pair<VoxelCoord, std::uint32_t>> tiles,
    std::uint32_t &mask);

// The packed form evaluated on the CPU, as relief_glsl() does on the GPU.
class ReliefSampler {
  public:
    ReliefSampler() = default;
    explicit ReliefSampler(ReliefPack pack) : pack_(std::move(pack)) {}
    [[nodiscard]] Vec3 bend(std::uint32_t layer, Vec3 point,
                            Vec3 normal) const;
    // The relief's paint at `point` (unit `normal`), triplanar as bend
    // reads slopes, bilinear within a projection and weighted by coverage.
    // Coverage 0 where there is none.
    [[nodiscard]] ReliefPaintRead paint(std::uint32_t layer, Vec3 point,
                                        Vec3 normal) const;
    [[nodiscard]] bool empty() const noexcept { return pack_.empty(); }
    [[nodiscard]] const ReliefPack &pack() const noexcept { return pack_; }

  private:
    ReliefPack pack_;
};

// GLSL defining `vec3 relief_bend(uint layer, vec3 p, vec3 n)` and
// `vec4 relief_paint(uint layer, vec3 p, vec3 n, out vec2 rough_metal)`
// (sRGB colour and coverage). `table` and
// `tile` are expressions of an unsigned index `i` reading those words, e.g.
// "texelFetch(relief_table, int(i)).r" or "paint[base + i]".
[[nodiscard]] std::string relief_glsl(const std::string &table,
                                      const std::string &tile);

} // namespace dcc
