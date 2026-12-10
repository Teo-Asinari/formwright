// The chart unwrap: what it packs, how it orients, and what it costs.
#include "dcc/primitives.hpp"
#include "dcc/surface_sculpt.hpp"
#include "dcc/texture_paint.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <span>
#include <vector>

namespace {
void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

std::vector<dcc::SeamVertex> seam_vertices(const dcc::PrimitiveMesh &mesh) {
    std::vector<dcc::SeamVertex> out;
    out.reserve(mesh.vertices.size());
    for (const auto &vertex : mesh.vertices)
        out.push_back({vertex.position, vertex.u, vertex.v});
    return out;
}
std::vector<dcc::SeamVertex> seam_vertices(const dcc::Mesh &mesh) {
    std::vector<dcc::SeamVertex> out;
    out.reserve(mesh.vertices.size());
    for (const auto &vertex : mesh.vertices)
        out.push_back({vertex.position, 0.F, 0.F});
    return out;
}

float uv_area(const dcc::SeamVertex &a, const dcc::SeamVertex &b,
              const dcc::SeamVertex &c) {
    return 0.5F * ((b.u - a.u) * (c.v - a.v) - (b.v - a.v) * (c.u - a.u));
}
float world_area(const dcc::SeamVertex &a, const dcc::SeamVertex &b,
                 const dcc::SeamVertex &c) {
    const dcc::Vec3 ab{b.position.x - a.position.x,
                       b.position.y - a.position.y,
                       b.position.z - a.position.z};
    const dcc::Vec3 ac{c.position.x - a.position.x,
                       c.position.y - a.position.y,
                       c.position.z - a.position.z};
    const dcc::Vec3 n{ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z,
                      ab.x * ac.y - ab.y * ac.x};
    return 0.5F * std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
}

// Every chart's UV extent, so two charts can be checked for overlap.
std::vector<std::array<float, 4>>
chart_bounds(const dcc::ChartUnwrap &unwrap) {
    const float big = std::numeric_limits<float>::max();
    std::vector<std::array<float, 4>> bounds(unwrap.charts,
                                             {big, big, -big, -big});
    for (std::size_t t = 0; t < unwrap.triangle_charts.size(); ++t) {
        auto &box = bounds[unwrap.triangle_charts[t]];
        for (std::size_t k = 0; k < 3; ++k) {
            const auto &vertex = unwrap.vertices[unwrap.indices[t * 3 + k]];
            box[0] = std::min(box[0], vertex.u);
            box[1] = std::min(box[1], vertex.v);
            box[2] = std::max(box[2], vertex.u);
            box[3] = std::max(box[3], vertex.v);
        }
    }
    return bounds;
}

// UV area over world area, per chart: how many texels a unit of surface gets.
std::vector<double> chart_density(const dcc::ChartUnwrap &unwrap) {
    std::vector<double> uv(unwrap.charts, 0.0), world(unwrap.charts, 0.0);
    for (std::size_t t = 0; t < unwrap.triangle_charts.size(); ++t) {
        const auto &a = unwrap.vertices[unwrap.indices[t * 3]];
        const auto &b = unwrap.vertices[unwrap.indices[t * 3 + 1]];
        const auto &c = unwrap.vertices[unwrap.indices[t * 3 + 2]];
        uv[unwrap.triangle_charts[t]] +=
            std::abs(static_cast<double>(uv_area(a, b, c)));
        world[unwrap.triangle_charts[t]] +=
            static_cast<double>(world_area(a, b, c));
    }
    std::vector<double> density;
    for (std::size_t c = 0; c < unwrap.charts; ++c)
        if (world[c] > 1e-9)
            density.push_back(uv[c] / world[c]);
    return density;
}

void check_inside_unit_square(const dcc::ChartUnwrap &unwrap,
                              const char *what) {
    for (const auto &vertex : unwrap.vertices) {
        check(std::isfinite(vertex.u) && std::isfinite(vertex.v), what);
        check(vertex.u >= -1e-5F && vertex.u <= 1.F + 1e-5F &&
                  vertex.v >= -1e-5F && vertex.v <= 1.F + 1e-5F,
              what);
    }
}

// Every triangle that covers area in 3D must wind the same way in UV, or a
// texture reads mirrored on that face.
void check_orientation(const dcc::ChartUnwrap &unwrap, const char *what) {
    for (std::size_t t = 0; t * 3 + 2 < unwrap.indices.size(); ++t) {
        const auto &a = unwrap.vertices[unwrap.indices[t * 3]];
        const auto &b = unwrap.vertices[unwrap.indices[t * 3 + 1]];
        const auto &c = unwrap.vertices[unwrap.indices[t * 3 + 2]];
        if (world_area(a, b, c) <= 1e-12F)
            continue;
        check(uv_area(a, b, c) > 0.F, what);
    }
}

// Texels whose centre lies strictly inside more than one triangle. Strictly,
// because a shared edge passing exactly through a texel centre is not an
// overlap.
std::size_t doubly_covered_texels(const dcc::ChartUnwrap &unwrap,
                                  int resolution) {
    std::vector<std::uint8_t> hits(static_cast<std::size_t>(resolution) *
                                       static_cast<std::size_t>(resolution),
                                   0);
    std::size_t twice = 0;
    const auto grid = static_cast<float>(resolution);
    for (std::size_t t = 0; t * 3 + 2 < unwrap.indices.size(); ++t) {
        const auto &a = unwrap.vertices[unwrap.indices[t * 3]];
        const auto &b = unwrap.vertices[unwrap.indices[t * 3 + 1]];
        const auto &c = unwrap.vertices[unwrap.indices[t * 3 + 2]];
        const float ax = a.u * grid, ay = a.v * grid, bx = b.u * grid,
                    by = b.v * grid;
        const float cx = c.u * grid, cy = c.v * grid;
        const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (std::abs(area) < 1e-9F)
            continue;
        const float sign = area > 0.F ? 1.F : -1.F;
        const int x0 =
            std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx}))));
        const int x1 =
            std::min(resolution - 1,
                     static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
        const int y0 =
            std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy}))));
        const int y1 =
            std::min(resolution - 1,
                     static_cast<int>(std::ceil(std::max({ay, by, cy}))));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5F,
                            py = static_cast<float>(y) + 0.5F;
                const float w0 =
                    ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) * sign;
                const float w1 =
                    ((cx - bx) * (py - by) - (cy - by) * (px - bx)) * sign;
                const float w2 =
                    ((ax - cx) * (py - cy) - (ay - cy) * (px - cx)) * sign;
                if (w0 <= 1e-4F || w1 <= 1e-4F || w2 <= 1e-4F)
                    continue;
                auto &cell = hits[static_cast<std::size_t>(y) *
                                      static_cast<std::size_t>(resolution) +
                                  static_cast<std::size_t>(x)];
                if (cell == 1)
                    ++twice;
                if (cell < 2)
                    ++cell;
            }
    }
    return twice;
}

