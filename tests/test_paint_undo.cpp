#include "dcc/paint_undo.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace dcc;

namespace {

constexpr std::uint32_t kChannels = 6;
// The GPU session keys a tile by `layer * 6 + channel`, so the fake carries
// two layers' worth of slots and a stroke can be checked against the layer it
// actually landed on.
constexpr std::uint32_t kLayers = 2;
constexpr std::uint32_t kChannelSlots = kChannels * kLayers;
constexpr std::uint32_t kSize = 512; // four 128-pixel tiles across

// The headless twin of the GPU session's channel targets: RGBA8 texels the
// history captures and restores through the same interface OpenGL uses.
class FakeBackend final : public TilePaintBackend {
  public:
    FakeBackend() {
        for (auto &image : images_)
            image.assign(std::size_t{kSize} * kSize * 4, 0);
    }

    [[nodiscard]] std::size_t
    snapshot_byte_size(const TileKey &key) const override {
        return std::size_t{key.width} * key.height * 4;
    }
    [[nodiscard]] std::vector<TileSnapshot>
    capture_tiles(std::span<const TileKey> keys) override {
        ++batches;
        return capture_tile_row_runs(*this, keys, 4);
    }
    [[nodiscard]] TileSnapshot capture_tile(const TileKey &key) override {
        ++captures;
        TileSnapshot out(snapshot_byte_size(key));
        const auto &image = images_.at(key.channel);
        for (std::uint32_t row = 0; row < key.height; ++row) {
            const auto src = ((std::size_t{key.y} + row) * kSize + key.x) * 4;
            std::copy_n(image.begin() + static_cast<std::ptrdiff_t>(src),
                        std::size_t{key.width} * 4,
                        out.begin() + static_cast<std::ptrdiff_t>(
                                          std::size_t{row} * key.width * 4));
        }
        return out;
    }
    void restore_tile(const TileKey &key,
                      const TileSnapshot &snapshot) override {
        ++restores;
        // One failing restore, not a poisoned backend: the rollback the
        // history performs afterwards has to be able to run.
        if (fail_on_restore && restores == *fail_on_restore)
            throw std::runtime_error("simulated restore failure");
        auto &image = images_.at(key.channel);
        for (std::uint32_t row = 0; row < key.height; ++row) {
            const auto dst = ((std::size_t{key.y} + row) * kSize + key.x) * 4;
            std::copy_n(snapshot.begin() +
                            static_cast<std::ptrdiff_t>(std::size_t{row} *
                                                        key.width * 4),
                        std::size_t{key.width} * 4,
                        image.begin() + static_cast<std::ptrdiff_t>(dst));
        }
    }

    // Procedural state per target, standing in for a layer's fill and mask
    // parameters.
    void restore_state(std::uint32_t target,
                       const std::string &state) override {
        ++state_restores;
        if (fail_on_state && state_restores == *fail_on_state)
            throw std::runtime_error("simulated state failure");
        states[target] = state;
    }

    void fill(std::uint32_t channel, ImageRegion rect, std::uint8_t value) {
        auto &image = images_.at(channel);
        for (std::uint32_t y = rect.y; y < rect.y + rect.height; ++y)
            for (std::uint32_t x = rect.x; x < rect.x + rect.width; ++x)
                for (std::size_t k = 0; k < 4; ++k)
                    image[((std::size_t{y} * kSize + x) * 4) + k] = value;
    }
    [[nodiscard]] std::uint8_t texel(std::uint32_t channel, std::uint32_t x,
                                     std::uint32_t y) const {
        return images_.at(channel)[(std::size_t{y} * kSize + x) * 4];
    }

    std::size_t captures{}, restores{}, batches{};
    std::optional<std::size_t> fail_on_restore{};
    std::map<std::uint32_t, std::string> states;
    std::size_t state_restores{};
    std::optional<std::size_t> fail_on_state{};

