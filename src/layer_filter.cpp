#include "dcc/layer_filter.hpp"

#include "json_value.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace dcc {
namespace {

float levels(float x, const LayerFilter &f) {
    x = std::clamp((x - f.in_low) / (f.in_high - f.in_low), 0.F, 1.F);
    x = std::pow(x, 1.F / f.gamma);
    return f.out_low + x * (f.out_high - f.out_low);
}

// The textbook hexcone conversion, as the shader writes it.
std::array<float, 3> to_hsv(float r, float g, float b) {
    const float hi = std::max({r, g, b}), lo = std::min({r, g, b});
    const float d = hi - lo;
    float h = 0.F;
    if (d > 0.F) {
        if (hi == r)
            h = (g - b) / d;
        else if (hi == g)
            h = 2.F + (b - r) / d;
        else
            h = 4.F + (r - g) / d;
        h /= 6.F;
        h -= std::floor(h);
    }
    return {h, hi > 0.F ? d / hi : 0.F, hi};
}

std::array<float, 3> from_hsv(float h, float s, float v) {
    const auto channel = [&](float n) {
        const float k = std::fmod(n + h * 6.F, 6.F);
        return v - v * s * std::clamp(std::min(k, 4.F - k), 0.F, 1.F);
    };
    return {channel(5.F), channel(3.F), channel(1.F)};
}

} // namespace

const char *layer_filter_kind_name(LayerFilterKind kind) noexcept {
    switch (kind) {
    case LayerFilterKind::levels:
        return "levels";
    case LayerFilterKind::hsv:
        return "hsv";
    case LayerFilterKind::invert:
        return "invert";
    case LayerFilterKind::blur:
        return "blur";
    case LayerFilterKind::sharpen:
        return "sharpen";
    case LayerFilterKind::count:
        break;
    }
    return "levels";
}

PremultipliedRgba apply_layer_filter(PremultipliedRgba texel,
                                     const LayerFilter &f) noexcept {
    if (!(texel.a > 0.F))
        return texel;
    const float inv = 1.F / texel.a;
    std::array<float, 3> c{std::clamp(texel.r * inv, 0.F, 1.F),
                           std::clamp(texel.g * inv, 0.F, 1.F),
                           std::clamp(texel.b * inv, 0.F, 1.F)};
    switch (f.kind) {
    case LayerFilterKind::levels:
        for (auto &v : c)
            v = levels(v, f);
        break;
    case LayerFilterKind::hsv: {
        auto hsv = to_hsv(c[0], c[1], c[2]);
        hsv[0] = hsv[0] + f.hue - std::floor(hsv[0] + f.hue);
        hsv[1] = std::clamp(hsv[1] * f.saturation, 0.F, 1.F);
        hsv[2] = std::clamp(hsv[2] * f.value, 0.F, 1.F);
        c = from_hsv(hsv[0], hsv[1], hsv[2]);
        break;
    }
    case LayerFilterKind::invert:
        for (auto &v : c)
            v = 1.F - v;
        break;
    case LayerFilterKind::blur:
    case LayerFilterKind::sharpen:
    case LayerFilterKind::count:
        return texel;
    }
    return {c[0] * texel.a, c[1] * texel.a, c[2] * texel.a, texel.a};
}

std::uint32_t filter_radius_texels(const LayerFilter &f,
                                   std::uint32_t size) noexcept {
    const float texels = std::round(f.radius * static_cast<float>(size));
    if (!(texels >= 1.F))
        return 1;
    return std::min(kMaxFilterRadius, static_cast<std::uint32_t>(texels));
}

std::vector<float> filter_kernel(std::uint32_t radius) {
    std::vector<float> weights(radius + 1);
    const float sigma = std::max(0.5F, static_cast<float>(radius) * 0.5F);
    for (std::uint32_t i = 0; i <= radius; ++i) {
        const auto x = static_cast<float>(i);
        weights[i] = std::exp(-(x * x) / (2.F * sigma * sigma));
    }
    return weights;
}

