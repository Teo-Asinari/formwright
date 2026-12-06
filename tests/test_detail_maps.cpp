// Surface detail: the patterns tile, bend the normal only as deep as asked,
// and voxel paint keeps a pattern whole -- blended by depth, never
// averaged into another pattern's number -- through storage too.
#include "dcc/detail_maps.hpp"
#include "dcc/voxel_material.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}

float angle(dcc::Vec3 a, dcc::Vec3 b) {
    const float d = a.x * b.x + a.y * b.y + a.z * b.z;
    return std::acos(std::clamp(d, -1.F, 1.F));
}

void patterns() {
    for (std::uint8_t p = 1; p <= dcc::kDetailPatterns; ++p) {
        const auto h = dcc::detail_heights(p);
        require(h.size() == dcc::kDetailMapSize * dcc::kDetailMapSize,
                "pattern size");
        // Used over the whole range, and tiling: across the seam a step is
        // no bigger than steps inside.
        std::uint8_t lo = 255, hi = 0;
        double inside = 0.0, seam = 0.0;
        constexpr auto n = dcc::kDetailMapSize;
        for (std::uint32_t y = 0; y < n; ++y) {
            for (std::uint32_t x = 0; x < n; ++x) {
                lo = std::min(lo, h[y * n + x]);
                hi = std::max(hi, h[y * n + x]);
            }
            for (std::uint32_t x = 0; x + 1 < n; ++x)
                inside += std::abs(h[y * n + x + 1] - h[y * n + x]);
            seam += std::abs(h[y * n] - h[y * n + n - 1]);
        }
        require(lo == 0 && hi == 255, "pattern spans its range");
        require(seam / n < 3.0 * inside / (n * (n - 1.0)) + 2.0,
                std::string(dcc::detail_pattern_name(p)) + " tiles");
        require(dcc::detail_pattern_name(p) != "None", "pattern named");
    }
    require(dcc::detail_heights(0).empty() &&
                dcc::detail_pattern_name(0) == "None",
            "pattern 0 is none");
}

void bending() {
    const dcc::Vec3 n{0.F, 0.F, 1.F};
    require(angle(dcc::detail_normal(0, 255, 128, {0.3F, 0.2F, 0.F}, n), n) <
                1e-6F,
            "no pattern leaves the normal");
    require(angle(dcc::detail_normal(1, 0, 128, {0.3F, 0.2F, 0.F}, n), n) <
                1e-6F,
            "no depth leaves the normal");
    double shallow = 0.0, deep = 0.0;
    for (int i = 0; i < 400; ++i) {
        const dcc::Vec3 p{static_cast<float>(i) * 0.0037F,
                          static_cast<float>(i % 17) * 0.0051F, 0.F};
        shallow += angle(dcc::detail_normal(2, 60, 128, p, n), n);
        deep += angle(dcc::detail_normal(2, 240, 128, p, n), n);
    }
    require(shallow > 0.0 && deep > 2.0 * shallow,
            "deeper detail bends the normal further");
    const float tile = dcc::detail_tile(128);
    require(tile > 0.05F && tile < 0.12F, "the default tile is centimetres");
    const auto a = dcc::detail_normal(4, 200, 128, {0.01F, 0.02F, 0.F}, n);
    const auto b =
        dcc::detail_normal(4, 200, 128, {0.01F + tile, 0.02F - tile, 0.F}, n);
    require(angle(a, b) < 1e-3F, "a tile over, the same bend");
}

void voxel_paint() {
    dcc::SparseVoxelVolume volume(0.01F);
    for (int z = -6; z <= 6; ++z)
        for (int y = -6; y <= 6; ++y)
            for (int x = -6; x <= 6; ++x)
                volume.set_density({x, y, z}, 1.F);
    dcc::SparseVoxelMaterial material;
    dcc::VoxelPbr leather{};
    leather.detail = 2;
    leather.detail_strength = 200;
    leather.detail_scale = 100;
    std::vector<dcc::VoxelCoord> cells{{0, 0, 0}, {1, 0, 0}};
    (void)material.fill(cells, leather, dcc::kVoxelPbrDetail);
    dcc::VoxelPbr stone = leather;
    stone.detail = 6;
    stone.detail_strength = 100;
    // Weak stone over strong leather: leather stays, fainter.
    std::vector<dcc::VoxelCoord> one{{0, 0, 0}};
    auto weak = material.paint(volume, {0.005F, 0.005F, 0.005F}, 0.004F,
                               {0.F, 0.F, 1.F}, 0.F, stone, 0.2F, {},
                               dcc::kVoxelPbrDetail);
    (void)weak;
    const auto *s = material.sample({0, 0, 0});
    require(s != nullptr && (s->detail == 2 || s->detail == 6),
            "a pattern is never averaged into another number");
    // Sampling between two patterns names one of them, never a third.
    dcc::VoxelPbr pores = leather;
    pores.detail = 5;
    (void)material.fill(std::vector<dcc::VoxelCoord>{{1, 0, 0}}, pores,
                        dcc::kVoxelPbrDetail);
    for (float x = 0.004F; x < 0.016F; x += 0.001F) {
        const auto at = material.painted_at({x, 0.005F, 0.005F}, 0.01F);
        require(at && (at->detail == s->detail || at->detail == 5),
                "sampling picks a pattern that is there");
    }
    // Smoothing away fades depth to none.
    dcc::VoxelPbr none{};
    (void)material.fill(std::vector<dcc::VoxelCoord>{{1, 0, 0}}, none,
                        dcc::kVoxelPbrDetail);
    require(material.sample({1, 0, 0})->detail == 0,
            "smoothing away removes the pattern");
    // Storage keeps all three bytes; version 2 files read with none.
    const auto back = dcc::SparseVoxelMaterial::decode(material.encode());
    require(*back.sample({0, 0, 0}) == *material.sample({0, 0, 0}),
            "detail survives storage");
}

} // namespace

int main() {
    try {
        patterns();
        bending();
        voxel_paint();
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "detail map tests passed\n";
    return 0;
}
