// The automatic unwraps measured, as the voxel-first export would meet them
// (docs/UV_UNWRAP_BASELINE.md). Each mesh -- a few voxel sculpts made here,
// and any OBJs named on the command line -- is voxelized and re-extracted at
// a modest density, standing in for the decimated mesh an export unwraps;
// Smart UV Project and xatlas unwrap it, and each result is measured:
//
//   islands   charts in the atlas
//   fill      atlas texels some triangle covers (a 1024 square, texel centres)
//   stretch   area-weighted mean and 95th percentile of each triangle's
//             stretch (1 is none; the larger singular value over the smaller)
//   spread    area-weighted standard deviation of log2 texel density, in
//             octaves: 0 is one texel size everywhere
//   seams     total length of the 3D edges the unwrap cut, in multiples of
//             the square root of the surface area
//
// An OBJ that carries its own UVs is also measured as it came, at full
// resolution: a hand-made layout to compare against.
//
// With --decimate, each mesh is instead re-voxelized finely (--high-res,
// 256 across) and decimated to each budget given, as the export will be;
// those rows have res 0.
//
//   dcc_uv_unwrap_bench [--res N ... | --decimate N ... [--high-res N]]
//                       [--csv FILE] [mesh.obj ...]

#include "bench_corpus.hpp"
#include "dcc/mesh_decimate.hpp"
#include "dcc/obj_io.hpp"
#include "dcc/sculpt_shapes.hpp"
#include "dcc/texture_paint.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using bench_corpus::extract;
using bench_corpus::load;
using bench_corpus::Shape;
using dcc::Vec3;

struct Result {
    std::string mesh, method;
    int res{};
    std::size_t triangles{}, islands{};
    double fill{}, overlap{}, stretch_mean{}, stretch_p95{}, spread{}, seams{},
        ms{};
    // Triangles stretched over 4x: how many, their share of the surface,
    // and how many of them have an edge under 1% of the median edge.
    std::size_t outliers{}, outlier_slivers{};
    double outlier_area{};
};

// --- measuring
// ---------------------------------------------------------------

// Fill, and the share of covered texels two charts both cover (overlap): an
// unwrap that packs correctly has none.
std::map<std::pair<std::int32_t, std::int32_t>, int> *clashes = nullptr;
std::pair<double, double>
coverage_of(std::span<const dcc::SeamVertex> vertices,
            std::span<const std::uint32_t> indices,
            std::span<const std::uint32_t> charts, int side = 1024) {
    constexpr std::int32_t kNone = -1, kMany = -2;
    const auto cells = static_cast<std::size_t>(side);
    const auto texels = static_cast<float>(side);
    std::vector<std::int32_t> covered(cells * cells, kNone);
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const auto &a = vertices[indices[t]], &b = vertices[indices[t + 1]],
                   &c = vertices[indices[t + 2]];
        const float ax = a.u * texels, ay = a.v * texels, bx = b.u * texels,
                    by = b.v * texels, cx = c.u * texels, cy = c.v * texels;
        const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (!(std::abs(area) > 0.F) || !std::isfinite(area))
            continue;
        const int x0 = std::clamp(
            static_cast<int>(std::floor(std::min({ax, bx, cx}))), 0, side - 1);
        const int x1 = std::clamp(
            static_cast<int>(std::ceil(std::max({ax, bx, cx}))), 0, side - 1);
        const int y0 = std::clamp(
            static_cast<int>(std::floor(std::min({ay, by, cy}))), 0, side - 1);
        const int y1 = std::clamp(
            static_cast<int>(std::ceil(std::max({ay, by, cy}))), 0, side - 1);
        const float sign = area > 0.F ? 1.F : -1.F;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5F,
                            py = static_cast<float>(y) + 0.5F;
                const float w0 = ((bx - px) * (cy - py) -
                                  (by - py) * (cx - px)),
                            w1 = ((cx - px) * (ay - py) -
                                  (cy - py) * (ax - px)),
                            w2 = ((ax - px) * (by - py) -
                                  (ay - py) * (bx - px));
                if (w0 * sign > 0.F && w1 * sign > 0.F && w2 * sign > 0.F) {
                    auto &cell = covered[static_cast<std::size_t>(y) * cells +
                                         static_cast<std::size_t>(x)];
                    const auto chart =
                        charts.empty()
                            ? 0
                            : static_cast<std::int32_t>(charts[t / 3]);
                    if (cell >= 0 && cell != chart && clashes != nullptr)
                        ++(*clashes)[{std::min(cell, chart),
                                      std::max(cell, chart)}];
                    cell = cell == kNone || cell == chart ? chart : kMany;
                }
            }
    }
    const auto used = std::count_if(covered.begin(), covered.end(),
                                    [](std::int32_t c) { return c != kNone; });
    const auto clash = std::count(covered.begin(), covered.end(), kMany);
    return {static_cast<double>(used) / static_cast<double>(covered.size()),
            used > 0 ? static_cast<double>(clash) / static_cast<double>(used)
                     : 0.0};
}

