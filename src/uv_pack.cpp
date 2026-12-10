// A chart packer of our own (dcc::pack_charts_skyline), for the merged
// unwrap: xatlas's random placement packs the merged unwrap's large,
// irregular charts poorly, its brute force costs minutes, and its quarter
// turns have overlapped long charts (docs/UV_UNWRAP_BASELINE.md).
//
// Each chart is turned to its minimum-area bounding rectangle, then tried
// in four quarter turns. At a given scale each turn is rasterized onto the
// packing grid, grown by the padding so the footprint is conservative, and
// reduced to a per-column profile: the lowest and highest texel it covers.
// Charts go in largest first; each is dropped onto the skyline -- the
// highest texel filled in each column so far -- at the column offset and
// turn that keeps the stack lowest, then wastes least room beneath it. A
// search over the scale finds the largest at which everything fits in the
// square. Space under an overhang is not reused; the skyline is a
// deliberately simple first version.
#include "dcc/texture_paint.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <vector>

namespace dcc {
namespace {

// Raster, skyline and footprint indices are ints the code has already
// checked are non-negative; this is the one place they become sizes.
constexpr std::size_t ix(int i) { return static_cast<std::size_t>(i); }

using Index = std::uint32_t;
using Point = std::array<double, 2>;

double cross(const Point &o, const Point &a, const Point &b) {
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
}

// The angle that turns `points` so their bounding rectangle is smallest:
// one of the convex hull's edge directions.
double best_angle(std::vector<Point> points) {
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());
    if (points.size() < 3)
        return 0;
    std::vector<Point> hull(points.size() * 2);
    std::size_t k = 0;
    for (const auto &p : points) {
        while (k >= 2 && cross(hull[k - 2], hull[k - 1], p) <= 0)
            --k;
        hull[k++] = p;
    }
    for (std::size_t i = points.size() - 1, t = k + 1; i-- > 0;) {
        while (k >= t && cross(hull[k - 2], hull[k - 1], points[i]) <= 0)
            --k;
        hull[k++] = points[i];
    }
    hull.resize(k - 1);
    double best = std::numeric_limits<double>::max(), angle = 0;
    for (std::size_t i = 0; i < hull.size(); ++i) {
        const auto &a = hull[i], &b = hull[(i + 1) % hull.size()];
        const double theta = std::atan2(b[1] - a[1], b[0] - a[0]);
        const double c = std::cos(-theta), s = std::sin(-theta);
        double lo_x = 1e300, lo_y = 1e300, hi_x = -1e300, hi_y = -1e300;
        for (const auto &p : hull) {
            const double x = p[0] * c - p[1] * s, y = p[0] * s + p[1] * c;
            lo_x = std::min(lo_x, x);
            hi_x = std::max(hi_x, x);
            lo_y = std::min(lo_y, y);
            hi_y = std::max(hi_y, y);
        }
        if (const double area = (hi_x - lo_x) * (hi_y - lo_y); area < best) {
            best = area;
            angle = -theta;
        }
    }
    return angle;
}

// One chart's triangles, in its own UV units, turned to its best angle.
struct Chart {
    std::vector<std::array<Point, 3>> triangles;
    double area{}; // in UV units
};

// A chart at one scale and quarter turn: its raster's size and profile.
struct Footprint {
    int width{}, height{};
    std::vector<int> bottom, top; // per column; bottom > top: empty column
    Point offset{};               // UV of the raster's corner, turned
    int turn{};
};

Point turned(const Point &p, int turn) {
    switch (turn & 3) {
    case 1:
        return {-p[1], p[0]};
    case 2:
        return {-p[0], -p[1]};
    case 3:
        return {p[1], -p[0]};
    default:
        return p;
    }
}

Footprint footprint(const Chart &chart, double scale, int turn, int pad) {
    Footprint f;
    f.turn = turn;
    double lo_x = 1e300, lo_y = 1e300, hi_x = -1e300, hi_y = -1e300;
    for (const auto &t : chart.triangles)
        for (const auto &p : t) {
            const auto q = turned(p, turn);
            lo_x = std::min(lo_x, q[0] * scale);
            hi_x = std::max(hi_x, q[0] * scale);
            lo_y = std::min(lo_y, q[1] * scale);
            hi_y = std::max(hi_y, q[1] * scale);
        }
    // A margin of the padding and one texel round the chart, so growing its
    // raster never runs off the raster.
    const int margin = pad + 1;
    f.offset = {lo_x - margin, lo_y - margin};
    f.width = static_cast<int>(std::ceil(hi_x - lo_x)) + 2 * margin + 1;
    f.height = static_cast<int>(std::ceil(hi_y - lo_y)) + 2 * margin + 1;
    std::vector<std::uint8_t> cells(static_cast<std::size_t>(f.width) *
                                    static_cast<std::size_t>(f.height));
    const auto mark = [&](int x, int y) {
        if (x >= 0 && y >= 0 && x < f.width && y < f.height)
            cells[ix(y) * ix(f.width) + ix(x)] = 1;
    };
    for (const auto &t : chart.triangles) {
        std::array<Point, 3> q;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto r = turned(t[k], turn);
            q[k] = {r[0] * scale - f.offset[0], r[1] * scale - f.offset[1]};
        }
        // Every texel the triangle's bounds touch whose square it meets:
        // its centre inside, or a corner of the triangle in the texel --
        // conservative enough with the growth below.
        const double area = cross(q[0], q[1], q[2]);
        const int x0 = static_cast<int>(
                      std::floor(std::min({q[0][0], q[1][0], q[2][0]}))),
                  x1 = static_cast<int>(
                      std::floor(std::max({q[0][0], q[1][0], q[2][0]}))),
                  y0 = static_cast<int>(
                      std::floor(std::min({q[0][1], q[1][1], q[2][1]}))),
                  y1 = static_cast<int>(
                      std::floor(std::max({q[0][1], q[1][1], q[2][1]})));
        for (const auto &corner : q)
            mark(static_cast<int>(std::floor(corner[0])),
                 static_cast<int>(std::floor(corner[1])));
        if (!(std::abs(area) > 0))
            continue;
        const double sign = area > 0 ? 1 : -1;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const Point c{x + 0.5, y + 0.5};
                if (sign * cross(q[0], q[1], c) >= 0 &&
                    sign * cross(q[1], q[2], c) >= 0 &&
                    sign * cross(q[2], q[0], c) >= 0)
                    mark(x, y);
            }
    }
    // Grown by the padding plus one texel: a triangle missing every texel
    // centre still lies within one texel of a marked one.
    const int grow = pad + 1;
    std::vector<std::uint8_t> grown(cells.size());
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x) {
            if (!cells[ix(y) * ix(f.width) + ix(x)])
                continue;
            for (int dy = -grow; dy <= grow; ++dy)
                for (int dx = -grow; dx <= grow; ++dx) {
                    const int gx = x + dx, gy = y + dy;
                    if (gx >= 0 && gy >= 0 && gx < f.width && gy < f.height)
                        grown[ix(gy) * ix(f.width) + ix(gx)] = 1;
                }
        }
    f.bottom.assign(ix(f.width), f.height);
    f.top.assign(ix(f.width), -1);
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x)
            if (grown[ix(y) * ix(f.width) + ix(x)]) {
                f.bottom[ix(x)] = std::min(f.bottom[ix(x)], y);
                f.top[ix(x)] = std::max(f.top[ix(x)], y);
            }
    return f;
}

