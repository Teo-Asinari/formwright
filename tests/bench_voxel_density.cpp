// How voxel sculpting and painting scale with voxel density. Run by hand:
// dcc_voxel_density_bench [densities...]
//
// One sphere one unit across, at N voxels across (64 .. 384), and one brush
// 0.08 units in radius -- the same brush on the same object, as it is on
// screen. Each stroke is 24 pointer events a little over a quarter radius
// apart across the sphere's front. Per event it times what the viewport does
// on the CPU: the dab itself and then the work that follows it -- the
// changed chunks' surfaces re-extracted for sculpting, the changed chunks'
// vertex colours re-read for paint. GPU upload and drawing are not included.
// "enter" is voxelizing the mesh and extracting the whole surface, what
// entering voxel sculpt or applying a remesh costs.
#include "dcc/paint_pattern.hpp"
#include "dcc/sculpt_session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}
double median(std::vector<double> v) {
    if (v.empty())
        return 0.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
double p90(std::vector<double> v) {
    if (v.empty())
        return 0.0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, v.size() * 9 / 10)];
}

// A UV sphere of radius 0.5: what entering voxel sculpt voxelizes.
dcc::Mesh sphere_mesh() {
    dcc::Mesh mesh;
    mesh.name = "sphere";
    constexpr int kRings = 96, kSegments = 192;
    for (int r = 0; r <= kRings; ++r) {
        const float th = 3.14159265F * static_cast<float>(r) / kRings;
        for (int s = 0; s <= kSegments; ++s) {
            const float ph = 6.2831853F * static_cast<float>(s) / kSegments;
            const dcc::Vec3 n{std::sin(th) * std::cos(ph), std::cos(th),
                              std::sin(th) * std::sin(ph)};
            mesh.vertices.push_back({{n.x * 0.5F, n.y * 0.5F, n.z * 0.5F}, n});
        }
    }
    const auto at = [](int r, int s) {
        return static_cast<std::uint32_t>(r * (kSegments + 1) + s);
    };
    for (int r = 0; r < kRings; ++r)
        for (int s = 0; s < kSegments; ++s) {
            const auto a = at(r, s), b = at(r + 1, s), c = at(r + 1, s + 1),
                       d = at(r, s + 1);
            mesh.indices.insert(mesh.indices.end(), {a, b, c, a, c, d});
        }
    return mesh;
}

// The viewport's follow-up to a sculpt event: every changed chunk's surface.
std::size_t refresh_chunks(const dcc::SculptSession &session) {
    std::size_t vertices = 0;
    const auto changes = session.take_chunk_changes();
    for (const auto key : changes.keys)
        if (const auto *chunk = session.chunk(key))
            vertices += chunk->vertices.size();
    return vertices;
}
// ...and to a paint event: every recoloured chunk's vertices re-read.
std::size_t recolor_chunks(dcc::SculptSession &session) {
    std::size_t vertices = 0;
    unsigned sink = 0;
    for (const auto key : session.take_material_chunks())
        if (const auto *chunk = session.chunk(key))
            for (const auto &v : chunk->vertices) {
                sink += session.material_at(v.position).color[0];
                ++vertices;
            }
    if (sink == 0xFFFFFFFFU)
        std::puts("");
    return vertices;
}

std::vector<std::uint8_t> rings() {
    std::vector<std::uint8_t> out(256 * 256);
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
            const float u = (static_cast<float>(x) + .5F) / 128.F - 1.F;
            const float v = (static_cast<float>(y) + .5F) / 128.F - 1.F;
            const float r = std::hypot(u, v);
            out[static_cast<std::size_t>(y) * 256 +
                static_cast<std::size_t>(x)] =
                static_cast<std::uint8_t>(std::lround(
                    std::clamp(1.F - r, 0.F, 1.F) *
                    (.5F + .5F * std::cos(r * 6.F * 3.14159265F)) * 255.F));
        }
    return out;
}

dcc::MaterialGraph bricks() {
    dcc::MaterialGraph g;
    g.name = "Bricks";
    const auto h = g.add("tile", {{"columns", 4.F}, {"rows", 12.F}});
    g.output("base_color",
             g.add("gradient_map",
                   {{"stops", std::vector<float>{0.F, .3F, .3F, .3F, 1.F, .55F,
                                                 .22F, .12F}}},
                   {{"input", h}}));
    g.output("height", h);
    return g;
}
} // namespace

