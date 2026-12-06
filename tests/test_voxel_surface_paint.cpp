#include "dcc/sculpt_session.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <set>
#include <source_location>
#include <stdexcept>

using namespace dcc;
namespace {
void require(bool value,
             std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("surface paint test line " +
                                 std::to_string(at.line()));
}

SparseVoxelVolume slab(int width, int depth) {
    SparseVoxelVolume out(1.F);
    for (int z = -depth; z <= 0; ++z)
        for (int y = -width; y <= width; ++y)
            for (int x = -width; x <= width; ++x)
                out.set_density({x, y, z}, 1.F);
    return out;
}

// An exhaustive, uncached mesh supplies an independent spatial-query oracle.
std::vector<VoxelCoord> oracle(const SparseVoxelVolume &v, VoxelCoord lo,
                               VoxelCoord hi, Vec3 toward) {
    std::set<VoxelCoord> out;
    for (const auto &vertex : v.extract_surface(MeshId{1}).vertices) {
        const auto n = vertex.normal;
        if (n.x * toward.x + n.y * toward.y + n.z * toward.z <= 0.F)
            continue;
        const auto cell = [&](float p) {
            return static_cast<int>(std::floor(p / v.voxel_size() - .5F));
        };
        const VoxelCoord base{cell(vertex.position.x), cell(vertex.position.y),
                              cell(vertex.position.z)};
        for (int z = 0; z < 2; ++z)
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 2; ++x) {
                    const VoxelCoord c{base.x + x, base.y + y, base.z + z};
                    if (c.x >= lo.x && c.x <= hi.x && c.y >= lo.y &&
                        c.y <= hi.y && c.z >= lo.z && c.z <= hi.z)
                        out.insert(c);
                }
    }
    return {out.begin(), out.end()};
}

void index_follows_geometry() {
    auto v = slab(11, 4);
    const VoxelCoord lo{-9, -8, -6}, hi{4, 7, 2};
    const auto check = [&] {
        for (const Vec3 toward :
             {Vec3{0, 0, 1}, Vec3{0, 0, -1}, Vec3{1, -2, 3}}) {
            auto actual = v.surface_samples(lo, hi, toward);
            const auto count = actual.size();
            std::sort(actual.begin(), actual.end());
            actual.erase(std::unique(actual.begin(), actual.end()),
                         actual.end());
            require(actual.size() == count);
            require(actual == oracle(v, lo, hi, toward));
        }
    };
    (void)v.take_chunk_changes();
    check();
    require(v.take_chunk_changes().keys.empty());
    // Carve a hole through a negative chunk boundary, then undo the density
    // change. Query refreshes must leave the GPU change report available.
    for (int z = -4; z <= 0; ++z)
        v.set_density({-8, -1, z}, 0.F);
    check();
    require(!v.take_chunk_changes().keys.empty());
    for (int z = -4; z <= 0; ++z)
        v.set_density({-8, -1, z}, 1.F);
    check();
    // A different extraction isovalue and a copied field cannot stale it.
    (void)v.remesh(MeshId{1}, "other iso", .7F);
    check();
    auto copy = v;
    copy.set_density({-8, -1, 0}, 0.F);
    auto actual = copy.surface_samples(lo, hi, {0, 0, 1});
    std::sort(actual.begin(), actual.end());
    require(actual == oracle(copy, lo, hi, {0, 0, 1}));
    check();
    // Remove every chunk, then add a new disconnected piece.
    v = SparseVoxelVolume(1.F);
    require(v.surface_samples(lo, hi).empty());
    v.set_density({-8, 0, 0}, 1.F);
    check();
    v.set_density({-8, 0, 0}, 0.F);
    check();
}

