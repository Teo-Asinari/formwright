#include "dcc/paint_coverage.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>

using namespace dcc;
namespace {
void require(bool value,
             std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("paint coverage test line " +
                                 std::to_string(at.line()));
}

PreviewScene grid(int n) {
    PreviewScene s;
    for (int y = 0; y <= n; ++y)
        for (int x = 0; x <= n; ++x) {
            const auto u = static_cast<float>(x) / static_cast<float>(n);
            const auto v = static_cast<float>(y) / static_cast<float>(n);
            s.vertices.push_back({{2 * u - 1, 2 * v - 1, .3F * u}, {}, u, v});
        }
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const auto a = static_cast<std::uint32_t>(y * (n + 1) + x);
            const auto b = a + 1, d = a + static_cast<std::uint32_t>(n + 1);
            s.indices.insert(s.indices.end(), {a, b, d + 1, a, d + 1, d});
        }
    PreviewDraw draw;
    draw.index_count = static_cast<std::uint32_t>(s.indices.size());
    s.draws.push_back(draw);
    return s;
}

PaintCoverageGeometry geometry(const PreviewScene &s) {
    return {s.vertices, s.indices, s.draws};
}

// Sample points independently in each triangle. Every point reaching the
// brush must name a captured UV tile, for every mirror/projection image.
void covers_samples(const PreviewScene &s,
                    std::span<const PaintCoverageProjection> views,
                    const TileMask &mask) {
    for (std::size_t at = 0; at < s.indices.size(); at += 3) {
        const auto &a = s.vertices[s.indices[at]],
                   &b = s.vertices[s.indices[at + 1]],
                   &c = s.vertices[s.indices[at + 2]];
        for (int i = 0; i <= 7; ++i)
            for (int j = 0; j <= 7 - i; ++j) {
                const double t = i / 7.0, u = j / 7.0, v = 1 - t - u;
                const double point[]{
                    a.position.x * t + b.position.x * u + c.position.x * v,
                    a.position.y * t + b.position.y * u + c.position.y * v,
                    a.position.z * t + b.position.z * u + c.position.z * v, 1};
                for (const auto &view : views) {
                    double p[3]{};
                    for (std::size_t r = 0; r < 3; ++r)
                        for (std::size_t k = 0; k < 4; ++k)
                            p[r] += view.matrix[r * 4 + k] * point[k];
                    if (p[2] <= 0 || p[0] / p[2] < view.ndc.min_x ||
                        p[0] / p[2] > view.ndc.max_x ||
                        p[1] / p[2] < view.ndc.min_y ||
                        p[1] / p[2] > view.ndc.max_y)
                        continue;
                    const double tx = a.u * t + b.u * u + c.u * v;
                    const double ty = a.v * t + b.v * u + c.v * v;
                    if (tx < 0 || tx > 1 || ty < 0 || ty > 1)
                        continue;
                    const auto x = static_cast<std::uint32_t>(tx * 2048) / 128;
                    const auto y = static_cast<std::uint32_t>(ty * 2048) / 128;
                    require(mask.touched(std::min(x, 15U), std::min(y, 15U)));
                }
            }
    }
}

void projection_and_mirrors() {
    for (const int n : {1, 32}) {
        auto s = grid(n);
        PaintCoverageIndex index;
        require(index.reset(geometry(s)));
        for (const double perspective : {0., .4})
            for (const float at : {-.65F, -.1F, .4F}) {
                PaintCoverageProjection p;
                p.matrix = {1, .15, 0, .1, -.2,         1,
                            0, -.1, 0, 0,  perspective, 1};
                p.ndc = {at, -.13F, at + .08F, .17F};
                auto mirrored = p;
                mirrored.matrix[0] *= -1;
                mirrored.matrix[4] *= -1;
                const PaintCoverageProjection views[]{p, mirrored};
                const auto mask =
                    index.query(geometry(s), views, {2048, 2048});
                require(mask.has_value());
                covers_samples(s, views, *mask);
                require(mask->count() < 128);
            }
    }
}

void fallback_and_rebuild() {
    auto s = grid(8);
    PaintCoverageIndex index;
    require(index.reset(geometry(s)));
    PaintCoverageProjection p;
    p.matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1};
    p.ndc = {-.05F, -.05F, .05F, .05F};
    require(index.query(geometry(s), {&p, 1}, {2048, 2048}).has_value());
    auto near_eye = p;
    near_eye.matrix[8] = 1;
    require(!index.query(geometry(s), {&near_eye, 1}, {2048, 2048}));
    auto broad = p;
    broad.ndc = {-1, -1, 1, 1};
    require(!index.query(geometry(s), {&broad, 1}, {2048, 2048}));
    // Broad is refused only by the default bound: a caller allowing every
    // tile gets the mask, and one allowing fewer than it names gets none.
    const auto everything =
        index.query(geometry(s), {&broad, 1}, {2048, 2048}, 16 * 16);
    require(everything.has_value() && everything->count() > 16 * 16 / 2);
    require(!index.query(geometry(s), {&broad, 1}, {2048, 2048},
                         everything->count() - 1));
    for (auto &v : s.vertices)
        v.position.x += 3;
    require(index.reset(geometry(s)));
    const auto away = index.query(geometry(s), {&p, 1}, {2048, 2048});
    require(away && away->count() == 0);
    s.indices[0] = static_cast<std::uint32_t>(s.vertices.size());
    require(!index.reset(geometry(s)));
    require(!index.query(geometry(s), {&p, 1}, {2048, 2048}));
}
} // namespace

int main() {
    projection_and_mirrors();
    fallback_and_rebuild();
    std::cout << "Paint coverage index tests passed\n";
}
