#include "dcc/preview_io.hpp"
#include "dcc/texture_paint.hpp"
#include "dcc/uv_overlay_style.hpp"
#include <cmath>
#include <utility>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool near(double value, double expected, double tolerance = 1e-9) {
    return std::abs(value - expected) <= tolerance;
}

std::vector<dcc::SeamVertex> rectangle(float world_width, float world_height,
                                       float uv_width, float uv_height) {
    return {{{0.F, 0.F, 0.F}, 0.F, 0.F},
            {{world_width, 0.F, 0.F}, uv_width, 0.F},
            {{world_width, world_height, 0.F}, uv_width, uv_height},
            {{0.F, world_height, 0.F}, 0.F, uv_height}};
}

} // namespace

int main(int argc, char **argv) {
    const std::vector<std::uint32_t> indices{0, 1, 2, 0, 2, 3};
    const std::vector<std::uint32_t> one_island{0, 0};

    {
        const auto vertices = rectangle(2.F, 2.F, 0.5F, 0.5F);
        const auto measured =
            dcc::measure_uv_islands(vertices, indices, one_island, 1);
        require(measured.size() == 1, "one island has one diagnostic");
        const auto &island = measured.front();
        require(island.triangles == 2, "both island triangles are counted");
        require(near(island.surface_area, 4.0),
                "surface area is in mesh units");
        require(near(island.uv_area, 0.25), "UV area is in atlas units");
        require(near(island.texels_per_unit(1024), 256.0),
                "density is texels per mesh unit");
        require(near(island.max_stretch, 1.0),
                "a similarity mapping has unit stretch");
    }

    {
        const auto vertices = rectangle(1.F, 1.F, 0.5F, 0.25F);
        const auto measured =
            dcc::measure_uv_islands(vertices, indices, one_island, 1);
        const auto &island = measured.front();
        require(near(island.surface_area, 1.0), "unit square surface area");
        require(near(island.uv_area, 0.125), "compressed UV rectangle area");
        require(near(island.texels_per_unit(1024), 1024.0 * std::sqrt(0.125)),
                "density follows the island area ratio");
        require(near(island.max_stretch, 2.0),
                "two-to-one directional compression reports 2x stretch");
    }

    {
        auto vertices = rectangle(1.F, 1.F, 1.F, 1.F);
        vertices.push_back({{0.F, 0.F, 1.F}, 0.F, 0.F});
        const std::vector<std::uint32_t> mixed_indices{0, 1, 2, 0, 2,
                                                       3, 0, 4, 99};
        const std::vector<std::uint32_t> islands{
            0, 0, 1, std::numeric_limits<std::uint32_t>::max()};
        const auto first =
            dcc::measure_uv_islands(vertices, mixed_indices, islands, 2);
        const auto second =
            dcc::measure_uv_islands(vertices, mixed_indices, islands, 2);
        require(first.size() == 2 && first[1].triangles == 0,
                "invalid indices do not contaminate another island");
        require(!first[1].valid() && first[1].texels_per_unit(2048) == 0.0,
                "an empty island has no numeric density");
        require(first[0].surface_area == second[0].surface_area &&
                    first[0].uv_area == second[0].uv_area &&
                    first[0].max_stretch == second[0].max_stretch,
                "the same fixture produces identical diagnostics");
    }

    {
        const auto uniform = rectangle(1, 1, .5F, .5F);
        const auto stretched = rectangle(1, 1, 1, .25F);
        const auto plain = dcc::measure_uv_triangles(uniform, indices);
        const auto distorted = dcc::measure_uv_triangles(stretched, indices);
        require(near(plain[0].density(), distorted[0].density()),
                "equal UV area must have equal texel density");
        require(near(distorted[0].stretch, 4),
                "anisotropy is independent of density");
        require(near(dcc::uv_diagnostic_value(dcc::UvVisualization::density,
                                              plain[0], .5),
                     .65, 1e-6),
                "target density has neutral value");
        require(dcc::uv_diagnostic_value(dcc::UvVisualization::stretch,
                                         distorted[0], .5) <
                    dcc::uv_diagnostic_value(dcc::UvVisualization::stretch,
                                             plain[0], .5),
                "directional distortion must darken the stretch view");
        {
            const auto at = dcc::uv_density_tint(.5, .5);
            require(at[0] == 1.F && at[1] == 1.F && at[2] == 1.F,
                    "the reference density is untinted");
            const auto low = dcc::uv_density_tint(.125, .5);
            const auto high = dcc::uv_density_tint(2, .5);
            const auto same = [](std::array<float, 3> a,
                                 std::array<float, 3> b) {
                return std::abs(a[0] - b[0]) < 1e-6F &&
                       std::abs(a[1] - b[1]) < 1e-6F &&
                       std::abs(a[2] - b[2]) < 1e-6F;
            };
            require(same(low, dcc::kUvDensityBelow) &&
                        same(high, dcc::kUvDensityAbove),
                    "two octaves off saturate to blue below, red above");
            require(same(dcc::uv_density_tint(.01, .5), dcc::kUvDensityBelow),
                    "the tint clamps past two octaves");
            const auto half = dcc::uv_density_tint(.25, .5);
            require(half[2] == 1.F && half[0] < 1.F && half[0] > low[0],
                    "one octave below is part-way to blue");
            const auto unknown = dcc::uv_density_tint(.5, 0);
            require(unknown[0] == 1.F && unknown[2] == 1.F,
                    "no reference reads neutral");
        }
        dcc::UvMetricTransform scaled{{2, 0, 0, 0, 2, 0, 0, 0, 2}};
        const auto larger =
            dcc::measure_uv_triangles(uniform, indices, scaled);
        require(near(larger[0].density(), plain[0].density() / 2),
                "doubling object scale halves density");
        require(near(larger[0].stretch, 1),
                "uniform scaling creates no anisotropy");
        scaled.linear[4] = 1;
        const auto uneven =
            dcc::measure_uv_triangles(uniform, indices, scaled);
        require(near(uneven[0].stretch, 2),
                "nonuniform object scale affects distortion");
        auto varying = rectangle(1, 1, 1, 1);
        varying[3].v = .25F;
        const auto local = dcc::measure_uv_triangles(varying, indices);
        require(local[0].density() > local[1].density(),
                "diagnostics must reveal differences within a single island");
        require(
            near(dcc::uv_average_density(local), std::sqrt(.625)),
            "reference uses total area, not an unweighted triangle average");
        const auto collapsed =
            dcc::measure_uv_triangles(rectangle(1, 1, 1, 0), indices);
        require(!collapsed[0].valid() && collapsed[0].density() == 0,
                "collapsed UVs must be invalid rather than perfect stretch");
        const std::vector<std::uint32_t> bad{0, 1, 999};
        require(!dcc::measure_uv_triangles(uniform, bad)[0].valid(),
                "invalid indices are rejected safely");
        for (const auto role : {dcc::UvOverlayRole::open_boundary,
                                dcc::UvOverlayRole::generated_seam}) {
            const auto style = dcc::uv_overlay_style(role);
            require(style.r == 0 && style.g == 0 && style.b == 0,
                    "island borders the unwrap made stay black");
        }
        // Seams the user marked are the strong red-orange, never black like
        // a border: drawn black they could not be told from one.
        for (const auto role : {dcc::UvOverlayRole::committed_seam,
                                dcc::UvOverlayRole::session_mark}) {
            const auto style = dcc::uv_overlay_style(role);
            require(style.r == dcc::kUvSeamRgb[0] &&
                        style.g == dcc::kUvSeamRgb[1] &&
                        style.b == dcc::kUvSeamRgb[2] && style.r > 200 &&
                        style.g < 120 && style.b < 120,
                    "marked seams are the saturated seam colour");
            require(style.width_px > dcc::uv_overlay_style(
                                         dcc::UvOverlayRole::generated_seam)
                                         .width_px,
                    "marked seams are heavier than island borders");
        }
        // Island tints keep their distance from the seam hue whatever the
        // theme asks for, including a family running through red (252 +
        // 179 degrees, a real user theme) and the whole wheel.
        const auto gap = [](float hue) {
            // Degrees between `hue` and the seam hue, the short way round.
            return std::fabs(std::fmod(hue - dcc::kUvSeamHue + 540.F, 360.F) -
                             180.F);
        };
        for (const auto &[start, span] :
             {std::pair{252.F, 179.F}, std::pair{0.F, 360.F},
              std::pair{350.F, 40.F}})
            for (int island = 0; island < 200; ++island) {
                const float raw =
                    start + span * std::fmod(static_cast<float>(island) *
                                                 0.61803398875F,
                                             1.F);
                require(gap(dcc::uv_island_hue(raw)) >=
                            dcc::kUvIslandSeamGap - 1e-3F,
                        "an island tint came within the seam's hue band");
            }
        require(dcc::uv_island_hue(dcc::kUvSeamHue + 50.F) ==
                    dcc::kUvSeamHue + 50.F,
                "the first hue past the band is kept");
    }
    if (argc > 1) {
        auto scene = dcc::make_cube_preview();
        scene.vertices = {{{-1, 0, 0}, {0, 0, 1}, .05F, .05F},
                          {{0, 0, 0}, {0, 0, 1}, .65F, .05F},
                          {{0, 1, 0}, {0, 0, 1}, .65F, .65F},
                          {{-1, 1, 0}, {0, 0, 1}, .05F, .35F},
                          {{.2F, 0, 0}, {0, 0, 1}, .75F, .05F},
                          {{1.2F, 0, 0}, {0, 0, 1}, .95F, .05F},
                          {{1.2F, 1, 0}, {0, 0, 1}, .95F, .25F},
                          {{.2F, 1, 0}, {0, 0, 1}, .75F, .25F}};
        scene.indices = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
        scene.draws[0].index_count = 12;
        scene.objects[0].name = "UV Density Fixture";
        dcc::save_preview_scene(argv[1], scene);
    }
    return 0;
}