// Weighted percentile over (value, weight) pairs.
double percentile(std::vector<std::pair<double, double>> v, double q) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    double total = 0;
    for (const auto &[x, w] : v)
        total += w;
    double run = 0;
    for (const auto &[x, w] : v) {
        run += w;
        if (run >= q * total)
            return x;
    }
    return v.back().first;
}

// Edges of the input surface the unwrap cut: two triangles share them in 3D
// (by `weld`, an id per input corner) but not in the atlas.
double seam_length(std::span<const dcc::SeamVertex> vertices,
                   std::span<const std::uint32_t> indices,
                   std::span<const std::uint32_t> weld, double area) {
    // 3D edge -> the atlas corner pairs that use it.
    std::map<std::pair<std::uint32_t, std::uint32_t>,
             std::vector<std::pair<std::uint32_t, std::uint32_t>>>
        uses;
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
        for (std::size_t e = 0; e < 3; ++e) {
            const auto a = indices[t + e], b = indices[t + (e + 1) % 3];
            auto key = std::pair{weld[a], weld[b]};
            auto corners = std::pair{a, b};
            if (key.first > key.second) {
                std::swap(key.first, key.second);
                std::swap(corners.first, corners.second);
            }
            uses[key].push_back(corners);
        }
    double length = 0;
    for (const auto &[key, list] : uses) {
        if (list.size() < 2)
            continue; // an open boundary, not a cut
        const auto same = [&](std::uint32_t i, std::uint32_t j) {
            return vertices[i].u == vertices[j].u &&
                   vertices[i].v == vertices[j].v;
        };
        const bool cut = !(same(list[0].first, list[1].first) &&
                           same(list[0].second, list[1].second));
        if (cut) {
            const auto &p = vertices[list[0].first].position,
                       &q = vertices[list[0].second].position;
            length += std::hypot(p.x - q.x, p.y - q.y, p.z - q.z);
        }
    }
    return area > 0 ? length / std::sqrt(area) : 0;
}

