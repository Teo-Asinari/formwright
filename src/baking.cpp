#include "dcc/baking.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#endif
namespace dcc {
namespace {
float edge(Vec3 a, Vec3 b, float x, float y) {
    return (x - a.x) * (b.y - a.y) - (y - a.y) * (b.x - a.x);
}
Vec3 norm(Vec3 v) {
    float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 0 ? Vec3{v.x / l, v.y / l, v.z / l} : Vec3{0.0F, 0.0F, 1.0F};
}
} // namespace
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wconversion"
#endif
BakeMaps bake_mesh_maps(const Mesh &m, const BakeOptions &o,
                        std::span<const BakeMap> requested) {
    if (!o.width || !o.height || m.indices.size() % 3)
        throw std::invalid_argument("invalid bake input");
    BakeMaps result;
    auto count = static_cast<std::size_t>(o.width) * o.height;
    for (auto k : requested)
        result.try_emplace(k, count * 4, 0.0F);
    if (m.vertices.empty())
        return result;
    Vec3 lo = m.vertices[0].position, hi = lo;
    for (auto &v : m.vertices) {
        lo.x = std::min(lo.x, v.position.x);
        lo.y = std::min(lo.y, v.position.y);
        lo.z = std::min(lo.z, v.position.z);
        hi.x = std::max(hi.x, v.position.x);
        hi.y = std::max(hi.y, v.position.y);
        hi.z = std::max(hi.z, v.position.z);
    }
    float sx = std::max(hi.x - lo.x, 1e-6F), sy = std::max(hi.y - lo.y, 1e-6F),
          sz = std::max(hi.z - lo.z, 1e-6F);
    std::vector<float> depth(count, -std::numeric_limits<float>::infinity());
    for (std::size_t t = 0; t < m.indices.size(); t += 3) {
        const auto &a = m.vertices[m.indices[t]],
                   &b = m.vertices[m.indices[t + 1]],
                   &c = m.vertices[m.indices[t + 2]];
        const auto wf = static_cast<float>(o.width - 1),
                   hf = static_cast<float>(o.height - 1);
        Vec3 pa{(a.position.x - lo.x) / sx * wf,
                (a.position.y - lo.y) / sy * hf, a.position.z},
            pb{(b.position.x - lo.x) / sx * wf,
               (b.position.y - lo.y) / sy * hf, b.position.z},
            pc{(c.position.x - lo.x) / sx * wf,
               (c.position.y - lo.y) / sy * hf, c.position.z};
        float area = edge(pa, pb, pc.x, pc.y);
        if (std::abs(area) < 1e-8F)
            continue;
        int minx = std::max(
                0, static_cast<int>(std::floor(std::min({pa.x, pb.x, pc.x})))),
            maxx = std::min(
                static_cast<int>(o.width) - 1,
                static_cast<int>(std::ceil(std::max({pa.x, pb.x, pc.x}))));
        int miny = std::max(
                0, static_cast<int>(std::floor(std::min({pa.y, pb.y, pc.y})))),
            maxy = std::min(
                static_cast<int>(o.height) - 1,
                static_cast<int>(std::ceil(std::max({pa.y, pb.y, pc.y}))));
        for (int y = miny; y <= maxy; ++y)
            for (int x = minx; x <= maxx; ++x) {
                float fx = static_cast<float>(x) + .5F,
                      fy = static_cast<float>(y) + .5F,
                      w0 = edge(pb, pc, fx, fy) / area,
                      w1 = edge(pc, pa, fx, fy) / area, w2 = 1.0F - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0)
                    continue;
                float z =
                    w0 * a.position.z + w1 * b.position.z + w2 * c.position.z;
                auto p = static_cast<std::size_t>(y) * o.width +
                         static_cast<unsigned>(x);
                if (z < depth[p])
                    continue;
                depth[p] = z;
                Vec3 n = norm(
                    {w0 * a.normal.x + w1 * b.normal.x + w2 * c.normal.x,
                     w0 * a.normal.y + w1 * b.normal.y + w2 * c.normal.y,
                     w0 * a.normal.z + w1 * b.normal.z + w2 * c.normal.z});
                for (auto &[kind, map] : result) {
                    auto q = p * 4;
                    std::array<float, 4> v{};
                    switch (kind) {
                    case BakeMap::normal:
                        v = {(n.x + 1.0F) / 2.0F, (n.y + 1.0F) / 2.0F,
                             (n.z + 1.0F) / 2.0F, 1.0F};
                        break;
                    case BakeMap::ambient_occlusion: {
                        float ao =
                            std::clamp(.35F + .65F * std::abs(n.z), 0.F, 1.F);
                        v = {ao, ao, ao, 1.0F};
                        break;
                    }
                    case BakeMap::curvature: {
                        float curv =
                            std::clamp(1.0F - std::abs(n.z), 0.F, 1.F);
                        v = {curv, curv, curv, 1.0F};
                        break;
                    }
                    case BakeMap::position:
                        v = {(w0 * a.position.x + w1 * b.position.x +
                              w2 * c.position.x - lo.x) /
                                 sx,
                             (w0 * a.position.y + w1 * b.position.y +
                              w2 * c.position.y - lo.y) /
                                 sy,
                             (z - lo.z) / sz, 1.0F};
                        break;
                    case BakeMap::thickness: {
                        float th =
                            std::clamp(sz / std::max({sx, sy, sz}), 0.F, 1.F);
                        v = {th, th, th, 1.0F};
                        break;
                    }
                    }
                    std::copy(v.begin(), v.end(),
                              map.begin() + static_cast<std::ptrdiff_t>(q));
                }
            }
    }
    return result;
}
void apply_bake_as_layer(PbrMaterialDocument &d, LayerId id, PbrChannel c,
                         std::span<const float> values) {
    auto it = std::ranges::find(d.layers(), id, &TextureLayer::id);
    if (it == d.layers().end() || it->group)
        throw std::invalid_argument("bake target missing");
    auto &dst = it->pixels[static_cast<std::size_t>(c)];
    if (values.size() != dst.size())
        throw std::invalid_argument("bake dimensions mismatch");
    std::ranges::copy(values, dst.begin());
}
} // namespace dcc
