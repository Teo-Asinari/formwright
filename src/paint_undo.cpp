#include "dcc/paint_undo.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <utility>

namespace dcc {
namespace {

void collect_tiles(std::vector<TileRect> &out, ImageRegion rect,
                   TileImageSize size, std::uint32_t tile_size) {
    const std::uint64_t x0 = std::min<std::uint64_t>(rect.x, size.width);
    const std::uint64_t y0 = std::min<std::uint64_t>(rect.y, size.height);
    const std::uint64_t x1 = std::min<std::uint64_t>(
        std::uint64_t{rect.x} + rect.width, size.width);
    const std::uint64_t y1 = std::min<std::uint64_t>(
        std::uint64_t{rect.y} + rect.height, size.height);
    if (x1 <= x0 || y1 <= y0)
        return;
    const std::uint64_t step = tile_size;
    for (std::uint64_t ty = y0 / step; ty <= (y1 - 1) / step; ++ty)
        for (std::uint64_t tx = x0 / step; tx <= (x1 - 1) / step; ++tx) {
            const auto px = static_cast<std::uint32_t>(tx * step);
            const auto py = static_cast<std::uint32_t>(ty * step);
            // Border tiles are clipped, so a tile never names texels off the
            // image.
            out.push_back({px, py, std::min(tile_size, size.width - px),
                           std::min(tile_size, size.height - py)});
        }
}

void sort_unique(std::vector<TileRect> &v) {
    std::ranges::sort(v);
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

} // namespace

std::vector<TileRect>
tile_geometry_for_rects(std::span<const ImageRegion> rects, TileImageSize size,
                        std::uint32_t tile_size) {
    if (tile_size == 0)
        throw std::invalid_argument("tile size must be positive");
    std::vector<TileRect> out;
    if (size.width == 0 || size.height == 0)
        return out;
    for (const auto &rect : rects)
        collect_tiles(out, rect, size, tile_size);
    // Deduplication is what makes capture sparse: two rectangles on distant UV
    // islands contribute their own tiles and nothing in between, while
    // overlapping rectangles never pay for the same tile twice.
    sort_unique(out);
    return out;
}

std::size_t TileMask::count() const noexcept {
    std::size_t total = 0;
    for (const auto cell : cells)
        if (cell != 0)
            ++total;
    return total;
}

TileMask dilate_tile_mask(const TileMask &mask) {
    TileMask out{mask.columns, mask.rows,
                 std::vector<std::uint8_t>(
                     static_cast<std::size_t>(mask.columns) * mask.rows,
                     std::uint8_t{0})};
    if (mask.columns == 0 || mask.rows == 0)
        return out;
    for (std::uint32_t y = 0; y < mask.rows; ++y)
        for (std::uint32_t x = 0; x < mask.columns; ++x) {
            if (!mask.touched(x, y))
                continue;
            const std::uint32_t y0 = y == 0 ? 0 : y - 1;
            const std::uint32_t x0 = x == 0 ? 0 : x - 1;
            const std::uint32_t y1 = std::min(y + 1, mask.rows - 1);
            const std::uint32_t x1 = std::min(x + 1, mask.columns - 1);
            for (std::uint32_t ny = y0; ny <= y1; ++ny)
                for (std::uint32_t nx = x0; nx <= x1; ++nx)
                    out.cells[static_cast<std::size_t>(ny) * out.columns +
                              nx] = 1;
        }
    return out;
}

std::vector<ImageRegion> tile_mask_regions(const TileMask &mask,
                                           TileImageSize size,
                                           std::uint32_t tile_size) {
    if (tile_size == 0)
        throw std::invalid_argument("tile size must be positive");
    std::vector<ImageRegion> out;
    for (std::uint32_t y = 0; y < mask.rows; ++y) {
        const std::uint64_t top = std::uint64_t{y} * tile_size;
        if (top >= size.height)
            break;
        const auto height = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(tile_size, size.height - top));
        std::uint32_t run = 0;
        for (std::uint32_t x = 0; x <= mask.columns; ++x) {
            const bool set = x < mask.columns && mask.touched(x, y) &&
                             std::uint64_t{x} * tile_size < size.width;
            if (set) {
                ++run;
                continue;
            }
            if (run != 0) {
                const std::uint64_t left = std::uint64_t{x - run} * tile_size;
                const auto width =
                    static_cast<std::uint32_t>(std::min<std::uint64_t>(
                        std::uint64_t{run} * tile_size, size.width - left));
                out.push_back({static_cast<std::uint32_t>(left),
                               static_cast<std::uint32_t>(top), width,
                               height});
                run = 0;
            }
        }
    }
    return out;
}

std::vector<TileKey> tiles_for_rect(std::uint32_t channel, ImageRegion rect,
                                    TileImageSize size,
                                    std::uint32_t tile_size) {
    const std::array<ImageRegion, 1> one{rect};
    const auto geometry = tile_geometry_for_rects(one, size, tile_size);
    std::vector<TileKey> out;
    out.reserve(geometry.size());
    for (const auto &t : geometry)
        out.push_back({channel, t.x, t.y, t.width, t.height});
    return out;
}

std::vector<TileKey>
tiles_for_channel_rects(std::span<const std::uint32_t> channels,
                        std::span<const ImageRegion> rects, TileImageSize size,
                        std::uint32_t tile_size) {
    const auto geometry = tile_geometry_for_rects(rects, size, tile_size);
    std::vector<TileKey> out;
    out.reserve(geometry.size() * channels.size());
    for (const auto channel : channels)
        for (const auto &t : geometry)
            out.push_back({channel, t.x, t.y, t.width, t.height});
    return out;
}

std::vector<TileSnapshot>
TilePaintBackend::capture_tiles(std::span<const TileKey> keys) {
    std::vector<TileSnapshot> out;
    out.reserve(keys.size());
    for (const auto &key : keys)
        out.push_back(capture_tile(key));
    return out;
}

std::vector<TileSnapshot> capture_tile_row_runs(TilePaintBackend &backend,
                                                std::span<const TileKey> keys,
                                                std::size_t bytes_per_pixel) {
    std::vector<std::size_t> order(keys.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
        const auto &x = keys[a];
        const auto &y = keys[b];
        return std::array{x.channel, x.y, x.height, x.x, x.width} <
               std::array{y.channel, y.y, y.height, y.x, y.width};
    });
    std::vector<TileSnapshot> out(keys.size());
    for (std::size_t first = 0; first < order.size();) {
        auto run = keys[order[first]];
        std::size_t end = first + 1;
        while (end < order.size()) {
            const auto &next = keys[order[end]];
            if (next.channel != run.channel || next.y != run.y ||
                next.height != run.height ||
                std::uint64_t{run.x} + run.width != next.x ||
                std::uint64_t{run.width} + next.width > UINT32_MAX)
                break;
            run.width += next.width;
            ++end;
        }
        auto pixels = backend.capture_tile(run);
        // 0 asks the backend, run by run: channels may differ in depth.
        const std::size_t bpp =
            bytes_per_pixel != 0
                ? bytes_per_pixel
                : backend.snapshot_byte_size(run) /
                      std::max<std::size_t>(
                          static_cast<std::size_t>(run.width) * run.height, 1);
        if (bpp == 0)
            throw std::invalid_argument("empty pixel format");
        const auto stride = static_cast<std::size_t>(run.width) * bpp;
        if (pixels.size() != stride * run.height)
            throw std::runtime_error(
                "paint backend returned an invalid snapshot");
        for (auto i = first; i < end; ++i) {
            const auto index = order[i];
            const auto &key = keys[index];
            const auto row_bytes = static_cast<std::size_t>(key.width) * bpp;
            auto &tile = out[index];
            tile.resize(row_bytes * key.height);
            for (std::size_t row = 0; row < key.height; ++row)
                std::copy_n(pixels.data() + row * stride +
                                static_cast<std::size_t>(key.x - run.x) * bpp,
                            row_bytes, tile.data() + row * row_bytes);
        }
        first = end;
    }
    return out;
}

