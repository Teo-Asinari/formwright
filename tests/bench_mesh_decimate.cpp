// The decimator measured as the voxel-first export meets it
// (docs/MESH_DECIMATE_BASELINE.md). Each sculpt -- the corpus the unwrap
// bench uses, and any OBJs named on the command line -- is brought down to
// a few triangle budgets two ways: decimated, and re-extracted from voxels
// coarse enough to land on the same budget (the stand-in the unwrap
// baseline used). Each result is measured against the full sculpt:
//
//   dist      distance from the sculpt's vertices to the result's surface,
//             mean and largest, and the largest from the result's vertices
//             back to the sculpt, in % of the bounding-box diagonal
//   normal    angle between the sculpt's normal and the result's shading
//             normal at the nearest point, mean and 95th percentile
//   mapped    the same with the sculpt's normals baked to a world-space
//             normal map on the result (Smart UV Project, --size texels)
//             and read back through it: the detail a bake keeps
//   miss      covered texels whose bake ray found no sculpt in the cage
//
//   dcc_mesh_decimate_bench [--tris N ...] [--size N] [--res N]
//                           [--csv FILE] [mesh.obj ...]

#include "bench_corpus.hpp"
#include "dcc/baking.hpp"
#include "dcc/mesh_decimate.hpp"
#include "dcc/texture_paint.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using dcc::Vec3;

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 scale(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
float length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 normalize(Vec3 a) {
    const float l = length(a);
    return l > 0.F ? scale(a, 1.F / l) : a;
}

// Closest point on triangle abc to p, as barycentric weights (Ericson,
// Real-Time Collision Detection 5.1.5).
std::array<float, 3> closest_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return {1, 0, 0};
    const Vec3 bp = sub(p, b);
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return {0, 1, 0};
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        const float v = d1 / (d1 - d3);
        return {1 - v, v, 0};
    }
    const Vec3 cp = sub(p, c);
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return {0, 0, 1};
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        const float w = d2 / (d2 - d6);
        return {1 - w, 0, w};
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {0, 1 - w, w};
    }
    const float denom = 1.F / (va + vb + vc);
    const float v = vb * denom, w = vc * denom;
    return {1 - v - w, v, w};
}

// Triangles binned in a uniform grid, for nearest-point queries.
class TriangleGrid {
  public:
    TriangleGrid(std::span<const Vec3> positions,
                 std::span<const std::uint32_t> indices)
        : positions_(positions), indices_(indices) {
        lo_ = {1e30F, 1e30F, 1e30F};
        Vec3 hi{-1e30F, -1e30F, -1e30F};
        double edge = 0;
        for (const auto &p : positions) {
            lo_ = {std::min(lo_.x, p.x), std::min(lo_.y, p.y),
                   std::min(lo_.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y),
                  std::max(hi.z, p.z)};
        }
        const std::size_t tris = indices.size() / 3;
        for (std::size_t t = 0; t < tris; ++t)
            edge += length(
                sub(positions[indices[t * 3 + 1]], positions[indices[t * 3]]));
        cell_ = std::max(
            2.F * static_cast<float>(edge / std::max<std::size_t>(tris, 1)),
            1e-6F);
        for (std::size_t t = 0; t < tris; ++t) {
            Vec3 a = positions[indices[t * 3]], b = a;
            for (int k = 1; k < 3; ++k) {
                const auto &p = positions[indices[t * 3 + k]];
                a = {std::min(a.x, p.x), std::min(a.y, p.y),
                     std::min(a.z, p.z)};
                b = {std::max(b.x, p.x), std::max(b.y, p.y),
                     std::max(b.z, p.z)};
            }
            const auto i0 = at(a), i1 = at(b);
            for (int z = i0[2]; z <= i1[2]; ++z)
                for (int y = i0[1]; y <= i1[1]; ++y)
                    for (int x = i0[0]; x <= i1[0]; ++x)
                        cells_[key(x, y, z)].push_back(
                            static_cast<std::uint32_t>(t));
        }
    }