struct Placement {
    int x{}, y{}, turn{};
};

// Packs every chart at `scale` into a strip `side` wide; the height it
// reached, and where each went.
int pack_at(const std::vector<Chart> &charts, std::span<const Index> order,
            double scale, int side, int pad,
            std::vector<Placement> &placements,
            std::vector<Footprint> &chosen) {
    std::vector<int> skyline(ix(side), 0);
    int height = 0;
    placements.assign(charts.size(), {});
    chosen.assign(charts.size(), {});
    for (const auto c : order) {
        long long best_top = std::numeric_limits<long long>::max(),
                  best_waste = std::numeric_limits<long long>::max();
        Placement best{};
        Footprint best_print;
        for (int turn = 0; turn < 4; ++turn) {
            auto print = footprint(charts[c], scale, turn, pad);
            if (print.width > side)
                continue;
            for (int x = 0; x + print.width <= side; ++x) {
                int y = 0;
                for (int k = 0; k < print.width; ++k)
                    if (print.bottom[ix(k)] <= print.top[ix(k)])
                        y = std::max(y,
                                     skyline[ix(x + k)] - print.bottom[ix(k)]);
                long long top = 0, waste = 0;
                for (int k = 0; k < print.width; ++k)
                    if (print.bottom[ix(k)] <= print.top[ix(k)]) {
                        top =
                            std::max<long long>(top, y + print.top[ix(k)] + 1);
                        waste += y + print.bottom[ix(k)] - skyline[ix(x + k)];
                    }
                if (top < best_top ||
                    (top == best_top && waste < best_waste)) {
                    best_top = top;
                    best_waste = waste;
                    best = {x, y, turn};
                    best_print = print;
                }
            }
        }
        if (best_top == std::numeric_limits<long long>::max())
            return std::numeric_limits<int>::max(); // too wide
        for (int k = 0; k < best_print.width; ++k)
            if (best_print.bottom[ix(k)] <= best_print.top[ix(k)])
                skyline[ix(best.x + k)] =
                    std::max(skyline[ix(best.x + k)],
                             best.y + best_print.top[ix(k)] + 1);
        height = std::max(height, static_cast<int>(best_top));
        placements[c] = best;
        chosen[c] = std::move(best_print);
    }
    return height;
}

} // namespace