std::size_t StrokeRecord::byte_size() const noexcept {
    std::size_t total = pending_bytes;
    for (const auto &delta : deltas)
        total += delta.byte_size();
    for (const auto &state : states)
        total += state.byte_size();
    return total;
}

std::uint64_t TilePaintBackend::begin_capture(std::span<const TileKey> keys) {
    const auto ticket = next_ticket_++;
    held_.emplace(ticket, capture_tiles(keys));
    return ticket;
}
std::vector<TileSnapshot>
TilePaintBackend::finish_capture(std::uint64_t ticket) {
    const auto it = held_.find(ticket);
    if (it == held_.end())
        throw std::logic_error("unknown paint capture");
    auto out = std::move(it->second);
    held_.erase(it);
    return out;
}
void TilePaintBackend::drop_capture(std::uint64_t ticket) noexcept {
    held_.erase(ticket);
}
bool TilePaintBackend::capture_ready(std::uint64_t /*ticket*/) { return true; }

void TilePaintBackend::restore_state(std::uint32_t /*target*/,
                                     const std::string & /*state*/) {
    throw std::logic_error("this paint backend records no procedural state");
}

TileHistory::TileHistory(std::size_t memory_budget_bytes)
    : budget_(memory_budget_bytes) {}

const StrokeRecord *TileHistory::last_undo() const noexcept {
    return undo_.empty() ? nullptr : &undo_.back();
}
const StrokeRecord *TileHistory::last_redo() const noexcept {
    return redo_.empty() ? nullptr : &redo_.back();
}

