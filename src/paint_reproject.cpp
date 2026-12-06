#include "dcc/paint_reproject.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace dcc {
namespace {

// The four components at (u, v), 0..65535, bilinear between texel centres,
// clamped at the edges. Rows run from v = 0, as the GL targets read back.
std::array<float, 4> sample(const PaintedChannel &c, float u, float v) {
    if (c.width == 0 || c.height == 0)
        return {0.F, 0.F, 0.F, 0.F};
    const bool deep = c.rgba16.size() == c.rgba.size() && !c.rgba16.empty();
    const auto at = [&](std::uint32_t x, std::uint32_t y, std::size_t k) {
        const auto i = (std::size_t{y} * c.width + x) * 4 + k;
        return deep ? static_cast<float>(c.rgba16[i])
                    : static_cast<float>(c.rgba[i]) * 257.F;
    };
    if (c.width == 1 && c.height == 1)
        return {at(0, 0, 0), at(0, 0, 1), at(0, 0, 2), at(0, 0, 3)};
    const float fx = std::clamp(u * static_cast<float>(c.width) - 0.5F, 0.F,
                                static_cast<float>(c.width - 1));
    const float fy = std::clamp(v * static_cast<float>(c.height) - 0.5F, 0.F,
                                static_cast<float>(c.height - 1));
    const auto x0 = static_cast<std::uint32_t>(fx);
    const auto y0 = static_cast<std::uint32_t>(fy);
    const auto x1 = std::min(x0 + 1, c.width - 1);
    const auto y1 = std::min(y0 + 1, c.height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    std::array<float, 4> out{};
    for (std::size_t k = 0; k < 4; ++k) {
        const float top = at(x0, y0, k) * (1.F - tx) + at(x1, y0, k) * tx;
        const float bottom = at(x0, y1, k) * (1.F - tx) + at(x1, y1, k) * tx;
        out[k] = top * (1.F - ty) + bottom * ty;
    }
    return out;
}

// A full-size channel shaped like `like` (16 bits when it has them).
PaintedChannel blank(const PaintedChannel &like, std::uint32_t size) {
    PaintedChannel out;
    out.width = out.height = size;
    out.authored = like.authored;
    out.rgba.assign(std::size_t{size} * size * 4, 0);
    if (!like.rgba16.empty())
        out.rgba16.assign(out.rgba.size(), 0);
    return out;
}

void store(PaintedChannel &out, std::size_t texel,
           const std::array<float, 4> &value) {
    for (std::size_t k = 0; k < 4; ++k) {
        const float v = std::clamp(value[k], 0.F, 65535.F);
        out.rgba[texel * 4 + k] =
            static_cast<std::uint8_t>(std::lround(v / 257.F));
        if (!out.rgba16.empty())
            out.rgba16[texel * 4 + k] =
                static_cast<std::uint16_t>(std::lround(v));
    }
}

bool is_constant(const PaintedChannel &c) {
    return c.width <= 1 && c.height <= 1;
}

// Through the map: where it found the old surface, the old channel there;
// elsewhere transparent.
PaintedChannel carry(const PaintedChannel &in, const GraphImage &map) {
    if (is_constant(in))
        return in;
    const auto n = map.width;
    auto out = blank(in, n);
    detail::parallel_for(std::size_t{n} * n, 4096,
                         [&](std::size_t b, std::size_t e) {
                             for (std::size_t t = b; t < e; ++t) {
                                 const float *m = &map.pixels[t * 4];
                                 if (m[2] > 0.5F)
                                     store(out, t, sample(in, m[0], m[1]));
                             }
                         });
    return out;
}

bool is_base(const PaintedLayer &layer) {
    return layer.name == "Base" && !layer.folder && layer.fill.empty() &&
           layer.filter.empty();
}

} // namespace

PaintedChannel resample_painted_channel(const PaintedChannel &in,
                                        std::uint32_t size) {
    if (is_constant(in) || (in.width == size && in.height == size))
        return in;
    auto out = blank(in, size);
    detail::parallel_for(
        std::size_t{size} * size, 4096, [&](std::size_t b, std::size_t e) {
            for (std::size_t t = b; t < e; ++t)
                store(out, t,
                      sample(in,
                             (static_cast<float>(t % size) + 0.5F) /
                                 static_cast<float>(size),
                             (static_cast<float>(t / size) + 0.5F) /
                                 static_cast<float>(size)));
        });
    return out;
}

PaintedTextureSet
reproject_painted_set(const PaintedTextureSet &set,
                      const GraphImage &source_uv,
                      std::span<const PaintedChannel> old_seed,
                      std::span<const PaintedChannel> new_seed) {
    if (source_uv.channels != 4 || source_uv.width == 0 ||
        source_uv.width != source_uv.height ||
        source_uv.pixels.size() !=
            std::size_t{source_uv.width} * source_uv.height * 4)
        throw std::invalid_argument(
            "reproject: source_uv must be square RGBA");
    const auto n = source_uv.width;
    const bool merge_base = old_seed.size() >= painted_core_channel_count &&
                            new_seed.size() >= painted_core_channel_count;
    PaintedTextureSet out = set;
    out.resolution = n;
    for (std::size_t l = 0; l < out.layers.size(); ++l) {
        auto &layer = out.layers[l];
        if (layer.folder)
            continue;
        const bool base = l == 0 && merge_base && is_base(layer);
        for (std::size_t c = 0; c < painted_channel_count; ++c) {
            auto &channel = layer.channels[c];
            if (!(base && c < painted_core_channel_count)) {
                channel = carry(channel, source_uv);
                continue;
            }
            // Base: the old seed and the old Base read through the same map;
            // where they agree nothing was painted there, and the new seed
            // shows. 2/255 absorbs the seed's own resampling.
            const auto &was = old_seed[c];
            const auto now = resample_painted_channel(new_seed[c], n);
            auto merged = blank(channel, n);
            merged.authored = channel.authored;
            const auto &old_base = channel;
            detail::parallel_for(
                std::size_t{n} * n, 4096, [&](std::size_t b, std::size_t e) {
                    for (std::size_t t = b; t < e; ++t) {
                        const float *m = &source_uv.pixels[t * 4];
                        const float u = (static_cast<float>(t % n) + 0.5F) /
                                        static_cast<float>(n);
                        const float v = (static_cast<float>(t / n) + 0.5F) /
                                        static_cast<float>(n);
                        const auto fresh = sample(now, u, v);
                        if (m[2] <= 0.5F) {
                            store(merged, t, fresh);
                            continue;
                        }
                        const auto painted = sample(old_base, m[0], m[1]);
                        const auto seeded = sample(was, m[0], m[1]);
                        bool differs = false;
                        for (std::size_t k = 0; k < 4; ++k)
                            differs =
                                differs ||
                                std::abs(painted[k] - seeded[k]) > 2.F * 257.F;
                        store(merged, t, differs ? painted : fresh);
                    }
                });
            channel = std::move(merged);
        }
        if (layer.mask.width > 0)
            layer.mask = carry(layer.mask, source_uv);
        if (layer.mask_paint.width > 0)
            layer.mask_paint = carry(layer.mask_paint, source_uv);
    }
    return out;
}

} // namespace dcc