std::vector<PremultipliedRgba>
blur_premultiplied(std::span<const PremultipliedRgba> image,
                   std::uint32_t width, std::uint32_t height,
                   std::uint32_t radius) {
    const auto texels = static_cast<std::size_t>(width) * height;
    if (image.size() < texels)
        throw std::invalid_argument("image smaller than its size");
    const auto weights = filter_kernel(radius);
    const auto r = static_cast<std::int64_t>(radius);
    const auto pass = [&](std::span<const PremultipliedRgba> in,
                          bool horizontal) {
        std::vector<PremultipliedRgba> out(texels);
        // Rows are independent: each block writes only its own.
        detail::parallel_for(height, 16, [&](std::size_t y0, std::size_t y1) {
            for (auto y = static_cast<std::int64_t>(y0);
                 y < static_cast<std::int64_t>(y1); ++y)
                for (std::int64_t x = 0; x < width; ++x) {
                    PremultipliedRgba sum{};
                    for (std::int64_t k = -r; k <= r; ++k) {
                        const auto sx =
                            horizontal
                                ? std::clamp<std::int64_t>(x + k, 0, width - 1)
                                : x;
                        const auto sy = horizontal ? y
                                                   : std::clamp<std::int64_t>(
                                                         y + k, 0, height - 1);
                        const auto &t =
                            in[static_cast<std::size_t>(sy * width + sx)];
                        const float w =
                            weights[static_cast<std::size_t>(k < 0 ? -k : k)];
                        sum.r += w * t.r;
                        sum.g += w * t.g;
                        sum.b += w * t.b;
                        sum.a += w * t.a;
                    }
                    out[static_cast<std::size_t>(y * width + x)] = sum;
                }
        });
        return out;
    };
    const auto rows = pass(image.first(texels), true);
    return pass(rows, false);
}

PremultipliedRgba apply_spatial_filter(PremultipliedRgba texel,
                                       PremultipliedRgba blurred,
                                       const LayerFilter &f) noexcept {
    if (!(texel.a > 0.F) || !layer_filter_is_spatial(f.kind))
        return texel;
    const float inv = 1.F / texel.a;
    const std::array<float, 3> own{texel.r * inv, texel.g * inv,
                                   texel.b * inv};
    // The neighbourhood's colour, weighted by how painted each neighbour is;
    // a texel alone in its neighbourhood (blurred.a is then its own share)
    // still has one.
    const float binv = blurred.a > 0.F ? 1.F / blurred.a : 0.F;
    const std::array<float, 3> around{blurred.r * binv, blurred.g * binv,
                                      blurred.b * binv};
    std::array<float, 3> c{};
    for (std::size_t k = 0; k < 3; ++k) {
        const float v = f.kind == LayerFilterKind::blur
                            ? around[k]
                            : own[k] + f.amount * (own[k] - around[k]);
        c[k] = std::clamp(v, 0.F, 1.F);
    }
    return {c[0] * texel.a, c[1] * texel.a, c[2] * texel.a, texel.a};
}

PremultipliedRgba filter_over(PremultipliedRgba below, const LayerFilter &f,
                              float coverage) noexcept {
    const auto to = apply_layer_filter(below, f);
    const float k = std::clamp(coverage, 0.F, 1.F);
    return {below.r + (to.r - below.r) * k, below.g + (to.g - below.g) * k,
            below.b + (to.b - below.b) * k, below.a};
}

std::string layer_filter_to_json(const LayerFilter &f) {
    auto out = json::Value::object();
    out.set("kind",
            json::Value::of(std::string(layer_filter_kind_name(f.kind))));
    const auto put = [&](const char *key, float v) {
        out.set(key, json::Value::of(static_cast<double>(v)));
    };
    switch (f.kind) {
    case LayerFilterKind::levels:
        put("in_low", f.in_low);
        put("in_high", f.in_high);
        put("gamma", f.gamma);
        put("out_low", f.out_low);
        put("out_high", f.out_high);
        break;
    case LayerFilterKind::hsv:
        put("hue", f.hue);
        put("saturation", f.saturation);
        put("value", f.value);
        break;
    case LayerFilterKind::blur:
        put("radius", f.radius);
        break;
    case LayerFilterKind::sharpen:
        put("radius", f.radius);
        put("amount", f.amount);
        break;
    case LayerFilterKind::invert:
    case LayerFilterKind::count:
        break;
    }
    return json::dump(out) + "\n";
}