void TileHistory::begin_stroke(std::string label) {
    if (open_)
        throw std::logic_error("a paint stroke is already open");
    open_ = OpenStroke{.label = std::move(label)};
}

bool TileHistory::stroke_recording() const noexcept {
    return open_ && !open_->abandoned;
}
bool TileHistory::stroke_abandoned() const noexcept {
    return open_ && open_->abandoned;
}
std::size_t TileHistory::stroke_tile_count() const noexcept {
    return open_ ? open_->before.size() + open_->pending_keys.size() : 0;
}

void TileHistory::settle(TilePaintBackend &backend, OpenStroke &stroke) {
    auto pending = std::move(stroke.pending);
    stroke.pending.clear();
    stroke.pending_keys.clear();
    for (std::size_t p = 0; p < pending.size(); ++p) {
        std::vector<TileSnapshot> snapshots;
        try {
            snapshots = backend.finish_capture(pending[p].ticket);
        } catch (...) {
            for (std::size_t q = p + 1; q < pending.size(); ++q)
                backend.drop_capture(pending[q].ticket);
            throw;
        }
        if (snapshots.size() != pending[p].keys.size()) {
            for (std::size_t q = p + 1; q < pending.size(); ++q)
                backend.drop_capture(pending[q].ticket);
            throw std::runtime_error("invalid paint capture batch");
        }
        for (std::size_t i = 0; i < snapshots.size(); ++i)
            stroke.before.emplace(pending[p].keys[i], std::move(snapshots[i]));
    }
}

void TileHistory::drop_pending(TilePaintBackend &backend,
                               OpenStroke &stroke) noexcept {
    for (const auto &pending : stroke.pending)
        backend.drop_capture(pending.ticket);
    stroke.pending.clear();
    stroke.pending_keys.clear();
}