Result measure(std::span<const dcc::SeamVertex> vertices,
               std::span<const std::uint32_t> indices,
               std::span<const std::uint32_t> weld, std::size_t islands,
               std::span<const std::uint32_t> charts) {
    Result r;
    r.triangles = indices.size() / 3;
    r.islands = islands;
    std::tie(r.fill, r.overlap) = coverage_of(vertices, indices, charts);
    const auto tris = dcc::measure_uv_triangles(vertices, indices);
    {
        std::vector<float> edges;
        const auto edge = [&](std::size_t t, std::size_t e) {
            const auto &p = vertices[indices[t * 3 + e]].position;
            const auto &q = vertices[indices[t * 3 + (e + 1) % 3]].position;
            return std::hypot(p.x - q.x, p.y - q.y, p.z - q.z);
        };
        for (std::size_t t = 0; t < tris.size(); ++t)
            for (std::size_t e = 0; e < 3; ++e)
                edges.push_back(edge(t, e));
        auto mid =
            edges.begin() + static_cast<std::ptrdiff_t>(edges.size() / 2);
        std::nth_element(edges.begin(), mid, edges.end());
        const float median = edges.empty() ? 0.F : *mid;
        double total = 0;
        for (const auto &t : tris)
            if (t.valid())
                total += t.surface_area;
        for (std::size_t t = 0; t < tris.size(); ++t) {
            if (!tris[t].valid() || tris[t].stretch <= 4)
                continue;
            ++r.outliers;
            if (r.outliers <= 8) {
                const auto &a = vertices[indices[t * 3]],
                           &b = vertices[indices[t * 3 + 1]],
                           &c = vertices[indices[t * 3 + 2]];
                std::fprintf(
                    stderr,
                    "      tri %zu chart %u: stretch %.1f, edges %.3f %.3f "
                    "%.3f of median, uv (%.4f,%.4f) (%.4f,%.4f) (%.4f,%.4f)\n",
                    t, charts.empty() ? 0U : charts[t], tris[t].stretch,
                    edge(t, 0) / median, edge(t, 1) / median,
                    edge(t, 2) / median, a.u, a.v, b.u, b.v, c.u, c.v);
            }
            r.outlier_area += total > 0 ? tris[t].surface_area / total : 0;
            if (std::min({edge(t, 0), edge(t, 1), edge(t, 2)}) <
                median * 0.01F)
                ++r.outlier_slivers;
        }
    }
    std::vector<std::pair<double, double>> stretch;
    std::vector<std::pair<double, double>> density;
    double area = 0, weighted = 0;
    for (const auto &t : tris) {
        if (!t.valid())
            continue;
        stretch.emplace_back(t.stretch, t.surface_area);
        density.emplace_back(std::log2(t.density()), t.surface_area);
        area += t.surface_area;
        weighted += t.stretch * t.surface_area;
    }
    r.stretch_mean = area > 0 ? weighted / area : 0;
    r.stretch_p95 = percentile(stretch, 0.95);
    double mean = 0;
    for (const auto &[d, w] : density)
        mean += d * w;
    mean = area > 0 ? mean / area : 0;
    double var = 0;
    for (const auto &[d, w] : density)
        var += (d - mean) * (d - mean) * w;
    r.spread = area > 0 ? std::sqrt(var / area) : 0;
    r.seams = seam_length(vertices, indices, weld, area);
    return r;
}

std::vector<dcc::SeamVertex> seam_vertices(const dcc::Mesh &mesh) {
    std::vector<dcc::SeamVertex> out;
    out.reserve(mesh.vertices.size());
    for (const auto &v : mesh.vertices)
        out.push_back({v.position, 0.F, 0.F});
    return out;
}