int main(int argc, char **argv) {
    std::vector<int> densities{64, 96, 128, 192, 256, 384};
    if (argc > 1) {
        densities.clear();
        for (int i = 1; i < argc; ++i)
            densities.push_back(std::atoi(argv[i]));
    }
    const auto mesh = sphere_mesh();
    constexpr float kRadius = 0.08F;
    constexpr int kEvents = 24;
    dcc::SculptBrush alpha_brush;
    alpha_brush.alpha = dcc::sculpt_alpha_from_luma(256, 256, rings());
    const auto pattern = std::make_shared<const dcc::PaintPattern>(
        dcc::PaintPattern::from_graph(bricks(), 512));
    dcc::VoxelPbr red;
    red.color = {200, 30, 40, 255};

    std::puts("density voxel_mm brush_vox enter_ms tris(k) mem_MB | "
              "event median / p90 ms: add  clay_strips  smooth  paint  "
              "relief  pattern");
    for (const int n : densities) {
        const float voxel = 1.F / static_cast<float>(n);
        const auto enter_start = Clock::now();
        auto volume = dcc::SparseVoxelVolume::voxelize(mesh, voxel);
        dcc::SculptSession probe(volume);
        std::size_t triangles = 0;
        for (const auto key : probe.chunk_keys())
            if (const auto *chunk = probe.chunk(key))
                triangles += chunk->indices.size() / 3;
        const double enter_ms = ms_since(enter_start);
        const double mem_mb =
            static_cast<double>(volume.memory_bytes()) / (1024.0 * 1024.0);

        // The front of the sphere, facing +z; events across it.
        const auto point = [&](int i) {
            const float a = (static_cast<float>(i) - kEvents / 2.F) * 0.3F *
                            kRadius / 0.5F;
            return dcc::Vec3{0.5F * std::sin(a), 0.F, 0.5F * std::cos(a)};
        };
        const auto sculpt = [&](dcc::SculptBrushMode mode) {
            dcc::SculptSession session(volume);
            (void)session.chunk_keys(); // as the viewport has, on entry
            (void)session.take_chunk_changes();
            dcc::SculptBrush brush;
            brush.mode = mode;
            brush.radius = kRadius;
            std::vector<double> times;
            session.begin();
            for (int i = 0; i < kEvents; ++i) {
                const auto start = Clock::now();
                (void)session.dab(point(i), brush, 1.F);
                (void)refresh_chunks(session);
                times.push_back(ms_since(start));
            }
            session.finish();
            return times;
        };
        const auto paint = [&](int kind) {
            dcc::SculptSession session(volume);
            (void)session.chunk_keys();
            (void)session.take_chunk_changes();
            (void)session.set_relief({}, {});
            if (kind == 1)
                session.set_relief_brush(dcc::SculptSession::ReliefBrush{
                    dcc::ReliefStamp::Mode::raise, 0.1F * kRadius});
            if (kind == 2) {
                session.set_paint_pattern(pattern, 0.25F);
                dcc::SculptSession::ReliefBrush b{
                    dcc::ReliefStamp::Mode::raise, 0.01F};
                b.pattern = true;
                session.set_relief_brush(b);
            }
            std::vector<double> times;
            session.begin();
            for (int i = 0; i < kEvents; ++i) {
                const auto start = Clock::now();
                (void)session.paint_to(point(i), kRadius, 0.F, red, 0.8F,
                                       &alpha_brush, dcc::Vec3{0, 0, 1},
                                       kind == 1 ? 0U : 0xFU, true, kind == 1,
                                       false);
                (void)recolor_chunks(session);
                times.push_back(ms_since(start));
            }
            session.finish();
            return times;
        };
        const auto add = sculpt(dcc::SculptBrushMode::add);
        const auto strips = sculpt(dcc::SculptBrushMode::clay_strips);
        const auto smooth = sculpt(dcc::SculptBrushMode::smooth);
        const auto colour = paint(0);
        const auto relief = paint(1);
        const auto pattern_times = paint(2);
        const auto cell = [](const std::vector<double> &t) {
            static char buffer[32];
            std::snprintf(buffer, sizeof buffer, "%6.1f/%-6.1f", median(t),
                          p90(t));
            return std::string(buffer);
        };
        std::printf("%7d %8.2f %9.1f %8.0f %7.0f %6.0f | %s %s %s %s %s %s\n",
                    n, voxel * 1000.F, kRadius / voxel, enter_ms,
                    static_cast<double>(triangles) / 1000.0, mem_mb,
                    cell(add).c_str(), cell(strips).c_str(),
                    cell(smooth).c_str(), cell(colour).c_str(),
                    cell(relief).c_str(), cell(pattern_times).c_str());
        std::fflush(stdout);
    }
}