LayerFilter layer_filter_from_json(std::string_view text) {
    const auto v = json::parse(text, "layer filter JSON");
    if (v.kind != json::Kind::object)
        throw std::invalid_argument("layer filter JSON is not an object");
    LayerFilter f;
    const auto *kind = v.get("kind");
    if (kind == nullptr || kind->kind != json::Kind::string)
        throw std::invalid_argument("layer filter has no kind");
    bool known = false;
    for (int k = 0; k < static_cast<int>(LayerFilterKind::count); ++k)
        if (kind->text ==
            layer_filter_kind_name(static_cast<LayerFilterKind>(k))) {
            f.kind = static_cast<LayerFilterKind>(k);
            known = true;
        }
    if (!known)
        throw std::invalid_argument("unknown layer filter " + kind->text);
    const auto read = [&](const char *key, float &into) {
        const auto *n = v.get(key);
        if (n == nullptr)
            return;
        if (n->kind != json::Kind::number || !std::isfinite(n->number))
            throw std::invalid_argument(std::string("layer filter ") + key +
                                        " is not a number");
        into = static_cast<float>(n->number);
    };
    read("in_low", f.in_low);
    read("in_high", f.in_high);
    read("gamma", f.gamma);
    read("out_low", f.out_low);
    read("out_high", f.out_high);
    read("hue", f.hue);
    read("saturation", f.saturation);
    read("value", f.value);
    read("radius", f.radius);
    read("amount", f.amount);
    if (!(f.in_high > f.in_low) || !(f.gamma > 0.F) ||
        !(f.saturation >= 0.F) || !(f.value >= 0.F) || !(f.radius > 0.F) ||
        f.radius > 0.25F || !(f.amount >= 0.F))
        throw std::invalid_argument("degenerate layer filter");
    return f;
}

std::span<const LayerFilterParam> layer_filter_params(LayerFilterKind kind) {
    using F = LayerFilter;
    static const std::array<LayerFilterParam, 5> levels_params{{
        {"in low", &F::in_low, 0.F, 1.F, 0.05F},
        {"in high", &F::in_high, 0.F, 1.F, 0.05F},
        {"gamma", &F::gamma, 0.1F, 10.F, 0.1F},
        {"out low", &F::out_low, 0.F, 1.F, 0.05F},
        {"out high", &F::out_high, 0.F, 1.F, 0.05F},
    }};
    static const std::array<LayerFilterParam, 3> hsv_params{{
        {"hue", &F::hue, -0.5F, 0.5F, 1.F / 72.F},
        {"saturation", &F::saturation, 0.F, 4.F, 0.05F},
        {"value", &F::value, 0.F, 4.F, 0.05F},
    }};
    // Radius steps by a thousandth of the texture: two texels at 2K.
    static const std::array<LayerFilterParam, 2> spatial_params{{
        {"radius", &F::radius, 0.0005F, 0.03F, 0.001F},
        {"amount", &F::amount, 0.F, 4.F, 0.1F},
    }};
    switch (kind) {
    case LayerFilterKind::levels:
        return levels_params;
    case LayerFilterKind::hsv:
        return hsv_params;
    case LayerFilterKind::blur:
        return std::span(spatial_params).first(1);
    case LayerFilterKind::sharpen:
        return spatial_params;
    default:
        return {};
    }
}

LayerFilter nudge_layer_filter(LayerFilter filter, std::size_t param,
                               float steps) {
    const auto params = layer_filter_params(filter.kind);
    if (param >= params.size())
        return filter;
    const auto &p = params[param];
    float &value = filter.*p.field;
    value += steps * p.step;
    if (p.field == &LayerFilter::hue) {
        // A turn and its negative are the same hue; keep it in [-0.5, 0.5).
        value -= std::floor(value + 0.5F);
        return filter;
    }
    // Snapped to the step's grid, so a value reached by nudging reads back
    // as the round number it looks like.
    value = std::round(value / p.step) * p.step;
    value = std::clamp(value, p.low, p.high);
    constexpr float gap = 0.01F;
    if (p.field == &LayerFilter::in_low)
        value = std::min(value, filter.in_high - gap);
    else if (p.field == &LayerFilter::in_high)
        value = std::max(value, filter.in_low + gap);
    return filter;
}

std::span<const LayerFilterPreset> layer_filter_presets() {
    static const std::array<LayerFilterPreset, 10> presets{{
        {"Levels: more contrast",
         {LayerFilterKind::levels, 0.15F, 0.85F, 1.F, 0.F, 1.F}},
        {"Levels: brighten", {LayerFilterKind::levels, 0.F, 1.F, 1.6F}},
        {"Levels: darken", {LayerFilterKind::levels, 0.F, 1.F, 0.6F}},
        {"Levels: flatten",
         {LayerFilterKind::levels, 0.F, 1.F, 1.F, 0.25F, 0.75F}},
        {"HSV: desaturate", {.kind = LayerFilterKind::hsv, .saturation = 0.F}},
        {"HSV: hue +30", {.kind = LayerFilterKind::hsv, .hue = 1.F / 12.F}},
        {"Invert", {.kind = LayerFilterKind::invert}},
        {"Blur: soft", {.kind = LayerFilterKind::blur, .radius = 0.003F}},
        {"Blur: strong", {.kind = LayerFilterKind::blur, .radius = 0.015F}},
        {"Sharpen",
         {.kind = LayerFilterKind::sharpen, .radius = 0.002F, .amount = 1.F}},
    }};
    return presets;
}

} // namespace dcc
