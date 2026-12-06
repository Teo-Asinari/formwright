#include "dcc/color_picker.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

using namespace dcc;

namespace {

bool close_to(float a, float b, float tolerance = 1e-4F) {
    return std::abs(a - b) <= tolerance;
}

bool same_color(ColorRgb a, ColorRgb b, float tolerance = 1e-4F) {
    return close_to(a.r, b.r, tolerance) && close_to(a.g, b.g, tolerance) &&
           close_to(a.b, b.b, tolerance);
}

// --- HSV --------------------------------------------------------------------

void the_hue_wheel_lands_on_the_colours_it_is_named_after() {
    assert(same_color(hsv_to_rgb({0.F, 1.F, 1.F}), {1.F, 0.F, 0.F}));
    assert(same_color(hsv_to_rgb({60.F, 1.F, 1.F}), {1.F, 1.F, 0.F}));
    assert(same_color(hsv_to_rgb({120.F, 1.F, 1.F}), {0.F, 1.F, 0.F}));
    assert(same_color(hsv_to_rgb({180.F, 1.F, 1.F}), {0.F, 1.F, 1.F}));
    assert(same_color(hsv_to_rgb({240.F, 1.F, 1.F}), {0.F, 0.F, 1.F}));
    assert(same_color(hsv_to_rgb({300.F, 1.F, 1.F}), {1.F, 0.F, 1.F}));
    // Zero saturation is grey at every hue; zero value is black at every one.
    assert(same_color(hsv_to_rgb({210.F, 0.F, 0.75F}), {0.75F, 0.75F, 0.75F}));
    assert(same_color(hsv_to_rgb({210.F, 1.F, 0.F}), {0.F, 0.F, 0.F}));
}

// The saturation/value square the viewport draws is one bilinear gradient
// between white, the hue, and black -- which is only legitimate because
// hsv_to_rgb really is v * lerp(white, hue, s). If that stops holding, the
// square stops agreeing with the colour it hands the brush.
void the_square_is_a_bilinear_ramp_between_white_the_hue_and_black() {
    for (float h = 0.F; h < 360.F; h += 17.F) {
        const auto pure = hsv_to_rgb({h, 1.F, 1.F});
        for (float s = 0.F; s <= 1.F; s += 0.125F)
            for (float v = 0.F; v <= 1.F; v += 0.125F) {
                const auto expected = ColorRgb{v * (1.F - s + s * pure.r),
                                               v * (1.F - s + s * pure.g),
                                               v * (1.F - s + s * pure.b)};
                assert(same_color(hsv_to_rgb({h, s, v}), expected));
            }
    }
}

void hue_wraps_instead_of_sticking_at_the_end_of_the_strip() {
    assert(same_color(hsv_to_rgb({360.F, 1.F, 1.F}),
                      hsv_to_rgb({0.F, 1.F, 1.F})));
    assert(same_color(hsv_to_rgb({420.F, 1.F, 0.5F}),
                      hsv_to_rgb({60.F, 1.F, 0.5F})));
    assert(same_color(hsv_to_rgb({-60.F, 1.F, 1.F}),
                      hsv_to_rgb({300.F, 1.F, 1.F})));
    // Saturation and value are clamped, not wrapped: a drag off the square
    // edge stays at the edge.
    assert(
        same_color(hsv_to_rgb({0.F, 4.F, 9.F}), hsv_to_rgb({0.F, 1.F, 1.F})));
    assert(same_color(hsv_to_rgb({0.F, -1.F, -1.F}), {0.F, 0.F, 0.F}));
}

void hsv_survives_a_round_trip_through_rgb() {
    for (float h = 0.F; h < 360.F; h += 11.F)
        for (float s = 0.05F; s <= 1.F; s += 0.1F)
            for (float v = 0.05F; v <= 1.F; v += 0.1F) {
                const ColorHsv start{h, s, v};
                const auto back = rgb_to_hsv(hsv_to_rgb(start));
                assert(close_to(back.s, s, 1e-3F));
                assert(close_to(back.v, v, 1e-3F));
                // Hue is an angle, so 359.9 and 0.1 are neighbours.
                const float delta = std::abs(back.h - h);
                assert(std::min(delta, 360.F - delta) < 0.2F);
            }
}

void grey_reports_no_hue_rather_than_a_stale_one() {
    const auto grey = rgb_to_hsv({0.4F, 0.4F, 0.4F});
    assert(close_to(grey.h, 0.F) && close_to(grey.s, 0.F) &&
           close_to(grey.v, 0.4F));
    const auto black = rgb_to_hsv({0.F, 0.F, 0.F});
    assert(close_to(black.h, 0.F) && close_to(black.s, 0.F) &&
           close_to(black.v, 0.F));
}

void scene_entry_preserves_hdr_and_remembers_achromatic_components() {
    HsvEditor editor;
    editor.sync({8.F, 4.F, 2.F});
    const auto start = editor.hsv();
    assert(close_to(start.h, 20.F));
    assert(close_to(start.s, 0.75F));
    assert(close_to(start.v, 8.F));
    assert(same_color(editor.set(start), {8.F, 4.F, 2.F}));

    const auto grey = editor.set({210.F, 0.F, 0.5F});
    editor.sync(grey); // Rebuilding the UI must not reset hue.
    assert(close_to(editor.hsv().h, 210.F));
    const auto black = editor.set({210.F, 0.8F, 0.F});
    editor.sync(black);
    assert(close_to(editor.hsv().h, 210.F));
    assert(close_to(editor.hsv().s, 0.8F));
    auto lifted = editor.hsv();
    lifted.v = 4.F;
    assert(same_color(editor.set(lifted), {0.8F, 2.4F, 4.F}));

    // Undo, external edits and another property must be read from RGB.
    editor.sync({0.F, 2.F, 0.F});
    assert(close_to(editor.hsv().h, 120.F));
    assert(close_to(editor.hsv().v, 2.F));
    assert(same_color(editor.set({-60.F, 2.F, -1.F}), {0.F, 0.F, 0.F}));
    assert(close_to(editor.hsv().h, 300.F));
    assert(close_to(editor.hsv().s, 1.F));
}

// --- hex --------------------------------------------------------------------

void hex_names_the_exact_byte_the_paint_target_stores() {
    assert(format_hex({0.F, 0.F, 0.F}) == "000000");
    assert(format_hex({1.F, 1.F, 1.F}) == "FFFFFF");
    // The preset the swatch row already offered: rgb8(196, 68, 62).
    assert(format_hex({196.F / 255.F, 68.F / 255.F, 62.F / 255.F}) ==
           "C4443E");
    // Out-of-range input is clamped rather than wrapped into a nonsense byte.
    assert(format_hex({-1.F, 2.F, 0.5F}) == "00FF80");
}

void hex_parses_the_forms_a_person_actually_types() {
    const auto full = parse_hex("C4443E");
    assert(
        full &&
        same_color(*full, {196.F / 255.F, 68.F / 255.F, 62.F / 255.F}, 1e-6F));
    // Leading hash, surrounding spaces, and lower case are all the same
    // colour.
    const auto messy = parse_hex("  #c4443e ");
    assert(messy && same_color(*messy, *full, 1e-6F));
    // Three digits double each nibble, as CSS does.
    const auto shorthand = parse_hex("#F0C");
    assert(shorthand &&
           same_color(*shorthand, {1.F, 0.F, 204.F / 255.F}, 1e-6F));
    // Round trip: every byte triple survives format -> parse unchanged.
    for (int r = 0; r < 256; r += 17)
        for (int g = 0; g < 256; g += 37)
            for (int b = 0; b < 256; b += 51) {
                const ColorRgb start{static_cast<float>(r) / 255.F,
                                     static_cast<float>(g) / 255.F,
                                     static_cast<float>(b) / 255.F};
                const auto back = parse_hex(format_hex(start));
                assert(back && same_color(*back, start, 1e-6F));
            }
}

void a_bad_hex_field_is_rejected_rather_than_half_read() {
    assert(!parse_hex(""));
    assert(!parse_hex("#"));
    assert(!parse_hex("12345"));   // wrong length
    assert(!parse_hex("1234567")); // wrong length
    assert(!parse_hex("C4443G"));  // not a hex digit
    assert(!parse_hex("0x4443E")); // no C-style prefix
    assert(!parse_hex("C4443E extra"));
}

// --- scalar fields ----------------------------------------------------------

void a_scalar_field_takes_decimals_and_percentages() {
    const auto half = parse_unit_scalar("0.5");
    assert(half && close_to(*half, 0.5F));
    const auto bare = parse_unit_scalar(".45");
    assert(bare && close_to(*bare, 0.45F));
    const auto whole = parse_unit_scalar(" 1 ");
    assert(whole && close_to(*whole, 1.F));
    const auto pct = parse_unit_scalar("45%");
    assert(pct && close_to(*pct, 0.45F));
    const auto spaced_pct = parse_unit_scalar("  7.5 % ");
    assert(spaced_pct && close_to(*spaced_pct, 0.075F));
    // Out of range clamps: a typed 200 is full, not a wrapped value.
    const auto over = parse_unit_scalar("200%");
    assert(over && close_to(*over, 1.F));
    const auto under = parse_unit_scalar("-3");
    assert(under && close_to(*under, 0.F));

    assert(!parse_unit_scalar(""));
    assert(!parse_unit_scalar("%"));
    assert(!parse_unit_scalar("abc"));
    assert(!parse_unit_scalar("0.5x"));
    assert(!parse_unit_scalar("0.5 0.5"));
    assert(!parse_unit_scalar("inf"));
    assert(!parse_unit_scalar("nan"));
}

void a_scalar_readout_round_trips_through_its_own_text() {
    assert(format_unit_scalar(0.F) == "0.00");
    assert(format_unit_scalar(1.F) == "1.00");
    assert(format_unit_scalar(0.456F) == "0.46");
    assert(format_unit_scalar(2.F) == "1.00");
    for (int i = 0; i <= 100; ++i) {
        const float value = static_cast<float>(i) / 100.F;
        const auto back = parse_unit_scalar(format_unit_scalar(value));
        assert(back && close_to(*back, value, 1e-3F));
    }
}

// --- track mapping ----------------------------------------------------------

void a_track_maps_a_pointer_to_a_fraction_and_back() {
    assert(close_to(slider_fraction(40.F, 40.F, 200.F), 0.F));
    assert(close_to(slider_fraction(140.F, 40.F, 200.F), 0.5F));
    assert(close_to(slider_fraction(240.F, 40.F, 200.F), 1.F));
    // A drag that leaves the widget pins to the end it left by.
    assert(close_to(slider_fraction(-500.F, 40.F, 200.F), 0.F));
    assert(close_to(slider_fraction(9000.F, 40.F, 200.F), 1.F));
    // A collapsed track has no fraction to report and must not divide by zero.
    assert(close_to(slider_fraction(17.F, 40.F, 0.F), 0.F));
    assert(close_to(slider_fraction(17.F, 40.F, -8.F), 0.F));

    for (int i = 0; i <= 20; ++i) {
        const float fraction = static_cast<float>(i) / 20.F;
        const float x = slider_position(fraction, 40.F, 200.F);
        assert(close_to(slider_fraction(x, 40.F, 200.F), fraction));
    }
    assert(close_to(slider_position(-1.F, 40.F, 200.F), 40.F));
    assert(close_to(slider_position(2.F, 40.F, 200.F), 240.F));
}

} // namespace

int main() {
    the_hue_wheel_lands_on_the_colours_it_is_named_after();
    the_square_is_a_bilinear_ramp_between_white_the_hue_and_black();
    hue_wraps_instead_of_sticking_at_the_end_of_the_strip();
    hsv_survives_a_round_trip_through_rgb();
    grey_reports_no_hue_rather_than_a_stale_one();
    scene_entry_preserves_hdr_and_remembers_achromatic_components();
    hex_names_the_exact_byte_the_paint_target_stores();
    hex_parses_the_forms_a_person_actually_types();
    a_bad_hex_field_is_rejected_rather_than_half_read();
    a_scalar_field_takes_decimals_and_percentages();
    a_scalar_readout_round_trips_through_its_own_text();
    a_track_maps_a_pointer_to_a_fraction_and_back();
    std::cout << "colour picker tests passed\n";
    return 0;
}
