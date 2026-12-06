// Pins how the brushes feel, measured on a flat slab (dcc::measure_stroke):
// one straight stroke's peak displacement and width, in brush radii. The table
// these bands were read from is printed by dcc_sculpt_tuning.
#include "dcc/sculpt_tuning.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("sculpt tuning test failed at line " +
                                 std::to_string(where.line()));
}
dcc::SculptBrush brush(dcc::SculptBrushMode mode) {
    dcc::SculptBrush b;
    b.mode = mode;
    return b; // default strength, spacing and falloff
}
} // namespace

int main() {
    using dcc::measure_stroke;
    using dcc::SculptBrushMode;
    const auto add = brush(SculptBrushMode::add);

    // One default add stroke raises a visible ridge -- about a seventh of the
    // radius -- not the two thirds it used to, and several passes build a
    // bead.
    const auto one = measure_stroke(add, 8, 1.F, 1);
    require(one.height > 0.10F && one.height < 0.20F);
    const auto three = measure_stroke(add, 8, 1.F, 3);
    require(three.height > 2.5F * one.height &&
            three.height < 3.3F * one.height);

    // Strength is per stroke: spacing, voxel size and falloff shape do not
    // change how much a stroke builds.
    float lowest = 1e9F, highest = 0.F;
    for (const float spacing : {0.2F, 0.35F, 0.5F}) {
        auto spaced = add;
        spaced.spacing = spacing;
        const float h = measure_stroke(spaced, 8, 1.F, 1).height;
        lowest = std::min(lowest, h);
        highest = std::max(highest, h);
    }
    require(highest < 1.1F * lowest);
    const auto finer = measure_stroke(add, 16, 1.F, 1);
    require(std::abs(finer.height - one.height) < 0.1F * one.height);
    auto linear = add;
    linear.falloff = dcc::SculptFalloff::linear;
    require(std::abs(measure_stroke(linear, 8, 1.F, 1).height - one.height) <
            0.25F * one.height);

    // Pen pressure: linear by default, shaped by the curve, and optionally
    // sizing the brush instead of only weakening it.
    const auto half = measure_stroke(add, 8, 0.5F, 1);
    require(half.height > 0.4F * one.height &&
            half.height < 0.6F * one.height);
    auto firm = add;
    firm.pressure_gamma = 2.F;
    const auto firm_half = measure_stroke(firm, 8, 0.5F, 1);
    require(firm_half.height > 0.18F * one.height &&
            firm_half.height < 0.32F * one.height);
    auto sized = add;
    sized.pressure_size = true;
    const auto sized_half = measure_stroke(sized, 16, 0.5F, 1);
    require(sized_half.width < 0.8F * finer.width);

    // Subtract is add's mirror: the same depth for the same stroke. It used to
    // empty the whole brush ball in a dab and dig through the slab.
    const auto sub =
        measure_stroke(brush(SculptBrushMode::subtract), 8, 1.F, 1);
    require(sub.height < 0.F &&
            std::abs(std::abs(sub.height) - one.height) < 0.05F * one.height);
    require(
        measure_stroke(brush(SculptBrushMode::subtract), 8, 1.F, 3).height >
        -0.6F);

    // Crease is a narrow, bounded groove.
    const auto crease =
        measure_stroke(brush(SculptBrushMode::crease), 8, 1.F, 1);
    require(crease.height < 0.F && std::abs(crease.height) < one.height &&
            crease.width < one.width);
    require(measure_stroke(brush(SculptBrushMode::crease), 8, 1.F, 3).height >
            -0.4F);

    // The building brushes build; smooth and flatten take a real bite out of a
    // ridge (three add passes) in one pass -- smooth used to move it 0.5%.
    for (const auto mode :
         {SculptBrushMode::inflate, SculptBrushMode::clay_add,
          SculptBrushMode::clay_strips})
        require(measure_stroke(brush(mode), 8, 1.F, 1).height >
                0.5F * one.height);
    require(measure_stroke(brush(SculptBrushMode::smooth), 8, 1.F, 1).height <
            -0.1F * three.height);
    require(measure_stroke(brush(SculptBrushMode::flatten), 8, 1.F, 1).height <
            -0.1F * three.height);
    // A wide smooth blurs at half resolution: it takes about the same bite
    // out of a ridge as the full-resolution blur, and as much as a small
    // smooth does for its size.
    {
        dcc::detail::set_sculpt_coarse_smooth(false);
        const auto full =
            measure_stroke(brush(SculptBrushMode::smooth), 32, 1.F, 1);
        dcc::detail::set_sculpt_coarse_smooth(true);
        const auto coarse =
            measure_stroke(brush(SculptBrushMode::smooth), 32, 1.F, 1);
        std::cout << "  wide smooth: full " << full.height << " (width "
                  << full.width << "), half resolution " << coarse.height
                  << " (width " << coarse.width << ")\n";
        require(coarse.height < 0.F && full.height < 0.F);
        require(std::abs(coarse.height - full.height) <
                0.25F * std::abs(full.height));
        require(std::abs(coarse.width - full.width) <
                0.25F * std::max(full.width, 0.1F));
    }

    // The reticle's readout is the brush's own arithmetic, so it has to agree
    // with what a stroke measurably does.
    for (const auto mode :
         {SculptBrushMode::add, SculptBrushMode::subtract,
          SculptBrushMode::inflate, SculptBrushMode::clay_add,
          SculptBrushMode::crease}) {
        auto b = brush(mode);
        b.radius = 1.F;
        const float predicted = dcc::brush_reticle(b).stroke_displacement;
        const float measured = measure_stroke(b, 8, 1.F, 1).height;
        std::cout << "  reticle " << static_cast<int>(mode) << ": predicted "
                  << predicted << " measured " << measured << "\n";
        require(std::abs(predicted - measured) < 0.15F * std::abs(measured));
    }
    require(dcc::brush_reticle(brush(SculptBrushMode::smooth))
                .stroke_displacement == 0.F);
    auto ring = add;
    ring.radius = 1.F;
    require(std::abs(dcc::brush_reticle(ring).falloff_radius - 0.5F) <
            0.01F); // smoothstep halves mid-radius
    ring.falloff = dcc::SculptFalloff::constant;
    require(dcc::brush_reticle(ring).falloff_radius >
            0.99F); // constant never falls
    auto narrow = brush(SculptBrushMode::crease);
    narrow.radius = 1.F;
    require(dcc::brush_reticle(narrow).falloff_radius < 0.4F);
    require(std::abs(dcc::brush_reticle(ring, 0.5F).stroke_displacement -
                     0.5F * dcc::brush_reticle(ring).stroke_displacement) <
            1e-5F);

    // Inverted, a brush does its own opposite by the same amount: Ctrl (or V)
    // turns add into subtract and back, digs with clay, raises a crease,
    // deflates with inflate, sharpens with smooth and pushes away from
    // flatten's plane.
    const auto inverted = [](SculptBrushMode mode) {
        auto b = brush(mode);
        b.invert = true;
        return b;
    };
    const auto inverted_add =
        measure_stroke(inverted(SculptBrushMode::add), 8, 1.F, 1);
    require(inverted_add.height < 0.F &&
            std::abs(std::abs(inverted_add.height) - one.height) <
                0.1F * one.height);
    const auto inverted_sub =
        measure_stroke(inverted(SculptBrushMode::subtract), 8, 1.F, 1);
    require(inverted_sub.height > 0.F &&
            std::abs(inverted_sub.height - one.height) < 0.1F * one.height);
    const auto inverted_crease =
        measure_stroke(inverted(SculptBrushMode::crease), 8, 1.F, 1);
    require(inverted_crease.height > 0.F && inverted_crease.width < one.width);
    for (const auto mode :
         {SculptBrushMode::inflate, SculptBrushMode::clay_add,
          SculptBrushMode::clay_strips}) {
        const auto dug = measure_stroke(inverted(mode), 8, 1.F, 1);
        std::cout << "  inverted " << static_cast<int>(mode) << ": "
                  << dug.height << "\n";
        require(dug.height < -0.3F * one.height);
    }
    // Smooth and flatten are measured on a ridge, and their inverses move its
    // crest the opposite way: sharpening lifts the crest (while cutting the
    // shoulders beside it, which is why this reads the centre line rather than
    // the largest displacement anywhere), and inverted flatten drives the
    // crest away from the plane instead of down to it.
    const auto smoothed =
        measure_stroke(brush(SculptBrushMode::smooth), 8, 1.F, 1);
    const auto flattened =
        measure_stroke(brush(SculptBrushMode::flatten), 8, 1.F, 1);
    const auto sharpened =
        measure_stroke(inverted(SculptBrushMode::smooth), 8, 1.F, 1);
    const auto unflattened =
        measure_stroke(inverted(SculptBrushMode::flatten), 8, 1.F, 1);
    std::cout << "  centre line: smooth " << smoothed.centre << " sharpen "
              << sharpened.centre << ", flatten " << flattened.centre
              << " inverted " << unflattened.centre << std::endl;
    require(smoothed.centre < 0.F && sharpened.centre > 0.F);
    require(flattened.centre < 0.F && unflattened.centre > 0.F);

    // The hard-surface three, all measured on the same raised ridge.
    //
    // Scrape and fill are one brush's arithmetic run in two directions, so
    // each inverted has to land exactly where the other lands forward. That
    // equality is the whole claim: if they ever drift apart, one of them has
    // grown a special case the other did not.
    const auto scraped =
        measure_stroke(brush(SculptBrushMode::scrape), 8, 1.F, 3);
    const auto filled =
        measure_stroke(brush(SculptBrushMode::fill), 8, 1.F, 3);
    const auto unscraped =
        measure_stroke(inverted(SculptBrushMode::scrape), 8, 1.F, 3);
    const auto unfilled =
        measure_stroke(inverted(SculptBrushMode::fill), 8, 1.F, 3);
    std::cout << "  scrape " << scraped.height << " (inverted "
              << unscraped.height << "), fill " << filled.height
              << " (inverted " << unfilled.height << ")" << std::endl;
    require(scraped.height < 0.F && filled.height > 0.F);
    require(std::abs(unscraped.height - filled.height) < 1e-4F);
    require(std::abs(unfilled.height - scraped.height) < 1e-4F);

    // Neither runs away: each dab stops at the plane fitted under it, so
    // passes past the first do steadily less. Add, which has no plane to stop
    // at, is the contrast.
    const auto fill_five =
        measure_stroke(brush(SculptBrushMode::fill), 8, 1.F, 6);
    const auto fill_twelve =
        measure_stroke(brush(SculptBrushMode::fill), 8, 1.F, 12);
    std::cout << "  fill 3/6/12 passes: " << filled.height << " "
              << fill_five.height << " " << fill_twelve.height << std::endl;
    require(fill_twelve.height - fill_five.height <
            fill_five.height - filled.height);

    // Pinch draws the surface across itself toward the dab's axis, so the
    // ridge's flanks move and its crest very nearly does not -- which is what
    // separates a pinch from a carve that happens to be narrow.
    const auto pinched =
        measure_stroke(brush(SculptBrushMode::pinch), 8, 1.F, 3);
    const auto spread =
        measure_stroke(inverted(SculptBrushMode::pinch), 8, 1.F, 3);
    std::cout << "  pinch flank " << pinched.height << " crest "
              << pinched.centre << ", spread flank " << spread.height
              << std::endl;
    require(std::abs(pinched.centre) < 0.5F * std::abs(pinched.height));
    require(pinched.height < 0.F && spread.height > 0.F);
    // It moves the surface sideways, so the reticle has no stem to draw.
    require(dcc::brush_reticle(brush(SculptBrushMode::pinch))
                .stroke_displacement == 0.F);
    // The reticle follows the inversion, so the stem it draws points the way
    // the stroke will actually move the surface.
    for (const auto mode :
         {SculptBrushMode::add, SculptBrushMode::subtract,
          SculptBrushMode::inflate, SculptBrushMode::clay_add,
          SculptBrushMode::crease}) {
        auto upright = brush(mode);
        upright.radius = 1.F;
        auto flipped = upright;
        flipped.invert = true;
        require(std::abs(dcc::brush_reticle(flipped).stroke_displacement +
                         dcc::brush_reticle(upright).stroke_displacement) <
                1e-6F);
    }

    std::cout << "sculpt tuning tests passed\n";
}