// A flat grid of quads in the XY plane, so a cut can be placed exactly.
void build_grid(int cells, std::vector<dcc::SeamVertex> &vertices,
                std::vector<std::uint32_t> &indices) {
    const auto side = cells + 1;
    for (int y = 0; y <= cells; ++y)
        for (int x = 0; x <= cells; ++x)
            vertices.push_back(
                {dcc::Vec3{static_cast<float>(x), static_cast<float>(y), 0.F},
                 0.F, 0.F});
    for (int y = 0; y < cells; ++y)
        for (int x = 0; x < cells; ++x) {
            const auto a = static_cast<std::uint32_t>(y * side + x);
            const auto b = static_cast<std::uint32_t>(y * side + x + 1);
            const auto c = static_cast<std::uint32_t>((y + 1) * side + x + 1);
            const auto d = static_cast<std::uint32_t>((y + 1) * side + x);
            indices.insert(indices.end(), {a, b, c, a, c, d});
        }
}

// Area-weighted mean of each triangle's stretch: the ratio of the larger to
// the smaller singular value of its map from the surface to UV. 1 is a
// similarity; a projection along an axis climbs toward a chart's rim.
double mean_stretch(const dcc::ChartUnwrap &unwrap) {
    double total = 0.0, weight = 0.0;
    for (std::size_t t = 0; t * 3 + 2 < unwrap.indices.size(); ++t) {
        const auto &a = unwrap.vertices[unwrap.indices[t * 3]];
        const auto &b = unwrap.vertices[unwrap.indices[t * 3 + 1]];
        const auto &c = unwrap.vertices[unwrap.indices[t * 3 + 2]];
        const double area = world_area(a, b, c);
        if (area <= 1e-12 || std::abs(uv_area(a, b, c)) <= 1e-14F)
            continue;
        // A frame in the triangle's plane: e1 along ab, e2 across it.
        const double ab[3]{b.position.x - a.position.x,
                           b.position.y - a.position.y,
                           b.position.z - a.position.z};
        const double ac[3]{c.position.x - a.position.x,
                           c.position.y - a.position.y,
                           c.position.z - a.position.z};
        const double lab =
            std::sqrt(ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2]);
        const double x2 =
            (ab[0] * ac[0] + ab[1] * ac[1] + ab[2] * ac[2]) / lab;
        const double y2 = 2.0 * area / lab;
        // Columns of the Jacobian: dUV/dx and dUV/dy in that frame.
        const double du1 = b.u - a.u, dv1 = b.v - a.v;
        const double du2 = c.u - a.u, dv2 = c.v - a.v;
        const double su = du1 / lab, sv = dv1 / lab;
        const double tu = (du2 - su * x2) / y2, tv = (dv2 - sv * x2) / y2;
        const double p = su * su + sv * sv, q = tu * tu + tv * tv;
        const double r = su * tu + sv * tv;
        const double root = std::sqrt((p - q) * (p - q) + 4.0 * r * r);
        const double big = std::sqrt(0.5 * (p + q + root));
        const double small = std::sqrt(std::max(0.5 * (p + q - root), 1e-30));
        total += area * big / small;
        weight += area;
    }
    return weight > 0.0 ? total / weight : 0.0;
}