void paint_is_a_surface_band() {
    auto v = slab(20, 8);
    SparseVoxelMaterial paint;
    const VoxelPbr red{{220, 20, 30, 255}, 180, 40};
    const VoxelPbr blue{{20, 30, 220, 255}, 0, 160};
    paint.put({0, 0, -3}, blue); // Existing deep paint must survive.
    const auto before = paint.encode();
    const auto densities = v.encode();
    const auto tx =
        paint.paint_surface(v, {0, 0, 1}, 5.F, {0, 0, 1}, red, 1.F, {});
    require(!tx.empty());
    require(paint.at({.5F, .5F, 1.F}, 1.F, {}).color == red.color);
    require(paint.sample({0, 0, 1}) != nullptr); // Outside interpolation.
    require(*paint.sample({0, 0, -3}) == blue);
    require(paint.sample({0, 0, -8}) == nullptr); // Back-facing surface.
    require(v.encode() == densities);
    for (const auto &c : tx)
        require(c.cell.z == 0 || c.cell.z == 1);
    const auto after = paint.encode();
    paint.undo(tx);
    require(paint.encode() == before);
    paint.redo(tx);
    require(paint.encode() == after);
    require(SparseVoxelMaterial::decode(after).encode() == after);
    // Only the armed channel changes, including on already painted samples.
    const auto masked = paint.paint_surface(v, {0, 0, 1}, 5.F, {0, 0, 1}, blue,
                                            1.F, {}, 1U << 4);
    require(!masked.empty());
    require(paint.sample({0, 0, 0})->color == red.color);
    require(paint.sample({0, 0, 0})->metallic == blue.metallic);
    // Deep painting remains available and really does reach the interior.
    const auto deep =
        paint.paint(v, {0, 0, 1}, 5.F, {0, 0, 1}, 5.F, red, 1.F, {});
    require(!deep.empty());
    require(paint.sample({0, 0, -3})->color == red.color);
}

void sparse_query_skips_empty_space() {
    SparseVoxelVolume v(1.F);
    v.set_density({-1'000'000, 0, 0}, 1.F);
    v.set_density({1'000'000, 0, 0}, 1.F);
    const VoxelCoord lo{-2'000'000, -2'000'000, -2'000'000};
    const VoxelCoord hi{2'000'000, 2'000'000, 2'000'000};
    auto actual = v.surface_samples(lo, hi, {0, 0, 1});
    std::sort(actual.begin(), actual.end());
    require(actual == oracle(v, lo, hi, {0, 0, 1}));
}

void work_tracks_area() {
    auto v = slab(32, 12);
    SparseVoxelMaterial small, large;
    const VoxelPbr red{{220, 20, 30, 255}, 0, 40};
    const auto a =
        small.paint_surface(v, {0, 0, 1}, 4.F, {0, 0, 1}, red, 1.F, {});
    const auto b =
        large.paint_surface(v, {0, 0, 1}, 8.F, {0, 0, 1}, red, 1.F, {});
    require(b.size() > a.size() * 3 && b.size() < a.size() * 5);
    std::cout << "surface samples, radii 4/8: " << a.size() << '/' << b.size()
              << '\n';
}

void blending_keeps_exact_bytes() {
    SparseVoxelVolume v(1.F);
    v.set_density({0, 0, 0}, 1.F);
    SparseVoxelMaterial paint;
    const float alphas[]{.1F, std::nextafter(.5F, 0.F),
                         .5F, std::nextafter(.5F, 1.F),
                         .9F, 1.F};
    for (int a = 0; a < 256; ++a)
        for (int b = 0; b < 256; ++b)
            for (const auto alpha : alphas) {
                VoxelPbr base, target;
                base.color[0] = static_cast<std::uint8_t>(a);
                target.color[0] = static_cast<std::uint8_t>(b);
                paint.put({0, 0, 0}, base);
                (void)paint.paint(v, {.5F, .5F, .5F}, .5F, {0, 1, 0}, 0.F,
                                  target, alpha, base, 1);
                const auto expected = static_cast<std::uint8_t>(
                    std::lround(static_cast<float>(a) +
                                static_cast<float>(b - a) * alpha));
                require(paint.sample({0, 0, 0})->color[0] == expected);
            }
}

void stroke_undo_and_symmetry() {
    SparseVoxelVolume v(.05F);
    for (int z = -12; z < 12; ++z)
        for (int y = -12; y < 12; ++y)
            for (int x = -12; x < 12; ++x) {
                const float r =
                    std::hypot((static_cast<float>(x) + .5F) * .05F,
                               (static_cast<float>(y) + .5F) * .05F,
                               (static_cast<float>(z) + .5F) * .05F);
                v.set_density({x, y, z}, sculpt_density_of((.45F - r) / .05F));
            }
    SculptSession session(std::move(v));
    const auto density = session.volume().encode();
    const VoxelPbr red{{220, 20, 30, 255}, 0, 40};
    SculptBrush brush;
    brush.symmetry_x = true;
    const auto hit = session.stroke_point({1, .1F, 0}, {-1, 0, 0}, .13F);
    require(hit.has_value());
    session.begin();
    require(session.paint_to(*hit, .13F, 0.F, red, 1.F, &brush, Vec3{1, 0, 0},
                             kVoxelPbrAll, true));
    session.finish();
    require(session.volume().encode() == density);
    require(session.material_at(*hit).color[1] < 100);
    require(session.material_at({-hit->x, hit->y, hit->z}).color[1] < 100);
    const auto paint = session.material().encode();
    const auto changed = session.take_material_chunks();
    require(!changed.empty());
    require(session.undo() && session.material().empty());
    require(session.revision() == 0);
    require(session.take_material_chunks() == changed);
    require(session.redo() && session.material().encode() == paint);
    require(session.revision() == 0);
    require(session.take_material_chunks() == changed);
}

