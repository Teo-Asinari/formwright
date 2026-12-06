#include "dcc/obj_io.hpp"
#include "dcc/sculpt_session.hpp"
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>
namespace {
// The incremental mesh has to be indistinguishable from the from-scratch one,
// including the welded normals, or a seam shows up under the brush.
bool same_mesh(const dcc::Mesh &a, const dcc::Mesh &b) {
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
}

float ray_depth(dcc::Vec3 point, dcc::Vec3 origin, dcc::Vec3 direction) {
    const float length =
        std::sqrt(direction.x * direction.x + direction.y * direction.y +
                  direction.z * direction.z);
    assert(length > 0.F);
    direction = {direction.x / length, direction.y / length,
                 direction.z / length};
    return (point.x - origin.x) * direction.x +
           (point.y - origin.y) * direction.y +
           (point.z - origin.z) * direction.z;
}

bool near_point(dcc::Vec3 a, dcc::Vec3 b, float epsilon = 1e-4F) {
    return std::abs(a.x - b.x) <= epsilon && std::abs(a.y - b.y) <= epsilon &&
           std::abs(a.z - b.z) <= epsilon;
}
} // namespace
// Scrap removal: a main blob, a speck and a chunk floating clear of it.
// Ctrl+L takes the speck only, the pointer takes the chunk, the main body is
// never taken, and each is one undo record that restores every sample.
void loose_pieces() {
    dcc::SparseVoxelVolume volume(0.1F);
    const auto ball = [&](int cx, int r, float density) {
        for (int z = -r - 2; z <= r + 2; ++z)
            for (int y = -r - 2; y <= r + 2; ++y)
                for (int x = -r - 2; x <= r + 2; ++x) {
                    const float d = std::sqrt(float(x * x + y * y + z * z));
                    // A falloff shell past the surface, as brushes leave.
                    const float v = d <= float(r) ? density
                                    : d <= float(r) + 2.F
                                        ? 0.4F * (float(r) + 2.F - d) / 2.F
                                        : 0.F;
                    if (v > 0.F)
                        volume.set_density({cx + x, y, z}, v);
                }
    };
    ball(0, 8, 1.F);  // the body: about 2100 samples
    ball(20, 1, 1.F); // a speck: 7, far under 2%
    ball(40, 4, 1.F); // a chunk: about 250, over 2%
    const auto before = volume.cells();
    dcc::SculptSession session(volume);
    assert(session.volume().pieces().size() == 3);

    const auto swept = session.remove_small_pieces(0.02F);
    assert(swept.pieces == 3 && swept.removed == 1 && swept.cells == 7);
    assert(session.volume().pieces().size() == 2);
    // The speck's falloff went with it: nothing left near where it was.
    for (int z = -3; z <= 3; ++z)
        for (int y = -3; y <= 3; ++y)
            for (int x = 17; x <= 23; ++x)
                assert(session.volume().density({x, y, z}) == 0.F);
    // The body's own falloff is untouched.
    assert(session.volume().density({9, 0, 0}) > 0.F);

    // The main body is never taken from under the pointer.
    const auto refused =
        session.remove_piece_near({0.05F, 0.05F, 0.85F}, 0.2F);
    assert(refused.removed == 0);
    const auto chunk = session.remove_piece_near({4.05F, 0.05F, 0.45F}, 0.2F);
    assert(chunk.removed == 1 && chunk.cells > 100);
    assert(session.volume().pieces().size() == 1);

    assert(session.undo() && session.undo());
    assert(session.volume().cells() == before);
    assert(session.redo());
    assert(session.volume().pieces().size() == 2);
}