bool TileHistory::touch_tiles(TilePaintBackend &backend,
                              std::span<const TileKey> keys) {
    if (!open_)
        throw std::logic_error("no paint stroke is open");
    auto &stroke = *open_;
    if (stroke.abandoned)
        return false;
    // The same tile is commonly named by several dabs or several triangle
    // bounds in one batch; counting it more than once could reject a stroke
    // that fits.
    std::vector<TileKey> fresh(keys.begin(), keys.end());
    std::ranges::sort(fresh);
    fresh.erase(std::unique(fresh.begin(), fresh.end()), fresh.end());
    std::erase_if(fresh, [&](const TileKey &key) {
        return stroke.before.contains(key) ||
               stroke.pending_keys.contains(key);
    });
    if (fresh.empty())
        return true;
    std::size_t added = 0;
    for (const auto &key : fresh)
        added += 2 * backend.snapshot_byte_size(key); // before + after
    if (stroke.estimated_bytes + added > budget_) {
        // Reject before doing any capture work: an oversized stroke costs
        // nothing but still paints.
        drop_pending(backend, stroke);
        stroke.before.clear();
        stroke.estimated_bytes = 0;
        stroke.abandoned = true;
        return false;
    }
    const auto ticket = backend.begin_capture(fresh);
    stroke.estimated_bytes += added;
    stroke.pending_keys.insert(fresh.begin(), fresh.end());
    stroke.pending.push_back({ticket, std::move(fresh)});
    return true;
}

bool TileHistory::touch_channel_rects(TilePaintBackend &backend,
                                      std::span<const std::uint32_t> channels,
                                      std::span<const ImageRegion> rects,
                                      TileImageSize size,
                                      std::uint32_t tile_size) {
    const auto keys =
        tiles_for_channel_rects(channels, rects, size, tile_size);
    return touch_tiles(backend, keys);
}

const StrokeRecord *TileHistory::commit_stroke(TilePaintBackend &backend) {
    if (!open_)
        throw std::logic_error("no paint stroke is open");
    auto stroke = std::move(*open_);
    open_.reset();
    if (stroke.abandoned) {
        drop_pending(backend, stroke);
        return nullptr;
    }
    if (stroke.before.empty() && stroke.pending.empty())
        return nullptr;
    StrokeRecord record;
    record.sequence = ++sequence_;
    record.label = std::move(stroke.label);
    // Every tile in key order, collected or not; an uncollected snapshot is
    // empty until its capture arrives, and its size is counted meanwhile.
    std::vector<TileKey> keys;
    for (const auto &entry : stroke.before)
        keys.push_back(entry.first);
    keys.insert(keys.end(), stroke.pending_keys.begin(),
                stroke.pending_keys.end());
    std::ranges::sort(keys);
    record.deltas.reserve(keys.size());
    for (const auto &key : keys) {
        const auto found = stroke.before.find(key);
        const auto size = backend.snapshot_byte_size(key);
        record.pending_bytes += size; // the after
        if (found == stroke.before.end())
            record.pending_bytes += size;
        record.deltas.push_back({key,
                                 found != stroke.before.end()
                                     ? std::move(found->second)
                                     : TileSnapshot{},
                                 TileSnapshot{}});
    }
    const auto delta_of = [&](const TileKey &key) {
        return static_cast<std::size_t>(std::ranges::lower_bound(keys, key) -
                                        keys.begin());
    };
    std::vector<Unresolved> arriving;
    for (auto &pending : stroke.pending) {
        Unresolved u{pending.ticket, record.sequence, false, {}};
        for (const auto &key : pending.keys)
            u.deltas.push_back(delta_of(key));
        arriving.push_back(std::move(u));
    }
    // The afters are read now, behind the stroke's last dab.
    Unresolved after{backend.begin_capture(keys), record.sequence, true, {}};
    after.deltas.resize(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i)
        after.deltas[i] = i;
    arriving.push_back(std::move(after));
    const auto *pushed = push(std::move(record));
    for (auto &u : arriving) {
        if (pushed == nullptr)
            backend.drop_capture(u.ticket);
        else
            unresolved_.push_back(std::move(u));
    }
    return pushed;
}

