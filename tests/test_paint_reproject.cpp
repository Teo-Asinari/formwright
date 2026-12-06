#include "dcc/paint_reproject.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

constexpr std::uint32_t kN = 4;

dcc::PaintedChannel solid(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                          std::uint8_t a = 255) {
    dcc::PaintedChannel c;
    c.width = c.height = kN;
    for (std::uint32_t t = 0; t < kN * kN; ++t)
        c.rgba.insert(c.rgba.end(), {r, g, b, a});
    return c;
}

std::array<std::uint8_t, 4> texel(const dcc::PaintedChannel &c,
                                  std::uint32_t x, std::uint32_t y) {
    const auto i = (std::size_t{y} * c.width + x) * 4;
    return {c.rgba[i], c.rgba[i + 1], c.rgba[i + 2], c.rgba[i + 3]};
}

void set_texel(dcc::PaintedChannel &c, std::uint32_t x, std::uint32_t y,
               std::array<std::uint8_t, 4> v) {
    const auto i = (std::size_t{y} * c.width + x) * 4;
    for (std::size_t k = 0; k < 4; ++k)
        c.rgba[i + k] = v[k];
}

} // namespace

int main() {
    // The new layout mirrors the old in u; texel (3, 3) found no surface.
    dcc::GraphImage map(kN, kN, 4, 0.F);
    for (std::uint32_t y = 0; y < kN; ++y)
        for (std::uint32_t x = 0; x < kN; ++x) {
            if (x == 3 && y == 3)
                continue;
            const auto t = (std::size_t{y} * kN + x) * 4;
            map.pixels[t] = (static_cast<float>(kN - 1 - x) + 0.5F) / kN;
            map.pixels[t + 1] = (static_cast<float>(y) + 0.5F) / kN;
            map.pixels[t + 2] = 1.F;
        }
    dcc::PaintedTextureSet set;
    set.object = "Thing_game";
    set.resolution = kN;
    dcc::PaintedLayer base;
    base.name = "Base";
    dcc::PaintedLayer stroke;
    stroke.name = "Layer 1";
    for (std::size_t c = 0; c < dcc::painted_channel_count; ++c) {
        base.channels[c] = solid(200, 0, 0); // the old seed: red
        stroke.channels[c] = solid(0, 0, 0, 0);
    }
    // Painted on Base at (0, 1): blue. On the layer at (1, 2): white.
    set_texel(base.channels[0], 0, 1, {0, 0, 255, 255});
    set_texel(stroke.channels[0], 1, 2, {255, 255, 255, 255});
    set.layers = {base, stroke};
    std::vector<dcc::PaintedChannel> old_seed, new_seed;
    for (std::size_t c = 0; c < dcc::painted_channel_count; ++c) {
        old_seed.push_back(solid(200, 0, 0));
        dcc::PaintedChannel green; // a constant new seed
        green.width = green.height = 1;
        green.rgba = {0, 180, 0, 255};
        new_seed.push_back(green);
    }
    const auto out = dcc::reproject_painted_set(set, map, old_seed, new_seed);
    require(out.resolution == kN && out.layers.size() == 2, "shape");
    const auto &b = out.layers[0].channels[0];
    // Base: the new seed everywhere but where Base was painted, which moved
    // with the mirror to (3, 1); the unmapped texel takes the new seed.
    require(texel(b, 3, 1) == std::array<std::uint8_t, 4>{0, 0, 255, 255},
            "Base keeps its stroke, mirrored");
    require(texel(b, 0, 1) == std::array<std::uint8_t, 4>{0, 180, 0, 255},
            "Base shows the new seed where unpainted");
    require(texel(b, 3, 3) == std::array<std::uint8_t, 4>{0, 180, 0, 255},
            "Base takes the new seed where nothing was found");
    const auto &s = out.layers[1].channels[0];
    require(texel(s, 2, 2) == std::array<std::uint8_t, 4>{255, 255, 255, 255},
            "the layer's stroke moves with the mirror");
    require(texel(s, 1, 2)[3] == 0, "and is gone from where it was");
    require(texel(s, 3, 3)[3] == 0, "unmapped texels are transparent");
    // Without seeds, Base is carried like any layer.
    const auto plain = dcc::reproject_painted_set(set, map);
    require(texel(plain.layers[0].channels[0], 0, 1) ==
                std::array<std::uint8_t, 4>{200, 0, 0, 255},
            "unseeded Base keeps the old seed");
    // Resampling doubles a channel.
    const auto big = dcc::resample_painted_channel(solid(10, 20, 30), 8);
    require(big.width == 8 && texel(big, 7, 7)[1] == 20, "resample");
    std::cout << "paint reproject tests passed\n";
    return 0;
}
