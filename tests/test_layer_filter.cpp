#include "dcc/layer_filter.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace dcc;

namespace {

bool near(float a, float b, float tolerance = 1e-4F) {
    return std::fabs(a - b) <= tolerance;
}

void levels_remap_each_component() {
    const LayerFilter contrast{LayerFilterKind::levels, 0.25F, 0.75F};
    // Straight 0.5 at half coverage: the filter works on straight colour and
    // premultiplies again, so alpha never moves.
    const auto out = apply_layer_filter({0.25F, 0.1F, 0.4F, 0.5F}, contrast);
    assert(near(out.a, 0.5F));
    assert(near(out.r, 0.25F)); // 0.5 stays at the middle
    assert(near(out.g, 0.F));   // 0.2 is below in_low
    assert(near(out.b, 0.5F));  // 0.8 is above in_high
    LayerFilter gamma{};
    gamma.gamma = 2.F;
    assert(near(apply_layer_filter({0.25F, 0, 0, 1}, gamma).r, 0.5F));
    LayerFilter out_range{};
    out_range.out_low = 0.2F;
    out_range.out_high = 0.4F;
    assert(near(apply_layer_filter({1, 0, 0.5F, 1}, out_range).r, 0.4F));
    assert(near(apply_layer_filter({1, 0, 0.5F, 1}, out_range).g, 0.2F));
}

void hsv_turns_hue_and_scales_the_rest() {
    LayerFilter hue{.kind = LayerFilterKind::hsv, .hue = 1.F / 3.F};
    const auto green = apply_layer_filter({1, 0, 0, 1}, hue);
    assert(near(green.r, 0.F) && near(green.g, 1.F) && near(green.b, 0.F));
    LayerFilter grey{.kind = LayerFilterKind::hsv, .saturation = 0.F};
    const auto g = apply_layer_filter({0.8F, 0.2F, 0.4F, 1}, grey);
    assert(near(g.r, 0.8F) && near(g.g, 0.8F) && near(g.b, 0.8F));
    LayerFilter dim{.kind = LayerFilterKind::hsv, .value = 0.5F};
    const auto d = apply_layer_filter({0.8F, 0.4F, 0.2F, 1}, dim);
    assert(near(d.r, 0.4F) && near(d.g, 0.2F) && near(d.b, 0.1F));
}

void invert_and_empty_texels() {
    const LayerFilter invert{.kind = LayerFilterKind::invert};
    const auto out = apply_layer_filter({0.2F, 0.5F, 0.F, 0.5F}, invert);
    assert(near(out.r, 0.3F) && near(out.g, 0.F) && near(out.b, 0.5F) &&
           near(out.a, 0.5F));
    // Nothing painted below: nothing to filter, not black.
    const auto empty = apply_layer_filter({0, 0, 0, 0}, invert);
    assert(empty.r == 0.F && empty.a == 0.F);
}

void coverage_blends_towards_the_filtered_texel() {
    const LayerFilter invert{.kind = LayerFilterKind::invert};
    const PremultipliedRgba below{0.2F, 0.2F, 0.2F, 1.F};
    assert(near(filter_over(below, invert, 0.F).r, 0.2F));
    assert(near(filter_over(below, invert, 1.F).r, 0.8F));
    assert(near(filter_over(below, invert, 0.5F).r, 0.5F));
    assert(near(filter_over(below, invert, 0.5F).a, 1.F));
}

void json_round_trips_and_rejects_nonsense() {
    for (const auto &preset : layer_filter_presets())
        assert(layer_filter_from_json(layer_filter_to_json(preset.filter)) ==
               preset.filter);
    for (const std::string_view bad :
         {"", "[]", "{}", R"({"kind":"emboss"})",
          R"({"kind":"blur","radius":0})", R"({"kind":"blur","radius":0.5})",
          R"({"kind":"sharpen","amount":-1})",
          R"({"kind":"levels","in_low":0.5,"in_high":0.5})",
          R"({"kind":"levels","gamma":0})",
          R"({"kind":"hsv","saturation":-1})",
          R"({"kind":"levels","gamma":"x"})"}) {
        bool threw = false;
        try {
            static_cast<void>(layer_filter_from_json(bad));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        assert(threw);
    }
}

// The Gaussian: symmetric, at the texel count the radius asks for, clamped
// at the edges, and weighted by coverage so unpainted texels lend no colour.
void spatial_filters_blur_by_coverage() {
    const LayerFilter blur{.kind = LayerFilterKind::blur, .radius = 0.25F};
    assert(filter_radius_texels(blur, 8) == 2);
    assert(filter_radius_texels(blur, 4096) == kMaxFilterRadius);
    assert(filter_radius_texels({.radius = 1e-6F}, 64) == 1);
    const auto k = filter_kernel(2);
    assert(k.size() == 3 && near(k[0], 1.F) && k[1] > k[2]);

    // A red texel beside a transparent gutter keeps its colour and alpha.
    std::vector<PremultipliedRgba> row(8, PremultipliedRgba{});
    for (std::size_t x = 0; x < 4; ++x)
        row[x] = {0.5F, 0.F, 0.F, 0.5F}; // half-covered pure red
    const auto blurred = blur_premultiplied(row, 8, 1, 2);
    const auto edge = apply_spatial_filter(row[3], blurred[3], blur);
    assert(near(edge.r, 0.5F) && near(edge.g, 0.F) && near(edge.a, 0.5F));
    // Unpainted texels stay unpainted.
    assert(apply_spatial_filter(row[5], blurred[5], blur).a == 0.F);

    // A step blurs towards the middle; sharpening pushes it apart.
    std::vector<PremultipliedRgba> step(8);
    for (std::size_t x = 0; x < 8; ++x) {
        const float v = x < 4 ? 0.2F : 0.8F;
        step[x] = {v, v, v, 1.F};
    }
    const auto around = blur_premultiplied(step, 8, 1, 2);
    const auto soft = apply_spatial_filter(step[3], around[3], blur);
    assert(soft.r > 0.2F && soft.r < 0.5F);
    const LayerFilter sharpen{
        .kind = LayerFilterKind::sharpen, .radius = 0.25F, .amount = 1.F};
    assert(apply_spatial_filter(step[3], around[3], sharpen).r < 0.2F);
    assert(apply_spatial_filter(step[4], around[4], sharpen).r > 0.8F);
    // Far from the step nothing moves, and the edges are clamped, not black.
    assert(near(apply_spatial_filter(step[0], around[0], sharpen).r, 0.2F));
    assert(near(apply_spatial_filter(step[7], around[7], blur).r, 0.8F));
    // Columns as well as rows.
    std::vector<PremultipliedRgba> column(8);
    for (std::size_t y = 0; y < 8; ++y)
        column[y] = step[y];
    const auto down = blur_premultiplied(column, 1, 8, 2);
    assert(near(down[3].r / down[3].a, around[3].r / around[3].a));
}

void parameters_nudge_within_range() {
    assert(layer_filter_params(LayerFilterKind::levels).size() == 5);
    assert(layer_filter_params(LayerFilterKind::hsv).size() == 3);
    assert(layer_filter_params(LayerFilterKind::blur).size() == 1);
    assert(layer_filter_params(LayerFilterKind::sharpen).size() == 2);
    assert(layer_filter_params(LayerFilterKind::invert).empty());

    LayerFilter f{};
    f = nudge_layer_filter(f, 2, 3.F); // gamma
    assert(near(f.gamma, 1.3F));
    f = nudge_layer_filter(f, 2, -100.F);
    assert(near(f.gamma, 0.1F));
    // The input range never closes: in_low stops short of in_high.
    f.in_high = 0.3F;
    f = nudge_layer_filter(f, 0, 20.F);
    assert(f.in_low < f.in_high && near(f.in_low, 0.29F));
    f = nudge_layer_filter(f, 1, -20.F);
    assert(f.in_high > f.in_low);
    // What a nudge makes, a project reads back.
    static_cast<void>(layer_filter_from_json(layer_filter_to_json(f)));

    LayerFilter hsv{.kind = LayerFilterKind::hsv, .hue = 0.49F};
    hsv = nudge_layer_filter(hsv, 0, 1.F);
    assert(hsv.hue < 0.F && hsv.hue >= -0.5F);
    LayerFilter blur{.kind = LayerFilterKind::blur};
    for (int i = 0; i < 100; ++i)
        blur = nudge_layer_filter(blur, 0, 1.F);
    assert(near(blur.radius, 0.03F));
    static_cast<void>(layer_filter_from_json(layer_filter_to_json(blur)));
    // An index past the kind's parameters changes nothing.
    assert(nudge_layer_filter(blur, 1, 1.F) == blur);
}

} // namespace

int main() {
    levels_remap_each_component();
    hsv_turns_hue_and_scales_the_rest();
    invert_and_empty_texels();
    coverage_blends_towards_the_filtered_texel();
    json_round_trips_and_rejects_nonsense();
    spatial_filters_blur_by_coverage();
    parameters_nudge_within_range();
    std::cout << "layer filter tests passed\n";
    return 0;
}