// One unwrap measured: Smart UV Project when `xatlas` is empty, else xatlas
// with those options.
void unwrap_and_measure(const std::string &name, int res,
                        const dcc::Mesh &mesh, const std::string &label,
                        const std::optional<dcc::XatlasOptions> &xatlas,
                        std::vector<Result> &results) {
    const auto input = seam_vertices(mesh);
    {
        const auto start = std::chrono::steady_clock::now();
        dcc::MergedUnwrapOptions::Stats stats;
        std::map<std::pair<std::int32_t, std::int32_t>, int> clash;
        clashes = &clash;
        const auto unwrap =
            label.starts_with("merged")
                ? dcc::unwrap_merged(
                      input, mesh.indices, {}, 2048, {},
                      dcc::MergedUnwrapOptions{
                          .seeds =
                              label == "merged_axis"
                                  ? dcc::MergedUnwrapOptions::Seeds::axis
                                  : dcc::MergedUnwrapOptions::Seeds::xatlas,
                          .solve_tolerance =
                              label == "merged_t8" ? 1e-8 : 1e-12,
                          .brute_force = label.starts_with("merged_b"),
                          .rotate = label == "merged_rot",
                          .pack_resolution = label == "merged_b512"    ? 512U
                                             : label == "merged_b1024" ? 1024U
                                                                       : 0U,
                          .skyline = label == "merged_skyline",
                          .stats = &stats})
            : xatlas ? dcc::unwrap_xatlas(input, mesh.indices, {}, 2048, {},
                                          *xatlas)
                     : dcc::unwrap_charts(input, mesh.indices);
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - start)
                              .count();
        auto r = measure(unwrap.vertices, unwrap.indices, unwrap.source,
                         unwrap.charts, unwrap.triangle_charts);
        r.mesh = name;
        r.method = label;
        clashes = nullptr;
        // The charts in a clash: their UV bounds and how many pieces they
        // fall into in UV (by shared output vertices).
        const auto chart_shape = [&](std::int32_t c) {
            std::map<std::uint32_t, std::uint32_t> up;
            const std::function<std::uint32_t(std::uint32_t)> find =
                [&](std::uint32_t v) {
                    auto it = up.try_emplace(v, v).first;
                    return it->second == v ? v
                                           : (it->second = find(it->second));
                };
            float lo_u = 1e9F, lo_v = 1e9F, hi_u = -1e9F, hi_v = -1e9F;
            std::size_t faces = 0;
            for (std::size_t t = 0; t < unwrap.triangle_charts.size(); ++t) {
                if (static_cast<std::int32_t>(unwrap.triangle_charts[t]) != c)
                    continue;
                ++faces;
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto v = unwrap.indices[t * 3 + k];
                    lo_u = std::min(lo_u, unwrap.vertices[v].u);
                    lo_v = std::min(lo_v, unwrap.vertices[v].v);
                    hi_u = std::max(hi_u, unwrap.vertices[v].u);
                    hi_v = std::max(hi_v, unwrap.vertices[v].v);
                    const auto a = find(v),
                               b = find(unwrap.indices[t * 3 + (k + 1) % 3]);
                    if (a != b)
                        up[std::max(a, b)] = std::min(a, b);
                }
            }
            std::set<std::uint32_t> roots;
            for (const auto &[v, parent] : up)
                roots.insert(find(v));
            std::fprintf(stderr,
                         "        chart %d: %zu faces, %zu UV pieces, u %.4f.."
                         "%.4f v %.4f..%.4f\n",
                         c, faces, roots.size(), lo_u, hi_u, lo_v, hi_v);
        };
        std::set<std::int32_t> shown;
        for (const auto &[pair, texels] : clash)
            for (const auto c : {pair.first, pair.second})
                if (shown.insert(c).second)
                    chart_shape(c);
        for (const auto &[pair, texels] : clash) {
            const auto describe = [&](std::int32_t c) {
                return c >= 0 && static_cast<std::size_t>(c) <
                                     stats.charts.size()
                           ? (stats.charts[static_cast<std::size_t>(c)].seed
                                  ? "seed"
                                  : "flattened")
                           : "?";
            };
            std::fprintf(stderr,
                         "      overlap: charts %d (%s) and %d (%s), %d "
                         "texels\n",
                         pair.first, describe(pair.first), pair.second,
                         describe(pair.second), texels);
        }
        std::fprintf(stderr,
                     "    stretch>4: %zu triangles (%zu slivers), %.4f%% of "
                     "the surface\n",
                     r.outliers, r.outlier_slivers, r.outlier_area * 100);
        if (label.starts_with("merged"))
            std::fprintf(stderr,
                         "    %zu charts in, %zu merges, %zu not disks, %zu "
                         "flattens of %zu triangles: xatlas %.0f ms, flatten "
                         "%.0f ms, pack %.0f ms\n",
                         stats.start_charts, stats.merges, stats.not_disks,
                         stats.flattens, stats.flattened_triangles,
                         stats.xatlas_ms, stats.flatten_ms, stats.pack_ms);
        if (label == "merged") {
            std::fprintf(
                stderr, "    rejected: %zu folds, %zu stretched, %zu uneven\n",
                stats.folds, stats.stretched, stats.uneven);
            std::fprintf(stderr,
                         "    %zu seam relaxations in %.0f ms; %zu of %zu "
                         "merged charts kept their whole solve\n",
                         stats.relaxes, stats.relax_ms, stats.polished,
                         stats.merges);

            for (std::size_t c = 0; c < stats.charts.size(); ++c)
                if (stats.charts[c].worst > 4)
                    std::fprintf(stderr,
                                 "      final chart %zu: %s, %zu faces, worst "
                                 "stretch %.1f\n",
                                 c,
                                 stats.charts[c].seed ? "seed" : "flattened",
                                 stats.charts[c].faces, stats.charts[c].worst);
        }
        r.res = res;
        r.ms = ms;
        results.push_back(r);
        std::fprintf(stderr, "  %s %d %s: %zu tris, %zu islands, %.0f ms\n",
                     name.c_str(), res, r.method.c_str(), r.triangles,
                     r.islands, ms);
    }
}

} // namespace