// A coverage callback gates each cell: an uncovered cell is not written at
// all (no base sample appears), covered cells blend by the weight, and the
// unarmed bytes of painted cells keep their values.
void coverage_gates_cells() {
    auto v = slab(20, 8);
    const VoxelPbr red{{220, 20, 30, 255}, 180, 40};
    const VoxelPbr blue{{20, 30, 220, 255}, 0, 160};
    const auto left = [](Vec3 p) { return p.x < 0.F ? 1.F : 0.F; };
    for (const bool deep : {false, true}) {
        SparseVoxelMaterial paint;
        paint.put({2, 0, 0}, blue);
        paint.put({-2, 0, 0}, blue);
        const auto tx = deep
                            ? paint.paint(v, {0, 0, 1}, 5.F, {0, 0, 1}, 3.F,
                                          red, 1.F, {}, 0xFU, left)
                            : paint.paint_surface(v, {0, 0, 1}, 5.F, {0, 0, 1},
                                                  red, 1.F, {}, 0xFU, left);
        require(!tx.empty());
        for (const auto &c : tx)
            require(c.cell.x < 0);
        require(*paint.sample({2, 0, 0}) == blue);
        require(paint.sample({3, 1, 0}) == nullptr);
        const auto *painted = paint.sample({-2, 0, 0});
        require(painted && painted->color == red.color);
        require(painted->metallic == blue.metallic &&
                painted->roughness == blue.roughness);
        // A half weight lands halfway; a non-finite one covers nothing.
        SparseVoxelMaterial half;
        half.put({0, 0, 0}, blue);
        (void)half.paint_surface(v, {.5F, .5F, 1.F}, 5.F, {0, 0, 1}, red, 1.F,
                                 {}, 1U, [](Vec3) { return .5F; });
        require(half.sample({0, 0, 0})->color[0] == 120);
        SparseVoxelMaterial none;
        require(none.paint_surface(v, {0, 0, 1}, 5.F, {0, 0, 1}, red, 1.F, {},
                                   kVoxelPbrAll,
                                   [](Vec3) { return std::nanf(""); })
                    .empty());
        require(none.empty());
    }
}

SculptSession slab_session() { return SculptSession(slab(20, 8)); }

// The brush alpha lies across each dab as a sculpt dab's does; the stencil
// masks by where a cell falls in the view. Either is off unless asked for,
// and neither touches the shape. One stroke stays one undo record.
void session_brush_images() {
    const VoxelPbr red{{220, 20, 30, 255}, 0, 40};
    SculptBrush brush;
    // Bright at the dab's -x edge, dark at its +x edge.
    brush.alpha = sculpt_alpha_from_luma(2, 1, {255, 0});
    const auto stroke = [&](SculptSession &session, bool alpha, bool stencil) {
        session.begin();
        const bool changed = session.paint_to(
            {0, 0, 1}, 6.F, 0.F, red, 1.F, &brush, Vec3{0, 0, 1}, kVoxelPbrAll,
            true, alpha, stencil);
        session.finish();
        return changed;
    };
    const auto green = [](const SculptSession &session, float x) {
        return static_cast<int>(session.material_at({x, .5F, 1.F}).color[1]);
    };
    auto plain = slab_session();
    require(stroke(plain, false, false));
    require(green(plain, -3.5F) == green(plain, 3.5F));
    auto alpha = slab_session();
    const auto density = alpha.volume().encode();
    require(stroke(alpha, true, false));
    require(alpha.volume().encode() == density);
    require(green(alpha, -3.5F) < green(alpha, 3.5F));
    require(alpha.undo() && alpha.material().empty());
    // The view stencil: a black image over the whole view paints nothing;
    // one bright on the right paints the right more.
    const auto screen = sculpt_ortho_xy(-10.F, 10.F, -10.F, 10.F);
    auto black = sculpt_stencil_from_luma(2, 1, {0, 0}, .5F, .5F, 4.F);
    auto stencil = slab_session();
    stencil.set_stencil(&black, &screen);
    require(!stroke(stencil, false, true));
    require(stencil.material().empty());
    require(stroke(stencil, true, false)); // the stencil is not asked for
    auto ramp = sculpt_stencil_from_luma(2, 1, {0, 255}, .5F, .5F, 1.F);
    auto right = slab_session();
    right.set_stencil(&ramp, &screen);
    require(stroke(right, false, true));
    require(green(right, -3.5F) > green(right, 3.5F));
}

