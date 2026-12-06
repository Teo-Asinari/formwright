#include "dcc/sculpt_tuning.hpp"
#include "dcc/surface_sculpt.hpp"
#include "dcc/voxel_sculpt.hpp"
#include "scratch_path.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

int main() {
    using namespace dcc;
    const auto require = [](bool condition,
                            std::source_location where =
                                std::source_location::current()) {
        if (!condition)
            throw std::runtime_error("voxel sculpt test failed at line " +
                                     std::to_string(where.line()));
    };
    // Remesh output is clean for UV unwrapping: no two vertices in one
    // place, no triangle without area, two triangles per edge -- even where
    // a sample sits exactly at the iso value (which stacked the vertices of
    // every cell around it) or two sheets meet across a voxel face.
    {
        const auto check_clean = [&](const Mesh &m) {
            require(!m.indices.empty());
            std::map<std::tuple<float, float, float>, int> places;
            for (const auto &vertex : m.vertices)
                ++places[{vertex.position.x, vertex.position.y,
                          vertex.position.z}];
            std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
            for (std::size_t t = 0; t < m.indices.size(); t += 3) {
                const auto &a = m.vertices[m.indices[t]].position;
                const auto &b = m.vertices[m.indices[t + 1]].position;
                const auto &c = m.vertices[m.indices[t + 2]].position;
                const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z},
                    w{c.x - a.x, c.y - a.y, c.z - a.z};
                const Vec3 n{u.y * w.z - u.z * w.y, u.z * w.x - u.x * w.z,
                             u.x * w.y - u.y * w.x};
                require(n.x * n.x + n.y * n.y + n.z * n.z > 0.F);
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto i = m.indices[t + k],
                               j = m.indices[t + (k + 1) % 3];
                    ++edges[{std::min(i, j), std::max(i, j)}];
                }
            }
            for (const auto &[edge, users] : edges)
                require(users == 2);
            return places;
        };
        // A lone sample exactly at the iso value.
        SparseVoxelVolume lone(0.1F);
        lone.set_density({0, 0, 0}, 0.5F);
        const auto lone_places = check_clean(lone.remesh(MeshId{1}));
        for (const auto &[place, count] : lone_places)
            require(count == 1);
        // Two inside samples on a face's diagonal: four triangles met at
        // the edge between the cells either side of that face.
        SparseVoxelVolume diagonal(0.1F);
        diagonal.set_density({0, 0, 0}, 1.F);
        diagonal.set_density({1, 1, 0}, 1.F);
        const auto mesh = diagonal.remesh(MeshId{2});
        (void)check_clean(mesh);
        // A blob with a sample on the iso value at its edge.
        SparseVoxelVolume blob(0.1F);
        for (int z = -2; z <= 2; ++z)
            for (int y = -2; y <= 2; ++y)
                for (int x = -2; x <= 2; ++x)
                    if (x * x + y * y + z * z <= 4)
                        blob.set_density({x, y, z}, 0.9F);
        blob.set_density({3, 0, 0}, 0.5F);
        for (const auto &[place, count] : check_clean(blob.remesh(MeshId{3})))
            require(count == 1);
    }
    // Bounds cache follows single writes, batched membership changes,
    // subtraction, and value copies independently.
    {
        SparseVoxelVolume v(0.1F);
        require(!v.cell_bounds());
        v.set_density({-9, 0, 0}, 1.F);
        require(v.cell_bounds()->first.x == -16);
        auto copy = v;
        const SparseVoxelVolume::CellWrite writes[]{{{16, 0, 0}, 1.F},
                                                    {{-9, 0, 0}, 0.F}};
        v.set_densities(writes);
        require(v.cell_bounds()->first.x == 16);
        require(v.cell_bounds()->second.x == 23);
        require(copy.cell_bounds()->first.x == -16);
        v.set_density({16, 0, 0}, 0.F);
        require(!v.cell_bounds());
        copy.boolean_subtract(copy);
        require(!copy.cell_bounds());
    }
    SparseVoxelVolume volume(0.25F);
    volume.set_density({0, 0, 0}, 1.0F);
    require(volume.active_voxel_count() == 1);
    auto surface = volume.extract_surface(MeshId{9});
    require(!surface.indices.empty());
    // Closed interpolated surface: each geometric edge has two incident
    // triangles.
    using Point = std::tuple<int, int, int>;
    std::map<std::pair<Point, Point>, int> edges;
    const auto quantize = [](Vec3 p) {
        return Point{static_cast<int>(std::lround(p.x * 100000)),
                     static_cast<int>(std::lround(p.y * 100000)),
                     static_cast<int>(std::lround(p.z * 100000))};
    };
    for (std::size_t i = 0; i < surface.indices.size(); i += 3) {
        for (std::size_t j = 0; j < 3; ++j) {
            const auto &vertex = surface.vertices[surface.indices[i + j]];
            require(std::isfinite(vertex.normal.x));
            const Vec3 offset{vertex.position.x - 0.125F,
                              vertex.position.y - 0.125F,
                              vertex.position.z - 0.125F};
            require(offset.x * vertex.normal.x + offset.y * vertex.normal.y +
                        offset.z * vertex.normal.z >
                    0.0F);
            auto a = quantize(vertex.position),
                 b = quantize(
                     surface.vertices[surface.indices[i + (j + 1) % 3]]
                         .position);
            if (b < a)
                std::swap(a, b);
            ++edges[{a, b}];
        }
    }
    for (const auto &[edge, count] : edges) {
        (void)edge;
        require(count == 2);
    }
    // Surface nets: each of the eight dual cells around the lone sample sees
    // three crossings, one per axis, each (1-iso) of a voxel from the sample
    // -- and its vertex is their mean, a third of that along every axis.
    const auto extent_at = [&](float iso) {
        float extent = 0.0F;
        for (const auto &v :
             volume.extract_surface(MeshId{9}, "iso", iso).vertices)
            extent = std::max(extent, std::abs(v.position.x - 0.125F));
        return extent;
    };
    require(surface.vertices.size() == 8 && surface.indices.size() == 36);
    require(std::abs(extent_at(0.5F) - 0.125F / 3.0F) < 0.00001F);
    require(std::abs(extent_at(0.75F) - 0.0625F / 3.0F) < 0.00001F);

    SparseVoxelVolume bricks;
    for (int z = -8; z < 0; ++z)
        for (int y = -8; y < 0; ++y)
            for (int x = -8; x < 0; ++x)
                bricks.set_density({x, y, z}, 0.7F);
    require(bricks.active_voxel_count() == 512 &&
            bricks.active_brick_count() == 1);
    bricks.set_density({-9, -1, -1}, 0.4F);
    require(bricks.active_brick_count() == 2 &&
            bricks.density({-9, -1, -1}) == 0.4F);
    bricks.set_density({-9, -1, -1}, 0.0F);
    require(bricks.active_brick_count() == 1);
    const auto snapshot = bricks.cells();
    require(snapshot.size() == 512 && snapshot.at({-8, -8, -8}) == 0.7F);
    bricks.boolean_subtract(bricks);
    require(bricks.active_voxel_count() == 0 &&
            bricks.active_brick_count() == 0);

    SparseVoxelVolume rhs(0.25F);
    rhs.set_density({1, 0, 0}, 0.75F);
    volume.boolean_union(rhs);
    require(volume.density({1, 0, 0}) == 0.75F);
    volume.boolean_subtract(rhs);
    require(volume.density({1, 0, 0}) == 0.0F);

    SparseVoxelVolume intersected(0.25F);
    intersected.set_density({0, 0, 0}, 1.0F);
    intersected.set_density({1, 0, 0}, 1.0F);
    intersected.boolean_intersect(rhs);
    require(intersected.active_voxel_count() == 1 &&
            intersected.density({1, 0, 0}) == 0.75F);
    const auto repeat = volume.extract_surface(MeshId{9});
    require(repeat.indices == surface.indices &&
            repeat.vertices.size() == surface.vertices.size());
    for (std::size_t i = 0; i < surface.vertices.size(); ++i)
        require(quantize(repeat.vertices[i].position) ==
                quantize(surface.vertices[i].position));

    const auto cube = make_cube_mesh(MeshId{1});
    const auto voxelized = SparseVoxelVolume::voxelize(cube, 0.2F);
    require(voxelized.active_voxel_count() > 8);
    require(voxelized.density({0, 0, 0}) >
            0.5F); // solid; near the faces it holds a distance band
    require(voxelized.density({50, 0, 0}) == 0.0F);
    auto cut = voxelized;
    SculptBrush carve;
    carve.mode = SculptBrushMode::subtract;
    carve.radius = 0.3F;
    carve.strength = 1.0F;
    carve.falloff = SculptFalloff::constant;
    const std::array<SculptSample, 1> interior_dab{
        {{{0.1F, 0.1F, 0.1F}, 1.0F}}};
    // Subtract recedes at the stroke's rate rather than emptying the ball in
    // one dab; held in place it digs until the dab centre lies outside the
    // surface.
    const auto carved = apply_sculpt_stroke(cut, interior_dab, carve);
    require(!carved.changes.empty() && cut.density({0, 0, 0}) < 1.0F);
    for (int i = 0; i < 400 && cut.density({0, 0, 0}) >= 0.5F; ++i)
        (void)apply_sculpt_stroke(cut, interior_dab, carve);
    require(cut.density({0, 0, 0}) < 0.5F);
    Mesh open_triangle{MeshId{20},
                       "open",
                       {{{0, 0, 0}, {}}, {{1, 0, 0}, {}}, {{0, 1, 0}, {}}},
                       {0, 1, 2}};
    const auto shell = SparseVoxelVolume::voxelize(open_triangle, 0.2F);
    require(shell.active_voxel_count() > 0 &&
            shell.density({0, 0, -1}) == 0.0F);
    bool oversized = false;
    try {
        (void)SparseVoxelVolume::voxelize(cube, 0.00001F);
    } catch (const std::invalid_argument &) {
        oversized = true;
    }
    require(oversized);

    const std::array<SculptSample, 2> line{
        {{{0, 0, 0}, 1}, {{1, 0, 0}, 0.5F}}};
    const auto sampled = sample_sculpt_stroke(line, 0.2F);
    require(sampled.size() >= 6);

    SparseVoxelVolume sculpt(0.1F);
    SculptBrush add;
    add.radius = 0.3F;
    add.strength = 1.0F;
    add.symmetry_x = true;
    const std::array<SculptSample, 1> dab{{{{0.4F, 0, 0}, 1}}};
    const auto tx = apply_sculpt_stroke(sculpt, dab, add);
    require(!tx.changes.empty());
    require(sculpt.density({4, 0, 0}) > 0.0F);
    require(sculpt.density({-4, 0, 0}) > 0.0F);
    SculptBrush xyz = add;
    xyz.symmetry_x = xyz.symmetry_y = xyz.symmetry_z = true;
    SparseVoxelVolume symmetric(0.1F);
    const std::array<SculptSample, 1> off_axis{{{{0.4F, 0.4F, 0.4F}, 1}}};
    (void)apply_sculpt_stroke(symmetric, off_axis, xyz);
    require(symmetric.density({4, 4, 4}) > 0.0F &&
            symmetric.density({-4, 4, 4}) > 0.0F);
    require(symmetric.density({4, -4, 4}) > 0.0F &&
            symmetric.density({4, 4, -4}) > 0.0F);
    // One mirror axis other than X: the copy must be mirrored, not laid on
    // the stroke again.
    for (const int axis : {1, 2}) {
        SculptBrush one = add;
        one.symmetry_x = false;
        (axis == 1 ? one.symmetry_y : one.symmetry_z) = true;
        SparseVoxelVolume single(0.1F);
        (void)apply_sculpt_stroke(single, off_axis, one);
        require(single.density({4, 4, 4}) > 0.0F);
        require(axis == 1 ? single.density({4, -4, 4}) > 0.0F
                          : single.density({4, 4, -4}) > 0.0F);
    }
    // An off-centre object mirrors about its own origin, not the world's.
    {
        SculptBrush offset = add;
        offset.symmetry_frame.origin = {1.0F, 0.0F, 0.0F};
        SparseVoxelVolume moved(0.1F);
        const std::array<SculptSample, 1> right{{{{1.4F, 0, 0}, 1}}};
        (void)apply_sculpt_stroke(moved, right, offset);
        require(moved.density({14, 0, 0}) > 0.0F);
        require(moved.density({6, 0, 0}) > 0.0F);
        require(moved.density({-14, 0, 0}) == 0.0F);
    }
    // A turned object mirrors across its own X plane: turned a quarter about
    // z, its X axis is world +y.
    {
        SculptBrush turned = add;
        turned.symmetry_frame.axes = {
            Vec3{0.F, 1.F, 0.F}, Vec3{-1.F, 0.F, 0.F}, Vec3{0.F, 0.F, 1.F}};
        SparseVoxelVolume rotated(0.1F);
        const std::array<SculptSample, 1> corner{{{{0.4F, 0.4F, 0}, 1}}};
        (void)apply_sculpt_stroke(rotated, corner, turned);
        require(rotated.density({4, 4, 0}) > 0.0F);
        require(rotated.density({4, -4, 0}) > 0.0F);
        require(rotated.density({-4, 4, 0}) == 0.0F);
    }

    const auto journal = dcc::test::scratch_path("formwright_voxel_sculpt_test");
    VoxelSculptHistory history(SparseVoxelVolume(0.1F), journal);
    // Strength is per stroke, so one dab in empty space no longer makes a
    // surface; scrubbing back and forth over the spot does, the way a sculptor
    // would.
    std::vector<SculptSample> scrub;
    for (int i = 0; i < 40; ++i)
        scrub.push_back({{i % 2 == 0 ? 0.40F : 0.46F, 0, 0}, 1});
    history.commit(scrub, add);
    const auto active = history.volume().active_voxel_count();
    require(active > 0);
    require(history.undo() && history.volume().active_voxel_count() == 0);
    require(VoxelSculptHistory::recover(0.1F, journal)
                .volume()
                .active_voxel_count() == 0);
    require(history.redo() && history.volume().active_voxel_count() == active);
    const auto recovered = VoxelSculptHistory::recover(0.1F, journal);
    require(recovered.volume().active_voxel_count() == active);
    require(recovered.volume().cells() == history.volume().cells());
    auto remesh = recovered.remesh(MeshId{7});
    require(!remesh.indices.empty());
    dcc::test::remove_scratch(journal);

    // Incremental remeshing. extract_surface stays the from-scratch definition
    // of the surface, so pinning remesh() against it is what proves the
    // dirty-brick bookkeeping and the one-voxel neighbour skirt right.
    const auto same_mesh = [](const Mesh &a, const Mesh &b) {
        if (a.indices != b.indices || a.vertices.size() != b.vertices.size())
            return false;
        for (std::size_t i = 0; i < a.vertices.size(); ++i) {
            const auto &u = a.vertices[i];
            const auto &v = b.vertices[i];
            if (u.position.x != v.position.x || u.position.y != v.position.y ||
                u.position.z != v.position.z)
                return false;
            if (u.normal.x != v.normal.x || u.normal.y != v.normal.y ||
                u.normal.z != v.normal.z)
                return false;
        }
        return true;
    };
    // Seeded as a solid sphere: brushes work on a surface, and strength is per
    // stroke, so a lone dab in empty space no longer stamps a whole ball.
    // Its radius, 8.5 voxels, puts the surface across the brick seams at 0 and
    // at 8 cells on every axis, where the dabs below land.
    SparseVoxelVolume incremental(0.1F);
    for (int z = -13; z <= 13; ++z)
        for (int y = -13; y <= 13; ++y)
            for (int x = -13; x <= 13; ++x) {
                const float d =
                    8.5F -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                if (const float value = sculpt_density_of(d); value > 0.0F)
                    incremental.set_density({x, y, z}, value);
            }
    SculptBrush blob;
    blob.radius = 0.35F;
    blob.strength = 1.0F;
    require(incremental.cached_brick_count() == 0 &&
            incremental.dirty_brick_count() == 0);
    require(same_mesh(incremental.remesh(MeshId{3}),
                      incremental.extract_surface(MeshId{3})));
    require(incremental.cached_brick_count() > 0 &&
            incremental.dirty_brick_count() == 0);
    // Dabs on brick seams (multiples of eight cells) are the case a naive
    // per-brick extraction cracks on, so the walk deliberately crosses them in
    // every axis.
    for (const auto &direction : std::array<Vec3, 6>{{{1, 0, 0},
                                                      {1, 1, 0},
                                                      {0, 1, 1},
                                                      {-1, 0, 1},
                                                      {0, -1, -1},
                                                      {-1, -1, 0}}}) {
        const float scale = 0.85F / std::sqrt(direction.x * direction.x +
                                              direction.y * direction.y +
                                              direction.z * direction.z);
        const SculptSample step{
            {direction.x * scale, direction.y * scale, direction.z * scale},
            1.0F};
        (void)apply_sculpt_stroke(incremental,
                                  std::span{&step, std::size_t{1}}, blob);
        require(incremental.dirty_brick_count() > 0);
        require(same_mesh(incremental.remesh(MeshId{3}),
                          incremental.extract_surface(MeshId{3})));
        require(incremental.dirty_brick_count() == 0);
    }
    // Carving back out again empties bricks; the cache has to drop them, not
    // keep stale geometry, and a no-op write must not dirty anything.
    SculptBrush carve_back;
    carve_back.mode = SculptBrushMode::subtract;
    carve_back.radius = 0.5F;
    carve_back.strength = 1.0F;
    carve_back.falloff = SculptFalloff::constant;
    const std::array<SculptSample, 1> erase{{{{0.8F, 0.8F, 0.0F}, 1.0F}}};
    for (int i = 0; i < 80; ++i)
        (void)apply_sculpt_stroke(incremental, erase, carve_back);
    require(same_mesh(incremental.remesh(MeshId{3}),
                      incremental.extract_surface(MeshId{3})));
    incremental.set_density({0, 0, 0}, incremental.density({0, 0, 0}));
    require(incremental.dirty_brick_count() == 0);
    // A different isovalue cannot reuse geometry cut at the old one.
    require(same_mesh(incremental.remesh(MeshId{3}, "iso", 0.8F),
                      incremental.extract_surface(MeshId{3}, "iso", 0.8F)));
    require(same_mesh(incremental.remesh(MeshId{3}),
                      incremental.extract_surface(MeshId{3})));
    // Boolean intersect edits samples in place rather than through
    // set_density.
    SparseVoxelVolume half(0.1F);
    for (const auto &[cell, value] : incremental.cells())
        if (cell.x >= 0)
            half.set_density(cell, value);
    incremental.boolean_intersect(half);
    require(same_mesh(incremental.remesh(MeshId{3}),
                      incremental.extract_surface(MeshId{3})));

    // Welded output: shared edges reference one vertex, so every edge still
    // has exactly two incident triangles and no position appears twice.
    const auto welded = incremental.remesh(MeshId{3});
    require(welded.vertices.size() * 3 < welded.indices.size());
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> shared;
    for (std::size_t i = 0; i < welded.indices.size(); i += 3)
        for (std::size_t j = 0; j < 3; ++j) {
            auto a = welded.indices[i + j],
                 b = welded.indices[i + (j + 1) % 3];
            if (b < a)
                std::swap(a, b);
            ++shared[{a, b}];
        }
    for (const auto &[edge, count] : shared) {
        (void)edge;
        require(count == 2);
    }
    std::map<Point, std::size_t> distinct;
    for (const auto &vertex : welded.vertices) {
        require(std::isfinite(vertex.normal.x) &&
                std::isfinite(vertex.normal.y) &&
                std::isfinite(vertex.normal.z));
        require(distinct.emplace(quantize(vertex.position), distinct.size())
                    .second);
    }

    // Determinism: brick storage is hashed now, so ordering has to come from
    // the extraction itself rather than from container iteration order.
    SparseVoxelVolume forward(0.1F), backward(0.1F);
    const auto ordered = incremental.cells();
    for (auto it = ordered.begin(); it != ordered.end(); ++it)
        forward.set_density(it->first, it->second);
    for (auto it = ordered.rbegin(); it != ordered.rend(); ++it)
        backward.set_density(it->first, it->second);
    require(same_mesh(forward.extract_surface(MeshId{3}),
                      backward.extract_surface(MeshId{3})));
    require(same_mesh(forward.remesh(MeshId{3}), backward.remesh(MeshId{3})));

    // Threads change nothing: the same strokes, run on one thread and on all
    // of them, leave identical fields and identical meshes, for every brush.
    const auto run = [&](unsigned threads) {
        set_sculpt_threads(threads);
        SparseVoxelVolume field(0.05F);
        for (int z = -14; z <= 14; ++z)
            for (int y = -14; y <= 14; ++y)
                for (int x = -14; x <= 14; ++x) {
                    const float d =
                        10.0F -
                        std::sqrt(static_cast<float>(x * x + y * y + z * z));
                    if (const float value = sculpt_density_of(d); value > 0.0F)
                        field.set_density({x, y, z}, value);
                }
        (void)field.remesh(MeshId{4});
        for (int mode = 0; mode < 8; ++mode) {
            SculptBrush b;
            b.mode = static_cast<SculptBrushMode>(mode);
            b.radius = 0.3F;
            b.strength = 0.6F;
            const std::array<SculptSample, 2> path{
                {{{0.5F, -0.2F, 0.1F}, 1.0F}, {{0.2F, 0.45F, 0.1F}, 0.7F}}};
            (void)apply_sculpt_stroke(field, path, b);
        }
        return std::pair{field.cells(), field.remesh(MeshId{4})};
    };
    const unsigned all = sculpt_threads();
    const auto serial = run(1), parallel = run(all);
    require(serial.first == parallel.first &&
            same_mesh(serial.second, parallel.second));
    set_sculpt_threads(all);

    bool rejected = false;
    try {
        SparseVoxelVolume invalid(0.0F);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected);

    // Image alpha on the shipped voxel stroke. All-white is identity; a stripe
    // moves one side of the dab and not the other; rotation/scale/follow
    // change which locus that is.
    {
        SculptBrush identity_brush;
        identity_brush.mode = SculptBrushMode::add;
        identity_brush.radius = 1.0F;
        identity_brush.strength = 0.3F;
        const auto none = measure_stroke(identity_brush, 8, 1.F, 1);
        auto white = identity_brush;
        white.alpha =
            sculpt_alpha_from_luma(4, 4, std::vector<std::uint8_t>(16, 255));
        const auto identity = measure_stroke(white, 8, 1.F, 1);
        std::cout << "  voxel alpha identity: " << identity.height
                  << " vs none " << none.height << "\n";
        require(std::abs(identity.height - none.height) < 0.02F);
    }
    const auto alpha_height = [](const SparseVoxelVolume &field, float x,
                                 float y) {
        const float voxel = field.voxel_size();
        const int cx = static_cast<int>(std::floor(x / voxel));
        const int cy = static_cast<int>(std::floor(y / voxel));
        const int top = 40;
        float above = field.density({cx, cy, top});
        for (int z = top - 1; z > -top; --z) {
            const float here = field.density({cx, cy, z});
            if (here >= 0.5F) {
                const float t =
                    above < here ? (0.5F - above) / (here - above) : 0.0F;
                return ((static_cast<float>(z) + 1.5F) - t) * voxel;
            }
            above = here;
        }
        return static_cast<float>(-top) * voxel;
    };
    const auto make_alpha_slab = [] {
        SparseVoxelVolume field(0.05F);
        for (int z = -20; z <= 8; ++z)
            for (int y = -20; y <= 20; ++y)
                for (int x = -20; x <= 20; ++x) {
                    const float density =
                        sculpt_density_of(-(static_cast<float>(z) + 0.5F));
                    if (density > 0.0F)
                        field.set_density({x, y, z}, density);
                }
        return field;
    };
    std::vector<std::uint8_t> stripe(8 * 8, 0);
    for (int row = 0; row < 8; ++row)
        for (int col = 4; col < 8; ++col)
            stripe[static_cast<std::size_t>(row) * 8 +
                   static_cast<std::size_t>(col)] = 255;
    {
        auto field = make_alpha_slab();
        SculptBrush striped;
        striped.mode = SculptBrushMode::add;
        striped.radius = 0.4F;
        striped.strength = 1.0F;
        striped.spacing = 1.0F;
        striped.alpha = sculpt_alpha_from_luma(8, 8, stripe);
        const std::array<SculptSample, 1> sample{{{{0.F, 0.F, 0.F}, 1.F}}};
        (void)apply_sculpt_stroke(field, sample, striped);
        const float bright = alpha_height(field, 0.2F, 0.F);
        const float dark = alpha_height(field, -0.2F, 0.F);
        std::cout << "  voxel alpha stripe: bright " << bright << " dark "
                  << dark << "\n";
        require(bright > dark + 0.02F);
    }
    // Height stamp: the alpha is the height. One dab raises the surface by
    // grey times the depth (strength times the radius) and leaves black where
    // it was; inverted, it sinks it by the same amount.
    for (const bool sink : {false, true}) {
        auto field = make_alpha_slab();
        SculptBrush stamp;
        stamp.mode = SculptBrushMode::height_stamp;
        stamp.radius = 0.4F;
        stamp.strength = 0.5F; // 0.2 deep
        stamp.invert = sink;
        stamp.alpha = sculpt_alpha_from_luma(8, 8, stripe);
        const std::array<SculptSample, 1> sample{{{{0.F, 0.F, 0.F}, 1.F}}};
        (void)apply_sculpt_stroke(field, sample, stamp);
        const float bright = alpha_height(field, 0.2F, 0.F);
        const float dark = alpha_height(field, -0.2F, 0.F);
        const float outside = alpha_height(field, 0.2F, 0.6F);
        std::cout << "  height stamp" << (sink ? " inverted" : "")
                  << ": bright " << bright << " dark " << dark << "\n";
        require(std::abs(bright - (sink ? -0.2F : 0.2F)) < 0.03F);
        require(std::abs(dark) < 0.02F && std::abs(outside) < 0.02F);
    }
    {
        auto field = make_alpha_slab();
        SculptBrush rotated;
        rotated.mode = SculptBrushMode::add;
        rotated.radius = 0.4F;
        rotated.strength = 1.0F;
        rotated.spacing = 1.0F;
        rotated.alpha = sculpt_alpha_from_luma(8, 8, stripe, 1.5707963F);
        const std::array<SculptSample, 1> sample{{{{0.F, 0.F, 0.F}, 1.F}}};
        (void)apply_sculpt_stroke(field, sample, rotated);
        const float bright = alpha_height(field, 0.F, 0.2F);
        const float dark = alpha_height(field, 0.F, -0.2F);
        std::cout << "  voxel alpha rotation: bright " << bright << " dark "
                  << dark << "\n";
        require(bright > dark + 0.02F);
    }
    {
        std::vector<std::uint8_t> dot(8 * 8, 0);
        for (int row = 3; row <= 4; ++row)
            for (int col = 3; col <= 4; ++col)
                dot[static_cast<std::size_t>(row) * 8 +
                    static_cast<std::size_t>(col)] = 255;
        SculptBrush tight;
        tight.mode = SculptBrushMode::add;
        tight.radius = 0.4F;
        tight.strength = 1.0F;
        tight.spacing = 1.0F;
        tight.alpha = sculpt_alpha_from_luma(8, 8, dot);
        auto wide = tight;
        wide.alpha.scale = 2.F;
        auto v_tight = make_alpha_slab();
        auto v_wide = make_alpha_slab();
        const std::array<SculptSample, 1> sample{{{{0.F, 0.F, 0.F}, 1.F}}};
        (void)apply_sculpt_stroke(v_tight, sample, tight);
        (void)apply_sculpt_stroke(v_wide, sample, wide);
        const float far_tight = alpha_height(v_tight, 0.15F, 0.F);
        const float far_wide = alpha_height(v_wide, 0.15F, 0.F);
        std::cout << "  voxel alpha scale: tight " << far_tight << " wide "
                  << far_wide << "\n";
        require(far_wide > far_tight + 0.01F);
    }
    {
        auto along_x = make_alpha_slab();
        auto along_y = make_alpha_slab();
        SculptBrush follow;
        follow.mode = SculptBrushMode::add;
        follow.radius = 0.4F;
        follow.strength = 1.0F;
        follow.spacing = 1.0F;
        follow.alpha = sculpt_alpha_from_luma(8, 8, stripe, 0.F, 1.F, true);
        const std::array<SculptSample, 2> x_path{
            {{{-0.4F, 0.F, 0.F}, 0.F}, {{0.F, 0.F, 0.F}, 1.F}}};
        const std::array<SculptSample, 2> y_path{
            {{{0.F, -0.4F, 0.F}, 0.F}, {{0.F, 0.F, 0.F}, 1.F}}};
        (void)apply_sculpt_stroke(along_x, x_path, follow);
        (void)apply_sculpt_stroke(along_y, y_path, follow);
        const float x_pos = alpha_height(along_x, 0.18F, 0.F);
        const float x_neg = alpha_height(along_x, -0.18F, 0.F);
        const float y_pos = alpha_height(along_y, 0.18F, 0.F);
        const float y_neg = alpha_height(along_y, -0.18F, 0.F);
        std::cout << "  voxel alpha stroke-follow: x-stroke " << x_pos << "/"
                  << x_neg << " y-stroke " << y_pos << "/" << y_neg << "\n";
        require(x_pos > x_neg + 0.01F);
        require(std::abs(y_pos - y_neg) < 0.5F * (x_pos - x_neg));
    }
    {
        SculptBrush voxel_brush;
        voxel_brush.alpha = sculpt_alpha_from_luma(2, 2, {1, 2, 3, 4});
        SurfaceBrush surface_brush;
        surface_brush.alpha = voxel_brush.alpha;
        require(surface_brush.alpha.luma == voxel_brush.alpha.luma);
        require(surface_brush.alpha.width == 2 &&
                surface_brush.alpha.height == 2);
    }
    {
        auto field = make_alpha_slab();
        auto stencil = sculpt_stencil_from_luma(8, 8, stripe, 0.5F, 0.5F, 1.F);
        const auto screen = sculpt_ortho_xy(-1.F, 1.F, -1.F, 1.F);
        SculptBrush stamped;
        stamped.mode = SculptBrushMode::add;
        stamped.radius = 0.4F;
        stamped.strength = 1.0F;
        stamped.spacing = 1.0F;
        const std::array<SculptSample, 1> sample{{{{0.F, 0.F, 0.F}, 1.F}}};
        (void)apply_sculpt_stroke(field, sample, stamped, &stencil, &screen);
        const float bright = alpha_height(field, 0.2F, 0.F);
        const float dark = alpha_height(field, -0.2F, 0.F);
        std::cout << "  voxel stencil: bright " << bright << " dark " << dark
                  << "\n";
        require(bright > dark + 0.02F);
        stencil.visible = false;
        auto hidden = make_alpha_slab();
        (void)apply_sculpt_stroke(hidden, sample, stamped, &stencil, &screen);
        const float hid_pos = alpha_height(hidden, 0.2F, 0.F);
        const float hid_neg = alpha_height(hidden, -0.2F, 0.F);
        std::cout << "  voxel stencil hidden: " << hid_pos << "/" << hid_neg
                  << "\n";
        require(std::abs(hid_pos - hid_neg) < 0.05F);
    }
}
