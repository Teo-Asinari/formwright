// Voxel Paint stroke latency with brush images and custom surface relief, at
// brush radii up to the largest a voxel brush allows (kSculptBrushMaxVoxels).
// Run by hand: dcc_voxel_relief_bench.
//
// Each stroke is one SculptSession::paint_to per pointer event, moving a
// little over a quarter radius (one dab each) along a 100-voxel
// signed-distance sphere, as the viewport calls it: material paint with its
// per-cell image coverage, the relief stamp and the stroke's undo bookkeeping.
// "first" is the stroke's first event on a fresh relief (cold: every patch is
// new); "warm" is the median of the remaining events; "again" the median when
// the same path is painted a second time over the relief it left; "undo" one
// undo of that stroke. Excluded: GPU uploads, remeshing and the frame around
// it.
#include "dcc/sculpt_session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}
double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[v.size() / 2];
}
double worst(const std::vector<double> &v) {
    return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end());
}

constexpr float kVoxel = 0.01F;
constexpr int kSphere = 100;

dcc::SparseVoxelVolume sphere() {
    dcc::SparseVoxelVolume volume(kVoxel);
    constexpr int r = kSphere + 4;
    for (int z = -r; z <= r; ++z)
        for (int y = -r; y <= r; ++y)
            for (int x = -r; x <= r; ++x) {
                const float d =
                    static_cast<float>(kSphere) -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                if (const float density = dcc::sculpt_density_of(d);
                    density > 0.F)
                    volume.set_density({x, y, z}, density);
            }
    return volume;
}

// A 256-square height image: rings fading out to the edge.
std::vector<std::uint8_t> rings() {
    std::vector<std::uint8_t> out(256 * 256);
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
            const float u = (static_cast<float>(x) + .5F) / 128.F - 1.F;
            const float v = (static_cast<float>(y) + .5F) / 128.F - 1.F;
            const float r = std::hypot(u, v);
            const float h = std::clamp(1.F - r, 0.F, 1.F) *
                            (.5F + .5F * std::cos(r * 6.F * 3.14159265F));
            out[static_cast<std::size_t>(y) * 256 +
                static_cast<std::size_t>(x)] =
                static_cast<std::uint8_t>(std::lround(h * 255.F));
        }
    return out;
}

struct Mode {
    const char *name;
    bool alpha, stencil, relief, erase;
    dcc::VoxelPbrMask mask;
};
} // namespace

int main() {
    const auto base = sphere();
    (void)base.take_chunk_changes();
    dcc::SculptBrush brush;
    brush.alpha = dcc::sculpt_alpha_from_luma(256, 256, rings());
    const auto stencil =
        dcc::sculpt_stencil_from_luma(256, 256, rings(), .5F, .5F, .8F);
    // The view: an orthographic look down -z over the sphere's front.
    const auto screen = dcc::sculpt_ortho_xy(-1.2F, 1.2F, -1.2F, 1.2F);
    dcc::VoxelPbr red;
    red.color = {200, 30, 40, 255};
    const Mode modes[]{
        {"colour", false, false, false, false, 0xFU},
        {"colour+alpha", true, false, false, false, 0xFU},
        {"relief", true, false, true, false, 0U},
        {"relief+colour", true, false, true, false, 0xFU},
        {"relief-stencil", false, true, true, false, 0U},
        {"erase", false, false, true, true, 0U},
    };
    constexpr int kEvents = 24;
    std::puts("mode            radius first_ms warm_ms warm_max_ms again_ms "
              "undo_ms dabs relief_cells");
    for (const int radius_voxels : {8, 16, 32, 48})
        for (const auto &mode : modes) {
            const float radius = static_cast<float>(radius_voxels) * kVoxel;
            dcc::SculptSession session(base);
            (void)session.set_relief({}, {});
            session.set_stencil(&stencil, &screen);
            // The path: across the front of the sphere, facing +z.
            const float r = static_cast<float>(kSphere) * kVoxel;
            const auto point = [&](int i) {
                const float a = (static_cast<float>(i) - kEvents / 2.F) *
                                0.3F * radius / r;
                return dcc::Vec3{r * std::sin(a), 0.F, r * std::cos(a)};
            };
            const auto stroke = [&](std::vector<double> &times) {
                session.begin();
                for (int i = 0; i < kEvents; ++i) {
                    const auto at = point(i);
                    const auto start = Clock::now();
                    (void)session.paint_to(at, radius, 0.F, red, 0.8F, &brush,
                                           dcc::Vec3{0.F, 0.F, 1.F}, mode.mask,
                                           true, mode.alpha, mode.stencil);
                    times.push_back(ms_since(start));
                }
                session.finish();
            };
            if (mode.erase) {
                // Something to erase: one raised stroke first.
                session.set_relief_brush(dcc::SculptSession::ReliefBrush{
                    dcc::ReliefStamp::Mode::raise, 0.1F * radius});
                std::vector<double> unused;
                session.begin();
                for (int i = 0; i < kEvents; ++i)
                    (void)session.paint_to(point(i), radius, 0.F, red, 0.8F,
                                           &brush, dcc::Vec3{0.F, 0.F, 1.F},
                                           0U, true, true, false);
                session.finish();
            }
            if (mode.relief)
                session.set_relief_brush(dcc::SculptSession::ReliefBrush{
                    mode.erase ? dcc::ReliefStamp::Mode::erase
                               : dcc::ReliefStamp::Mode::raise,
                    0.1F * radius});
            else
                session.set_relief_brush(std::nullopt);
            std::vector<double> first_stroke, second_stroke;
            stroke(first_stroke);
            const auto cells = session.relief().patch_count();
            stroke(second_stroke);
            const auto undo_start = Clock::now();
            (void)session.undo();
            const double undo_ms = ms_since(undo_start);
            const std::vector<double> warm(first_stroke.begin() + 1,
                                           first_stroke.end());
            const std::vector<double> again(second_stroke.begin() + 1,
                                            second_stroke.end());
            std::printf("%-15s %6d %8.2f %7.2f %11.2f %8.2f %7.2f %4d %12zu\n",
                        mode.name, radius_voxels, first_stroke.front(),
                        median(warm), worst(warm), median(again), undo_ms,
                        kEvents, cells);
        }
}