// A slab whose field is a real distance band, its top at z = 1, as brushes
// and voxelize() write it.
SculptSession banded_slab() {
    SparseVoxelVolume v(1.F);
    for (int z = -8; z <= 4; ++z)
        for (int y = -16; y <= 16; ++y)
            for (int x = -16; x <= 16; ++x)
                if (const float d =
                        sculpt_density_of(1.F - (static_cast<float>(z) + .5F));
                    d > 0.F)
                    v.set_density({x, y, z}, d);
    return SculptSession(std::move(v));
}

// The relief brush stamps the brush image as height on the surface, never
// the shape or the material, as one undo record; erase flattens it.
void session_relief() {
    const VoxelPbr red{{220, 20, 30, 255}, 0, 40};
    const Vec3 up{0, 0, 1};
    auto session = banded_slab();
    SculptBrush brush;
    brush.alpha = sculpt_alpha_from_luma(3, 3, {0, 0, 0, 0, 255, 0, 0, 0, 0});
    require(session.set_relief({}, {}));
    session.set_relief_brush(
        SculptSession::ReliefBrush{ReliefStamp::Mode::raise, 1.F});
    const auto density = session.volume().encode();
    const auto revision = session.relief_revision();
    session.begin();
    require(session.paint_to({0, 0, 1}, 6.F, 0.F, red, 1.F, &brush, up, 0U,
                             true, true, false));
    session.finish();
    require(session.volume().encode() == density);
    require(session.material().empty());
    require(session.relief_revision() != revision);
    require(!session.take_relief_changes().empty());
    const auto &relief = session.relief();
    require(!relief.empty());
    // The bump's flanks lean out, its top stays level.
    require(relief.bend({2.F, .3F, 1.F}, up).x > .02F);
    require(relief.bend({-2.F, .3F, 1.F}, up).x < -.02F);
    const auto bytes = relief.encode();
    require(session.undo() && session.relief().empty());
    require(session.redo() && session.relief().encode() == bytes);
    // Raising without an image does nothing.
    session.begin();
    require(!session.paint_to({0, 0, 1}, 6.F, 0.F, red, 1.F, &brush, up, 0U,
                              true, false, false));
    session.finish();
    require(session.relief().encode() == bytes);
    // Erase flattens inside the round brush.
    session.set_relief_brush(
        SculptSession::ReliefBrush{ReliefStamp::Mode::erase, 0.F});
    session.begin();
    require(session.paint_to({0, 0, 1}, 8.F, 0.F, red, 1.F, &brush, up, 0U,
                             true, false, false));
    session.finish();
    require(session.relief().bend({2.F, .3F, 1.F}, up) == up);
    require(session.undo() && session.relief().encode() == bytes);
    // A relief set from outside is the session's new starting state.
    require(session.set_relief(SurfaceRelief::decode(bytes), {}));
    require(session.relief().encode() == bytes);
}