int main(int argc, char **argv) {
    std::vector<int> densities;
    std::vector<std::filesystem::path> files;
    std::filesystem::path csv;
    bool sweep = false;
    std::string only; // measure just the mesh of this name
    // --decimate N: instead of re-extracting at --res, re-voxelize at
    // --high-res (256) and decimate to N triangles, as the export will.
    std::vector<std::size_t> budgets;
    int high_res = 256;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--sweep")
            sweep = true;
        else if (arg == "--only" && i + 1 < argc)
            only = argv[++i];
        else if (arg == "--res" && i + 1 < argc)
            densities.push_back(std::stoi(argv[++i]));
        else if (arg == "--csv" && i + 1 < argc)
            csv = argv[++i];
        else if (arg == "--decimate" && i + 1 < argc)
            budgets.push_back(std::stoul(argv[++i]));
        else if (arg == "--high-res" && i + 1 < argc)
            high_res = std::stoi(argv[++i]);
        else
            files.emplace_back(arg);
    }
    if (!budgets.empty() && !densities.empty()) {
        std::cerr << "--decimate and --res are exclusive\n";
        return 2;
    }
    if (densities.empty() && budgets.empty())
        densities = sweep ? std::vector<int>{48} : std::vector<int>{48, 64};
    // What each mesh is unwrapped with: the two shipped methods, or with
    // --sweep, xatlas across chart and packing options.
    std::vector<std::pair<std::string, std::optional<dcc::XatlasOptions>>>
        configs{{"smart", std::nullopt},
                {"xatlas", dcc::XatlasOptions{}},
                {"merged", dcc::XatlasOptions{}},
                {"merged_skyline", dcc::XatlasOptions{}}};
    // Axis seeds merge worse on dense organic meshes but are far quicker;
    // on decimated ones they are worth another look.
    if (!budgets.empty())
        configs.emplace_back("merged_axis", dcc::XatlasOptions{});
    if (sweep) {
        configs = {{"xatlas", dcc::XatlasOptions{}}};
        for (const float cost : {4.F, 8.F, 16.F, 32.F})
            for (const float normal : {2.F, 1.F}) {
                dcc::XatlasOptions o;
                o.max_cost = cost;
                o.normal_deviation_weight = normal;
                char label[48];
                std::snprintf(label, sizeof label, "cost%g_n%g", cost, normal);
                configs.emplace_back(label, o);
            }
        for (const bool rotate : {false, true})
            for (const bool brute : {false, true}) {
                if (!rotate && !brute)
                    continue;
                dcc::XatlasOptions o;
                o.rotate = rotate;
                o.brute_force = brute;
                configs.emplace_back(std::string("pack") +
                                         (rotate ? "_rot" : "") +
                                         (brute ? "_brute" : ""),
                                     o);
            }
    }

    std::vector<Shape> shapes = bench_corpus::built();
    std::vector<Result> results;
    for (const auto &file : files) {
        dcc::PreviewScene scene;
        auto shape = load(file, &scene);
        if (!shape)
            continue;
        // As it came, where it came with UVs: a hand-made layout.
        bool has_uvs = false;
        for (const auto &v : scene.vertices)
            has_uvs = has_uvs || v.u != 0.F || v.v != 0.F;
        if (has_uvs) {
            std::vector<dcc::SeamVertex> vertices;
            vertices.reserve(scene.vertices.size());
            for (const auto &v : scene.vertices)
                vertices.push_back({v.position, v.u, v.v});
            // Weld corners by position: the OBJ split them at its seams.
            std::map<std::tuple<float, float, float>, std::uint32_t> ids;
            std::vector<std::uint32_t> weld;
            weld.reserve(vertices.size());
            for (const auto &v : vertices)
                weld.push_back(
                    ids.try_emplace({v.position.x, v.position.y, v.position.z},
                                    static_cast<std::uint32_t>(ids.size()))
                        .first->second);
            const auto layout =
                dcc::build_uv_island_layout(vertices, scene.indices);
            auto r = measure(vertices, scene.indices, weld, layout.islands,
                             layout.triangle_islands);
            r.mesh = shape->name;
            r.method = "as made";
            results.push_back(r);
            std::fprintf(stderr, "  %s as made: %zu tris, %zu islands\n",
                         r.mesh.c_str(), r.triangles, r.islands);
        }
        shapes.push_back(std::move(*shape));
    }

    for (const auto &shape : shapes) {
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
        if (!budgets.empty()) {
            const auto high =
                extract(dcc::SparseVoxelVolume::voxelize(
                            shape.mesh, extent / static_cast<float>(high_res)),
                        shape.name);
            for (const auto budget : budgets) {
                dcc::DecimateOptions options;
                options.target_triangles = budget;
                const auto mesh = dcc::decimate_mesh(high, options);
                std::fprintf(stderr, "  %s: %zu -> %zu triangles\n",
                             shape.name.c_str(), high.indices.size() / 3,
                             mesh.indices.size() / 3);
                // res 0 marks a decimated mesh in the table and the CSV.
                for (const auto &[label, opts] : configs)
                    unwrap_and_measure(shape.name, 0, mesh, label, opts,
                                       results);
            }
        }
        for (const int res : densities) {
            const auto volume = dcc::SparseVoxelVolume::voxelize(
                shape.mesh, extent / static_cast<float>(res));
            const auto mesh = extract(volume, shape.name);
            for (const auto &[label, options] : configs)
                unwrap_and_measure(shape.name, res, mesh, label, options,
                                   results);
        }
    }

    std::printf("%-34s %-18s %4s %7s %7s %6s %7s %8s %8s %7s %6s %9s\n",
                "mesh", "method", "res", "tris", "islands", "fill", "overlap",
                "stretch", "p95", "spread", "seams", "ms");
    for (const auto &r : results)
        std::printf("%-34s %-18s %4d %7zu %7zu %5.1f%% %6.2f%% %8.3f %8.3f "
                    "%7.3f %6.1f %9.0f\n",
                    r.mesh.c_str(), r.method.c_str(), r.res, r.triangles,
                    r.islands, r.fill * 100, r.overlap * 100, r.stretch_mean,
                    r.stretch_p95, r.spread, r.seams, r.ms);
    if (!csv.empty()) {
        std::ofstream out(csv);
        out << "mesh,method,res,triangles,islands,fill,overlap,stretch_mean,"
               "stretch_p95,density_spread_octaves,seam_length,ms\n";
        for (const auto &r : results)
            out << r.mesh << ',' << r.method << ',' << r.res << ','
                << r.triangles << ',' << r.islands << ',' << r.fill << ','
                << r.overlap << ',' << r.stretch_mean << ',' << r.stretch_p95
                << ',' << r.spread << ',' << r.seams << ',' << r.ms << '\n';
    }
    return 0;
}
