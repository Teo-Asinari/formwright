// Sculpt performance at sculpture scale. Not a ctest: it prints timings.
//   dcc_sculpt_bench [radius-in-voxels ...]
#include "dcc/primitives.hpp"
#include "dcc/sculpt_session.hpp"
#include "dcc/voxel_sculpt.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}
double median(std::vector<double> v) {
    if (v.empty())
        return 0.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
double worst(const std::vector<double> &v) {
    return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end());
}

// A solid sphere written as the signed-distance band the brushes maintain.
dcc::SparseVoxelVolume sphere(float voxel, int radius) {
    dcc::SparseVoxelVolume volume(voxel);
    const int reach = radius + static_cast<int>(dcc::kSculptBand) + 1;
    for (int z = -reach; z <= reach; ++z)
        for (int y = -reach; y <= reach; ++y)
            for (int x = -reach; x <= reach; ++x) {
                const float d =
                    static_cast<float>(radius) -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                const float density = dcc::sculpt_density_of(d);
                if (density > 0.0F)
                    volume.set_density({x, y, z}, density);
            }
    return volume;
}

std::size_t chunk_bytes(const dcc::SurfaceChunk &c) {
    return c.vertices.size() * sizeof(dcc::Vertex) +
           c.indices.size() * sizeof(std::uint32_t);
}