    struct Hit {
        std::uint32_t triangle{};
        std::array<float, 3> weights{};
        float distance{std::numeric_limits<float>::infinity()};
    };
    [[nodiscard]] Hit nearest(Vec3 p) const {
        Hit best;
        const auto c = at(p);
        for (int ring = 0; ring < 64; ++ring) {
            for (int z = c[2] - ring; z <= c[2] + ring; ++z)
                for (int y = c[1] - ring; y <= c[1] + ring; ++y)
                    for (int x = c[0] - ring; x <= c[0] + ring; ++x) {
                        if (std::max({std::abs(x - c[0]), std::abs(y - c[1]),
                                      std::abs(z - c[2])}) != ring)
                            continue;
                        const auto it = cells_.find(key(x, y, z));
                        if (it == cells_.end())
                            continue;
                        for (const auto t : it->second) {
                            const Vec3 a = positions_[indices_[t * 3]],
                                       b = positions_[indices_[t * 3 + 1]],
                                       d = positions_[indices_[t * 3 + 2]];
                            const auto w = closest_on_triangle(p, a, b, d);
                            const Vec3 q =
                                add(add(scale(a, w[0]), scale(b, w[1])),
                                    scale(d, w[2]));
                            const float dist = length(sub(p, q));
                            if (dist < best.distance)
                                best = {t, w, dist};
                        }
                    }
            // Everything within `ring` cells of p's cell has been seen.
            if (best.distance <= static_cast<float>(ring) * cell_)
                break;
        }
        return best;
    }

  private:
    [[nodiscard]] std::array<int, 3> at(Vec3 p) const {
        return {static_cast<int>(std::floor((p.x - lo_.x) / cell_)),
                static_cast<int>(std::floor((p.y - lo_.y) / cell_)),
                static_cast<int>(std::floor((p.z - lo_.z) / cell_))};
    }
    static std::uint64_t key(int x, int y, int z) {
        const auto u = [](int v) {
            return static_cast<std::uint64_t>(
                       static_cast<std::uint32_t>(v + (1 << 20))) &
                   0x1FFFFFU;
        };
        return u(x) | (u(y) << 21) | (u(z) << 42);
    }
    std::span<const Vec3> positions_;
    std::span<const std::uint32_t> indices_;
    Vec3 lo_{};
    float cell_{};
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> cells_;
};

struct Result {
    std::string mesh, method;
    std::size_t source_triangles{}, triangles{};
    double ms{}, dist_mean{}, dist_max{}, back_max{}, normal_mean{},
        normal_p95{}, mapped_mean{}, mapped_p95{}, miss{};
};

std::vector<Vec3> positions_of(const dcc::Mesh &m) {
    std::vector<Vec3> out;
    out.reserve(m.vertices.size());
    for (const auto &v : m.vertices)
        out.push_back(v.position);
    return out;
}
std::vector<Vec3> normals_of(const dcc::Mesh &m) {
    std::vector<Vec3> out;
    out.reserve(m.vertices.size());
    for (const auto &v : m.vertices)
        out.push_back(v.normal);
    return out;
}

double percentile(std::vector<double> v, double q) {
    if (v.empty())
        return 0;
    auto at = v.begin() + static_cast<std::ptrdiff_t>(
                              q * static_cast<double>(v.size() - 1));
    std::nth_element(v.begin(), at, v.end());
    return *at;
}

double degrees(Vec3 a, Vec3 b) {
    return std::acos(std::clamp(dot(normalize(a), normalize(b)), -1.F, 1.F)) *
           57.29577951308232;
}

