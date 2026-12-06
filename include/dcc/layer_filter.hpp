#pragma once

#include "dcc/texture_paint.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

// A filter layer: no texels of its own, it changes what the stack below it
// composited to, in the channels it is set on, as far as its mask and opacity
// let it -- Substance's filter layer. Levels, HSV and invert work one texel
// at a time; blur and sharpen are spatial and need the whole image below.
enum class LayerFilterKind : std::uint8_t {
    levels,
    hsv,
    invert,
    blur,
    sharpen,
    count
};
[[nodiscard]] const char *layer_filter_kind_name(LayerFilterKind) noexcept;

struct LayerFilter {
    LayerFilterKind kind{LayerFilterKind::levels};
    // levels: each component from [in_low, in_high] to [0, 1], then through
    // gamma, then to [out_low, out_high].
    float in_low{0.F}, in_high{1.F}, gamma{1.F}, out_low{0.F}, out_high{1.F};
    // hsv: hue turned by `hue` turns, saturation and value scaled.
    float hue{0.F}, saturation{1.F}, value{1.F};
    // blur, sharpen: the Gaussian's radius as a fraction of the texture's
    // width, so it looks the same at every resolution; sharpen's strength.
    float radius{0.004F}, amount{1.F};
    bool operator==(const LayerFilter &) const = default;
};

[[nodiscard]] constexpr bool
layer_filter_is_spatial(LayerFilterKind kind) noexcept {
    return kind == LayerFilterKind::blur || kind == LayerFilterKind::sharpen;
}
// The kernel reaches this many texels either side at `size`, at least one and
// at most kMaxFilterRadius; sigma is half of it.
inline constexpr std::uint32_t kMaxFilterRadius = 64;
[[nodiscard]] std::uint32_t filter_radius_texels(const LayerFilter &,
                                                 std::uint32_t size) noexcept;
// The kernel's weights for offsets 0..radius (symmetric), unnormalized:
// normalization cancels, because the blur divides colour by alpha.
[[nodiscard]] std::vector<float> filter_kernel(std::uint32_t radius);
// A premultiplied image blurred by the kernel, rows then columns, clamped at
// the edges. Premultiplied, so unpainted texels contribute nothing to colour.
[[nodiscard]] std::vector<PremultipliedRgba>
blur_premultiplied(std::span<const PremultipliedRgba> image,
                   std::uint32_t width, std::uint32_t height,
                   std::uint32_t radius);
// A spatial filter at one texel, given the blur of its neighbourhood: the
// blurred (or unsharp-masked) straight colour, at the texel's own alpha.
[[nodiscard]] PremultipliedRgba
apply_spatial_filter(PremultipliedRgba texel, PremultipliedRgba blurred,
                     const LayerFilter &) noexcept;

// The filtered texel, colour filtered straight and premultiplied again;
// alpha is untouched. A spatial filter leaves the texel as it is here. Shared
// by the CPU flattener and pinned against the composite shader's twin.
[[nodiscard]] PremultipliedRgba
apply_layer_filter(PremultipliedRgba texel, const LayerFilter &) noexcept;
// A filter layer's contribution: `below` moved towards its filtered self by
// `coverage` (opacity times mask).
[[nodiscard]] PremultipliedRgba filter_over(PremultipliedRgba below,
                                            const LayerFilter &,
                                            float coverage) noexcept;

[[nodiscard]] std::string layer_filter_to_json(const LayerFilter &);
// Throws std::invalid_argument on malformed JSON, an unknown kind, or a
// non-finite or degenerate parameter (in_high <= in_low, gamma <= 0).
[[nodiscard]] LayerFilter layer_filter_from_json(std::string_view);

// The values a filter of one kind reads, in the order the viewport's
// parameter panel lists them, each with the range it is kept to and the step
// one key press moves it.
struct LayerFilterParam {
    const char *name;
    float LayerFilter::*field;
    float low, high, step;
};
[[nodiscard]] std::span<const LayerFilterParam>
    layer_filter_params(LayerFilterKind);
// `filter` with its parameter `param` (an index into layer_filter_params)
// moved by `steps` steps, clamped to its range and kept valid: the levels
// input range stays open (in_high above in_low) and hue wraps around.
[[nodiscard]] LayerFilter nudge_layer_filter(LayerFilter filter,
                                             std::size_t param, float steps);

struct LayerFilterPreset {
    const char *name;
    LayerFilter filter;
};
// Named starting points, in the order the viewport steps through them.
[[nodiscard]] std::span<const LayerFilterPreset> layer_filter_presets();

} // namespace dcc
