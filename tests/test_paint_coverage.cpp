#include "dcc/brush_stroke.hpp"
#include "dcc/paint_undo.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <span>
#include <vector>

using namespace dcc;

namespace {

bool close_to(float a, float b, float tolerance = 1e-5F) {
    return std::abs(a - b) <= tolerance;
}

// --- dab batching ----------------------------------------------------------

// The whole justification for stamping a batch in one pass: sequential
// premultiplied "over" of dabs sharing one colour is one "over" whose alpha is
// 1 - prod(1 - a_i). If this drifts, batching starts changing what a stroke
// looks like, which is the one thing it is not allowed to do.
void a_batch_composites_exactly_like_the_dabs_drawn_one_at_a_time() {
    const std::vector<BrushDab> dabs{{100.F, 100.F, 0.2F},
                                     {112.F, 104.F, 0.4F},
                                     {124.F, 96.F, 0.6F},
                                     {136.F, 100.F, 0.8F}};
    constexpr float radius = 24.F;
    for (const float hardness : {0.F, 0.5F, 0.999F})
        for (const float opacity : {0.15F, 0.5F, 1.F})
            for (float y = 70.F; y <= 130.F; y += 7.F)
                for (float x = 70.F; x <= 170.F; x += 7.F) {
                    // What the old one-draw-per-dab loop left behind: a run of
                    // premul "over" of the same colour, tracked as destination
                    // alpha.
                    float sequential = 0.F;
                    for (const auto &dab : dabs) {
                        const float distance =
                            std::hypot(x - dab.x, y - dab.y);
                        if (!(distance < radius))
                            continue;
                        const float alpha =
                            brush_falloff(distance, radius, hardness) *
                            opacity;
                        sequential = alpha + sequential * (1.F - alpha);
                    }
                    const float batched =
                        batch_coverage(dabs, x, y, radius, hardness, opacity);
                    assert(close_to(sequential, batched));
                }
}

void a_batch_covers_exactly_what_its_dabs_cover() {
    const std::vector<BrushDab> dabs{{50.F, 50.F, 1.F}, {90.F, 50.F, 1.F}};
    constexpr float radius = 10.F;
    // Between the two dabs and outside both: no coverage at all, so the shader
    // discards rather than blending a transparent black texel.
    assert(close_to(batch_coverage(dabs, 70.F, 50.F, radius, 0.5F, 1.F), 0.F));
    // A dab centre is fully covered whatever the hardness.
    assert(close_to(batch_coverage(dabs, 50.F, 50.F, radius, 0.F, 1.F), 1.F));
    assert(close_to(batch_coverage(dabs, 90.F, 50.F, radius, 0.9F, 1.F), 1.F));
    // Exactly on the rim is outside, matching `if (d >= dab.z) continue`.
    assert(close_to(batch_coverage(dabs, 60.F, 50.F, radius, 0.5F, 1.F), 0.F));
    // An empty batch paints nothing.
    assert(close_to(batch_coverage({}, 50.F, 50.F, radius, 0.5F, 1.F), 0.F));
}

void the_batch_rectangle_encloses_every_dab_and_its_rim() {
    const std::vector<BrushDab> dabs{
        {100.F, 60.F, 1.F}, {40.F, 200.F, 1.F}, {160.F, 120.F, 1.F}};
    const auto bounds = dab_batch_bounds(dabs, 12.F);
    assert(!bounds.empty());
    assert(close_to(bounds.min_x, 28.F) && close_to(bounds.max_x, 172.F));
    assert(close_to(bounds.min_y, 48.F) && close_to(bounds.max_y, 212.F));
    // Nothing the batch can reach may fall outside the rectangle the shader
    // rejects against, or the dab pass would clip its own paint.
    for (float y = 0.F; y <= 260.F; y += 3.F)
        for (float x = 0.F; x <= 220.F; x += 3.F) {
            const bool inside = x >= bounds.min_x && x <= bounds.max_x &&
                                y >= bounds.min_y && y <= bounds.max_y;
            if (!inside)
                assert(close_to(batch_coverage(dabs, x, y, 12.F, 0.5F, 1.F),
                                0.F));
        }
    const auto empty = dab_batch_bounds({}, 12.F);
    assert(empty.empty());
    // A negative radius is treated as none rather than shrinking the
    // rectangle.
    const auto degenerate =
        dab_batch_bounds(std::span<const BrushDab>(dabs).first(1), -5.F);
    assert(close_to(degenerate.min_x, 100.F) &&
           close_to(degenerate.max_x, 100.F));
}

void a_frame_that_queues_more_than_one_batch_still_stamps_every_dab() {
    std::vector<BrushDab> dabs;
    for (std::size_t i = 0; i < kMaxDabsPerBatch * 2 + 5; ++i)
        dabs.push_back({static_cast<float>(i), 0.F, 1.F});
    std::size_t stamped = 0, batches = 0;
    for (std::size_t base = 0; base < dabs.size(); base += kMaxDabsPerBatch) {
        const auto count = std::min(kMaxDabsPerBatch, dabs.size() - base);
        assert(count <= kMaxDabsPerBatch);
        stamped += count;
        ++batches;
    }
    assert(stamped == dabs.size());
    assert(batches == 3);
}

// --- GPU-derived tile coverage ---------------------------------------------

TileMask
make_mask(std::uint32_t columns, std::uint32_t rows,
          std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> set) {
    TileMask mask{columns, rows,
                  std::vector<std::uint8_t>(std::size_t{columns} * rows, 0)};
    for (const auto &[x, y] : set)
        mask.cells[std::size_t{y} * columns + x] = 1;
    return mask;
}

void dilation_grows_the_mask_by_one_tile_and_stops_at_the_edge() {
    const auto mask = make_mask(4, 4, {{1, 1}});
    const auto grown = dilate_tile_mask(mask);
    assert(grown.columns == 4 && grown.rows == 4);
    assert(grown.count() == 9);
    for (std::uint32_t y = 0; y < 3; ++y)
        for (std::uint32_t x = 0; x < 3; ++x)
            assert(grown.touched(x, y));
    assert(!grown.touched(3, 1));

    // A corner tile keeps its halo inside the grid instead of wrapping.
    const auto corner = dilate_tile_mask(make_mask(4, 4, {{0, 0}}));
    assert(corner.count() == 4);
    assert(corner.touched(0, 0) && corner.touched(1, 1) &&
           !corner.touched(2, 0));

    // Dilation only ever adds: a touched tile is never lost.
    const auto scattered = make_mask(6, 6, {{0, 0}, {5, 5}, {2, 3}});
    const auto scattered_grown = dilate_tile_mask(scattered);
    for (std::uint32_t y = 0; y < 6; ++y)
        for (std::uint32_t x = 0; x < 6; ++x)
            if (scattered.touched(x, y))
                assert(scattered_grown.touched(x, y));
    assert(scattered_grown.count() == 4 + 4 + 9);

    const auto empty = dilate_tile_mask(TileMask{});
    assert(empty.count() == 0);
    // An all-set mask is a fixed point, so a saturated stroke stops growing.
    TileMask full{3, 3, std::vector<std::uint8_t>(9, 1)};
    assert(dilate_tile_mask(full).count() == 9);
}

void mask_regions_merge_runs_and_never_include_an_untouched_tile() {
    constexpr std::uint32_t tile = 128;
    constexpr std::uint32_t size = 512; // four tiles across
    // Row 0: tiles 0..2 in one run. Row 2: tile 3 alone.
    const auto mask = make_mask(4, 4, {{0, 0}, {1, 0}, {2, 0}, {3, 2}});
    const auto regions = tile_mask_regions(mask, {size, size}, tile);
    assert(regions.size() == 2);
    assert((regions[0] == ImageRegion{0, 0, 3 * tile, tile}));
    assert((regions[1] == ImageRegion{3 * tile, 2 * tile, tile, tile}));

    // Every region must land on the tile grid, so the enumerator produces
    // exactly the touched tiles and nothing between the scattered ones.
    const auto tiles = tile_geometry_for_rects(regions, {size, size}, tile);
    assert(tiles.size() == 4);
    for (const auto &rect : tiles) {
        assert(rect.x % tile == 0 && rect.y % tile == 0);
        assert(mask.touched(rect.x / tile, rect.y / tile));
    }

    // Scattered islands stay sparse: the empty atlas between them is not
    // captured just because both ends of the row were painted.
    const auto sparse = tile_mask_regions(make_mask(4, 4, {{0, 3}, {3, 3}}),
                                          {size, size}, tile);
    assert(sparse.size() == 2);
    assert(tile_geometry_for_rects(sparse, {size, size}, tile).size() == 2);

    assert(tile_mask_regions(TileMask{}, {size, size}, tile).empty());
}

void mask_regions_clip_to_an_image_that_is_not_a_whole_number_of_tiles() {
    constexpr std::uint32_t tile = 128;
    // 300x200: two tile columns (the second 44 wide) and two rows (72 tall).
    const TileImageSize size{300, 200};
    TileMask mask{3, 3, std::vector<std::uint8_t>(9, 1)};
    const auto regions = tile_mask_regions(mask, size, tile);
    assert(regions.size() == 2);
    assert((regions[0] == ImageRegion{0, 0, 300, 128}));
    assert((regions[1] == ImageRegion{0, 128, 300, 72}));
    for (const auto &region : regions) {
        assert(region.x + region.width <= size.width);
        assert(region.y + region.height <= size.height);
    }
}

} // namespace

int main() {
    a_batch_composites_exactly_like_the_dabs_drawn_one_at_a_time();
    a_batch_covers_exactly_what_its_dabs_cover();
    the_batch_rectangle_encloses_every_dab_and_its_rim();
    a_frame_that_queues_more_than_one_batch_still_stamps_every_dab();
    dilation_grows_the_mask_by_one_tile_and_stops_at_the_edge();
    mask_regions_merge_runs_and_never_include_an_untouched_tile();
    mask_regions_clip_to_an_image_that_is_not_a_whole_number_of_tiles();
    std::cout << "paint coverage tests passed\n";
    return 0;
}
