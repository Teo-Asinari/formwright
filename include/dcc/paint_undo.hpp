#pragma once

#include "dcc/tiled_image.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

// Tile history for GPU paint sessions.
//
// Texel edits are megabytes per stroke, so they must never enter the
// transactional scene journal. This is the same split Blender draws between
// image undo and global undo: one stroke (mouse-down to mouse-up) becomes one
// record holding the tiles it actually touched, across every channel, and the
// record moves atomically between the undo and redo stacks.
//
// Capture is sparse. A stroke crossing scattered UV islands snapshots only the
// tiles those islands cover, never the bounding rectangle spanning the empty
// atlas between them.
//
// Capture is also budgeted. A stroke that would exceed the budget stops
// recording and is marked non-undoable before any snapshot work happens;
// painting itself always succeeds.

inline constexpr std::uint32_t kPaintUndoTileSize = 128;
inline constexpr std::size_t kPaintUndoDefaultBudget =
    std::size_t{256} * 1024 * 1024;

// Clipped tile geometry, without channel identity: the six channels of one
// session share the same tile grid, so the geometry is computed once.
struct TileRect {
    std::uint32_t x{}, y{}, width{}, height{};
    auto operator<=>(const TileRect &) const = default;
};

struct TileKey {
    std::uint32_t channel{};
    std::uint32_t x{}, y{}, width{}, height{};
    auto operator<=>(const TileKey &) const = default;
};

struct TileImageSize {
    std::uint32_t width{}, height{};
};

// Deterministic, sorted, duplicate-free tile coverage of the given rectangles.
[[nodiscard]] std::vector<TileRect>
tile_geometry_for_rects(std::span<const ImageRegion> rects, TileImageSize size,
                        std::uint32_t tile_size = kPaintUndoTileSize);
[[nodiscard]] std::vector<TileKey>
tiles_for_rect(std::uint32_t channel, ImageRegion rect, TileImageSize size,
               std::uint32_t tile_size = kPaintUndoTileSize);
// The union of `rects` for every channel in `channels`, computed once.
[[nodiscard]] std::vector<TileKey>
tiles_for_channel_rects(std::span<const std::uint32_t> channels,
                        std::span<const ImageRegion> rects, TileImageSize size,
                        std::uint32_t tile_size = kPaintUndoTileSize);

// Which undo tiles a batch of dabs reached, one byte per tile, straight off
// the GPU. The dab pass already rasterises in UV space, so a second pass with
// the same predicate answers the question exactly; the alternative -- and what
// this replaces -- was projecting every triangle on the CPU, once per batch.
struct TileMask {
    std::uint32_t columns{}, rows{};
    std::vector<std::uint8_t>
        cells; // row-major, row 0 first; nonzero means touched
    [[nodiscard]] bool touched(std::uint32_t x,
                               std::uint32_t y) const noexcept {
        if (x >= columns || y >= rows)
            return false;
        const auto index = static_cast<std::size_t>(y) * columns + x;
        return index < cells.size() && cells[index] != 0;
    }
    [[nodiscard]] std::size_t count() const noexcept;
};

// Grow the mask by one tile in every direction. Coverage is rasterised at full
// texture resolution, so the mask cannot lose a tile the dab pass wrote; the
// halo is the margin that keeps undo conservative anyway, in the same spirit
// as the one-texel margin the CPU projection used to add per triangle.
[[nodiscard]] TileMask dilate_tile_mask(const TileMask &mask);

// The touched tiles as image regions, merging each row's runs into one region
// so the tile enumerator sees a handful of rectangles rather than hundreds.
// Scattered UV islands stay scattered: an untouched tile is never included.
[[nodiscard]] std::vector<ImageRegion>
tile_mask_regions(const TileMask &mask, TileImageSize size,
                  std::uint32_t tile_size = kPaintUndoTileSize);

using TileSnapshot = std::vector<std::uint8_t>;