ChartUnwrap pack_charts_skyline(const ChartUnwrap &unwrap,
                                std::uint32_t resolution,
                                std::uint32_t padding) {
    if (unwrap.indices.empty() || unwrap.charts == 0)
        return {};
    // Each chart's triangles, turned to its best angle about its centroid.
    std::vector<Chart> charts(unwrap.charts);
    std::vector<std::vector<Point>> points(unwrap.charts);
    for (std::size_t t = 0; t < unwrap.triangle_charts.size(); ++t) {
        const auto c = unwrap.triangle_charts[t];
        if (c >= unwrap.charts)
            continue;
        std::array<Point, 3> tri;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto &v = unwrap.vertices[unwrap.indices[t * 3 + k]];
            tri[k] = {v.u, v.v};
            points[c].push_back(tri[k]);
        }
        charts[c].area += std::abs(cross(tri[0], tri[1], tri[2])) * 0.5;
        charts[c].triangles.push_back(tri);
    }
    std::vector<double> angles(unwrap.charts, 0);
    for (std::size_t c = 0; c < charts.size(); ++c) {
        angles[c] = best_angle(points[c]);
        const double cs = std::cos(angles[c]), sn = std::sin(angles[c]);
        for (auto &t : charts[c].triangles)
            for (auto &p : t)
                p = {p[0] * cs - p[1] * sn, p[0] * sn + p[1] * cs};
    }
    double total = 0;
    for (const auto &c : charts)
        total += c.area;
    if (!(total > 0))
        return {};
    std::vector<Index> order(charts.size());
    std::iota(order.begin(), order.end(), Index{0});
    std::stable_sort(order.begin(), order.end(), [&](Index a, Index b) {
        return charts[a].area > charts[b].area;
    });
    // The packing grid: at most 1024 texels across, the gutter scaled to
    // keep its width in the atlas's texels.
    const int side = static_cast<int>(std::min<std::uint32_t>(
        std::max<std::uint32_t>(resolution, 64), 1024));
    const int pad = std::max(1, static_cast<int>(std::lround(
                                    static_cast<double>(padding) * side /
                                    std::max<std::uint32_t>(resolution, 1))));
    // The largest scale at which everything fits the square: from what a
    // full square would allow, downward.
    double hi = std::sqrt(static_cast<double>(side) * side / total), lo = 0;
    std::vector<Placement> placements, best_placements;
    std::vector<Footprint> prints, best_prints;
    double best_scale = 0;
    for (int step = 0; step < 18; ++step) {
        const double scale = lo > 0 ? (lo + hi) * 0.5 : hi * 0.5;
        if (pack_at(charts, order, scale, side, pad, placements, prints) <=
            side) {
            lo = scale;
            best_scale = scale;
            best_placements = placements;
            best_prints = prints;
        } else {
            hi = scale;
        }
        if (lo > 0 && hi / lo < 1.005)
            break;
    }
    if (!(best_scale > 0))
        return {};
    // Each corner: turned to its chart's best angle, its quarter turn,
    // scaled, and moved to its place, in [0, 1].
    ChartUnwrap out = unwrap;
    std::vector<char> done(out.vertices.size(), 0);
    for (std::size_t t = 0; t < out.triangle_charts.size(); ++t) {
        const auto c = out.triangle_charts[t];
        if (c >= charts.size())
            continue;
        const double cs = std::cos(angles[c]), sn = std::sin(angles[c]);
        const auto &at = best_placements[c];
        const auto &print = best_prints[c];
        for (std::size_t k = 0; k < 3; ++k) {
            const auto v = out.indices[t * 3 + k];
            if (done[v])
                continue;
            done[v] = 1;
            auto &vertex = out.vertices[v];
            const Point p{vertex.u * cs - vertex.v * sn,
                          vertex.u * sn + vertex.v * cs};
            const auto q = turned(p, at.turn);
            vertex.u = static_cast<float>(
                (q[0] * best_scale - print.offset[0] + at.x) / side);
            vertex.v = static_cast<float>(
                (q[1] * best_scale - print.offset[1] + at.y) / side);
        }
    }
    return out;
}

} // namespace dcc
