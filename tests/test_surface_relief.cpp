#include "dcc/surface_relief.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

using namespace dcc;
namespace {
void require(bool value,
             std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("surface relief test line " +
                                 std::to_string(at.line()));
}

// A flat floor at z = 0.5 under cells z = 0, x and y in -r..r.
std::vector<VoxelCoord> floor_cells(int r) {
    std::vector<VoxelCoord> out;
    for (int y = -r; y <= r; ++y)
        for (int x = -r; x <= r; ++x)
            out.push_back({x, y, 0});
    return out;
}
std::optional<ReliefPlane> floor_plane(VoxelCoord c) {
    return ReliefPlane{{(static_cast<float>(c.x) + .5F),
                        (static_cast<float>(c.y) + .5F), .5F},
                       {0, 0, 1}};
}
ReliefStamp disk(float radius, float depth,
                 ReliefStamp::Mode mode = ReliefStamp::Mode::raise,
                 float opacity = 1.F) {
    ReliefStamp s;
    s.mode = mode;
    s.depth = depth;
    s.opacity = opacity;
    s.profile = [radius](Vec3 p) -> std::optional<float> {
        if (std::abs(p.x) > 3.F || std::abs(p.y) > 3.F)
            return std::nullopt;
        return std::hypot(p.x, p.y) < radius ? 1.F : 0.F;
    };
    return s;
}
float angle(Vec3 a, Vec3 b) {
    return std::acos(std::clamp(a.x * b.x + a.y * b.y + a.z * b.z, -1.F, 1.F));
}

void raise_bends_and_undoes() {
    SurfaceRelief relief(1.F);
    const auto cells = floor_cells(4);
    const auto tx = relief.stamp(cells, floor_plane, disk(2.F, .1F));
    require(!tx.empty());
    require(!relief.empty());
    // Only cells the image reaches hold patches.
    require(relief.patch({4, 4, 0}) == nullptr);
    require(relief.patch({0, 0, 0}) != nullptr);
    // Inside the disk the full depth, outside untouched.
    require(std::abs(relief.height({0, 0, 0}, 2, 4, 4) - .1F) < 1e-3F);
    require(relief.height({-3, -3, 0}, 2, 2, 2) == 0.F);
    const Vec3 up{0, 0, 1};
    // Flat inside: the normal stands; on the rim it leans outward.
    require(angle(relief.bend({.2F, .3F, .5F}, up), up) < 1e-3F);
    const auto rim = relief.bend({2.F, .1F, .5F}, up);
    require(rim.x > .05F && angle(rim, up) > .05F);
    const auto west = relief.bend({-2.F, .1F, .5F}, up);
    require(west.x < -.05F);
    // A wall facing x reads its own projection, not the floor's.
    require(angle(relief.bend({2.F, .1F, .5F}, {1, 0, 0}), {1, 0, 0}) < 1e-2F);
    // Cells beyond any patch are untouched.
    require(relief.bend({30.F, 0, .5F}, up) == up);
    // Undo removes everything, redo puts it back byte for byte.
    const auto after = relief.encode();
    relief.undo(tx);
    require(relief.empty());
    relief.redo(tx);
    require(relief.encode() == after);
    require(SurfaceRelief::decode(after).encode() == after);
    bool threw = false;
    try {
        auto broken = after;
        broken.pop_back();
        (void)SurfaceRelief::decode(broken);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    require(threw);
}

void stamps_unite() {
    SurfaceRelief relief(1.F);
    const auto cells = floor_cells(4);
    (void)relief.stamp(cells, floor_plane, disk(2.F, .1F));
    const auto before = relief.encode();
    // A shallower raise and black image regions never lower anything.
    require(relief.stamp(cells, floor_plane, disk(2.F, .05F)).empty());
    require(relief.encode() == before);
    // Half opacity moves halfway toward a deeper target.
    (void)relief.stamp(cells, floor_plane,
                       disk(1.F, .2F, ReliefStamp::Mode::raise, .5F));
    require(std::abs(relief.height({0, 0, 0}, 2, 2, 2) - .15F) < 1e-3F);
    // Lowering carves down to its own depth, through raised relief too, but
    // never lifts what is already deeper.
    (void)relief.stamp(cells, floor_plane,
                       disk(3.F, .1F, ReliefStamp::Mode::lower));
    require(std::abs(relief.height({0, 0, 0}, 2, 2, 2) + .1F) < 1e-3F);
    require(std::abs(relief.height({2, 0, 0}, 2, 6, 4) + .1F) < 1e-3F);
    require(relief
                .stamp(cells, floor_plane,
                       disk(3.F, .05F, ReliefStamp::Mode::lower))
                .empty());
    ReliefStamp erase = disk(10.F, 0.F, ReliefStamp::Mode::erase);
    (void)relief.stamp(cells, floor_plane, erase);
    require(relief.height({0, 0, 0}, 2, 2, 2) == 0.F);
    require(relief.height({2, 0, 0}, 2, 6, 4) == 0.F);
    // No plane, no write.
    SurfaceRelief none(1.F);
    require(none.stamp(
                    cells,
                    [](VoxelCoord) { return std::optional<ReliefPlane>{}; },
                    disk(2.F, .1F))
                .empty());
}

void borders_follow_owners() {
    SurfaceRelief relief(1.F);
    // Paint the left cell only, then its neighbour: the neighbour's border
    // reads the left cell's edge as it stands, so slopes meet across.
    const std::vector<VoxelCoord> left{{0, 0, 0}};
    ReliefStamp ramp;
    ramp.depth = 1.F;
    ramp.profile = [](Vec3 p) -> std::optional<float> {
        return std::clamp(p.x * .25F + .5F, 0.F, 1.F);
    };
    (void)relief.stamp(left, floor_plane, ramp);
    const std::vector<VoxelCoord> right{{1, 0, 0}};
    (void)relief.stamp(right, floor_plane, ramp);
    const auto *a = relief.patch({0, 0, 0});
    const auto *b = relief.patch({1, 0, 0});
    require(a && b);
    // z projection: left's last core column (i = 9) is right's border
    // column i = 1, and right's first core column (i = 2) is left's
    // border column i = 10.
    for (int j = 2; j < 10; ++j) {
        require(relief.height({0, 0, 0}, 2, 9, j) ==
                relief.height({1, 0, 0}, 2, 1, j));
        require(relief.height({1, 0, 0}, 2, 2, j) ==
                relief.height({0, 0, 0}, 2, 10, j));
    }
    const Vec3 up{0, 0, 1};
    const auto l = relief.bend({.999F, .5F, .5F}, up);
    const auto r = relief.bend({1.001F, .5F, .5F}, up);
    require(angle(l, r) < 2e-3F);
    require(l.x < -.1F); // rising toward +x leans the normal back
}

void packed_matches() {
    SurfaceRelief one(1.F), two(.5F);
    (void)one.stamp(floor_cells(4), floor_plane, disk(2.F, .1F));
    (void)two.stamp(
        floor_cells(6),
        [](VoxelCoord c) {
            return std::optional<ReliefPlane>{
                ReliefPlane{{(static_cast<float>(c.x) + .5F) * .5F,
                             (static_cast<float>(c.y) + .5F) * .5F, .25F},
                            {0, 0, 1}}};
        },
        disk(1.5F, .05F));
    const SurfaceRelief *layers[]{&one, nullptr, &two};
    const ReliefSampler sampler(pack_reliefs(layers));
    require(!sampler.empty() && sampler.pack().table[0] == 3);
    const Vec3 n{.3F, -.2F, .93F};
    const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    const Vec3 unit{n.x / len, n.y / len, n.z / len};
    for (int k = 0; k < 200; ++k) {
        const Vec3 p{-3.F + .031F * static_cast<float>(k),
                     .7F - .013F * static_cast<float>(k), .5F};
        require(sampler.bend(1, p, unit) == one.bend(p, unit));
        const Vec3 h{p.x * .5F, p.y * .5F, .25F};
        require(sampler.bend(3, h, unit) == two.bend(h, unit));
        require(sampler.bend(2, p, unit) == unit);
        require(sampler.bend(0, p, unit) == unit);
        require(sampler.bend(4, p, unit) == unit);
    }
    require(!relief_glsl("t[i]", "w[i]").empty());
}

ReliefPaintStamp paint_disk(float radius, std::array<std::uint8_t, 3> color,
                            float opacity = 1.F) {
    ReliefPaintStamp s;
    s.opacity = opacity;
    s.sample = [radius, color](Vec3 p) -> std::optional<ReliefPaintSample> {
        if (std::hypot(p.x, p.y) >= radius)
            return std::nullopt;
        return ReliefPaintSample{color, 40, 200, 1.F};
    };
    return s;
}
bool near(int a, int b, int slack = 1) { return std::abs(a - b) <= slack; }

void paint_lays_over_and_undoes() {
    SurfaceRelief relief(1.F);
    const auto cells = floor_cells(4);
    const auto tx =
        relief.paint(cells, floor_plane, paint_disk(2.F, {255, 0, 0}));
    require(!tx.empty() && relief.painted());
    const auto in = relief.paint_texel({0, 0, 0}, 2, 4, 4);
    require(in.coverage == 255 && in.color[0] == 255 && in.color[1] == 0);
    require(in.roughness == 40 && in.metallic == 200);
    // Outside the disk nothing covers; far cells hold nothing at all.
    require(relief.paint_texel({-3, -3, 0}, 2, 4, 4).coverage == 0);
    require(relief.patch({4, 4, 0}) == nullptr);
    // Paint never moves the heights.
    require(relief.height({0, 0, 0}, 2, 4, 4) == 0.F);
    const Vec3 up{0, 0, 1};
    require(relief.bend({.2F, .3F, .5F}, up) == up);
    // Undo, redo and saving are exact.
    const auto after = relief.encode();
    relief.undo(tx);
    require(relief.empty());
    relief.redo(tx);
    require(relief.encode() == after);
    require(SurfaceRelief::decode(after).encode() == after);
    bool threw = false;
    try {
        auto broken = after;
        broken.pop_back();
        (void)SurfaceRelief::decode(broken);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    require(threw);
    // Raising relief over paint keeps the paint.
    (void)relief.stamp(cells, floor_plane, disk(1.F, .1F));
    require(relief.paint_texel({0, 0, 0}, 2, 4, 4) == in);
    // Erasing everywhere leaves no cell carrying paint.
    ReliefPaintStamp erase = paint_disk(10.F, {});
    erase.mode = ReliefPaintStamp::Mode::erase;
    require(!relief.paint(cells, floor_plane, erase).empty());
    require(!relief.painted());
    require(std::abs(relief.height({0, 0, 0}, 2, 4, 4) - .1F) < 1e-3F);
}

void paint_mixes_by_coverage() {
    SurfaceRelief relief(1.F);
    const auto cells = floor_cells(2);
    (void)relief.paint(cells, floor_plane, paint_disk(2.F, {255, 0, 0}, .5F));
    auto t = relief.paint_texel({0, 0, 0}, 2, 4, 4);
    // Fresh texels take the colour outright, covering by the opacity.
    require(near(t.coverage, 128) && t.color[0] == 255);
    (void)relief.paint(cells, floor_plane, paint_disk(2.F, {0, 0, 255}, .5F));
    t = relief.paint_texel({0, 0, 0}, 2, 4, 4);
    // Half over half: three quarters covered, a third of it red.
    require(near(t.coverage, 191) && near(t.color[0], 85, 2) &&
            near(t.color[2], 170, 2));
    // A channel not armed keeps what the texel holds.
    ReliefPaintStamp rough = paint_disk(2.F, {0, 255, 0});
    rough.color = false;
    rough.metallic = false;
    rough.sample = [](Vec3 p) -> std::optional<ReliefPaintSample> {
        if (std::hypot(p.x, p.y) >= 2.F)
            return std::nullopt;
        return ReliefPaintSample{{0, 255, 0}, 250, 0, 1.F};
    };
    (void)relief.paint(cells, floor_plane, rough);
    const auto r = relief.paint_texel({0, 0, 0}, 2, 4, 4);
    require(r.color == t.color && r.metallic == t.metallic);
    require(r.roughness == 250 && r.coverage == 255);
    // Where nothing covered yet, it takes the sample's (what is beneath).
    SurfaceRelief fresh(1.F);
    (void)fresh.paint(cells, floor_plane, rough);
    require(fresh.paint_texel({0, 0, 0}, 2, 4, 4).color[1] == 255);
    // Zero opacity or weight writes nothing.
    require(relief.paint(cells, floor_plane, paint_disk(2.F, {9, 9, 9}, 0.F))
                .empty());
}

void paint_borders_follow_owners() {
    SurfaceRelief relief(1.F);
    // The brush reaches only the left cell; the right is in the stamp's
    // cells but nothing paints it.
    const std::vector<VoxelCoord> both{{0, 0, 0}, {1, 0, 0}};
    ReliefPaintStamp ramp;
    ramp.sample = [](Vec3 p) -> std::optional<ReliefPaintSample> {
        if (p.x >= 1.F)
            return std::nullopt;
        const auto red = static_cast<std::uint8_t>(
            std::clamp(p.x * 100.F + 20.F, 0.F, 255.F));
        return ReliefPaintSample{{red, 0, 0}, 128, 0, 1.F};
    };
    (void)relief.paint(both, floor_plane, ramp);
    // The cell beside it, never painted, holds its edge as a border, so
    // filtering across the boundary fades instead of stepping.
    const auto *b = relief.patch({1, 0, 0});
    require(b && b->painted());
    for (int j = 2; j < 10; ++j) {
        require(relief.paint_texel({0, 0, 0}, 2, 9, j) ==
                relief.paint_texel({1, 0, 0}, 2, 1, j));
        require(relief.paint_texel({1, 0, 0}, 2, 2, j).coverage == 0);
        require(relief.paint_texel({0, 0, 0}, 2, 10, j).coverage == 0);
    }
    // Painting the neighbour too: each border reads the other's core.
    const std::vector<VoxelCoord> right{{1, 0, 0}};
    ReliefPaintStamp blue = paint_disk(10.F, {0, 0, 255});
    (void)relief.paint(right, floor_plane, blue);
    for (int j = 2; j < 10; ++j)
        require(relief.paint_texel({1, 0, 0}, 2, 2, j) ==
                relief.paint_texel({0, 0, 0}, 2, 10, j));
}

// A flat coat over relief paint moves it as it moves the voxels beneath:
// the detail -- how each texel differs from what is beneath -- survives.
void tint_keeps_detail() {
    SurfaceRelief relief(1.F);
    const auto cells = floor_cells(2);
    // Detail: a red ramp across x over voxels that are a flat mid grey.
    ReliefPaintStamp ramp;
    ramp.sample = [](Vec3 p) -> std::optional<ReliefPaintSample> {
        if (std::hypot(p.x, p.y) >= 2.F)
            return std::nullopt;
        const auto red = static_cast<std::uint8_t>(
            std::clamp(128.F + p.x * 40.F, 0.F, 255.F));
        return ReliefPaintSample{{red, 128, 128}, 100, 20, 1.F};
    };
    (void)relief.paint(cells, floor_plane, ramp);
    const auto left = relief.paint_texel({-1, 0, 0}, 2, 4, 4);
    const auto right = relief.paint_texel({1, 0, 0}, 2, 4, 4);
    require(left.color[0] < right.color[0]);
    // Tint toward blue over the grey, half strength.
    ReliefPaintStamp coat;
    coat.mode = ReliefPaintStamp::Mode::tint;
    coat.opacity = .5F;
    coat.roughness = false;
    coat.sample = [](Vec3 p) -> std::optional<ReliefPaintSample> {
        if (std::hypot(p.x, p.y) >= 2.F)
            return std::nullopt;
        ReliefPaintSample s{{0, 0, 255}, 250, 200, 1.F};
        s.base_color = {128, 128, 128};
        s.base_roughness = 128;
        s.base_metallic = 20;
        return s;
    };
    require(!relief.paint(cells, floor_plane, coat).empty());
    const auto l = relief.paint_texel({-1, 0, 0}, 2, 4, 4);
    const auto r = relief.paint_texel({1, 0, 0}, 2, 4, 4);
    // Every texel moved by the same half of (blue - grey): the ramp stays.
    require(near(l.color[0], left.color[0] - 64) &&
            near(r.color[0], right.color[0] - 64));
    require(near(r.color[0] - l.color[0], right.color[0] - left.color[0], 2));
    require(near(l.color[2], 128 + 64) && near(l.color[1], 128 - 64));
    // Metallic moves too; roughness, not armed, keeps the detail's.
    require(near(l.metallic, 20 + 90) && l.roughness == 100);
    // Coverage is the detail's, untouched.
    require(l.coverage == left.coverage);
    // Texels nothing covers are left to the voxels.
    SurfaceRelief bare(1.F);
    require(bare.paint(cells, floor_plane, coat).empty());
    require(!bare.painted());
}

void packed_paint_reads_back() {
    // Two layers, the second painted, so tiles and paint blocks share one
    // buffer at offsets the table and links carry.
    SurfaceRelief bare(1.F), painted(1.F);
    (void)bare.stamp(floor_cells(3), floor_plane, disk(2.F, .1F));
    (void)painted.stamp(floor_cells(3), floor_plane, disk(1.F, .05F));
    (void)painted.paint(floor_cells(3), floor_plane,
                        paint_disk(2.F, {255, 0, 0}));
    const SurfaceRelief *layers[]{&bare, &painted};
    const ReliefSampler sampler(pack_reliefs(layers));
    const Vec3 up{0, 0, 1};
    const Vec3 in{.3F, .2F, .5F};
    const auto red = sampler.paint(2, in, up);
    require(std::abs(red.coverage - 1.F) < 1e-3F);
    require(std::abs(red.color.x - 1.F) < 1e-3F && red.color.y < 1e-3F);
    require(std::abs(red.roughness - 40.F / 255.F) < 1e-3F);
    require(std::abs(red.metallic - 200.F / 255.F) < 1e-3F);
    // The CPU's own read is the packed one.
    const auto own = painted.paint_at(in, up);
    require(own.coverage == red.coverage && own.color.x == red.color.x);
    // No paint: outside the disk, in the bare layer, and beyond any cell.
    require(sampler.paint(2, {2.6F, .2F, .5F}, up).coverage < 0.05F);
    require(sampler.paint(1, in, up).coverage == 0.F);
    require(sampler.paint(2, {30.F, 0, .5F}, up).coverage == 0.F);
    // Slopes still read as before in both layers.
    for (int k = 0; k < 50; ++k) {
        const Vec3 p{-2.5F + .1F * static_cast<float>(k), .3F, .5F};
        require(sampler.bend(1, p, up) == bare.bend(p, up));
        require(sampler.bend(2, p, up) == painted.bend(p, up));
    }
    // At the disk's edge coverage falls off smoothly, and colour stays red
    // (straight colour, weighted by coverage, never darkened by the
    // uncovered side).
    float last = 1.F;
    for (int k = 0; k <= 20; ++k) {
        const Vec3 p{1.8F + .02F * static_cast<float>(k), 0.F, .5F};
        const auto read = sampler.paint(2, p, up);
        require(read.coverage <= last + 1e-4F);
        last = read.coverage;
        if (read.coverage > 0.01F)
            require(read.color.x > .99F);
    }
}

void reads_version_one() {
    SurfaceRelief relief(1.F);
    (void)relief.stamp(floor_cells(3), floor_plane, disk(2.F, .1F));
    const auto v2 = relief.encode();
    // Version 1 was version 2 without the paint byte after each patch.
    constexpr std::size_t kHeader = 28;
    constexpr std::size_t kPatch = 12 + sizeof(ReliefHeights);
    std::vector<std::uint8_t> v1(v2.begin(), v2.begin() + kHeader);
    v1[4] = 1;
    for (std::size_t at = kHeader; at < v2.size(); at += kPatch + 1) {
        require(v2[at + kPatch] == 0);
        v1.insert(v1.end(), v2.begin() + static_cast<std::ptrdiff_t>(at),
                  v2.begin() + static_cast<std::ptrdiff_t>(at + kPatch));
    }
    require(SurfaceRelief::decode(v1).encode() == v2);
}
// A pattern's relief is laid, not raised: heights move toward a signed
// target by the brush weight, so they can go below the surface, fade into
// it at a rim, and a second lay replaces the first rather than uniting.
void lay_sets_signed_heights() {
    SurfaceRelief relief(1.F);
    const auto cells = floor_cells(4);
    const auto lay = [](float target) {
        ReliefStamp s;
        s.mode = ReliefStamp::Mode::lay;
        s.depth = .1F;
        s.profile = [target](Vec3 p) -> std::optional<float> {
            if (std::abs(p.x) > 3.F || std::abs(p.y) > 3.F)
                return std::nullopt;
            return target;
        };
        // Full weight inside 2, half in the ring out to 3, none beyond.
        s.weight = [](Vec3 p) {
            const float r = std::hypot(p.x, p.y);
            return r < 2.F ? 1.F : (r < 3.F ? .5F : 0.F);
        };
        return s;
    };
    require(!relief.stamp(cells, floor_plane, lay(-.5F)).empty());
    require(std::abs(relief.height({0, 0, 0}, 2, 4, 4) + .05F) < 1e-3F);
    require(std::abs(relief.height({2, 0, 0}, 2, 6, 4) + .025F) < 1e-3F);
    require(relief.height({4, 4, 0}, 2, 4, 4) == 0.F);
    (void)relief.stamp(cells, floor_plane, lay(.5F));
    require(std::abs(relief.height({0, 0, 0}, 2, 4, 4) - .05F) < 1e-3F);
    // Half of the way from -0.025 toward +0.05.
    require(std::abs(relief.height({2, 0, 0}, 2, 6, 4) - .0125F) < 1e-3F);
}
} // namespace

int main() {
    try {
        raise_bends_and_undoes();
        stamps_unite();
        borders_follow_owners();
        packed_matches();
        paint_lays_over_and_undoes();
        paint_mixes_by_coverage();
        paint_borders_follow_owners();
        tint_keeps_detail();
        reads_version_one();
        packed_paint_reads_back();
        lay_sets_signed_heights();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Surface relief tests passed\n";
}
