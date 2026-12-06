#include "dcc/fill_projection.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace dcc;

namespace {

bool near(float a, float b, float tolerance = 1e-5F) {
    return std::fabs(a - b) <= tolerance;
}

void weights_follow_the_normal() {
    const auto up = triplanar_weights({0.F, 1.F, 0.F}, 4.F);
    assert(near(up[0], 0.F) && near(up[1], 1.F) && near(up[2], 0.F));
    // A diagonal between X and Z splits evenly, whatever the sharpness.
    const float d = std::sqrt(0.5F);
    for (float sharpness : {1.F, 4.F, 32.F}) {
        const auto w = triplanar_weights({d, 0.F, -d}, sharpness);
        assert(near(w[0], 0.5F) && near(w[1], 0.F) && near(w[2], 0.5F));
    }
    // Sharper hands over faster: off the diagonal, the nearer plane gains.
    const Vec3 tilted{0.8F, 0.F, 0.6F};
    assert(triplanar_weights(tilted, 8.F)[0] >
           triplanar_weights(tilted, 2.F)[0]);
    const auto w = triplanar_weights(tilted, 3.F);
    assert(near(w[0] + w[1] + w[2], 1.F));
    const auto none = triplanar_weights({0.F, 0.F, 0.F}, 4.F);
    assert(near(none[0], 1.F / 3.F) && near(none[2], 1.F / 3.F));
}

void coordinates_span_the_box_in_repeats() {
    // A box from (-1, 0, 2) with longest side 4, tiled twice.
    const auto c =
        triplanar_coords({1.F, 2.F, 4.F}, {-1.F, 0.F, 2.F}, 4.F, 2.F);
    // q = (1, 1, 1): each plane reads its own pair of axes.
    assert(near(c[0][0], 1.F) && near(c[0][1], 1.F));
    const auto far =
        triplanar_coords({3.F, 0.F, 2.F}, {-1.F, 0.F, 2.F}, 4.F, 2.F);
    assert(near(far[1][0], 2.F) && near(far[1][1], 0.F)); // Y reads (x, z)
    assert(near(far[2][0], 2.F) && near(far[2][1], 0.F)); // Z reads (x, y)
    assert(near(far[0][0], 0.F));                         // X reads (z, y)
}

void a_flat_map_leaves_the_normal_alone() {
    const float d = std::sqrt(0.5F);
    const Vec3 n{d, d, 0.F};
    const std::array<Vec3, 3> flat{Vec3{0, 0, 1}, Vec3{0, 0, 1},
                                   Vec3{0, 0, 1}};
    const auto out = triplanar_normal(flat, n, triplanar_weights(n, 4.F));
    assert(near(out.x, d) && near(out.y, d) && near(out.z, 0.F));
}

void a_slope_bends_along_its_plane() {
    // Facing +Z, only the Z plane counts: its u is object X, so a slope in
    // the map's x tips the normal towards +X.
    const Vec3 n{0.F, 0.F, 1.F};
    const std::array<Vec3, 3> maps{Vec3{0, 0, 1}, Vec3{0, 0, 1},
                                   Vec3{0.5F, 0.F, 0.866F}};
    const auto out = triplanar_normal(maps, n, triplanar_weights(n, 4.F));
    assert(out.x > 0.4F && near(out.y, 0.F) && out.z > 0.8F);
    assert(near(out.x * out.x + out.y * out.y + out.z * out.z, 1.F));
    // Facing +X, the X plane's u is object Z.
    const Vec3 side{1.F, 0.F, 0.F};
    const std::array<Vec3, 3> x_slope{Vec3{0.5F, 0.F, 0.866F}, Vec3{0, 0, 1},
                                      Vec3{0, 0, 1}};
    const auto bent =
        triplanar_normal(x_slope, side, triplanar_weights(side, 4.F));
    assert(bent.z > 0.4F && near(bent.y, 0.F));
}

} // namespace

int main() {
    weights_follow_the_normal();
    coordinates_span_the_box_in_repeats();
    a_flat_map_leaves_the_normal_alone();
    a_slope_bends_along_its_plane();
    std::cout << "fill projection tests passed\n";
    return 0;
}