// `low` measured against `high` (see the file comment).
void measure(const dcc::Mesh &high, const dcc::Mesh &low, float diagonal,
             std::uint32_t size, Result &r) {
    r.triangles = low.indices.size() / 3;
    const auto high_pos = positions_of(high), high_nrm = normals_of(high);
    const auto low_pos = positions_of(low), low_nrm = normals_of(low);

    // Smart UV Project, then the sculpt's normals baked through it.
    std::vector<dcc::SeamVertex> seam;
    seam.reserve(low.vertices.size());
    for (const auto &v : low.vertices)
        seam.push_back({v.position, 0.F, 0.F});
    const auto unwrap = dcc::unwrap_charts(seam, low.indices);
    std::vector<Vec3> bake_pos, bake_nrm;
    std::vector<std::array<float, 2>> bake_uv;
    for (std::size_t i = 0; i < unwrap.vertices.size(); ++i) {
        bake_pos.push_back(unwrap.vertices[i].position);
        bake_nrm.push_back(low.vertices[unwrap.source[i]].normal);
        bake_uv.push_back({unwrap.vertices[i].u, unwrap.vertices[i].v});
    }
    dcc::BakeSurface low_surface{bake_pos, bake_nrm, bake_uv, unwrap.indices};
    dcc::BakeSurface high_surface{high_pos, high_nrm, {}, high.indices};
    dcc::UvBakeOptions options;
    options.size = size;
    options.maps = {"world_normal"};
    const auto maps = dcc::bake_uv_maps(low_surface, &high_surface, options);
    const auto &world = maps.at("world_normal");
    const auto &coverage = maps.at("coverage");
    const auto &miss = maps.at("miss");
    double covered = 0, missed = 0;
    for (std::size_t i = 0; i < coverage.pixels.size(); ++i)
        if (coverage.pixels[i] > 0.5F) {
            ++covered;
            missed += miss.pixels[i] > 0.5F ? 1 : 0;
        }
    r.miss = covered > 0 ? missed / covered : 0;

    // The result's triangle t, as the unwrap numbers it, is the input's t.
    const TriangleGrid low_grid(low_pos, low.indices);
    std::vector<double> dist, normal, mapped;
    dist.reserve(high_pos.size());
    for (std::size_t i = 0; i < high_pos.size(); ++i) {
        const auto hit = low_grid.nearest(high_pos[i]);
        if (!std::isfinite(hit.distance))
            continue;
        dist.push_back(hit.distance / diagonal);
        Vec3 n{}, at{};
        float u = 0, v = 0;
        for (int k = 0; k < 3; ++k) {
            const auto corner = hit.triangle * 3 + static_cast<unsigned>(k);
            n = add(n, scale(low_nrm[low.indices[corner]], hit.weights[k]));
            const auto &sv = unwrap.vertices[unwrap.indices[corner]];
            u += sv.u * hit.weights[k];
            v += sv.v * hit.weights[k];
            at = add(at, scale(sv.position, hit.weights[k]));
        }
        normal.push_back(degrees(high_nrm[i], n));
        const Vec3 baked{world.sample(u, v, 0) * 2.F - 1.F,
                         world.sample(u, v, 1) * 2.F - 1.F,
                         world.sample(u, v, 2) * 2.F - 1.F};
        mapped.push_back(degrees(high_nrm[i], baked));
    }
    const TriangleGrid high_grid(high_pos, high.indices);
    for (const auto &p : low_pos)
        r.back_max = std::max(
            r.back_max,
            static_cast<double>(high_grid.nearest(p).distance) / diagonal);
    double sum = 0, sum_n = 0, sum_m = 0;
    for (std::size_t i = 0; i < dist.size(); ++i) {
        sum += dist[i];
        sum_n += normal[i];
        sum_m += mapped[i];
        r.dist_max = std::max(r.dist_max, dist[i]);
    }
    const auto n = static_cast<double>(std::max<std::size_t>(dist.size(), 1));
    r.dist_mean = sum / n;
    r.normal_mean = sum_n / n;
    r.mapped_mean = sum_m / n;
    r.normal_p95 = percentile(normal, 0.95);
    r.mapped_p95 = percentile(mapped, 0.95);
}

// The sculpt re-extracted from voxels sized to land near `target`.
dcc::Mesh reextract(const dcc::Mesh &high, float extent, std::size_t target) {
    float res = 64;
    dcc::Mesh out;
    for (int i = 0; i < 3; ++i) {
        const auto volume =
            dcc::SparseVoxelVolume::voxelize(high, extent / res);
        out = volume.extract_surface(dcc::MeshId{1}, high.name);
        const auto tris = static_cast<float>(out.indices.size() / 3);
        if (tris <= 0)
            break;
        res *= std::sqrt(static_cast<float>(target) / tris);
    }
    return out;
}

} // namespace