// Volumetric paint: colour soaks into the volume, so carving reveals it;
// one stroke is one undo record with the shape; added clay can carry a
// material.
void volumetric_paint() {
    dcc::SculptSession session; // the starter sphere, radius 0.45
    const dcc::VoxelPbr red{{220, 30, 30, 255}, 0, 60};
    const dcc::VoxelPbr blue{{30, 40, 220, 255}, 255, 20};
    const auto base = session.base_material();
    const dcc::Vec3 top{0.F, 0.45F, 0.F};
    assert(session.material_at(top) == base);
    session.begin();
    // Soaked 0.25 deep.
    assert(session.paint_to(top, 0.2F, 0.25F, red, 1.F));
    session.finish();
    // Match the original cell-by-cell dependency rule, including negative
    // coordinates and lower brick faces/edges/corners. Undo and redo must
    // republish the same exact chunk set.
    std::set<dcc::VoxelCoord> expected_chunks;
    const auto axis = [](int v) { return v / 8 - (v % 8 < 0); };
    session.material().each([&](dcc::VoxelCoord cell, const dcc::VoxelPbr &) {
        for (int dz = -1; dz <= 0; ++dz)
            for (int dy = -1; dy <= 0; ++dy)
                for (int dx = -1; dx <= 0; ++dx)
                    expected_chunks.insert({axis(cell.x + dx),
                                            axis(cell.y + dy),
                                            axis(cell.z + dz)});
    });
    const auto matches_chunks = [&] {
        const auto keys = session.take_material_chunks();
        return std::set<dcc::VoxelCoord>(keys.begin(), keys.end()) ==
               expected_chunks;
    };
    assert(matches_chunks());
    const auto painted_bytes = session.material().encode();
    assert(session.undo());
    assert(session.material().empty() && matches_chunks());
    assert(session.redo());
    assert(session.material().encode() == painted_bytes && matches_chunks());
    assert(session.material_at(top).color[1] < 100);
    assert(session.material_at({0.F, 0.3F, 0.F}).color[1] < 100);
    // Soaking in from the side, along a given direction, reaches as deep.
    session.begin();
    assert(session.paint_to({0.45F, 0.F, 0.F}, 0.15F, 0.25F, red, 1.F, nullptr,
                            dcc::Vec3{1.F, 0.F, 0.F}));
    session.finish();
    assert(session.material_at({0.3F, 0.F, 0.F}).color[1] < 100);
    assert(session.material_at({0.45F, -0.3F, 0.F}).color[1] > 150);
    assert(session.undo());
    // Untouched far side.
    assert(session.material_at({0.F, -0.45F, 0.F}) == base);
    assert(!session.take_material_chunks().empty());

    // Carve 0.12 into the painted cap: the new surface is still red.
    dcc::SculptBrush carve{dcc::SculptBrushMode::subtract, 0.2F, 1.F, 0.2F};
    // Dabs land only as the pointer moves: zig-zag across the cap.
    session.begin();
    for (int i = 0; i < 16; ++i)
        static_cast<void>(
            session.dab({(i % 2 == 0 ? -0.04F : 0.04F), 0.45F, 0.F}, carve));
    session.finish();
    const auto floor = session.hit({0.F, 2.F, 0.F}, {0.F, -1.F, 0.F});
    assert(floor && floor->y < 0.42F);
    assert(session.material_at(*floor).color[1] < 100);

    // Undo the carve, then the paint: back to the object's own material.
    assert(session.undo());
    assert(session.undo());
    assert(session.material_at(top) == base);
    assert(session.redo());
    assert(session.material_at(top).color[1] < 100);

    // Clay added with a clay material carries it.
    session.set_clay_material(blue);
    dcc::SculptBrush add{dcc::SculptBrushMode::add, 0.2F, 1.F, 0.2F};
    const dcc::Vec3 side{0.45F, 0.F, 0.F};
    session.begin();
    for (int i = 0; i < 16; ++i)
        static_cast<void>(
            session.dab({side.x, (i % 2 == 0 ? -0.04F : 0.04F), 0.F}, add));
    session.finish();
    const auto bump = session.hit({2.F, 0.F, 0.F}, {-1.F, 0.F, 0.F});
    assert(bump && bump->x > 0.46F);
    assert(session.material_at(*bump).color[0] < 100);
    assert(session.undo());
    assert(session.material_at({0.44F, 0.F, 0.F}).color[0] > 150);

    // A tube lays it too.
    session.begin();
    for (int i = 0; i <= 10; ++i)
        static_cast<void>(session.tube_to(
            {0.F, -0.45F, -0.2F + 0.04F * static_cast<float>(i)}, 0.08F,
            false));
    session.finish();
    const auto ridge = session.hit({0.F, -2.F, 0.F}, {0.F, 1.F, 0.F});
    assert(ridge && ridge->y < -0.46F);
    assert(session.material_at(*ridge).color[0] < 100);
}

// Every channel lives in the voxels; a stroke writes only the armed ones,
// and the lot survives being kept as bytes.
void paint_channels() {
    dcc::SculptSession session;
    const dcc::Vec3 top{0.F, 0.45F, 0.F};
    dcc::VoxelPbr glow;
    glow.emission = {0, 255, 0};
    glow.emission_strength = 51;
    glow.subsurface = 200;
    // Emission, its strength and subsurface only (bytes 6-10).
    session.begin();
    assert(session.paint_to(top, 0.2F, 0.1F, glow, 1.F, nullptr, std::nullopt,
                            0x07C0));
    session.finish();
    auto at = session.material_at(top);
    assert(at.emission[1] > 180 && at.emission_strength > 35 &&
           at.subsurface > 140);
    assert(at.color == session.base_material().color); // colour untouched
    // Base colour only: the emission stays.
    dcc::VoxelPbr red;
    red.color = {230, 20, 20, 255};
    session.begin();
    assert(session.paint_to(top, 0.2F, 0.1F, red, 1.F, nullptr, std::nullopt,
                            0x000F));
    session.finish();
    at = session.material_at(top);
    assert(at.color[1] < 100 && at.emission[1] > 180 && at.subsurface > 140);
    const auto bytes = session.material().encode();
    const auto back = dcc::SparseVoxelMaterial::decode(bytes);
    assert(back.sample_count() == session.material().sample_count());
    assert(back.encode() == bytes);
}

