// Prints the surface brushes' response on a flat sheet -- peak displacement
// and width of one stroke, in brush radii -- next to what the reticle
// predicts. The bands sculpt.surface_brush_tuning pins were read from this
// table.
#include "dcc/surface_sculpt.hpp"

#include <cstdio>

int main() {
    using dcc::SurfaceBrushMode;
    const SurfaceBrushMode modes[]{
        SurfaceBrushMode::draw,        SurfaceBrushMode::clay,
        SurfaceBrushMode::clay_strips, SurfaceBrushMode::smooth,
        SurfaceBrushMode::flatten,     SurfaceBrushMode::inflate,
        SurfaceBrushMode::crease};
    std::printf("%-12s %9s %9s %9s %9s %9s %9s\n", "brush", "height", "width",
                "3 passes", "predicted", "inverted", "no dyntopo");
    for (const auto mode : modes) {
        dcc::SurfaceBrush b;
        b.mode = mode;
        const auto one = dcc::measure_surface_stroke(b, 8, 1.0F, 1);
        const auto three = dcc::measure_surface_stroke(b, 8, 1.0F, 3);
        auto inv = b;
        inv.invert = true;
        const auto inverted = dcc::measure_surface_stroke(inv, 8, 1.0F, 1);
        dcc::DetailSettings off;
        off.mode = dcc::DetailMode::off;
        const auto fixed = dcc::measure_surface_stroke(b, 8, 1.0F, 1, off);
        b.radius = 1.0F;
        std::printf("%-12s %9.4f %9.4f %9.4f %9.4f %9.4f %9.4f\n",
                    dcc::kSurfaceBrushNames[static_cast<int>(mode)],
                    one.height, one.width, three.height,
                    dcc::surface_brush_reticle(b).stroke_displacement,
                    inverted.height, fixed.height);
    }
    dcc::SurfaceBrush draw;
    for (const float spacing : {0.1F, 0.2F, 0.35F, 0.5F}) {
        draw.spacing = spacing;
        std::printf("draw spacing %.2f: %.4f\n", static_cast<double>(spacing),
                    dcc::measure_surface_stroke(draw, 8, 1.0F, 1).height);
    }
    draw.spacing = 0.2F;
    for (const int density : {4, 8, 16})
        std::printf(
            "draw at %d edges per radius: %.4f\n", density,
            dcc::measure_surface_stroke(draw, density, 1.0F, 1).height);
    std::printf("draw at pressure 0.5: %.4f\n",
                dcc::measure_surface_stroke(draw, 8, 0.5F, 1).height);
}