// What a stroke costs in the app: SculptSession::dab, which also folds each
// dab into the stroke's undo record, then the chunk refresh. Pointer events
// a third of a radius apart along an arc, as a steady drag makes them.
void session_bench(int sphere_radius, const char *only, int only_size) {
    const float voxel = 0.01F;
    struct Case {
        const char *name;
        dcc::SculptBrushMode mode;
        bool mirror;
    };
    const Case cases[]{
        {"add", dcc::SculptBrushMode::add, false},
        {"add mirrored", dcc::SculptBrushMode::add, true},
        {"clay", dcc::SculptBrushMode::clay_add, false},
        {"clay strips", dcc::SculptBrushMode::clay_strips, false},
        {"smooth", dcc::SculptBrushMode::smooth, false},
        {"inflate", dcc::SculptBrushMode::inflate, false}};
    std::printf("\n== session strokes on a sphere %d voxels across\n",
                sphere_radius * 2);
    for (const int brush_voxels : {16, 32, 48})
        for (const auto &c : cases) {
            if ((only != nullptr && std::strcmp(only, c.name) != 0) ||
                (only_size != 0 && only_size != brush_voxels))
                continue;
            dcc::SculptSession session(sphere(voxel, sphere_radius));
            (void)session.take_chunk_changes();
            dcc::SculptBrush brush;
            brush.mode = c.mode;
            brush.radius = static_cast<float>(brush_voxels) * voxel;
            brush.symmetry_x = c.mirror;
            std::vector<double> event_ms, refresh_ms;
            dcc::detail::sculpt_phase_times() = {};
            const auto start = Clock::now();
            session.begin();
            const int events = 40;
            const float r = static_cast<float>(sphere_radius) * voxel;
            for (int i = 0; i < events; ++i) {
                const float angle =
                    0.3F + static_cast<float>(i) * brush.radius / 3.0F / r;
                const dcc::Vec3 p{r * std::cos(angle), r * std::sin(angle),
                                  0.1F * r};
                const auto t = Clock::now();
                (void)session.dab(p, brush, 1.0F);
                const auto mid = Clock::now();
                (void)session.take_chunk_changes();
                refresh_ms.push_back(ms_since(mid));
                event_ms.push_back(ms_since(t));
            }
            const auto t = Clock::now();
            session.finish();
            const double finish_ms = ms_since(t);
            std::printf(
                "   brush %2d vox %-12s: event %6.2f ms (worst %6.2f), "
                "of it refresh %5.2f | finish %5.2f ms | stroke %7.1f "
                "ms\n",
                brush_voxels, c.name, median(event_ms), worst(event_ms),
                median(refresh_ms), finish_ms, ms_since(start));
            const auto &spent = dcc::detail::sculpt_phase_times();
            const double n = 40.0;
            std::printf(
                "        per event: stroke %5.2f (dabs %4.2f: dist "
                "%5.2f) mask %5.2f clay %5.2f merge %5.2f note %5.2f "
                "prologue %5.2f\n",
                spent.stroke_ms / n, static_cast<double>(spent.dabs) / n,
                spent.distance_ms / n, spent.mask_ms / n, spent.clay_ms / n,
                spent.merge_ms / n, spent.note_ms / n, spent.prologue_ms / n);
        }
}
// Where a dab's time goes, by phase, for each brush and size: the per-dab
// mean of detail::sculpt_phase_times over a walk round a sphere 250 voxels
// across, at the default strength, dabs a fifth of a radius apart as a
// stroke's spacing makes them.
void phase_bench(const char *only, int only_size) {
    const float voxel = 0.01F;
    const int sphere_radius = 125;
    struct Case {
        const char *name;
        dcc::SculptBrushMode mode;
    };
    const Case cases[]{{"add", dcc::SculptBrushMode::add},
                       {"inflate", dcc::SculptBrushMode::inflate},
                       {"clay", dcc::SculptBrushMode::clay_add},
                       {"clay strips", dcc::SculptBrushMode::clay_strips},
                       {"flatten", dcc::SculptBrushMode::flatten},
                       {"smooth", dcc::SculptBrushMode::smooth}};
    std::printf("phase ms per dab (sphere %d across)   %-6s %-6s %-6s %-6s "
                "%-6s %-6s | %-6s | Mcube  kwrites\n",
                sphere_radius * 2, "gather", "dist", "blur", "plane", "decide",
                "write", "total");
    for (const int brush_voxels : {16, 32, 48, 64})
        for (const auto &c : cases) {
            if ((only != nullptr && std::strcmp(only, c.name) != 0) ||
                (only_size != 0 && only_size != brush_voxels))
                continue;
            for (const int variant : {0, 1}) {
                // 0 the original path, 1 constant tiles.
                dcc::detail::set_sculpt_constant_tiles(variant >= 1);
                auto volume = sphere(voxel, sphere_radius);
                dcc::SculptBrush brush;
                brush.mode = c.mode;
                brush.radius = static_cast<float>(brush_voxels) * voxel;
                const float r = static_cast<float>(sphere_radius) * voxel;
                const auto at = [&](int i) {
                    const float angle = 0.3F + static_cast<float>(i) *
                                                   brush.radius *
                                                   brush.spacing / r;
                    return dcc::SculptSample{
                        {r * std::cos(angle), r * std::sin(angle), 0.1F * r},
                        1.0F};
                };
                // Two warm-up dabs, then the measured ones.
                for (int i = 0; i < 2; ++i) {
                    const auto s = at(i);
                    (void)dcc::apply_sculpt_stroke(
                        volume, std::span{&s, std::size_t{1}}, brush);
                }
                auto &t = dcc::detail::sculpt_phase_times();
                t = {};
                const int dabs = 30;
                const auto start = Clock::now();
                for (int i = 2; i < dabs + 2; ++i) {
                    const auto s = at(i);
                    (void)dcc::apply_sculpt_stroke(
                        volume, std::span{&s, std::size_t{1}}, brush);
                }
                const double total = ms_since(start);
                const double n = static_cast<double>(t.dabs);
                std::printf(
                    "   %2d vox %-12s               %6.2f %6.2f %6.2f %6.2f "
                    "%6.2f %6.2f | %6.2f | %5.2f %7.1f\n",
                    brush_voxels, c.name, t.gather_ms / n, t.distance_ms / n,
                    t.blur_ms / n, t.plane_ms / n, t.decide_ms / n,
                    t.write_ms / n, total / n,
                    static_cast<double>(t.cube_cells) / n / 1e6,
                    static_cast<double>(t.writes) / n / 1e3);
                std::printf(
                    "        dist = seed %5.2f  frontier %5.2f  grow %5.2f  "
                    "settle %5.2f  sweeps %5.2f | region %6.1f k cells\n",
                    t.seed_ms / n, t.frontier_ms / n, t.grow_ms / n,
                    t.settle_ms / n, t.sweep_ms / n,
                    static_cast<double>(t.region_cells) / n / 1e3);
                // Every sample's bits, in coordinate order: equal sums mean
                // the two paths left the same field.
                std::uint64_t sum = 1469598103934665603ULL;
                for (const auto &[cell, value] : volume.cells()) {
                    std::uint32_t bits = 0;
                    std::memcpy(&bits, &value, sizeof bits);
                    for (const auto part :
                         {static_cast<std::uint32_t>(cell.x),
                          static_cast<std::uint32_t>(cell.y),
                          static_cast<std::uint32_t>(cell.z), bits})
                        sum = (sum ^ part) * 1099511628211ULL;
                }
                std::printf("        variant %d, field %016llx\n", variant,
                            static_cast<unsigned long long>(sum));
            }
        }
}
} // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "handoff") == 0) {
        // The thread pool's fixed cost: one parallel_for over a trivial body.
        std::vector<double> ms;
        std::atomic<int> sink{0};
        for (int i = 0; i < 2000; ++i) {
            const auto t = Clock::now();
            dcc::detail::parallel_for(64, 1,
                                      [&](std::size_t b, std::size_t e) {
                                          sink += static_cast<int>(e - b);
                                      });
            ms.push_back(ms_since(t));
        }
        std::printf("parallel_for hand-off: median %.1f us, worst %.1f us\n",
                    median(ms) * 1e3, worst(ms) * 1e3);
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "phases") == 0) {
        // dcc_sculpt_bench phases [brush name [voxels [threads]]]
        if (argc > 4)
            dcc::set_sculpt_threads(static_cast<unsigned>(std::atoi(argv[4])));
        phase_bench(argc > 2 ? argv[2] : nullptr,
                    argc > 3 ? std::atoi(argv[3]) : 0);
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "session") == 0) {
        // dcc_sculpt_bench session [sphere radius [brush name [voxels]]]
        session_bench(argc > 2 ? std::atoi(argv[2]) : 125,
                      argc > 3 ? argv[3] : nullptr,
                      argc > 4 ? std::atoi(argv[4]) : 0);
        return 0;
    }
    // Solid voxelization of a dense mesh, as entering sculpt mode does it.
    {
        auto params = dcc::primitive_defaults(dcc::PrimitiveKind::ico_sphere);
        params.subdivisions = 6;
        const auto ico =
            dcc::build_primitive(dcc::PrimitiveKind::ico_sphere, params);
        dcc::Mesh mesh{dcc::MeshId{1}, "ico"};
        for (const auto &v : ico.vertices)
            mesh.vertices.push_back({v.position, v.normal});
        mesh.indices = ico.indices;
        for (const int across : {160, 320}) {
            const auto t = Clock::now();
            const auto volume = dcc::SparseVoxelVolume::voxelize(
                mesh, 1.0F / static_cast<float>(across));
            std::printf("voxelize %zu triangles at %d voxels across: %.0f ms, "
                        "%zu bricks\n",
                        mesh.indices.size() / 3, across, ms_since(t),
                        volume.active_brick_count());
        }
    }
    std::vector<int> radii;
    for (int i = 1; i < argc; ++i)
        radii.push_back(std::atoi(argv[i]));
    if (radii.empty())
        radii = {50, 125, 200};
    const float voxel = 0.01F;
    for (const int radius : radii) {
        auto t = Clock::now();
        auto volume = sphere(voxel, radius);
        const double build_ms = ms_since(t);
        t = Clock::now();
        const auto first = volume.take_chunk_changes();
        const double rebuild_ms = ms_since(t);
        std::size_t tris = 0, bytes = 0;
        for (const auto key : first.keys) {
            const auto *c = volume.chunk(key);
            tris += c->indices.size() / 3;
            bytes += chunk_bytes(*c);
        }
        std::printf("\n== sphere %d voxels across: %zu chunks, %zu tris, %.1f "
                    "MB of vertex+index data\n",
                    radius * 2, first.keys.size(), tris,
                    static_cast<double>(bytes) / 1e6);
        std::printf("   volume fill %.0f ms, first full extraction %.0f ms\n",
                    build_ms, rebuild_ms);
        t = Clock::now();
        const auto welded = volume.remesh(dcc::MeshId{1});
        std::printf("   welded whole-mesh assembly (old per-dab path) %.1f "
                    "ms, %zu verts\n",
                    ms_since(t), welded.vertices.size());

        for (const int brush_voxels : {4, 8, 16, 32, 48, 64}) {
            dcc::SculptBrush brush;
            brush.mode = dcc::SculptBrushMode::add;
            brush.radius = static_cast<float>(brush_voxels) * voxel;
            brush.strength = 0.1F;
            std::vector<double> dab_ms, chunk_ms, assemble_ms;
            std::vector<double> dab_kb;
            std::size_t dirty_chunks = 0;
            const int dabs = 24;
            for (int i = 0; i < dabs; ++i) {
                // Walk around the equator, one brush radius apart.
                const float angle = static_cast<float>(i) *
                                    static_cast<float>(brush_voxels) /
                                    static_cast<float>(radius);
                const float r = static_cast<float>(radius) * voxel;
                const dcc::SculptSample s{
                    {r * std::cos(angle), r * std::sin(angle), 0.1F * r},
                    1.0F};
                t = Clock::now();
                (void)dcc::apply_sculpt_stroke(
                    volume, std::span{&s, std::size_t{1}}, brush);
                dab_ms.push_back(ms_since(t));
                t = Clock::now();
                const auto changes = volume.take_chunk_changes();
                chunk_ms.push_back(ms_since(t));
                std::size_t uploaded = 0;
                for (const auto key : changes.keys)
                    if (const auto *c = volume.chunk(key))
                        uploaded += chunk_bytes(*c);
                dab_kb.push_back(static_cast<double>(uploaded) / 1e3);
                dirty_chunks += changes.keys.size();
                if (i % 6 == 0) {
                    t = Clock::now();
                    (void)volume.remesh(dcc::MeshId{1});
                    assemble_ms.push_back(ms_since(t));
                }
            }
            std::printf("   brush %2d vox: dab %6.2f ms (worst %6.2f) | chunk "
                        "refresh %5.2f ms (worst %5.2f), "
                        "%4.1f chunks, upload %6.1f KB | old path: +%6.1f ms "
                        "assembly, %6.1f MB upload\n",
                        brush_voxels, median(dab_ms), worst(dab_ms),
                        median(chunk_ms), worst(chunk_ms),
                        static_cast<double>(dirty_chunks) / dabs,
                        median(dab_kb), median(assemble_ms),
                        static_cast<double>(bytes) / 1e6);
        }
    }
}