// A voxel sculpt is kept as bytes: every density back within 16 bits.
void volume_round_trip() {
    dcc::SculptSession session;
    const auto &before = session.volume();
    const auto bytes = before.encode();
    const auto after = dcc::SparseVoxelVolume::decode(bytes);
    assert(after.voxel_size() == before.voxel_size());
    assert(after.active_voxel_count() == before.active_voxel_count());
    for (const auto &[cell, density] : before.cells())
        assert(std::abs(after.density(cell) - density) < 1.F / 65535.F);
    assert(after.encode() == bytes);
    bool threw = false;
    try {
        static_cast<void>(dcc::SparseVoxelVolume::decode(
            std::span(bytes).first(bytes.size() - 1)));
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    assert(threw);
}

void remesh_grid_history() {
    dcc::SculptSession session;
    const auto initial = session.volume().cells();
    const dcc::VoxelPbr red{{220, 30, 40, 255}, 180, 60};
    session.begin();
    assert(session.paint_to({0.F, 0.45F, 0.F}, 0.2F, 0.25F, red, 1.F));
    session.finish();
    const auto painted = session.material().encode();
    const float old_step = session.volume().voxel_size();
    const float old_min = session.brush_min();
    const auto mesh = session.mesh();
    auto next = dcc::SparseVoxelVolume::voxelize(mesh, old_step * 0.5F);
    const auto next_cells = next.cells();
    auto material = session.material().resampled(old_step, next.voxel_size());
    const auto next_paint = material.encode();
    assert(session.replace_volume(std::move(next), std::move(material)));
    assert(session.volume().cells() == next_cells);
    assert(session.material().encode() == next_paint);
    assert(session.brush_min() == old_min * 0.5F);
    assert(session.take_chunk_changes().rebuilt);
    assert(session.undo());
    assert(session.volume().voxel_size() == old_step);
    assert(session.volume().cells() == initial);
    assert(session.material().encode() == painted);
    assert(session.take_chunk_changes().rebuilt);
    assert(session.brush_min() == old_min);
    assert(session.undo()); // Paint stroke before the grid change.
    assert(session.material().empty());
    assert(session.redo() && session.redo());
    assert(session.volume().cells() == next_cells);
    assert(session.material().encode() == next_paint);
    session.begin();
    assert(!session.replace_volume(dcc::SparseVoxelVolume{1.F}, {}));
    session.finish();
    assert(session.volume().cells() == next_cells);
}

// A session placed in a frame keeps its grid in the frame's own terms and
// takes and gives the world: a dab, a mirror, a stamp, paint and the mesh
// all land where the same edit lands on an unplaced session, carried by the
// frame. This is what lets an object move between sessions without its
// voxels being remade.
void framed_session() {
    dcc::SymmetryFrame frame;
    frame.origin = {4.F, -2.F, 8.F};
    // A quarter turn about z: exact in floats.
    frame.axes = {dcc::Vec3{0.F, 1.F, 0.F}, dcc::Vec3{-1.F, 0.F, 0.F},
                  dcc::Vec3{0.F, 0.F, 1.F}};
    dcc::SculptSession plain;
    dcc::SculptSession placed;
    placed.set_frame(frame);
    const auto near = [](dcc::Vec3 a, dcc::Vec3 b) {
        return std::abs(a.x - b.x) < 1e-4F && std::abs(a.y - b.y) < 1e-4F &&
               std::abs(a.z - b.z) < 1e-4F;
    };
    // Rays.
    const auto local_hit = plain.hit({0.F, 0.F, 3.F}, {0.F, 0.F, -1.F});
    const auto world_hit = placed.hit(frame.world_point({0.F, 0.F, 3.F}),
                                      frame.world_vector({0.F, 0.F, -1.F}));
    assert(local_hit && world_hit &&
           near(*world_hit, frame.world_point(*local_hit)));
    assert(near(placed.surface_normal(*world_hit),
                frame.world_vector(plain.surface_normal(*local_hit))));
    // A mirrored dab: mirror about the object's own x, given in the world.
    dcc::SculptBrush brush;
    brush.radius = 0.2F;
    brush.symmetry_x = true;
    // Dyadic, so the frame carries every point exactly.
    const dcc::Vec3 at{0.25F, 0.3125F, 0.25F};
    plain.begin();
    assert(plain.dab(at, brush));
    plain.finish();
    brush.symmetry_frame = frame;
    placed.begin();
    assert(placed.dab(frame.world_point(at), brush));
    placed.finish();
    // A stamp.
    dcc::ShapeStamp stamp;
    stamp.shape = dcc::StampShape::box;
    stamp.center = {0.125F, -0.375F, 0.F};
    stamp.extent = {0.15F, 0.1F, 0.2F};
    assert(plain.stamp_preview(stamp) && plain.stamp_commit());
    auto moved = stamp;
    moved.center = frame.world_point(stamp.center);
    moved.axis_x = frame.world_vector(stamp.axis_x);
    moved.axis_y = frame.world_vector(stamp.axis_y);
    moved.axis_z = frame.world_vector(stamp.axis_z);
    assert(placed.stamp_preview(moved) && placed.stamp_commit());
    // Paint, read back at a world point.
    const dcc::VoxelPbr red{{220, 30, 40, 255}, 180, 60};
    plain.begin();
    assert(plain.paint_to({0.F, 0.4375F, 0.F}, 0.2F, 0.25F, red, 1.F));
    plain.finish();
    placed.begin();
    assert(placed.paint_to(frame.world_point({0.F, 0.4375F, 0.F}), 0.2F, 0.25F,
                           red, 1.F));
    placed.finish();
    // The grids are the same grid.
    const auto a = plain.volume().cells();
    const auto b = placed.volume().cells();
    assert(a.size() == b.size());
    for (const auto &[cell, density] : a) {
        const auto other = b.find(cell);
        assert(other != b.end() && std::abs(other->second - density) < 1e-5F);
    }
    assert(plain.material().encode() == placed.material().encode());
    assert(placed.material_at(frame.world_point({0.F, 0.4375F, 0.F})).color ==
           plain.material_at({0.F, 0.4375F, 0.F}).color);
    // The mesh comes out in the world; local_mesh in the grid.
    const auto local = plain.mesh();
    const auto world = placed.mesh();
    assert(same_mesh(placed.local_mesh(), local));
    assert(world.vertices.size() == local.vertices.size());
    for (std::size_t i = 0; i < local.vertices.size(); ++i) {
        assert(near(world.vertices[i].position,
                    frame.world_point(local.vertices[i].position)));
        assert(near(world.vertices[i].normal,
                    frame.world_vector(local.vertices[i].normal)));
    }
    // A tube's tip is reported in the world.
    placed.begin();
    static_cast<void>(
        placed.tube_to(frame.world_point({0.F, 0.5F, 0.F}), 0.1F, false));
    const auto tip = placed.tube_tip();
    assert(tip && near(tip->first, frame.world_point({0.F, 0.5F, 0.F})));
    placed.finish();
}

// A row of stamps laid along a drag is one undo record, stands on the form
// as it was before the drag, and turns to follow it.
void stamps_along_a_stroke() {
    // stamp_angle_toward turns orient_stamp's x axis onto the heading.
    for (const dcc::Vec3 normal :
         {dcc::Vec3{0.F, 1.F, 0.F}, dcc::Vec3{1.F, 0.F, 0.F},
          dcc::Vec3{0.F, 0.6F, 0.8F}}) {
        const dcc::Vec3 heading{0.3F, -0.48F, 0.36F};
        const float angle = dcc::stamp_angle_toward(normal, heading);
        const auto stamp = dcc::orient_stamp(dcc::StampShape::box, {}, normal,
                                             1.F, angle, false);
        // The heading, flattened across the normal, then unit.
        const float n =
            heading.x * normal.x + heading.y * normal.y + heading.z * normal.z;
        dcc::Vec3 flat{heading.x - normal.x * n, heading.y - normal.y * n,
                       heading.z - normal.z * n};
        const float len =
            std::sqrt(flat.x * flat.x + flat.y * flat.y + flat.z * flat.z);
        flat = {flat.x / len, flat.y / len, flat.z / len};
        assert(std::abs(stamp.axis_x.x - flat.x) < 1e-4F &&
               std::abs(stamp.axis_x.y - flat.y) < 1e-4F &&
               std::abs(stamp.axis_x.z - flat.z) < 1e-4F);
    }
    assert(dcc::stamp_angle_toward({0.F, 1.F, 0.F}, {0.F, 2.F, 0.F}) == 0.F);

    dcc::SculptSession session;
    const auto before = dcc::export_obj(session.mesh());
    const auto top = session.hit({0, 0, 3}, {0, 0, -1});
    assert(top);
    const auto sphere_at = [](dcc::Vec3 at) {
        dcc::ShapeStamp stamp;
        stamp.shape = dcc::StampShape::sphere;
        stamp.center = at;
        stamp.extent = {0.08F, 0.08F, 0.08F};
        return stamp;
    };
    // Only inside an open stroke.
    assert(!session.stamp_in_stroke(sphere_at(*top)));
    session.begin();
    assert(session.stamp_in_stroke(sphere_at(*top)));
    // Its own clay does not tip the next stamp: the normal is the form's.
    assert(session.surface_normal(*top).z > 0.99F);
    for (const float x : {0.15F, 0.3F})
        if (const auto on = session.hit({x, 0.F, 3.F}, {0, 0, -1}))
            assert(session.stamp_in_stroke(sphere_at(*on)));
    session.finish();
    assert(dcc::export_obj(session.mesh()) != before);
    assert(session.undo());
    assert(dcc::export_obj(session.mesh()) == before);
    assert(!session.undo());
}

// A live stroke hands apply_sculpt_stroke a dab at a time; lead_in is what
// turns a follow-stroke alpha on that dab.
void alpha_follows_lead_in() {
    dcc::SculptSession session;
    const auto top = session.hit({0, 0, 3}, {0, 0, -1});
    assert(top);
    dcc::SculptBrush brush;
    brush.radius = 0.2F;
    brush.spacing = 2.F;
    // Bright on one half only, so turning it moves where the clay goes.
    brush.alpha = dcc::sculpt_alpha_from_luma(2, 1, {255, 0}, 0.F, 1.F, true);
    const auto print = [&](dcc::Vec3 lead_in) {
        auto volume = session.volume();
        const dcc::SculptSample dab{*top, 1.F};
        return dcc::apply_sculpt_stroke(volume, std::span(&dab, 1), brush,
                                        nullptr, nullptr, lead_in)
            .changes;
    };
    // Where the clay goes along x: the bright half of the alpha leads or
    // trails the dab depending on the heading, and is off to the side when
    // the heading is along y.
    const auto lean_x = [&](dcc::Vec3 lead_in) {
        double sum = 0.0, weight = 0.0;
        for (const auto &c : print(lead_in)) {
            const double moved = std::abs(static_cast<double>(c.after) -
                                          static_cast<double>(c.before));
            sum += c.cell.x * moved;
            weight += moved;
        }
        assert(weight > 0.0);
        return sum / weight;
    };
    const double east = lean_x({1.F, 0.F, 0.F});
    const double west = lean_x({-1.F, 0.F, 0.F});
    const double north = lean_x({0.F, 1.F, 0.F});
    assert(std::abs(east - west) > 0.5);
    assert(std::abs(north - 0.5 * (east + west)) <
           0.25 * std::abs(east - west));
}

// Voxel grab: the clay under the anchor follows the pointer, the result
// depends only on where the pointer is, dragging back restores the clay,
// one drag is one undo record, and voxel paint travels with the clay.
void voxel_grab() {
    const auto top_height = [](const dcc::SculptSession &s) {
        const auto hit = s.hit({0.F, 3.F, 0.F}, {0.F, -1.F, 0.F});
        assert(hit);
        return hit->y;
    };
    dcc::SculptSession session; // the starter sphere, radius 0.45
    const auto start = session.volume().encode();
    const dcc::Vec3 top{0.F, 0.45F, 0.F};
    session.begin();
    assert(session.grab_begin(top, 0.3F));
    assert(session.grab_to({0.F, 0.8F, 0.F}));
    const float pulled = top_height(session);
    assert(pulled > 0.7F && pulled < 0.85F);
    // Back to where it took hold: the clay is as it was.
    static_cast<void>(session.grab_to(top));
    assert(session.volume().encode() == start);
    session.finish();
    assert(!session.undo());

    // Path independence: straight there, or by way of somewhere else.
    dcc::SculptSession direct, detour;
    for (auto *s : {&direct, &detour}) {
        s->begin();
        assert(s->grab_begin(top, 0.3F));
    }
    assert(direct.grab_to({0.1F, 0.7F, 0.F}));
    assert(detour.grab_to({-0.2F, 0.9F, 0.1F}));
    assert(detour.grab_to({0.1F, 0.7F, 0.F}));
    assert(direct.volume().encode() == detour.volume().encode());
    direct.finish();
    detour.finish();

    // A long pull stretches a horn out rather than folding: the tip
    // reaches near the pointer.
    dcc::SculptSession horn;
    horn.begin();
    assert(horn.grab_begin(top, 0.3F));
    assert(horn.grab_to({0.F, 1.5F, 0.F}));
    horn.finish();
    const float tip = top_height(horn);
    assert(tip > 1.3F);
    // The horn is one piece with the sphere.
    assert(horn.volume().pieces().size() == 1);
    assert(horn.undo());
    assert(horn.volume().encode() == start);
    assert(horn.redo());

    // Paint at the top rides up with it.
    dcc::SculptSession paint;
    const dcc::VoxelPbr red{{220, 30, 30, 255}, 0, 60};
    paint.begin();
    assert(paint.paint_to(top, 0.2F, 0.25F, red, 1.F));
    paint.finish();
    paint.begin();
    assert(paint.grab_begin(top, 0.3F));
    assert(paint.grab_to({0.F, 0.8F, 0.F}));
    paint.finish();
    const auto new_top = paint.hit({0.F, 3.F, 0.F}, {0.F, -1.F, 0.F});
    assert(new_top);
    const auto shown =
        paint.material_at({new_top->x, new_top->y - 0.03F, new_top->z});
    assert(shown.color[0] > 150 && shown.color[2] < 100);

    // Mirrored across x: a grab off-centre pulls both sides alike. The
    // starter sphere is centred on a cell centre, half a voxel off the
    // origin, so the mirror goes through its centre.
    const float c = 0.5F * dcc::kSculptVoxelSize;
    dcc::SculptSession mirrored;
    dcc::SculptBrush symmetric;
    symmetric.symmetry_x = true;
    symmetric.symmetry_frame.origin = {c, c, c};
    mirrored.begin();
    assert(mirrored.grab_begin({c + 0.3F, c + 0.34F, c}, 0.2F, &symmetric));
    assert(mirrored.grab_to({c + 0.5F, c + 0.5F, c}));
    mirrored.finish();
    const auto right = mirrored.hit({c + 0.3F, 3.F, c}, {0.F, -1.F, 0.F});
    const auto left = mirrored.hit({c - 0.3F, 3.F, c}, {0.F, -1.F, 0.F});
    std::cout << "voxel grab mirror: " << (right ? right->y : -1.F) << " "
              << (left ? left->y : -1.F) << '\n';
    // Both sides rose well above the sphere (0.335 there), and alike.
    assert(right && left && right->y > c + 0.42F);
    assert(std::abs(right->y - left->y) < 0.002F);
    std::cout << "voxel grab: top " << pulled << ", horn tip " << tip << '\n';
}

// What a drag costs on a fine grid, as the viewport sees it: a pull and the
// remesh of the chunks it moved, per frame. Printed, not asserted.
void voxel_grab_timing() {
    const float voxel = 0.0104F;
    dcc::SparseVoxelVolume volume(voxel);
    const int n = 52;
    for (int z = -n; z <= n; ++z)
        for (int y = -n; y <= n; ++y)
            for (int x = -n; x <= n; ++x) {
                const float r =
                    voxel *
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                if (const float d = dcc::sculpt_density_of((0.5F - r) / voxel);
                    d > 0.F)
                    volume.set_density({x, y, z}, d);
            }
    dcc::SculptSession session(std::move(volume));
    static_cast<void>(session.take_chunk_changes());
    using Clock = std::chrono::steady_clock;
    session.begin();
    assert(session.grab_begin({0.F, 0.5F, 0.F}, 0.3F));
    double grab_ms = 0, mesh_ms = 0, worst = 0;
    const int frames = 30;
    for (int f = 1; f <= frames; ++f) {
        const auto t0 = Clock::now();
        static_cast<void>(session.grab_to(
            {0.F, 0.5F + 1.F * static_cast<float>(f) / frames, 0.F}));
        const auto t1 = Clock::now();
        const auto changes = session.take_chunk_changes();
        for (const auto key : changes.keys)
            static_cast<void>(session.chunk(key));
        const auto t2 = Clock::now();
        const double g =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double m =
            std::chrono::duration<double, std::milli>(t2 - t1).count();
        grab_ms += g;
        mesh_ms += m;
        worst = std::max(worst, g + m);
    }
    const auto t3 = Clock::now();
    session.finish();
    const double finish_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - t3).count();
    std::cerr << "voxel grab timing: finish " << finish_ms << " ms\n";
    std::cerr << "voxel grab timing: grab " << grab_ms / frames
              << " ms/frame, remesh " << mesh_ms / frames
              << " ms/frame, worst frame " << worst << " ms\n";
}
// A height stamp lays one dab a press: dragging on adds nothing, so its
// height never stacks; the next press stamps again.
void height_stamp_once() {
    dcc::SculptSession session; // the starter sphere, radius 0.45
    dcc::SculptBrush stamp{dcc::SculptBrushMode::height_stamp, 0.15F, 0.5F};
    session.begin();
    assert(session.dab({0.F, 0.45F, 0.F}, stamp));
    assert(!session.dab({0.05F, 0.448F, 0.F}, stamp));
    assert(!session.dab({0.15F, 0.43F, 0.F}, stamp));
    session.finish();
    session.begin();
    assert(session.dab({0.15F, 0.43F, 0.F}, stamp));
    session.finish();

    // Dragged out: each preview replaces the last, so a wide then a narrow
    // drag leaves exactly what a narrow stamp alone leaves; commit is one
    // undo record and cancel puts the clay back.
    const auto top = [](const dcc::SculptSession &s, float x) {
        const auto hit = s.hit({x, 3.F, 0.F}, {0.F, -1.F, 0.F});
        assert(hit);
        return hit->y;
    };
    dcc::SculptSession dragged, direct;
    const float before = top(dragged, 0.1F);
    auto wide = stamp, narrow = stamp;
    wide.radius = 0.3F;
    narrow.radius = 0.08F;
    assert(dragged.height_stamp_preview({0.F, 0.45F, 0.F}, wide));
    assert(top(dragged, 0.1F) > before + 0.02F); // inside the wide one
    assert(dragged.height_stamp_preview({0.F, 0.45F, 0.F}, narrow));
    assert(std::abs(top(dragged, 0.1F) - before) < 0.01F); // outside now
    assert(dragged.stamp_commit());
    assert(direct.height_stamp_preview({0.F, 0.45F, 0.F}, narrow));
    assert(direct.stamp_commit());
    assert(dcc::export_obj(dragged.mesh()) == dcc::export_obj(direct.mesh()));
    const float raised = top(dragged, 0.F);
    assert(raised > 0.45F + 0.02F);
    assert(dragged.undo());
    assert(std::abs(top(dragged, 0.F) - top(dcc::SculptSession{}, 0.F)) <
           1e-4F);
    assert(dragged.height_stamp_preview({0.F, 0.45F, 0.F}, narrow));
    dragged.stamp_cancel();
    assert(std::abs(top(dragged, 0.F) - top(dcc::SculptSession{}, 0.F)) <
           1e-4F);
}