void TileHistory::collect(TilePaintBackend &backend, bool wait) {
    std::vector<Unresolved> kept;
    for (std::size_t n = 0; n < unresolved_.size(); ++n) {
        auto &u = unresolved_[n];
        if (!wait && !backend.capture_ready(u.ticket)) {
            kept.push_back(std::move(u));
            continue;
        }
        std::vector<TileSnapshot> snapshots;
        try {
            snapshots = backend.finish_capture(u.ticket);
        } catch (...) {
            for (std::size_t m = n + 1; m < unresolved_.size(); ++m)
                kept.push_back(std::move(unresolved_[m]));
            unresolved_ = std::move(kept);
            throw;
        }
        // Gone from both stacks (evicted, or a dropped redo branch): the
        // bytes have nowhere to go.
        StrokeRecord *record = nullptr;
        for (auto *stack : {&undo_, &redo_})
            for (auto &r : *stack)
                if (r.sequence == u.sequence)
                    record = &r;
        if (record == nullptr || snapshots.size() != u.deltas.size())
            continue;
        for (std::size_t i = 0; i < snapshots.size(); ++i) {
            auto &delta = record->deltas[u.deltas[i]];
            auto &into = u.after ? delta.after : delta.before;
            const auto expected = backend.snapshot_byte_size(delta.key);
            if (!into.empty() || snapshots[i].size() != expected)
                continue;
            into = std::move(snapshots[i]);
            record->pending_bytes -= expected;
        }
    }
    unresolved_ = std::move(kept);
}

bool TileHistory::collect_ready(TilePaintBackend &backend) {
    collect(backend, false);
    return !unresolved_.empty();
}

const StrokeRecord *TileHistory::push_states(std::string label,
                                             std::vector<StateDelta> states) {
    if (open_)
        throw std::logic_error("a paint stroke is open");
    std::erase_if(states, [](const StateDelta &state) {
        return state.before == state.after;
    });
    if (states.empty())
        return nullptr;
    StrokeRecord record;
    record.sequence = ++sequence_;
    record.label = std::move(label);
    record.states = std::move(states);
    return push(std::move(record));
}

const StrokeRecord *TileHistory::merge_states(std::string label,
                                              std::vector<StateDelta> states) {
    if (open_)
        throw std::logic_error("a paint stroke is open");
    const auto same_targets = [&](const StrokeRecord &last) {
        return std::ranges::equal(last.states, states, {}, &StateDelta::target,
                                  &StateDelta::target);
    };
    if (undo_.empty() || !redo_.empty() || undo_.back().label != label ||
        !undo_.back().deltas.empty() || !same_targets(undo_.back()))
        return push_states(std::move(label), std::move(states));
    auto &last = undo_.back();
    bytes_ -= last.byte_size();
    bool changed = false;
    for (std::size_t i = 0; i < states.size(); ++i) {
        last.states[i].after = std::move(states[i].after);
        changed = changed || last.states[i].before != last.states[i].after;
    }
    if (!changed) {
        undo_.pop_back();
        return nullptr;
    }
    bytes_ += last.byte_size();
    // A new sequence: watchers of the history see a merged step move too.
    last.sequence = ++sequence_;
    return &last;
}

const StrokeRecord *TileHistory::push(StrokeRecord record) {
    const auto size = record.byte_size();
    // A record that cannot fit atomically is never partially retained.
    if (size > budget_)
        return nullptr;
    // A new stroke invalidates the redo branch and reclaims its bytes.
    for (const auto &dropped : redo_)
        bytes_ -= dropped.byte_size();
    redo_.clear();
    undo_.push_back(std::move(record));
    bytes_ += size;
    // Oldest strokes are evicted first, deterministically.
    while (bytes_ > budget_ && !undo_.empty()) {
        bytes_ -= undo_.front().byte_size();
        undo_.erase(undo_.begin());
    }
    return &undo_.back();
}

void TileHistory::cancel_stroke(TilePaintBackend &backend) {
    if (!open_)
        return;
    auto stroke = std::move(*open_);
    open_.reset();
    settle(backend, stroke);
    for (const auto &[key, snapshot] : stroke.before)
        backend.restore_tile(key, snapshot);
}