void check_sources(const dcc::ChartUnwrap &unwrap,
                   std::span<const dcc::SeamVertex> vertices,
                   const char *what) {
    for (std::size_t i = 0; i < unwrap.vertices.size(); ++i) {
        const auto source = unwrap.source[i];
        check(source < vertices.size() &&
                  unwrap.vertices[i].position == vertices[source].position,
              what);
    }
}

bool same_unwrap(const dcc::ChartUnwrap &a, const dcc::ChartUnwrap &b) {
    if (a.charts != b.charts || a.indices != b.indices ||
        a.source != b.source || a.triangle_charts != b.triangle_charts ||
        a.vertices.size() != b.vertices.size())
        return false;
    for (std::size_t i = 0; i < a.vertices.size(); ++i)
        if (a.vertices[i].u != b.vertices[i].u ||
            a.vertices[i].v != b.vertices[i].v)
            return false;
    return true;
}

// The xatlas unwrap (Shift+U): the same contract as unwrap_charts, less
// stretch on a curved surface, and marked seams that close a region off.
void test_xatlas() {
    {
        const auto mesh = dcc::build_primitive(
            dcc::PrimitiveKind::cube,
            dcc::primitive_defaults(dcc::PrimitiveKind::cube));
        const auto vertices = seam_vertices(mesh);
        const auto unwrap = dcc::unwrap_xatlas(vertices, mesh.indices);
        check(unwrap.charts >= 1, "xatlas unwraps a cube");
        check(unwrap.indices.size() == mesh.indices.size() &&
                  unwrap.triangle_charts.size() == mesh.indices.size() / 3,
              "xatlas keeps every cube triangle and says its chart");
        check_sources(unwrap, vertices,
                      "every xatlas vertex names the vertex it copies");
        check_inside_unit_square(unwrap, "xatlas cube UVs in the unit square");
        check_orientation(unwrap, "xatlas cube triangles wind like faces");
        check(doubly_covered_texels(unwrap, 512) == 0,
              "no texel belongs to two xatlas cube charts");
        std::printf("xatlas cube: %zu charts\n", unwrap.charts);
    }
    {
        // Packing may turn charts a quarter turn. Upstream xatlas swapped u
        // and v for that, a mirror; the vendored copy turns them, so every
        // triangle still winds like its face and nothing overlaps.
        const auto mesh = dcc::make_surface_icosphere(1.F, 3);
        const auto vertices = seam_vertices(mesh);
        dcc::XatlasOptions turned;
        turned.rotate = true;
        turned.max_cost = 0.5F; // many small charts, so many are turned
        for (const bool brute : {false, true}) {
            turned.brute_force = brute;
            const auto unwrap = dcc::unwrap_xatlas(vertices, mesh.indices, {},
                                                   512, {}, turned);
            const auto plain =
                dcc::unwrap_xatlas(vertices, mesh.indices, {}, 512, {},
                                   dcc::XatlasOptions{.max_cost = 0.5F});
            check(unwrap.charts > 8, "a low chart cost makes many charts");
            check(!same_unwrap(unwrap, plain), "rotation changes the packing");
            check_inside_unit_square(unwrap,
                                     "turned charts stay in the atlas");
            check_orientation(unwrap,
                              "a turned chart is turned, not mirrored");
            check(doubly_covered_texels(unwrap, 512) == 0,
                  "turned charts do not overlap");
        }
    }
    {
        // The merged unwrap: xatlas's charts joined into fewer, larger ones
        // that still flatten without folds and within the stretch limits,
        // under the same contract.
        const auto mesh = dcc::make_surface_icosphere(1.F, 3);
        const auto vertices = seam_vertices(mesh);
        const auto xatlas = dcc::unwrap_xatlas(vertices, mesh.indices);
        const auto merged = dcc::unwrap_merged(vertices, mesh.indices);
        check(merged.charts >= 1 && merged.charts < xatlas.charts,
              "merging leaves fewer charts than xatlas");
        check(merged.indices.size() == mesh.indices.size() &&
                  merged.triangle_charts.size() == mesh.indices.size() / 3,
              "the merged unwrap keeps every triangle and says its chart");
        check_sources(merged, vertices,
                      "every merged vertex names the vertex it copies");
        check_inside_unit_square(merged, "merged UVs in the unit square");
        check_orientation(merged, "merged triangles wind like faces");
        check(doubly_covered_texels(merged, 512) == 0,
              "merged charts do not overlap");
        check(mean_stretch(merged) <= 1.05,
              "merged charts keep within the stretch limit");
        std::printf("icosphere(3): xatlas %zu charts, merged %zu (stretch "
                    "%.3f)\n",
                    xatlas.charts, merged.charts, mean_stretch(merged));
    }
    {
        const auto mesh = dcc::make_surface_icosphere(1.F, 3);
        const auto vertices = seam_vertices(mesh);
        const auto boxed = dcc::unwrap_charts(vertices, mesh.indices);
        const auto unwrap = dcc::unwrap_xatlas(vertices, mesh.indices);
        check_inside_unit_square(unwrap,
                                 "xatlas sphere UVs in the unit square");
        check_orientation(unwrap, "xatlas sphere triangles wind like faces");
        check(doubly_covered_texels(unwrap, 512) == 0,
              "an xatlas sphere unwrap does not overlap itself");
        const auto ours = mean_stretch(boxed), theirs = mean_stretch(unwrap);
        std::printf("icosphere(3) stretch: axis charts %.3f (%zu charts), "
                    "xatlas %.3f (%zu charts)\n",
                    ours, boxed.charts, theirs, unwrap.charts);
        check(theirs < ours, "xatlas stretches a sphere less than the axis "
                             "projection does");
        check(same_unwrap(unwrap, dcc::unwrap_xatlas(vertices, mesh.indices)),
              "the xatlas unwrap is the same every run");
    }
    {
        std::vector<dcc::SeamVertex> vertices;
        std::vector<std::uint32_t> indices;
        build_grid(4, vertices, indices);
        const auto flat = dcc::unwrap_xatlas(vertices, indices);
        check(flat.charts == 1, "xatlas keeps an uncut grid in one chart");
        std::vector<std::array<dcc::Vec3, 2>> cuts;
        for (int x = 0; x < 4; ++x)
            cuts.push_back({dcc::Vec3{static_cast<float>(x), 2.F, 0.F},
                            dcc::Vec3{static_cast<float>(x + 1), 2.F, 0.F}});
        const auto split = dcc::unwrap_xatlas(vertices, indices, cuts);
        check(split.charts == 2, "a cut across the grid gives xatlas two "
                                 "charts");
        // Rows 0-1 are triangles 0..15, rows 2-3 the rest.
        for (std::size_t t = 0; t < 16; ++t)
            check(split.triangle_charts[t] != split.triangle_charts[t + 16],
                  "no xatlas chart crosses a marked seam");
        check_orientation(split, "cut grid xatlas triangles wind like faces");
    }
    {
        const std::vector<dcc::SeamVertex> vertices{{dcc::Vec3{}, 0.F, 0.F}};
        bool threw = false;
        try {
            const std::vector<std::uint32_t> past_end{0, 0, 7};
            static_cast<void>(dcc::unwrap_xatlas(vertices, past_end));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        check(threw, "xatlas rejects an index past the end");
    }
    {
        // A half-cylinder turning 0.5 degrees per segment: every neighbour
        // looks coplanar to xatlas, and before the patch in
        // third_party/xatlas the whole surface chained into one "planar"
        // chart, projected flat and squashed toward its sides.
        std::vector<dcc::SeamVertex> vertices;
        std::vector<std::uint32_t> indices;
        constexpr int kSegments = 360;
        for (int i = 0; i <= kSegments; ++i) {
            const float angle = 3.14159265F * static_cast<float>(i) /
                                static_cast<float>(kSegments);
            for (int z = 0; z < 2; ++z)
                vertices.push_back({dcc::Vec3{std::cos(angle), std::sin(angle),
                                              static_cast<float>(z)},
                                    0.F, 0.F});
        }
        for (int i = 0; i < kSegments; ++i) {
            const auto a = static_cast<std::uint32_t>(i * 2);
            indices.insert(indices.end(), {a, a + 1, a + 3, a, a + 3, a + 2});
        }
        const auto unwrap = dcc::unwrap_xatlas(vertices, indices);
        const auto stretch = mean_stretch(unwrap);
        std::printf("xatlas half-cylinder: %zu charts, stretch %.3f\n",
                    unwrap.charts, stretch);
        check(stretch < 1.1, "xatlas unfolds a finely curved surface rather "
                             "than projecting it");
    }
    {
        const auto mesh = dcc::make_surface_icosphere(1.F, 3);
        const auto vertices = seam_vertices(mesh);
        int calls = 0;
        const auto cancelled = dcc::unwrap_xatlas(
            vertices, mesh.indices, {}, 2048, [&](float done) {
                check(done >= 0.F && done <= 1.F,
                      "xatlas progress is a fraction");
                return ++calls < 3;
            });
        check(calls >= 3 && cancelled.charts == 0,
              "a cancelled xatlas unwrap comes back with no charts");
    }
    {
        const auto mesh = dcc::make_surface_icosphere(1.F, 5);
        const auto vertices = seam_vertices(mesh);
        const auto started = std::chrono::steady_clock::now();
        const auto unwrap = dcc::unwrap_xatlas(vertices, mesh.indices);
        const auto seconds = std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        std::printf("xatlas: %zu triangles into %zu charts in %.2f s\n",
                    mesh.indices.size() / 3, unwrap.charts, seconds);
        check(unwrap.indices.size() == mesh.indices.size(),
              "every triangle survives the xatlas unwrap");
        check_inside_unit_square(unwrap,
                                 "a dense xatlas unwrap packs inside 0..1");
    }
}
} // namespace

