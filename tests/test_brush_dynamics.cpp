#include "dcc/brush_dynamics.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>

using namespace dcc;
namespace {
void require(bool value,
             std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("brush dynamics test line " +
                                 std::to_string(at.line()));
}
bool near(float a, float b, float eps = 1e-5F) {
    return std::abs(a - b) <= eps;
}

// The defaults paint as the brush always did: pressure is opacity, size is
// the brush's, nothing turns or recolours.
void defaults_are_the_old_brush() {
    const BrushDynamics d;
    for (const std::uint64_t serial : {0ULL, 7ULL, 123456ULL}) {
        const auto v = vary_dab(d, 0.F, 0.6F, serial);
        require(near(v.radius_scale, 1.F));
        require(near(v.opacity, 0.6F));
        require(near(v.turn, 0.F));
        require(jitter_color({0.2F, 0.5F, 0.7F}, d, v.color_seed) ==
                std::array<float, 3>{0.2F, 0.5F, 0.7F});
    }
    // The old size jitter keeps its dabs (salt 3).
    const auto v = vary_dab(d, 0.5F, 1.F, 42);
    require(near(v.radius_scale, 1.F - 0.5F * dab_random(42, 3)));
}

void pressure_drives_size_through_a_curve() {
    BrushDynamics d;
    d.pressure_size = true;
    d.min_size = 0.2F;
    require(near(vary_dab(d, 0.F, 0.F, 1).radius_scale, 0.2F));
    require(near(vary_dab(d, 0.F, 1.F, 1).radius_scale, 1.F));
    require(near(vary_dab(d, 0.F, 0.5F, 1).radius_scale, 0.6F));
    d.pressure_gamma = 2.F;
    require(near(vary_dab(d, 0.F, 0.5F, 1).radius_scale, 0.2F + 0.8F * 0.25F));
    require(near(vary_dab(d, 0.F, 0.5F, 1).opacity, 0.25F));
    d.pressure_opacity = false;
    require(near(vary_dab(d, 0.F, 0.1F, 1).opacity, 1.F));
}

void jitter_stays_in_bounds_and_repeats() {
    BrushDynamics d;
    d.pressure_opacity = false;
    d.opacity_jitter = 0.5F;
    d.angle_jitter = 0.25F;
    float low = 1.F, high = 0.F, turn_low = 9.F, turn_high = -9.F;
    for (std::uint64_t s = 0; s < 2000; ++s) {
        const auto v = vary_dab(d, 0.F, 1.F, s);
        require(v.opacity >= 0.5F - 1e-6F && v.opacity <= 1.F);
        require(std::abs(v.turn) <= 0.25F * 3.14159265F + 1e-5F);
        low = std::min(low, v.opacity);
        high = std::max(high, v.opacity);
        turn_low = std::min(turn_low, v.turn);
        turn_high = std::max(turn_high, v.turn);
        const auto again = vary_dab(d, 0.F, 1.F, s);
        require(again.opacity == v.opacity && again.turn == v.turn &&
                again.color_seed == v.color_seed);
        // The colour seed is three whole bytes, exact in a float.
        require(v.color_seed >= 0.F && v.color_seed < 16777216.F &&
                v.color_seed == std::floor(v.color_seed));
    }
    require(low < 0.55F && high > 0.95F);
    require(turn_low < -0.7F && turn_high > 0.7F);
}

void colour_jitter_varies_within_its_amounts() {
    BrushDynamics d;
    d.value_jitter = 0.2F;
    const std::array<float, 3> base{0.6F, 0.3F, 0.2F};
    float darkest = 1.F, brightest = 0.F;
    for (std::uint64_t s = 0; s < 500; ++s) {
        const auto c =
            jitter_color(base, d, vary_dab(d, 0.F, 1.F, s).color_seed);
        const float v = std::max({c[0], c[1], c[2]});
        darkest = std::min(darkest, v);
        brightest = std::max(brightest, v);
        // Value alone keeps the hue and saturation: the channels keep
        // their ratios.
        require(near(c[1] / c[0], 0.5F, 2e-3F) &&
                near(c[2] / c[0], 1.F / 3.F, 2e-3F));
    }
    require(darkest >= 0.6F * 0.8F - 1e-3F &&
            brightest <= 0.6F * 1.2F + 1e-3F);
    require(darkest < 0.5F && brightest > 0.7F);
    // Hue jitter moves the colour; without it, nothing moves.
    d = {};
    d.hue_jitter = 0.2F;
    bool moved = false;
    for (std::uint64_t s = 0; s < 50; ++s) {
        const auto c =
            jitter_color(base, d, vary_dab(d, 0.F, 1.F, s).color_seed);
        moved = moved || std::abs(c[0] - base[0]) + std::abs(c[1] - base[1]) +
                                 std::abs(c[2] - base[2]) >
                             0.05F;
        for (const float x : c)
            require(x >= 0.F && x <= 1.F);
    }
    require(moved);
    require(!std::string(jitter_color_glsl()).empty());
}

void presets_round_trip() {
    const auto &shipped = default_brush_presets();
    require(shipped.size() >= 6);
    require(shipped.front().name == "Basic round");
    const auto text = brush_presets_to_text(shipped);
    const auto back = brush_presets_from_text(text);
    require(back.size() == shipped.size());
    for (std::size_t i = 0; i < back.size(); ++i) {
        require(back[i].name == shipped[i].name);
        require(back[i].custom);
        require(near(back[i].hardness, shipped[i].hardness) &&
                near(back[i].opacity, shipped[i].opacity) &&
                near(back[i].spacing, shipped[i].spacing) &&
                near(back[i].scatter, shipped[i].scatter) &&
                near(back[i].size_jitter, shipped[i].size_jitter) &&
                back[i].random_turn == shipped[i].random_turn);
        const auto &a = back[i].dynamics, &b = shipped[i].dynamics;
        require(a.pressure_opacity == b.pressure_opacity &&
                a.pressure_size == b.pressure_size &&
                near(a.min_size, b.min_size) &&
                near(a.pressure_gamma, b.pressure_gamma) &&
                near(a.opacity_jitter, b.opacity_jitter) &&
                near(a.hue_jitter, b.hue_jitter) && a.cluster == b.cluster);
    }
    // Junk is skipped, unknown keys ignored, values clamped.
    const auto odd = brush_presets_from_text(
        "\n\tno name\nMine\tcluster=99\topacity=abc\tfuture=1\tspacing=0\r\n");
    require(odd.size() == 1 && odd[0].name == "Mine");
    require(odd[0].dynamics.cluster == kMaxBrushCluster);
    require(near(odd[0].opacity, 1.F));
    require(near(odd[0].spacing, 0.01F));
}
} // namespace

int main() {
    try {
        defaults_are_the_old_brush();
        pressure_drives_size_through_a_curve();
        jitter_stays_in_bounds_and_repeats();
        colour_jitter_varies_within_its_amounts();
        presets_round_trip();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "brush dynamics tests passed\n";
}