// A pattern paints each cell its own colour, from where the cell is in the
// object's space, and lays its height as relief under the round brush.
void session_pattern() {
    MaterialGraph g;
    g.name = "Stripes";
    const auto c = g.add("checker", {{"tiles", 4.F}});
    g.output("base_color", c);
    g.output("height", c);
    auto pattern =
        std::make_shared<const PaintPattern>(PaintPattern::from_graph(g, 64));
    auto session = banded_slab();
    require(session.set_relief({}, {}));
    session.set_paint_pattern(pattern, 8.F);
    SculptSession::ReliefBrush brush{ReliefStamp::Mode::raise, 1.F};
    brush.pattern = true;
    session.set_relief_brush(brush);
    const VoxelPbr red{{220, 20, 30, 255}, 0, 40};
    const Vec3 up{0, 0, 1};
    session.begin();
    require(session.paint_to({0, 0, 1}, 6.F, 0.F, red, 1.F, nullptr, up, 0xFU,
                             true, false, false));
    session.finish();
    // Black and white squares, not the flat red.
    std::set<int> reds;
    session.material().each(
        [&](VoxelCoord, const VoxelPbr &v) { reds.insert(v.color[0]); });
    require(reds.size() >= 2 && !reds.contains(220));
    require(!session.relief().empty());
    // The pattern's colours also go into the relief, finer than the voxels:
    // two squares of the checker read black and white there, fully covered.
    const auto &relief = session.relief();
    require(relief.maybe_painted());
    const auto a = relief.paint_at({0.5F, 0.5F, 1.F}, up);
    const auto b = relief.paint_at({2.5F, 0.5F, 1.F}, up);
    require(a.coverage > 0.9F && b.coverage > 0.9F);
    require(std::abs(a.color.x - b.color.x) > 0.8F);
    // Sharp: across a square's edge the colour turns within a voxel.
    const auto left = relief.paint_at({1.8F, 0.5F, 1.F}, up);
    const auto right = relief.paint_at({2.2F, 0.5F, 1.F}, up);
    require(std::abs(left.color.x - right.color.x) > 0.6F);
    const auto bytes = relief.encode();
    require(session.undo() && session.material().empty() &&
            session.relief().empty());
    require(session.redo() && session.relief().encode() == bytes);
}
// Clay built up over painted relief takes the relief off where the surface
// moved, leaves it where it did not, and one undo brings it back.
void sculpt_sheds_relief() {
    MaterialGraph g;
    g.name = "Stripes";
    const auto c = g.add("checker", {{"tiles", 4.F}});
    g.output("base_color", c);
    auto pattern =
        std::make_shared<const PaintPattern>(PaintPattern::from_graph(g, 64));
    auto session = banded_slab();
    require(session.set_relief({}, {}));
    session.set_paint_pattern(pattern, 8.F);
    const VoxelPbr red{{220, 20, 30, 255}, 0, 40};
    const Vec3 up{0, 0, 1};
    session.begin();
    require(session.paint_to({0, 0, 1}, 8.F, 0.F, red, 1.F, nullptr, up, 0xFU,
                             true, false, false));
    session.finish();
    const auto painted = session.relief().encode();
    require(session.relief().paint_at({0.5F, 0.5F, 1.F}, up).coverage > 0.9F);
    require(session.relief().paint_at({4.5F, 0.5F, 1.F}, up).coverage > 0.4F);
    // A gentle dab barely moves the surface: the paint stays.
    SculptBrush light;
    light.mode = SculptBrushMode::smooth;
    light.radius = 3.F;
    light.strength = 0.05F;
    session.begin();
    (void)session.dab({0, 0, 1}, light, 1.F);
    session.finish();
    require(session.relief().paint_at({0.5F, 0.5F, 1.F}, up).coverage > 0.9F);
    // A blob of clay stamped over the middle sheds it there, not at the
    // rim, in the stamp's own undo record.
    ShapeStamp blob;
    blob.center = {0, 0, 1};
    blob.extent = {2.5F, 2.5F, 2.5F};
    require(session.stamp_preview(blob));
    require(session.stamp_commit());
    require(session.relief().patch({0, 0, 1}) == nullptr);
    require(session.relief().paint_at({4.5F, 0.5F, 1.F}, up).coverage > 0.4F);
    // One undo restores the clay and the relief as painted.
    require(session.undo());
    require(session.relief().paint_at({0.5F, 0.5F, 1.F}, up).coverage > 0.9F);
    require(session.redo() && session.relief().patch({0, 0, 1}) == nullptr);
    static_cast<void>(painted);
}
} // namespace

int main() {
    try {
        index_follows_geometry();
        paint_is_a_surface_band();
        sparse_query_skips_empty_space();
        work_tracks_area();
        blending_keeps_exact_bytes();
        stroke_undo_and_symmetry();
        coverage_gates_cells();
        session_brush_images();
        session_relief();
        session_pattern();
        sculpt_sheds_relief();
    } catch (const std::exception &error) {
        // An exception out of main is silent on Windows: say which line.
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Surface paint tests passed\n";
}