// Charts of one sliver triangle, far under a texel -- beside a real chart,
// beside each other, and one alone -- which xatlas's packer drops as
// degenerate. Decimated sculpts make such charts, and the whole merged
// unwrap used to come back empty over them.
void sliver_chart_survives_packing() {
    dcc::ChartUnwrap in;
    const auto vertex = [&](float x, float y, std::uint32_t source) {
        in.vertices.push_back({{x, y, 0.F}, x, y});
        in.source.push_back(source);
    };
    vertex(0, 0, 0);
    vertex(1, 0, 1);
    vertex(1, 1, 2);
    vertex(0, 1, 3);
    // A sliver on the quad's input vertex 1, flattened apart from it.
    const float e = 1e-6F;
    vertex(5, 5, 1);
    vertex(5 + e, 5, 4);
    vertex(5, 5 + e, 5);
    // A second sliver touching only the first (input vertices 4, 5, 6).
    vertex(8, 8, 4);
    vertex(8 + e, 8, 6);
    vertex(8, 8 + e, 5);
    // A speck sharing no vertex with anything: a floating crumb.
    vertex(11, 11, 10);
    vertex(11 + e, 11, 11);
    vertex(11, 11 + e, 12);
    in.indices = {0, 1, 2, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    in.triangle_charts = {0, 0, 1, 2, 3};
    in.charts = 4;
    const auto out = dcc::pack_chart_unwrap(in, 2048);
    check(out.indices.size() == 15, "packing sliver charts lost the unwrap");
    check(out.triangle_charts.size() == 5 && out.charts == 1,
          "dropped slivers must join the chart they touch");
    for (const auto c : out.triangle_charts)
        check(c == 0, "a triangle names a chart past the end");
    for (std::size_t i = 0; i < out.indices.size(); ++i) {
        const auto &v = out.vertices[out.indices[i]];
        check(v.u > 0.F && v.u < 1.F && v.v > 0.F && v.v < 1.F,
              "a corner was left at the atlas origin or outside it");
        check(out.source[out.indices[i]] == in.source[in.indices[i]],
              "a corner copies the wrong input vertex");
    }
    // Both slivers are a point where the quad holds input vertex 1.
    const auto &at = out.vertices[out.indices[1]];
    for (std::size_t k = 6; k < 12; ++k) {
        const auto &v = out.vertices[out.indices[k]];
        check(v.u == at.u && v.v == at.v,
              "a dropped sliver must shrink onto its neighbour");
    }
    // The speck is a point somewhere on the placed chart.
    const auto &speck = out.vertices[out.indices[12]];
    for (std::size_t k = 13; k < 15; ++k)
        check(out.vertices[out.indices[k]].u == speck.u &&
                  out.vertices[out.indices[k]].v == speck.v,
              "a dropped speck must shrink to a point");
}

int main() {
    sliver_chart_survives_packing();
    // --- a cube: one chart per face, packed without overlap
    // ------------------
    {
        const auto mesh = dcc::build_primitive(
            dcc::PrimitiveKind::cube,
            dcc::primitive_defaults(dcc::PrimitiveKind::cube));
        const auto vertices = seam_vertices(mesh);
        const auto unwrap = dcc::unwrap_charts(vertices, mesh.indices);
        check(unwrap.charts == 6, "a cube unwraps to one chart per face");
        check(unwrap.indices.size() == mesh.indices.size(),
              "the unwrap keeps every triangle");
        check(unwrap.triangle_charts.size() == mesh.indices.size() / 3,
              "every triangle is told which chart it landed in");
        check_inside_unit_square(unwrap,
                                 "cube UVs must land inside the unit square");
        check_orientation(unwrap,
                          "cube UV triangles must wind like their faces");
        for (std::size_t i = 0; i < unwrap.vertices.size(); ++i) {
            const auto source = unwrap.source[i];
            check(source < vertices.size() &&
                      unwrap.vertices[i].position == vertices[source].position,
                  "every output vertex names the input vertex it copies");
        }
        const auto bounds = chart_bounds(unwrap);
        for (std::size_t a = 0; a < bounds.size(); ++a)
            for (std::size_t b = a + 1; b < bounds.size(); ++b) {
                const bool apart = bounds[a][2] <= bounds[b][0] + 1e-6F ||
                                   bounds[b][2] <= bounds[a][0] + 1e-6F ||
                                   bounds[a][3] <= bounds[b][1] + 1e-6F ||
                                   bounds[b][3] <= bounds[a][1] + 1e-6F;
                check(apart, "packed charts must not overlap each other");
            }
        const auto density = chart_density(unwrap);
        check(density.size() == 6, "every cube chart covers area");
        const auto low = *std::ranges::min_element(density);
        const auto high = *std::ranges::max_element(density);
        check(high <= low * 1.01,
              "a cube's faces must all get the same texel density");
        check(doubly_covered_texels(unwrap, 512) == 0,
              "no texel may belong to two cube faces");
    }

    // --- a sphere: several charts, none overlapping
    // --------------------------
    {
        const auto mesh = dcc::make_surface_icosphere(1.F, 3);
        const auto vertices = seam_vertices(mesh);
        const auto unwrap = dcc::unwrap_charts(vertices, mesh.indices);
        check(unwrap.charts >= 6,
              "a sphere needs at least one chart per axis");
        check_inside_unit_square(
            unwrap, "sphere UVs must land inside the unit square");
        check_orientation(unwrap,
                          "sphere UV triangles must wind like their faces");
        check(doubly_covered_texels(unwrap, 512) == 0,
              "a sphere unwrap must not overlap itself");
        const auto density = chart_density(unwrap);
        const auto low = *std::ranges::min_element(density);
        const auto high = *std::ranges::max_element(density);
        check(high <= low * 2.0, "charts of one sphere must stay within a "
                                 "factor of two in texel density");
        std::printf("icosphere(3): %zu charts, density %.4f..%.4f\n",
                    unwrap.charts, low, high);
    }

    // --- a flat sheet: one chart, two when a cut crosses it
    // ------------------
    {
        const auto sheet = dcc::make_surface_sheet(1.F, 1.F, 0.25F);
        const auto vertices = seam_vertices(sheet);
        const auto unwrap = dcc::unwrap_charts(vertices, sheet.indices);
        check(unwrap.charts == 1, "a flat sheet is one chart");
        check_orientation(unwrap,
                          "sheet UV triangles must wind like their faces");
    }
    {
        std::vector<dcc::SeamVertex> vertices;
        std::vector<std::uint32_t> indices;
        build_grid(4, vertices, indices);
        const auto flat = dcc::unwrap_charts(vertices, indices);
        check(flat.charts == 1, "an uncut grid is one chart");
        // Cut straight across the middle row, edge by edge.
        std::vector<std::array<dcc::Vec3, 2>> cuts;
        for (int x = 0; x < 4; ++x)
            cuts.push_back({dcc::Vec3{static_cast<float>(x), 2.F, 0.F},
                            dcc::Vec3{static_cast<float>(x + 1), 2.F, 0.F}});
        const auto split = dcc::unwrap_charts(vertices, indices, cuts);
        check(split.charts == 2,
              "a cut across the grid separates it into two charts");
        check_inside_unit_square(
            split, "cut grid UVs must land inside the unit square");
        check_orientation(split,
                          "cut grid UV triangles must wind like their faces");
        // The two charts share the cut's vertices, each with its own copy.
        std::map<std::uint32_t, int> copies;
        for (const auto source : split.source)
            ++copies[source];
        const auto shared = static_cast<int>(std::ranges::count_if(
            copies, [](const auto &entry) { return entry.second > 1; }));
        check(shared == 5,
              "the five vertices on the cut are copied once per side");
    }

    // --- degenerate input
    // ----------------------------------------------------
    {
        std::vector<dcc::SeamVertex> vertices{
            {dcc::Vec3{0.F, 0.F, 0.F}, 0.F, 0.F},
            {dcc::Vec3{1.F, 0.F, 0.F}, 0.F, 0.F},
            {dcc::Vec3{2.F, 0.F, 0.F}, 0.F, 0.F},
            {dcc::Vec3{0.F, 1.F, 0.F}, 0.F, 0.F}};
        const std::vector<std::uint32_t> indices{0, 1, 2, 0, 1, 3};
        const auto unwrap = dcc::unwrap_charts(vertices, indices);
        check(unwrap.charts >= 1,
              "a mesh with a degenerate triangle still unwraps");
        for (const auto &vertex : unwrap.vertices)
            check(std::isfinite(vertex.u) && std::isfinite(vertex.v),
                  "a degenerate triangle must not produce NaN UVs");
    }
    {
        const std::vector<dcc::SeamVertex> vertices{{dcc::Vec3{}, 0.F, 0.F}};
        bool threw = false;
        try {
            const std::vector<std::uint32_t> ragged{0, 0};
            static_cast<void>(dcc::unwrap_charts(vertices, ragged));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        check(threw, "indices that are not whole triangles are rejected");
        threw = false;
        try {
            const std::vector<std::uint32_t> past_end{0, 0, 7};
            static_cast<void>(dcc::unwrap_charts(vertices, past_end));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        check(threw, "an index past the end of the vertices is rejected");
    }

    // --- a sculpt-sized mesh
    // -------------------------------------------------
    {
        const auto mesh = dcc::make_surface_icosphere(1.F, 8);
        const auto vertices = seam_vertices(mesh);
        const auto started = std::chrono::steady_clock::now();
        const auto unwrap = dcc::unwrap_charts(vertices, mesh.indices);
        const auto seconds = std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        std::printf("%zu triangles unwrapped into %zu charts in %.2f s\n",
                    mesh.indices.size() / 3, unwrap.charts, seconds);
        check(unwrap.indices.size() == mesh.indices.size(),
              "every triangle survives the unwrap");
        check_inside_unit_square(
            unwrap, "a dense mesh still packs inside the unit square");
#if defined(FORMWRIGHT_OPTIMIZED_BUILD)
        // A guard against the old hang, not a benchmark: alone this takes
        // about 5 s, and the parallel test run has pushed it past 10.
        check(seconds < 30.0,
              "1.3M triangles must unwrap in well under the old hang");
#endif
    }
    test_xatlas();
    std::cout << "uv unwrap tests passed\n";
}