// Past stamp_preview_max the viewport shows only a stamp's outline; the
// reach it measures by is the stamp's largest half-extent (a torus's ring
// and tube together), and such a stamp still applies when written.
void large_stamp_reach() {
    dcc::SculptSession session;
    const float voxel = session.volume().voxel_size();
    assert(std::abs(session.stamp_preview_max() -
                    dcc::kSculptStampPreviewVoxels * voxel) < 1e-6F);
    auto sphere =
        dcc::orient_stamp(dcc::StampShape::sphere, {0.F, 0.45F, 0.F},
                          {0.F, 1.F, 0.F}, 220.F * voxel, 0.F, false);
    assert(std::abs(dcc::stamp_reach(sphere) - 110.F * voxel) < 1e-4F);
    assert(dcc::stamp_reach(sphere) > session.stamp_preview_max());
    auto torus = sphere;
    torus.shape = dcc::StampShape::torus;
    torus.extent = {3.F, 1.F, 3.F};
    assert(dcc::stamp_reach(torus) == 4.F);
    assert(session.stamp_preview(sphere));
    assert(session.stamp_commit());
    assert(session.undo());
}

int main() {
    voxel_grab();
    height_stamp_once();
    large_stamp_reach();
    voxel_grab_timing();
    stamps_along_a_stroke();
    alpha_follows_lead_in();
    framed_session();
    remesh_grid_history();
    loose_pieces();
    volumetric_paint();
    volume_round_trip();
    paint_channels();
    dcc::SculptSession session;
    const auto original = dcc::export_obj(session.mesh());
    const auto hit = session.hit({0, 0, 3}, {0, 0, -1});
    assert(hit && hit->z > 0.3F && hit->z < 0.6F);
    assert(!session.hit({3, 3, 3}, {0, 0, -1}));
    // The normal at a hit on the starter sphere points back out along the ray.
    assert(session.surface_normal(*hit).z > 0.99F);

    // A transferred surface mask protects voxel edits. Fully protected changes
    // disappear from the transaction, so they add neither geometry nor undo.
    dcc::SculptSession protected_session;
    const auto protected_before = dcc::export_obj(protected_session.mesh());
    const auto protected_hit = protected_session.hit({0, 0, 3}, {0, 0, -1});
    assert(protected_hit);
    protected_session.set_mask_sampler([](dcc::Vec3) { return 1.F; });
    protected_session.begin();
    assert(!protected_session.dab(
        *protected_hit,
        dcc::SculptBrush{dcc::SculptBrushMode::add, 0.2F, 0.5F}));
    protected_session.finish();
    assert(dcc::export_obj(protected_session.mesh()) == protected_before);
    assert(!protected_session.undo());
    protected_session.set_mask_sampler([](dcc::Vec3) { return 0.F; });
    protected_session.begin();
    assert(protected_session.dab(
        *protected_hit,
        dcc::SculptBrush{dcc::SculptBrushMode::add, 0.2F, 0.5F}));
    protected_session.finish();
    assert(dcc::export_obj(protected_session.mesh()) != protected_before);

    // Stroke points normalize the pick ray and reject degenerate rays before
    // creating an anchor. A held pointer follows the original surface only up
    // to one brush radius, even after the previous dab has pushed that surface
    // toward the camera.
    dcc::SculptSession stroke_session;
    assert(!stroke_session.stroke_point({0, 0, 3}, {0, 0, 0}, 0.2F));
    stroke_session.begin();
    const dcc::Vec3 stroke_origin{0, 0, 3};
    const dcc::Vec3 stroke_direction{0, 0, -1};
    const auto first =
        stroke_session.stroke_point(stroke_origin, stroke_direction, 0.2F);
    assert(first);
    const float anchor_depth =
        ray_depth(*first, stroke_origin, stroke_direction);
    dcc::SculptBrush stroke_brush{dcc::SculptBrushMode::add, 0.2F, 0.5F,
                                  0.35F};
    assert(stroke_session.dab(*first, stroke_brush));
    const auto raw_after_dab =
        stroke_session.hit(stroke_origin, stroke_direction);
    const auto clamped =
        stroke_session.stroke_point(stroke_origin, stroke_direction, 0.2F);
    assert(raw_after_dab && clamped);
    const float raw_depth =
        ray_depth(*raw_after_dab, stroke_origin, stroke_direction);
    const float clamped_depth =
        ray_depth(*clamped, stroke_origin, stroke_direction);
    assert(raw_depth < anchor_depth - 1e-3F);
    assert(clamped_depth >= anchor_depth - 0.2F - 1e-4F);
    assert(std::abs(clamped_depth - anchor_depth) < 1e-4F);
    for (int i = 0; i < 100; ++i) {
        const auto point =
            stroke_session.stroke_point(stroke_origin, stroke_direction, 0.2F);
        assert(point && near_point(*point, *first));
        assert(!stroke_session.dab(*point, stroke_brush));
    }

    // Turned rays also follow the pre-stroke surface.
    const dcc::Vec3 turned_direction{0.1F, 0, -1.F};
    const auto turned_raw =
        stroke_session.hit(stroke_origin, turned_direction);
    const auto turned =
        stroke_session.stroke_point(stroke_origin, turned_direction, 0.2F);
    assert(turned_raw && turned);
    dcc::SculptSession untouched;
    const auto original_turned =
        untouched.hit(stroke_origin, turned_direction);
    assert(original_turned && near_point(*turned, *original_turned));
    // Orthographic pointer motion changes the origin rather than the
    // direction.
    const dcc::Vec3 shifted_origin{0.02F, 0, 3};
    const auto shifted =
        stroke_session.stroke_point(shifted_origin, stroke_direction, 0.2F);
    const auto original_shifted =
        untouched.hit(shifted_origin, stroke_direction);
    assert(shifted && original_shifted &&
           near_point(*shifted, *original_shifted));
    assert(
        !stroke_session.dab(*shifted, stroke_brush)); // below radius * spacing
    stroke_session.finish();

    dcc::SculptBrush brush;
    brush.radius = 0.2F;
    session.begin();
    assert(session.dab(*hit, brush));
    // The readout: what that dab did, in cells and in surface travel.
    assert(session.last_effect().cells > 0 &&
           session.last_effect().peak > 0.F &&
           session.last_effect().peak < brush.radius);
    assert(!session.dab({100, 0, 0}, brush));
    assert(
        !session.dab({0, 0, std::numeric_limits<float>::quiet_NaN()}, brush));
    assert(!session.undo());
    session.finish();
    const auto painted = dcc::export_obj(session.mesh());
    assert(painted != original);
    assert(session.undo());
    assert(dcc::export_obj(session.mesh()) == original);
    assert(session.redo());
    assert(dcc::export_obj(session.mesh()) == painted);
    session.begin();
    brush.mode = dcc::SculptBrushMode::subtract;
    assert(session.dab(*hit, brush));
    session.finish();
    assert(session.undo());
    assert(dcc::export_obj(session.mesh()) == painted);
    session.begin();
    brush.mode = dcc::SculptBrushMode::smooth;
    assert(session.dab(*hit, brush));
    session.finish();
    assert(!session.redo());
    assert(session.undo());
    assert(dcc::export_obj(session.mesh()) == painted);
    assert(same_mesh(session.mesh(), session.mesh_full()));
    assert(session.volume().dirty_brick_count() == 0);

    // A whole stroke, remeshed after every dab, stays pinned to the oracle.
    // The walk crosses brick seams and reaches the workspace edge, where the
    // dab is refused.
    const auto before_stroke = session.revision();
    session.begin();
    for (int i = 0; i < 24; ++i) {
        const float angle = static_cast<float>(i) * 0.37F;
        const dcc::Vec3 p{0.55F * std::cos(angle), 0.55F * std::sin(angle),
                          0.3F};
        if (!session.dab(p, brush))
            continue;
        assert(same_mesh(session.mesh(), session.mesh_full()));
    }
    // No workspace wall: the brush works wherever the surface is, and a dab is
    // refused only when it is nowhere near the content.
    dcc::SculptBrush wall{dcc::SculptBrushMode::add, 0.2F};
    assert(session.dab({0.5F, 0.2F, 0.3F}, wall));
    assert(!session.dab({5.0F, 0, 0}, brush));
    session.finish();
    assert(session.revision() > before_stroke);
    // Undo and redo replay densities rather than geometry, so they must dirty
    // the same bricks the stroke did.
    assert(session.undo());
    assert(same_mesh(session.mesh(), session.mesh_full()));
    assert(session.redo());
    assert(same_mesh(session.mesh(), session.mesh_full()));

    // Welded and watertight: every edge of the interactive mesh has two
    // triangles.
    const auto welded = session.mesh();
    assert(welded.vertices.size() * 3 < welded.indices.size());
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    for (std::size_t i = 0; i < welded.indices.size(); i += 3)
        for (std::size_t j = 0; j < 3; ++j) {
            auto a = welded.indices[i + j],
                 b = welded.indices[i + (j + 1) % 3];
            if (b < a)
                std::swap(a, b);
            ++edges[{a, b}];
        }
    for (const auto &[edge, count] : edges) {
        static_cast<void>(edge);
        assert(count == 2);
    }

    // A sculpt twenty units from the origin: the old two-unit workspace could
    // not raycast it or dab on it at all.
    dcc::SparseVoxelVolume far_volume(0.05F);
    for (int z = -8; z <= 8; ++z)
        for (int y = -8; y <= 8; ++y)
            for (int x = -8; x <= 8; ++x) {
                const float d =
                    5.F - std::sqrt(static_cast<float>(x * x + y * y + z * z));
                if (const float density = dcc::sculpt_density_of(d);
                    density > 0.F)
                    far_volume.set_density({400 + x, y, z}, density);
            }
    dcc::SculptSession far(far_volume);
    const auto far_hit = far.hit({20.F, 0.F, 5.F}, {0, 0, -1});
    assert(far_hit && std::abs(far_hit->x - 20.F) < 0.1F &&
           far_hit->z > 0.2F && far_hit->z < 0.3F);
    far.begin();
    assert(far.dab(*far_hit,
                   dcc::SculptBrush{dcc::SculptBrushMode::add, 0.2F, 0.3F}));
    far.finish();
    assert(same_mesh(far.mesh(), far.mesh_full()));
    // Brush limits follow the voxel size rather than a fixed world range.
    assert(std::abs(far.brush_max() - dcc::kSculptBrushMaxVoxels * 0.05F) <
           1e-6F);
    assert(std::abs(far.brush_min() - dcc::kSculptBrushMinVoxels * 0.05F) <
           1e-6F);
    std::cout << "sculpt session tests passed\n";
}