void TileHistory::apply(TilePaintBackend &backend, const StrokeRecord &record,
                        bool before) {
    std::size_t applied = 0, restored = 0;
    try {
        for (const auto &delta : record.deltas) {
            backend.restore_tile(delta.key,
                                 before ? delta.before : delta.after);
            ++applied;
        }
        for (const auto &state : record.states) {
            backend.restore_state(state.target,
                                  before ? state.before : state.after);
            ++restored;
        }
    } catch (...) {
        // Put back the state that existed before this failed operation: a
        // record is all-or-nothing across every channel and state it touched.
        for (std::size_t i = restored; i-- > 0;) {
            const auto &state = record.states[i];
            backend.restore_state(state.target,
                                  before ? state.after : state.before);
        }
        for (std::size_t i = applied; i-- > 0;) {
            const auto &delta = record.deltas[i];
            backend.restore_tile(delta.key,
                                 before ? delta.after : delta.before);
        }
        throw;
    }
}

bool TileHistory::undo(TilePaintBackend &backend) {
    if (undo_.empty())
        return false;
    collect(backend, true);
    apply(backend, undo_.back(), true);
    redo_.push_back(std::move(undo_.back()));
    undo_.pop_back();
    return true;
}

bool TileHistory::redo(TilePaintBackend &backend) {
    if (redo_.empty())
        return false;
    collect(backend, true);
    apply(backend, redo_.back(), false);
    undo_.push_back(std::move(redo_.back()));
    redo_.pop_back();
    return true;
}

void TileHistory::clear() noexcept {
    undo_.clear();
    redo_.clear();
    open_.reset();
    unresolved_.clear();
    bytes_ = 0;
}

void TileHistory::clear(TilePaintBackend &backend) noexcept {
    if (open_)
        drop_pending(backend, *open_);
    for (const auto &u : unresolved_)
        backend.drop_capture(u.ticket);
    clear();
}

std::string encode_layer_order(const LayerOrder &order) {
    std::string out = std::to_string(order.active);
    out += ';';
    for (std::size_t i = 0; i < order.ids.size(); ++i) {
        if (i > 0)
            out += ',';
        out += std::to_string(order.ids[i]);
    }
    return out;
}

LayerOrder decode_layer_order(std::string_view text) {
    const auto number = [](std::string_view field) {
        std::uint32_t value{};
        const auto *end = field.data() + field.size();
        const auto [ptr, ec] = std::from_chars(field.data(), end, value);
        if (field.empty() || ec != std::errc{} || ptr != end ||
            value == kLayerOrderTarget)
            throw std::invalid_argument("malformed layer order");
        return value;
    };
    const auto semicolon = text.find(';');
    if (semicolon == std::string_view::npos)
        throw std::invalid_argument("malformed layer order");
    LayerOrder order;
    order.active = number(text.substr(0, semicolon));
    text.remove_prefix(semicolon + 1);
    while (true) {
        const auto comma = text.find(',');
        order.ids.push_back(number(text.substr(0, comma)));
        if (comma == std::string_view::npos)
            break;
        text.remove_prefix(comma + 1);
    }
    auto sorted = order.ids;
    std::ranges::sort(sorted);
    if (std::ranges::adjacent_find(sorted) != sorted.end() ||
        !std::ranges::binary_search(sorted, order.active))
        throw std::invalid_argument("malformed layer order");
    return order;
}

std::vector<std::uint32_t> layer_ids_held_by(const TileHistory &history) {
    std::vector<std::uint32_t> held;
    const auto collect = [&](std::span<const StrokeRecord> records) {
        for (const auto &record : records)
            for (const auto &state : record.states)
                if (state.target == kLayerOrderTarget)
                    for (const auto *side : {&state.before, &state.after}) {
                        const auto order = decode_layer_order(*side);
                        held.insert(held.end(), order.ids.begin(),
                                    order.ids.end());
                    }
    };
    collect(history.undo_records());
    collect(history.redo_records());
    std::ranges::sort(held);
    held.erase(std::unique(held.begin(), held.end()), held.end());
    return held;
}

} // namespace dcc
