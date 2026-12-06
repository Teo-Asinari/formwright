#include "dcc/paint_pattern.hpp"

#include <cmath>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>

using namespace dcc;
namespace {
void require(bool value,
             std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("paint pattern test line " +
                                 std::to_string(at.line()));
}

// A two-by-two checker: black and white base colour, rough on white, and a
// height that is the checker itself.
MaterialGraph checker() {
    MaterialGraph g;
    g.name = "Checker";
    const auto c = g.add("checker", {{"tiles", 2.F}});
    g.output("base_color", c);
    g.output("roughness", c);
    g.output("height", c);
    return g;
}

void samples_triplanar_in_object_space() {
    const auto p = PaintPattern::from_graph(checker(), 64);
    require(p.name() == "Checker" && p.has_height());
    // A checker is half high, half low: its relief is laid around 0.5.
    require(p.height_mean() > .4F && p.height_mean() < .6F);
    const Vec3 up{0, 0, 1};
    VoxelPbr base;
    base.metallic = 77;
    // Facing z, the pattern lies over x and y: the two halves of a tile
    // differ, and repeat a tile further on.
    const auto a = p.material({0.1F, 0.1F, 0}, up, 1.F, base);
    const auto b = p.material({0.6F, 0.1F, 0}, up, 1.F, base);
    const auto a2 = p.material({1.1F, 2.1F, 5}, up, 1.F, base);
    require(a.color != b.color);
    require(a.color == a2.color);
    require(a.metallic == 77); // not in the pattern: the base's
    require((a.color[0] > 128) == (a.roughness > 128));
    // Height follows the same squares.
    require(std::abs(p.height({0.1F, 0.1F, 0}, up, 1.F) -
                     p.height({0.6F, 0.1F, 0}, up, 1.F)) > 0.5F);
    // Facing x, it lies over y and z instead: moving along x changes
    // nothing.
    const Vec3 side{1, 0, 0};
    require(p.material({0.1F, 0.1F, 0.1F}, side, 1.F, base).color ==
            p.material({0.6F, 0.1F, 0.1F}, side, 1.F, base).color);
    // The tile size scales it.
    require(p.material({0.3F, 0.1F, 0}, up, 2.F, base).color == a.color);
    // Half black, half white on average.
    const auto avg = p.average();
    require(std::abs(avg.color[0] - 0.5F) < 0.05F);
    require(std::abs(avg.roughness - 0.5F) < 0.05F);
    require(avg.metallic == 0.F);
    // No height output, no height.
    MaterialGraph flat;
    flat.output("base_color",
                flat.add("uniform",
                         {{"color", std::vector<float>{0.2F, 0.4F, 0.6F}}}));
    const auto f = PaintPattern::from_graph(flat, 16);
    require(!f.has_height() && f.height({0, 0, 0}, up, 1.F) == 0.F);
}
} // namespace

int main() {
    try {
        samples_triplanar_in_object_space();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "paint pattern tests passed\n";
}
