// Brush response on a flat slab: what one straight stroke does, as a fraction
// of the brush radius. Not a ctest -- it prints the table the tuning is read
// from.
//   dcc_sculpt_tuning
#include "dcc/sculpt_tuning.hpp"

#include <cstdio>

int main() {
    using dcc::SculptBrushMode;
    constexpr const char *names[]{"add",     "subtract",   "smooth",
                                  "flatten", "inflate",    "crease",
                                  "clay",    "clay strips"};
    std::printf("%-12s %7s %7s %8s %6s | %8s %8s\n", "brush", "r(vox)",
                "spacing", "pressure", "passes", "height/r", "width/r");
    for (int mode = 0; mode < 8; ++mode) {
        for (const float spacing : {0.2F, 0.35F, 0.5F}) {
            dcc::SculptBrush brush;
            brush.mode = static_cast<SculptBrushMode>(mode);
            brush.radius = 1.0F;
            brush.strength = dcc::kSculptDefaultStrength;
            brush.spacing = spacing;
            for (const int voxels : {8, 16}) {
                const auto r = dcc::measure_stroke(brush, voxels, 1.0F, 1);
                std::printf("%-12s %7d %7.2f %8.2f %6d | %+8.3f %8.3f\n",
                            names[mode], voxels, static_cast<double>(spacing),
                            1.0, 1, static_cast<double>(r.height),
                            static_cast<double>(r.width));
            }
        }
        dcc::SculptBrush brush;
        brush.mode = static_cast<SculptBrushMode>(mode);
        brush.strength = dcc::kSculptDefaultStrength;
        const auto half = dcc::measure_stroke(brush, 16, 0.5F, 1);
        const auto three = dcc::measure_stroke(brush, 16, 1.0F, 3);
        std::printf("%-12s %7d %7.2f %8.2f %6d | %+8.3f %8.3f\n", names[mode],
                    16, static_cast<double>(brush.spacing), 0.5, 1,
                    static_cast<double>(half.height),
                    static_cast<double>(half.width));
        std::printf("%-12s %7d %7.2f %8.2f %6d | %+8.3f %8.3f\n\n",
                    names[mode], 16, static_cast<double>(brush.spacing), 1.0,
                    3, static_cast<double>(three.height),
                    static_cast<double>(three.width));
    }
}