// Storage the history reads and writes. The GPU session implements this with
// framebuffer readback and glTexSubImage2D; tests implement it over plain
// arrays, which is what keeps every rule below headlessly verifiable.
class TilePaintBackend {
  public:
    TilePaintBackend() = default;
    TilePaintBackend(const TilePaintBackend &) = default;
    TilePaintBackend(TilePaintBackend &&) = default;
    TilePaintBackend &operator=(const TilePaintBackend &) = default;
    TilePaintBackend &operator=(TilePaintBackend &&) = default;
    virtual ~TilePaintBackend() = default;
    // Exact cost of one snapshot, consulted before any capture happens.
    [[nodiscard]] virtual std::size_t
    snapshot_byte_size(const TileKey &) const = 0;
    [[nodiscard]] virtual TileSnapshot capture_tile(const TileKey &) = 0;
    // Results retain input order. Backends may batch transfers without
    // changing the sparse per-tile history representation.
    [[nodiscard]] virtual std::vector<TileSnapshot>
        capture_tiles(std::span<const TileKey>);
    virtual void restore_tile(const TileKey &, const TileSnapshot &) = 0;
    // A capture in two halves, so a GPU backend can queue its reads behind
    // the work already submitted and collect the bytes later, rather than
    // stall the stroke for them. begin_capture starts reading `keys` and
    // returns a ticket; finish_capture returns their snapshots in that order
    // (each ticket once); drop_capture abandons one. The texels captured are
    // those at begin_capture. The defaults capture at once and hold the
    // result.
    [[nodiscard]] virtual std::uint64_t
        begin_capture(std::span<const TileKey>);
    [[nodiscard]] virtual std::vector<TileSnapshot>
    finish_capture(std::uint64_t ticket);
    virtual void drop_capture(std::uint64_t ticket) noexcept;
    // Whether finish_capture would return without waiting. The default's
    // captures are always ready.
    [[nodiscard]] virtual bool capture_ready(std::uint64_t ticket);
    // Puts back one procedural state (see StateDelta). Backends that record
    // none never receive a call; the default reports the misuse.
    virtual void restore_state(std::uint32_t target, const std::string &state);

  private:
    std::map<std::uint64_t, std::vector<TileSnapshot>> held_;
    std::uint64_t next_ticket_{1};
};

// Capture adjacent tiles on the same channel/row with one rectangular read.
// The backend must support arbitrary rectangles with tightly packed texels.
// A `bytes_per_pixel` of 0 takes each run's depth from snapshot_byte_size,
// for backends whose channels differ in depth.
[[nodiscard]] std::vector<TileSnapshot>
capture_tile_row_runs(TilePaintBackend &, std::span<const TileKey>,
                      std::size_t bytes_per_pixel);

struct TileDelta {
    TileKey key;
    TileSnapshot before, after;
    [[nodiscard]] std::size_t byte_size() const noexcept {
        return before.size() + after.size();
    }
};

// A procedural edit -- a fill's graph or repeats, a mask stack -- is a few
// parameters, not texels: the texels are re-derived from them. So the record
// keeps the parameters, serialised by the caller, and undo hands them back to
// the backend to re-render. `target` names what they belong to (a layer).
struct StateDelta {
    std::uint32_t target{};
    std::string before, after;
    [[nodiscard]] std::size_t byte_size() const noexcept {
        return before.size() + after.size();
    }
};

// One undo step: the tiles a stroke touched, the procedural states an edit
// changed, or both. Tiles are restored before states on either direction.
struct StrokeRecord {
    std::uint64_t sequence{};
    std::string label;
    std::vector<TileDelta> deltas;
    std::vector<StateDelta> states;
    // The size of the snapshots still to arrive (TileHistory::collect_ready),
    // counted now so the budget sees the record's full size from the start.
    std::size_t pending_bytes{};
    [[nodiscard]] std::size_t byte_size() const noexcept;
};

class TileHistory {
  public:
    explicit TileHistory(
        std::size_t memory_budget_bytes = kPaintUndoDefaultBudget);

    [[nodiscard]] std::size_t memory_budget_bytes() const noexcept {
        return budget_;
    }
    [[nodiscard]] std::size_t byte_size() const noexcept { return bytes_; }
    [[nodiscard]] std::size_t undo_count() const noexcept {
        return undo_.size();
    }
    [[nodiscard]] std::size_t redo_count() const noexcept {
        return redo_.size();
    }
    [[nodiscard]] const StrokeRecord *last_undo() const noexcept;
    [[nodiscard]] const StrokeRecord *last_redo() const noexcept;

    // One stroke at a time. Beginning a stroke while one is open cancels
    // nothing and instead reports the programming error.
    void begin_stroke(std::string label);
    [[nodiscard]] bool stroke_open() const noexcept {
        return open_.has_value();
    }
    // False once the open stroke has been abandoned for exceeding the budget:
    // the caller keeps painting, the stroke is simply not undoable.
    [[nodiscard]] bool stroke_recording() const noexcept;
    [[nodiscard]] bool stroke_abandoned() const noexcept;
    [[nodiscard]] std::size_t stroke_tile_count() const noexcept;
    // What the open stroke's captures will hold, before and after.
    [[nodiscard]] std::size_t stroke_bytes() const noexcept {
        return open_ ? open_->estimated_bytes : 0;
    }

    // Capture the previous contents of every named tile that this stroke has
    // not already captured. Returns whether the stroke is still recording.
    bool touch_tiles(TilePaintBackend &, std::span<const TileKey>);
    bool touch_channel_rects(TilePaintBackend &,
                             std::span<const std::uint32_t> channels,
                             std::span<const ImageRegion> rects,
                             TileImageSize size,
                             std::uint32_t tile_size = kPaintUndoTileSize);