  private:
    std::array<std::vector<std::uint8_t>, kChannelSlots> images_{};
};

std::vector<std::uint32_t> all_channels() {
    std::vector<std::uint32_t> channels;
    for (std::uint32_t c = 0; c < kChannels; ++c)
        channels.push_back(c);
    return channels;
}

void tile_coverage_clips_and_snaps_to_the_grid() {
    const std::array<ImageRegion, 1> one{ImageRegion{130, 5, 4, 4}};
    const auto tiles = tile_geometry_for_rects(one, {kSize, kSize}, 128);
    assert(tiles.size() == 1);
    assert((tiles[0] == TileRect{128, 0, 128, 128}));

    // A rectangle straddling a boundary names both tiles, once each.
    const std::array<ImageRegion, 1> straddle{ImageRegion{120, 120, 16, 16}};
    assert(tile_geometry_for_rects(straddle, {kSize, kSize}, 128).size() == 4);

    // A partial edge tile is clipped to the image, never past it.
    const std::array<ImageRegion, 1> edge{ImageRegion{0, 0, 1000, 1000}};
    const auto clipped = tile_geometry_for_rects(edge, {300, 200}, 128);
    assert(clipped.size() == 6); // 3 columns x 2 rows
    assert((clipped.back() == TileRect{256, 128, 44, 72}));

    // Degenerate and fully out-of-bounds rectangles cover nothing.
    const std::array<ImageRegion, 3> empty{ImageRegion{},
                                           ImageRegion{10, 10, 0, 5},
                                           ImageRegion{kSize + 4, 0, 8, 8}};
    assert(tile_geometry_for_rects(empty, {kSize, kSize}, 128).empty());

    bool threw = false;
    try {
        static_cast<void>(tile_geometry_for_rects(one, {kSize, kSize}, 0));
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    assert(threw);
}

void scattered_islands_capture_only_the_tiles_they_hit() {
    // Two dabs on distant UV islands. The bounding rectangle spanning them
    // would be 16 tiles; sparse capture must take exactly two.
    const std::array<ImageRegion, 2> islands{ImageRegion{8, 8, 16, 16},
                                             ImageRegion{400, 400, 16, 16}};
    const auto tiles = tile_geometry_for_rects(islands, {kSize, kSize}, 128);
    assert(tiles.size() == 2);
    assert((tiles.front() == TileRect{0, 0, 128, 128}));
    assert((tiles.back() == TileRect{384, 384, 128, 128}));
    // Nothing from the empty atlas between the islands.
    assert(std::ranges::none_of(
        tiles, [](const TileRect &t) { return t.x == 128 || t.x == 256; }));

    // Overlapping rectangles never pay for the same tile twice.
    const std::array<ImageRegion, 3> overlapping{ImageRegion{0, 0, 64, 64},
                                                 ImageRegion{16, 16, 8, 8},
                                                 ImageRegion{32, 0, 8, 8}};
    assert(tile_geometry_for_rects(overlapping, {kSize, kSize}, 128).size() ==
           1);

    // The channel expansion keeps that sparsity and adds identity only.
    const auto channels = all_channels();
    const auto keys =
        tiles_for_channel_rects(channels, islands, {kSize, kSize}, 128);
    assert(keys.size() == 2 * kChannels);
}

void one_stroke_is_one_undo_step_across_every_channel() {
    FakeBackend backend;
    TileHistory history;
    const auto channels = all_channels();
    const std::array<ImageRegion, 1> rects{ImageRegion{10, 10, 20, 20}};

    history.begin_stroke("Paint stroke");
    assert(history.stroke_open() && history.stroke_recording());
    assert(
        history.touch_channel_rects(backend, channels, rects, {kSize, kSize}));
    // Two frames of the same drag hit the same tile: it is captured once.
    assert(
        history.touch_channel_rects(backend, channels, rects, {kSize, kSize}));
    assert(history.stroke_tile_count() == kChannels);
    for (std::uint32_t c = 0; c < kChannels; ++c)
        backend.fill(c, {10, 10, 20, 20}, 200);
    const auto *record = history.commit_stroke(backend);
    assert(record != nullptr);
    assert(record->deltas.size() == kChannels);
    assert(!history.stroke_open());
    assert(history.undo_count() == 1 && history.redo_count() == 0);
    assert(history.byte_size() == record->byte_size());

    for (std::uint32_t c = 0; c < kChannels; ++c)
        assert(backend.texel(c, 12, 12) == 200);
    assert(history.undo(backend));
    // One step takes back every channel the stroke touched.
    for (std::uint32_t c = 0; c < kChannels; ++c)
        assert(backend.texel(c, 12, 12) == 0);
    assert(history.undo_count() == 0 && history.redo_count() == 1);
    assert(!history.undo(backend));

    assert(history.redo(backend));
    for (std::uint32_t c = 0; c < kChannels; ++c)
        assert(backend.texel(c, 12, 12) == 200);
    assert(history.undo_count() == 1 && history.redo_count() == 0);
    assert(!history.redo(backend));
}

void a_new_stroke_drops_the_redo_branch() {
    FakeBackend backend;
    TileHistory history;
    const std::array<std::uint32_t, 1> channels{0};

    const auto stroke = [&](ImageRegion rect, std::uint8_t value) {
        history.begin_stroke("Paint stroke");
        const std::array<ImageRegion, 1> rects{rect};
        static_cast<void>(history.touch_channel_rects(backend, channels, rects,
                                                      {kSize, kSize}));
        backend.fill(0, rect, value);
        return history.commit_stroke(backend) != nullptr;
    };

    assert(stroke({0, 0, 8, 8}, 50));
    assert(stroke({0, 0, 8, 8}, 90));
    assert(history.undo_count() == 2);
    assert(history.undo(backend));
    assert(backend.texel(0, 1, 1) == 50);
    assert(history.redo_count() == 1);
    const auto bytes_with_redo = history.byte_size();
    assert(stroke({0, 0, 8, 8}, 120));
    assert(history.redo_count() == 0);
    assert(history.byte_size() < bytes_with_redo || history.undo_count() == 2);
    assert(!history.redo(backend));
    // Undoing back through the surviving branch reaches the original content.
    assert(history.undo(backend));
    assert(backend.texel(0, 1, 1) == 50);
    assert(history.undo(backend));
    assert(backend.texel(0, 1, 1) == 0);
}

void an_oversized_stroke_stops_recording_but_still_paints() {
    FakeBackend backend;
    // Room for a single 128x128 RGBA tile pair (before + after) and no more.
    TileHistory history(2 * 128 * 128 * 4);
    const std::array<std::uint32_t, 1> channels{0};

    history.begin_stroke("Paint stroke");
    const std::array<ImageRegion, 1> first{ImageRegion{0, 0, 8, 8}};
    assert(
        history.touch_channel_rects(backend, channels, first, {kSize, kSize}));
    assert(history.stroke_recording());
    const auto captures_before = backend.captures;

    // The second tile cannot fit. The stroke is abandoned without capturing
    // it.
    const std::array<ImageRegion, 1> second{ImageRegion{300, 300, 8, 8}};
    assert(!history.touch_channel_rects(backend, channels, second,
                                        {kSize, kSize}));
    assert(backend.captures ==
           captures_before); // rejected before any GPU copy
    assert(history.stroke_abandoned() && !history.stroke_recording());
    assert(history.stroke_tile_count() == 0); // nothing partially retained

    // Painting still happens; it is simply not undoable.
    backend.fill(0, {0, 0, 8, 8}, 77);
    backend.fill(0, {300, 300, 8, 8}, 77);
    assert(history.commit_stroke(backend) == nullptr);
    assert(history.undo_count() == 0 && history.byte_size() == 0);
    assert(!history.undo(backend));
    assert(backend.texel(0, 1, 1) == 77);
    assert(backend.texel(0, 301, 301) == 77);
}

void the_oldest_stroke_is_evicted_when_the_budget_fills() {
    FakeBackend backend;
    constexpr std::size_t tile_pair = 2 * 128 * 128 * 4;
    TileHistory history(2 * tile_pair);
    const std::array<std::uint32_t, 1> channels{0};

    const auto stroke = [&](std::uint32_t x, std::uint8_t value) {
        history.begin_stroke("Paint stroke");
        const std::array<ImageRegion, 1> rects{ImageRegion{x, 0, 8, 8}};
        static_cast<void>(history.touch_channel_rects(backend, channels, rects,
                                                      {kSize, kSize}));
        backend.fill(0, {x, 0, 8, 8}, value);
        return history.commit_stroke(backend) != nullptr;
    };

    assert(stroke(0, 10));
    assert(stroke(128, 20));
    assert(history.undo_count() == 2 && history.byte_size() == 2 * tile_pair);
    assert(stroke(256, 30));
    // Two records is all the budget allows, so the oldest is gone.
    assert(history.undo_count() == 2);
    assert(history.byte_size() == 2 * tile_pair);
    assert(history.undo(backend) && history.undo(backend));
    assert(!history.undo(backend));
    assert(backend.texel(0, 130, 1) == 0);
    assert(backend.texel(0, 1, 1) == 10); // the evicted stroke stays painted
}

void a_cancelled_stroke_restores_and_records_nothing() {
    FakeBackend backend;
    TileHistory history;
    const std::array<std::uint32_t, 1> channels{0};
    history.begin_stroke("Paint stroke");
    const std::array<ImageRegion, 1> rects{ImageRegion{4, 4, 8, 8}};
    static_cast<void>(
        history.touch_channel_rects(backend, channels, rects, {kSize, kSize}));
    backend.fill(0, {4, 4, 8, 8}, 99);
    history.cancel_stroke(backend);
    assert(backend.texel(0, 5, 5) == 0);
    assert(history.undo_count() == 0 && !history.stroke_open());
    // Cancelling when nothing is open is a no-op rather than an error.
    history.cancel_stroke(backend);
}

void a_failed_restore_rolls_the_record_back() {
    FakeBackend backend;
    TileHistory history;
    const auto channels = all_channels();
    const std::array<ImageRegion, 1> rects{ImageRegion{0, 0, 8, 8}};
    history.begin_stroke("Paint stroke");
    static_cast<void>(
        history.touch_channel_rects(backend, channels, rects, {kSize, kSize}));
    for (std::uint32_t c = 0; c < kChannels; ++c)
        backend.fill(c, {0, 0, 8, 8}, 60);
    assert(history.commit_stroke(backend) != nullptr);

    backend.restores = 0;
    backend.fail_on_restore = 4; // fail partway through the six channels
    bool threw = false;
    try {
        static_cast<void>(history.undo(backend));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
    backend.fail_on_restore.reset();
    // Every channel still shows the painted state: no half-undone record.
    for (std::uint32_t c = 0; c < kChannels; ++c)
        assert(backend.texel(c, 1, 1) == 60);
    assert(history.undo_count() == 1 && history.redo_count() == 0);
    assert(history.undo(backend));
    for (std::uint32_t c = 0; c < kChannels; ++c)
        assert(backend.texel(c, 1, 1) == 0);
}

// A multi-channel stroke is the whole point of the six-channel MRT dab pass:
// one drag lays down base colour and roughness and metallic together. Undo has
// to take back exactly the channels that pass wrote -- no more (the untouched
// three must not cost six times the memory) and no fewer (a half-undone stroke
// is worse than none).
void a_multi_channel_stroke_captures_exactly_the_channels_it_wrote() {
    FakeBackend backend;
    TileHistory history;
    // Base colour, roughness and metallic armed; normal, height and emissive
    // off.
    const std::array<std::uint32_t, 3> armed{0, 1, 2};
    const std::array<ImageRegion, 1> rects{ImageRegion{10, 10, 20, 20}};
    for (std::uint32_t c = 0; c < kChannels; ++c)
        backend.fill(c, {0, 0, kSize, kSize}, 30);

    history.begin_stroke("Paint stroke");
    assert(history.touch_channel_rects(backend, armed, rects, {kSize, kSize}));
    // One tile per armed channel, and nothing for the three that are not.
    assert(history.stroke_tile_count() == armed.size());
    assert(backend.captures == armed.size());
    for (const auto c : armed)
        backend.fill(c, {10, 10, 20, 20}, 200);

    const auto *record = history.commit_stroke(backend);
    assert(record != nullptr);
    assert(record->deltas.size() == armed.size());
    for (const auto &delta : record->deltas)
        assert(std::ranges::find(armed, delta.key.channel) != armed.end());

    assert(history.undo(backend));
    // Every armed channel comes back in the one step ...
    for (const auto c : armed)
        assert(backend.texel(c, 12, 12) == 30);
    // ... and the disarmed ones were never recorded, so they are untouched.
    for (std::uint32_t c = 3; c < kChannels; ++c)
        assert(backend.texel(c, 12, 12) == 30);
    assert(history.redo(backend));
    for (const auto c : armed)
        assert(backend.texel(c, 12, 12) == 200);

    // A second stroke arming a different set on a different layer keys its
    // tiles by `layer * 6 + channel`, so the two records never restore each
    // other.
    const std::array<std::uint32_t, 2> upper{kChannels + 3, kChannels + 5};
    for (const auto c : upper)
        backend.fill(c, {0, 0, kSize, kSize}, 30);
    history.begin_stroke("Paint stroke");
    assert(history.touch_channel_rects(backend, upper, rects, {kSize, kSize}));
    for (const auto c : upper)
        backend.fill(c, {10, 10, 20, 20}, 90);
    const auto *second = history.commit_stroke(backend);
    assert(second != nullptr && second->deltas.size() == upper.size());
    assert(history.undo(backend));
    for (const auto c : upper)
        assert(backend.texel(c, 12, 12) == 30);
    // The first stroke's layer is still painted: undo took back one stroke.
    for (const auto c : armed)
        assert(backend.texel(c, 12, 12) == 200);
}

void row_runs_keep_sparse_channels_and_clipped_pixels_exact() {
    FakeBackend backend;
    // Deliberately unordered: adjacent tiles merge, holes and channels do not.
    const std::array<TileKey, 6> keys{{{0, 128, 0, 128, 128},
                                       {0, 0, 128, 128, 72},
                                       {0, 0, 0, 128, 128},
                                       {6, 0, 0, 128, 128},
                                       {0, 384, 0, 44, 128},
                                       {0, 128, 128, 44, 72}}};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto &key = keys[i];
        backend.fill(key.channel, {key.x, key.y, key.width, key.height},
                     static_cast<std::uint8_t>(i + 1));
    }
    const auto snapshots = backend.capture_tiles(keys);
    assert(backend.captures == 4);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        assert(snapshots[i].size() == backend.snapshot_byte_size(keys[i]));
        assert(std::ranges::all_of(
            snapshots[i], [i](std::uint8_t v) { return v == i + 1; }));
    }
    TileHistory history;
    history.begin_stroke("batched");
    assert(history.touch_tiles(backend, keys));
    assert(backend.captures == 8);
    assert(history.touch_tiles(backend, keys));
    assert(backend.captures == 8); // repeated dabs do not read back again
    for (const auto &key : keys)
        backend.fill(key.channel, {key.x, key.y, key.width, key.height}, 99);
    assert(history.commit_stroke(backend) != nullptr);
    assert(backend.captures == 12); // before and after both use row runs
    assert(history.undo(backend));
    for (std::size_t i = 0; i < keys.size(); ++i)
        assert(backend.texel(keys[i].channel, keys[i].x, keys[i].y) == i + 1);
    assert(history.redo(backend));
    for (const auto &key : keys)
        assert(backend.texel(key.channel, key.x, key.y) == 99);
}

void misuse_is_reported_rather_than_ignored() {
    FakeBackend backend;
    TileHistory history;
    bool threw = false;
    try {
        static_cast<void>(history.commit_stroke(backend));
    } catch (const std::logic_error &) {
        threw = true;
    }
    assert(threw);
    history.begin_stroke("Paint stroke");
    threw = false;
    try {
        history.begin_stroke("Paint stroke");
    } catch (const std::logic_error &) {
        threw = true;
    }
    assert(threw);
    history.cancel_stroke(backend);
    history.clear();
    assert(history.undo_count() == 0 && history.redo_count() == 0 &&
           history.byte_size() == 0);
}

void row_runs_preserve_mixed_channel_depths() {
    class MixedBackend final : public TilePaintBackend {
      public:
        std::size_t snapshot_byte_size(const TileKey &key) const override {
            return std::size_t{key.width} * key.height *
                   (key.channel == 1 ? 8U : 4U);
        }
        TileSnapshot capture_tile(const TileKey &key) override {
            const auto bpp = key.channel == 1 ? 8U : 4U;
            TileSnapshot out(snapshot_byte_size(key));
            for (std::size_t y = 0; y < key.height; ++y)
                for (std::size_t x = 0; x < key.width; ++x)
                    std::fill_n(out.begin() + static_cast<std::ptrdiff_t>(
                                                  (y * key.width + x) * bpp),
                                bpp, static_cast<std::uint8_t>(key.x + x));
            return out;
        }
        void restore_tile(const TileKey &, const TileSnapshot &) override {}
    } backend;
    const std::array<TileKey, 3> keys{
        {{1, 0, 0, 2, 2}, {0, 2, 0, 2, 2}, {1, 2, 0, 2, 2}}};
    const auto tiles = capture_tile_row_runs(backend, keys, 0);
    assert(tiles[0].size() == 32 && tiles[0][0] == 0 && tiles[0][8] == 1);
    assert(tiles[1].size() == 16 && tiles[1][0] == 2);
    assert(tiles[2].size() == 32 && tiles[2][0] == 2 && tiles[2][8] == 3);
}

// A procedural edit is one undo step on the same timeline as strokes: undo
// walks back through both kinds in order, and each hands its state back.
void procedural_edits_interleave_with_strokes() {
    FakeBackend backend;
    TileHistory history;
    const std::array<std::uint32_t, 1> channels{0};
    const std::array<ImageRegion, 1> rects{ImageRegion{0, 0, 8, 8}};

    history.begin_stroke("Paint stroke");
    static_cast<void>(
        history.touch_channel_rects(backend, channels, rects, {kSize, kSize}));
    backend.fill(0, rects[0], 40);
    const auto *stroke = history.commit_stroke(backend);
    assert(stroke != nullptr);
    const auto stroke_bytes = stroke->byte_size();

    backend.states[1] = "bricks x2";
    const auto *edit =
        history.push_states("Fill repeats", {{1, "bricks x1", "bricks x2"}});
    assert(edit != nullptr && edit->deltas.empty() &&
           edit->states.size() == 1);
    assert(history.undo_count() == 2);
    assert(history.byte_size() == stroke_bytes + edit->byte_size());

    assert(history.undo(backend));
    assert(backend.states[1] == "bricks x1");
    assert(backend.texel(0, 1, 1) == 40);
    assert(history.undo(backend));
    assert(backend.texel(0, 1, 1) == 0);
    assert(history.redo(backend));
    assert(history.redo(backend));
    assert(backend.states[1] == "bricks x2" && backend.texel(0, 1, 1) == 40);

    // A new edit drops the redo branch, as a stroke does.
    assert(history.undo(backend));
    assert(history.push_states("Fill material", {{1, "bricks x1", "rust"}}));
    assert(history.redo_count() == 0 && history.undo_count() == 2);
}

void nudges_of_one_value_merge_into_one_step() {
    FakeBackend backend;
    TileHistory history;
    const auto first =
        history.merge_states("Filter gamma", {{1, "g1.0", "g1.1"}})->sequence;
    const auto *step =
        history.merge_states("Filter gamma", {{1, "g1.1", "g1.2"}});
    assert(step != nullptr && history.undo_count() == 1);
    assert(step->sequence != first);
    assert(step->states[0].before == "g1.0" &&
           step->states[0].after == "g1.2");
    assert(history.byte_size() == step->byte_size());
    // Another value, or another layer, is a step of its own.
    assert(history.merge_states("Filter hue", {{1, "h0", "h1"}}));
    assert(history.merge_states("Filter hue", {{2, "h0", "h1"}}));
    assert(history.undo_count() == 3);
    backend.states[2] = "h1";
    assert(history.undo(backend) && backend.states[2] == "h0");
    // Undo leaves a redo branch, which a merge must not reach under.
    assert(history.merge_states("Filter hue", {{2, "h0", "h2"}}));
    assert(history.undo_count() == 3 && history.redo_count() == 0);
    // Nudged back to where it started: nothing left to undo.
    assert(history.merge_states("Filter hue", {{2, "h2", "h0"}}) == nullptr);
    assert(history.undo_count() == 2);
}

void an_unchanged_state_records_nothing() {
    FakeBackend backend;
    TileHistory history;
    assert(history.push_states("Nothing", {}) == nullptr);
    assert(history.push_states("Same", {{0, "a", "a"}}) == nullptr);
    assert(history.undo_count() == 0 && history.byte_size() == 0);
    // Only the deltas that changed are kept.
    const auto *edit =
        history.push_states("Two layers", {{0, "a", "a"}, {1, "b", "c"}});
    assert(edit != nullptr && edit->states.size() == 1 &&
           edit->states[0].target == 1);
    // Not while a stroke is open: the edit would land inside the stroke.
    history.begin_stroke("Paint stroke");
    bool threw = false;
    try {
        static_cast<void>(history.push_states("Mid-stroke", {{0, "a", "b"}}));
    } catch (const std::logic_error &) {
        threw = true;
    }
    assert(threw);
    history.cancel_stroke(backend);
}

void a_failed_state_restore_rolls_the_record_back() {
    FakeBackend backend;
    TileHistory history;
    backend.states = {{0, "a1"}, {1, "b1"}};
    assert(history.push_states("Smart material",
                               {{0, "a0", "a1"}, {1, "b0", "b1"}}));
    backend.fail_on_state = 2; // the second layer's restore throws
    bool threw = false;
    try {
        static_cast<void>(history.undo(backend));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
    // The first layer went back to where it was; the record stays undoable.
    assert(backend.states[0] == "a1" && backend.states[1] == "b1");
    assert(history.undo_count() == 1 && history.redo_count() == 0);
    backend.fail_on_state.reset();
    assert(history.undo(backend));
    assert(backend.states[0] == "a0" && backend.states[1] == "b0");
}

void layer_orders_round_trip_and_reject_what_they_cannot_be() {
    const LayerOrder order{{4, 0, 7}, 7};
    assert(encode_layer_order(order) == "7;4,0,7");
    assert(decode_layer_order(encode_layer_order(order)) == order);
    for (const std::string_view bad :
         {"", "7", "7;", "7;4,,0", "7;4,4", "3;4,0", "x;4", "7;4,0,7,",
          "4294967295;4294967295", "1;1 "}) {
        bool threw = false;
        try {
            static_cast<void>(decode_layer_order(bad));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        assert(threw);
    }
}

// A delete, as the viewport records it: the stack's order before and after,
// and a stroke on the deleted layer earlier on the timeline. The layer stays
// held while any record can bring it back, and not after.
void deleted_layers_are_held_until_no_record_names_them() {
    FakeBackend backend;
    TileHistory history;
    const std::array<std::uint32_t, 1> channels{0};
    const std::array<ImageRegion, 1> rects{ImageRegion{0, 0, 8, 8}};
    history.begin_stroke("Paint stroke");
    static_cast<void>(
        history.touch_channel_rects(backend, channels, rects, {kSize, kSize}));
    assert(history.commit_stroke(backend) != nullptr);
    assert(layer_ids_held_by(history).empty());

    const auto two = encode_layer_order({{0, 1}, 1});
    const auto one = encode_layer_order({{0}, 0});
    assert(
        history.push_states("Delete layer", {{kLayerOrderTarget, two, one}}));
    assert((layer_ids_held_by(history) == std::vector<std::uint32_t>{0, 1}));
    assert(history.undo(backend));
    assert(backend.states[kLayerOrderTarget] == two);
    assert(history.redo(backend));
    assert(backend.states[kLayerOrderTarget] == one);
    // Undone and then overwritten by a new step: the redo branch that could
    // have deleted it again is gone, but the stack still lists layer 1.
    assert(history.undo(backend));
    assert(history.push_states("Layer blend", {{1, "a", "b"}}));
    assert(layer_ids_held_by(history).empty());
    history.clear();
    assert(layer_ids_held_by(history).empty());
}

// Checked in every build type: the deferred-capture test must not vanish
// with NDEBUG.
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

// A backend whose captures arrive later, as the GPU one's do: begin_capture
// copies the texels now (what a queued read sees), finish_capture hands them
// over. The history must collect every capture before it records, never ask
// twice for a tile still in flight, and give up the ones it abandons.
class DeferredBackend final : public TilePaintBackend {
  public:
    std::vector<std::uint8_t> image =
        std::vector<std::uint8_t>(std::size_t{kSize} * kSize * 4, 0);
    int begun = 0, finished = 0, dropped = 0;
    [[nodiscard]] std::size_t
    snapshot_byte_size(const TileKey &key) const override {
        return std::size_t{key.width} * key.height * 4;
    }
    [[nodiscard]] TileSnapshot capture_tile(const TileKey &key) override {
        TileSnapshot out(snapshot_byte_size(key));
        for (std::uint32_t row = 0; row < key.height; ++row)
            std::copy_n(
                image.begin() +
                    static_cast<std::ptrdiff_t>(
                        ((std::size_t{key.y} + row) * kSize + key.x) * 4),
                std::size_t{key.width} * 4,
                out.begin() + static_cast<std::ptrdiff_t>(std::size_t{row} *
                                                          key.width * 4));
        return out;
    }
    void restore_tile(const TileKey &key, const TileSnapshot &tile) override {
        for (std::uint32_t row = 0; row < key.height; ++row)
            std::copy_n(
                tile.begin() + static_cast<std::ptrdiff_t>(std::size_t{row} *
                                                           key.width * 4),
                std::size_t{key.width} * 4,
                image.begin() +
                    static_cast<std::ptrdiff_t>(
                        ((std::size_t{key.y} + row) * kSize + key.x) * 4));
    }
    [[nodiscard]] std::uint64_t
    begin_capture(std::span<const TileKey> keys) override {
        ++begun;
        std::vector<TileSnapshot> now;
        for (const auto &key : keys)
            now.push_back(capture_tile(key));
        held.emplace(next, std::move(now));
        return next++;
    }
    [[nodiscard]] std::vector<TileSnapshot>
    finish_capture(std::uint64_t ticket) override {
        ++finished;
        auto out = std::move(held.at(ticket));
        held.erase(ticket);
        return out;
    }
    void drop_capture(std::uint64_t ticket) noexcept override {
        ++dropped;
        held.erase(ticket);
    }
    std::map<std::uint64_t, std::vector<TileSnapshot>> held;
    std::uint64_t next = 1;
};

void deferred_captures_are_collected_before_the_record() {
    DeferredBackend backend;
    TileHistory history;
    const TileKey a{0, 0, 0, 128, 128}, b{0, 128, 0, 128, 128};
    history.begin_stroke("stroke");
    require(history.touch_tiles(backend, std::array{a}), "first flush");
    std::fill_n(backend.image.begin(), 128 * 4, std::uint8_t{9});
    // The second flush names a again: still in flight, not asked for twice.
    require(history.touch_tiles(backend, std::array{a, b}), "second flush");
    require(backend.begun == 2, "one capture per flush with new tiles");
    require(history.stroke_tile_count() == 2, "both tiles counted in flight");
    std::fill_n(backend.image.begin() + 128 * 4, 128 * 4, std::uint8_t{7});
    const auto painted = backend.image;
    require(history.commit_stroke(backend) != nullptr, "stroke recorded");
    require(backend.finished == 0 && history.collecting(),
            "commit waits for no capture");
    require(!history.collect_ready(backend), "every capture arrived");
    require(backend.finished == 3 && backend.held.empty(),
            "two befores and the afters collected");
    require(history.undo(backend), "undo");
    require(std::ranges::all_of(backend.image,
                                [](std::uint8_t v) { return v == 0; }),
            "undo restores the texels as they were when captured");
    require(history.redo(backend) && backend.image == painted,
            "redo restores the texels as they were at commit");

    // Undo before anything was collected collects first.
    history.begin_stroke("second");
    require(history.touch_tiles(backend, std::array{a}), "second stroke");
    std::fill_n(backend.image.begin(), 128 * 4, std::uint8_t{3});
    require(history.commit_stroke(backend) != nullptr && history.collecting(),
            "second stroke in flight");
    require(history.undo(backend) && !history.collecting(),
            "undo waits for its captures");
    require(backend.image == painted, "undo of the second stroke");

    // Abandoned for the budget, or cleared: captures in flight are given up.
    TileHistory small(128 * 128 * 4);
    small.begin_stroke("too big");
    require(small.touch_tiles(backend, std::array{a}) == false,
            "a tile pair over budget abandons the stroke");
    TileHistory roomy;
    roomy.begin_stroke("cleared");
    require(roomy.touch_tiles(backend, std::array{a, b}), "captures begun");
    roomy.clear(backend);
    require(backend.dropped >= 1 && backend.held.empty(),
            "clearing gives up the capture in flight");
}

} // namespace

int main() {
    tile_coverage_clips_and_snaps_to_the_grid();
    scattered_islands_capture_only_the_tiles_they_hit();
    one_stroke_is_one_undo_step_across_every_channel();
    a_multi_channel_stroke_captures_exactly_the_channels_it_wrote();
    a_new_stroke_drops_the_redo_branch();
    an_oversized_stroke_stops_recording_but_still_paints();
    the_oldest_stroke_is_evicted_when_the_budget_fills();
    a_cancelled_stroke_restores_and_records_nothing();
    a_failed_restore_rolls_the_record_back();
    row_runs_keep_sparse_channels_and_clipped_pixels_exact();
    row_runs_preserve_mixed_channel_depths();
    misuse_is_reported_rather_than_ignored();
    procedural_edits_interleave_with_strokes();
    nudges_of_one_value_merge_into_one_step();
    an_unchanged_state_records_nothing();
    a_failed_state_restore_rolls_the_record_back();
    layer_orders_round_trip_and_reject_what_they_cannot_be();
    deleted_layers_are_held_until_no_record_names_them();
    deferred_captures_are_collected_before_the_record();
    std::cout << "paint tile undo tests passed\n";
    return 0;
}