int main(int argc, char **argv) {
    std::vector<std::size_t> budgets;
    std::vector<std::filesystem::path> files;
    std::filesystem::path csv;
    std::uint32_t size = 1024;
    int res = 0; // re-voxelize every sculpt at this many voxels across
    std::string only;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--tris" && i + 1 < argc)
            budgets.push_back(std::stoul(argv[++i]));
        else if (arg == "--size" && i + 1 < argc)
            size = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--res" && i + 1 < argc)
            res = std::stoi(argv[++i]);
        else if (arg == "--only" && i + 1 < argc)
            only = argv[++i];
        else if (arg == "--csv" && i + 1 < argc)
            csv = argv[++i];
        else
            files.emplace_back(arg);
    }
    if (budgets.empty())
        budgets = {5000, 10000, 20000};

    auto shapes = bench_corpus::built();
    for (const auto &file : files)
        if (auto shape = bench_corpus::load(file, nullptr))
            shapes.push_back(std::move(*shape));

    std::vector<Result> results;
    for (auto &shape : shapes) {
        if (!only.empty() && shape.name != only)
            continue;
        Vec3 lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
        for (const auto &v : shape.mesh.vertices) {
            lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y),
                  std::min(lo.z, v.position.z)};
            hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y),
                  std::max(hi.z, v.position.z)};
        }
        const float extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
        const float diagonal = length(sub(hi, lo));
        const dcc::Mesh high =
            res > 0 ? dcc::SparseVoxelVolume::voxelize(
                          shape.mesh, extent / static_cast<float>(res))
                          .extract_surface(dcc::MeshId{1}, shape.name)
                    : shape.mesh;
        std::fprintf(stderr, "%s: %zu triangles\n", shape.name.c_str(),
                     high.indices.size() / 3);
        for (const auto budget : budgets) {
            if (budget >= high.indices.size() / 3)
                continue;
            for (const bool decimate : {true, false}) {
                Result r;
                r.mesh = shape.name;
                r.method = decimate ? "decimate" : "re-extract";
                r.source_triangles = high.indices.size() / 3;
                const auto start = std::chrono::steady_clock::now();
                dcc::Mesh low;
                if (decimate) {
                    dcc::DecimateOptions options;
                    options.target_triangles = budget;
                    low = dcc::decimate_mesh(high, options);
                } else {
                    low = reextract(high, extent, budget);
                }
                r.ms = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - start)
                           .count();
                measure(high, low, diagonal, size, r);
                std::fprintf(stderr, "  %s %zu: %.0f ms\n", r.method.c_str(),
                             r.triangles, r.ms);
                results.push_back(r);
            }
        }
    }

    std::printf("%-26s %-10s %8s %7s %7s %7s %7s %7s %6s %6s %6s %6s %6s\n",
                "mesh", "method", "from", "tris", "ms", "dist%", "max%",
                "back%", "nrm", "nrm95", "map", "map95", "miss%");
    for (const auto &r : results)
        std::printf("%-26s %-10s %8zu %7zu %7.0f %7.3f %7.3f %7.3f %6.2f "
                    "%6.2f %6.2f %6.2f %6.2f\n",
                    r.mesh.c_str(), r.method.c_str(), r.source_triangles,
                    r.triangles, r.ms, r.dist_mean * 100, r.dist_max * 100,
                    r.back_max * 100, r.normal_mean, r.normal_p95,
                    r.mapped_mean, r.mapped_p95, r.miss * 100);
    if (!csv.empty()) {
        std::ofstream out(csv);
        out << "mesh,method,source_triangles,triangles,ms,dist_mean,dist_max,"
               "back_max,normal_mean_deg,normal_p95_deg,mapped_mean_deg,"
               "mapped_p95_deg,miss\n";
        for (const auto &r : results)
            out << r.mesh << ',' << r.method << ',' << r.source_triangles
                << ',' << r.triangles << ',' << r.ms << ',' << r.dist_mean
                << ',' << r.dist_max << ',' << r.back_max << ','
                << r.normal_mean << ',' << r.normal_p95 << ',' << r.mapped_mean
                << ',' << r.mapped_p95 << ',' << r.miss << '\n';
    }
    return 0;
}