    // Closes the stroke. Returns the committed record, or nullptr when the
    // stroke captured nothing or was abandoned. The record goes on the stack
    // at once, full size; captures still in flight -- the stroke's last
    // befores and every after -- fill it in as they arrive (collect_ready),
    // and undo or redo waits for any that have not.
    const StrokeRecord *commit_stroke(TilePaintBackend &);
    // Fills in every committed record whose captures have arrived, waiting
    // for none. Returns whether any are still outstanding.
    bool collect_ready(TilePaintBackend &);
    [[nodiscard]] bool collecting() const noexcept {
        return !unresolved_.empty();
    }
    // Closes the stroke, restoring every captured tile and keeping no record.
    void cancel_stroke(TilePaintBackend &);

    // Records an already-applied procedural edit as one undo step. Deltas
    // whose before and after match are dropped; nothing is recorded when none
    // remain. Like a stroke, it drops the redo branch and counts against the
    // budget. Not allowed while a stroke is open.
    const StrokeRecord *push_states(std::string label,
                                    std::vector<StateDelta> states);
    // push_states for an edit made in many small steps, such as a value
    // nudged by a held key: when the newest undo step is the same edit --
    // the same label, states only, on the same targets, with no redo branch
    // above it -- it takes the new after states and keeps its before states,
    // so the steps undo as one. A merge that brings every state back to where
    // the step began removes the step. Returns the step, or nullptr when
    // there is none.
    const StrokeRecord *merge_states(std::string label,
                                     std::vector<StateDelta> states);

    bool undo(TilePaintBackend &);
    bool redo(TilePaintBackend &);
    void clear() noexcept;
    // clear, also abandoning the open stroke's unfinished captures.
    void clear(TilePaintBackend &) noexcept;

    // Every record either stack holds, oldest first, for callers that keep
    // resources alive on the history's behalf.
    [[nodiscard]] std::span<const StrokeRecord> undo_records() const noexcept {
        return undo_;
    }
    [[nodiscard]] std::span<const StrokeRecord> redo_records() const noexcept {
        return redo_;
    }

  private:
    struct OpenStroke {
        std::string label{};
        std::map<TileKey, TileSnapshot> before{};
        // Captures begun and not yet collected, and the tiles they hold.
        struct Pending {
            std::uint64_t ticket{};
            std::vector<TileKey> keys{};
        };
        std::vector<Pending> pending{};
        std::set<TileKey> pending_keys{};
        std::size_t estimated_bytes{};
        bool abandoned{};
    };
    // Collects every pending capture into `before`.
    static void settle(TilePaintBackend &, OpenStroke &);
    // A committed record's capture still in flight: which record, which
    // side, and which of its deltas take the snapshots, in order.
    struct Unresolved {
        std::uint64_t ticket{}, sequence{};
        bool after{};
        std::vector<std::size_t> deltas;
    };
    void collect(TilePaintBackend &, bool wait);
    std::vector<Unresolved> unresolved_;
    static void drop_pending(TilePaintBackend &, OpenStroke &) noexcept;
    void apply(TilePaintBackend &, const StrokeRecord &, bool before);
    const StrokeRecord *push(StrokeRecord record);

    std::size_t budget_{};
    std::size_t bytes_{};
    std::uint64_t sequence_{};
    std::vector<StrokeRecord> undo_, redo_;
    std::optional<OpenStroke> open_;
};

// --- layer structure --------------------------------------------------------
// Deleting and reordering layers are undo steps too. Records address layers by
// a session-unique id rather than by position, so a stroke still restores its
// own layer after the stack is rearranged; the stack's shape is then one more
// procedural state, under a target no layer id can take. A deleted layer's
// textures stay alive while any recorded order still lists it, which is what
// lets undo bring it back without holding its texels in the history.
inline constexpr std::uint32_t kLayerOrderTarget = 0xFFFFFFFFU;

struct LayerOrder {
    std::vector<std::uint32_t> ids; // bottom of the stack first
    std::uint32_t active{};         // an id in `ids`
    auto operator<=>(const LayerOrder &) const = default;
};

[[nodiscard]] std::string encode_layer_order(const LayerOrder &);
// Throws std::invalid_argument on anything encode_layer_order cannot have
// written: an empty or duplicated id list, or an active id not in it.
[[nodiscard]] LayerOrder decode_layer_order(std::string_view);

// Every layer id some recorded order lists, on either side of either stack.
// A deleted layer outside this set can never come back, so its resources can
// go.
[[nodiscard]] std::vector<std::uint32_t>
layer_ids_held_by(const TileHistory &);

} // namespace dcc
