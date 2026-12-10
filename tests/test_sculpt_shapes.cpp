// Shape tools, measured: stamped volumes against the analytic ones, rotation,
// subtraction, the live preview replacing itself exactly, and tubes whose
// radius follows pressure.
#include "dcc/sculpt_session.hpp"
#include "dcc/sculpt_shapes.hpp"
#include "dcc/stamp_import.hpp"
#include <cstdio>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {
using namespace dcc;
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "shape tool test failed at line %u\n",
                     static_cast<unsigned>(where.line()));
        std::fflush(stderr);
        throw std::runtime_error("shape tool test failed at line " +
                                 std::to_string(where.line()));
    }
}
double volume_of(const SparseVoxelVolume &v) {
    std::size_t solid = 0;
    for (const auto &[cell, density] : v.cells()) {
        static_cast<void>(cell);
        if (density >= 0.5F)
            ++solid;
    }
    const double s = v.voxel_size();
    return static_cast<double>(solid) * s * s * s;
}
bool near(double measured, double expected, double tolerance,
          const char *what) {
    std::cout << "  " << what << ": " << measured << " vs " << expected << " ("
              << 100.0 * (measured / expected - 1.0) << "%)\n";
    return std::abs(measured / expected - 1.0) < tolerance;
}
float at(const SparseVoxelVolume &v, Vec3 p) {
    const float s = v.voxel_size();
    return v.density({static_cast<std::int32_t>(std::floor(p.x / s)),
                      static_cast<std::int32_t>(std::floor(p.y / s)),
                      static_cast<std::int32_t>(std::floor(p.z / s))});
}
} // namespace

int main() {
    constexpr double pi = std::numbers::pi;
    const float voxel = 0.02F;
    const auto stamped = [&](StampShape shape, Vec3 extent) {
        SparseVoxelVolume v(voxel);
        ShapeStamp s;
        s.shape = shape;
        s.extent = extent;
        (void)apply_stamp(v, s);
        return v;
    };
    // Every shape encloses its analytic volume.
    require(near(volume_of(stamped(StampShape::sphere, {0.3F, 0, 0})),
                 4.0 / 3.0 * pi * 0.027, 0.03, "sphere"));
    require(near(volume_of(stamped(StampShape::box, {0.3F, 0.2F, 0.1F})),
                 8.0 * 0.3 * 0.2 * 0.1, 0.05, "box"));
    require(near(volume_of(stamped(StampShape::cylinder, {0.2F, 0.3F, 0})),
                 pi * 0.04 * 0.6, 0.04, "cylinder"));
    require(near(volume_of(stamped(StampShape::cone, {0.25F, 0.3F, 0})),
                 pi * 0.0625 * 0.6 / 3.0, 0.05, "cone"));
    {
        // A cone stands on the surface point: base a tenth of its height
        // below, point out along the normal. Other shapes stay centred.
        const auto cone = orient_stamp(StampShape::cone, {1.F, 2.F, 3.F},
                                       {0, 0, 1}, 0.6F, 0.F, false);
        require(std::abs(cone.center.z - (3.F + 0.24F)) < 1e-5F &&
                std::abs(cone.center.x - 1.F) < 1e-6F);
        require(std::abs(cone.center.z - cone.extent.y - (3.F - 0.06F)) <
                1e-5F);
        const auto ball = orient_stamp(StampShape::sphere, {1.F, 2.F, 3.F},
                                       {0, 0, 1}, 0.6F, 0.F, false);
        require(ball.center.z == 3.F);
    }
    {
        // A tube drawn on clay joins it with a fillet: the crease fills in.
        // Split into segments it matches one unbroken segment exactly, so
        // the joins between segments never bead.
        const float v = 0.02F;
        const auto slab = [&] {
            SparseVoxelVolume out(v);
            ShapeStamp floor;
            floor.shape = StampShape::box;
            floor.extent = {0.5F, 0.1F, 0.5F};
            (void)apply_stamp(out, floor);
            return out;
        };
        SparseVoxelVolume hard = slab(), one = slab(), split = slab();
        (void)apply_tube(hard, {-0.2F, 0.1F, 0}, 0.06F, {0.2F, 0.1F, 0}, 0.06F,
                         false);
        // The clay before the stroke, as the session reports it.
        const SparseVoxelVolume base = slab();
        TubeBlend whole, parts;
        whole.fillet = parts.fillet = 2.F;
        whole.before = parts.before = [&base](VoxelCoord c) {
            return std::optional<float>(base.density(c));
        };
        (void)apply_tube(one, {-0.2F, 0.1F, 0}, 0.06F, {0.2F, 0.1F, 0}, 0.06F,
                         false, &whole);
        for (int k = 0; k < 4; ++k) {
            const float x0 = -0.2F + 0.1F * static_cast<float>(k);
            (void)apply_tube(split, {x0, 0.1F, 0}, 0.06F, {x0 + 0.1F, 0.1F, 0},
                             0.06F, false, &parts);
        }
        bool filled = false;
        for (const auto &[cell, density] : one.cells()) {
            require(std::abs(split.density(cell) - density) < 1e-6F);
            filled = filled || density > hard.density(cell) + 0.01F;
            require(density >= hard.density(cell));
        }
        for (const auto &[cell, density] : split.cells())
            require(std::abs(one.density(cell) - density) < 1e-6F);
        require(filled);
        // Away from the clay the tube is the hard tube: its top is where
        // it was.
        const VoxelCoord top{0, static_cast<std::int32_t>(0.16F / v), 0};
        require(std::abs(one.density(top) - hard.density(top)) < 1e-6F);
    }
    {
        // Stamp blend: a sphere half sunk in a slab grows out of it with a
        // fillet instead of a crease, carving rounds its rim, and a saved
        // stamp blends as a primitive does.
        const float v = 0.02F;
        const auto slab = [&] {
            SparseVoxelVolume out(v);
            ShapeStamp floor;
            floor.shape = StampShape::box;
            floor.extent = {0.6F, 0.1F, 0.6F};
            (void)apply_stamp(out, floor);
            return out;
        };
        const auto ball = [&](float blend, bool subtract) {
            ShapeStamp s;
            s.shape = StampShape::sphere;
            s.center = {0, 0.1F, 0};
            s.extent = {0.2F, 0.2F, 0.2F};
            s.blend = blend;
            s.subtract = subtract;
            return s;
        };
        SparseVoxelVolume hard = slab(), soft = slab();
        (void)apply_stamp(hard, ball(0.F, false));
        (void)apply_stamp(soft, ball(1.F, false));
        // Beside the crease: outside both with a hard join, inside the
        // fillet with a blend of ten voxels.
        require(hard.density({11, 6, 0}) < 0.5F);
        require(soft.density({11, 6, 0}) > 0.5F);
        for (const auto &[cell, density] : hard.cells())
            require(soft.density(cell) >= density);
        // Above the slab's stored band the clay's distance is carried
        // outward, so the fillet is what the true distances give, not the
        // over-fill a clamped band would.
        const auto blended = [](float a, float b, float k) {
            const float h = std::max(k - std::abs(a - b), 0.F) / k;
            return std::max(a, b) + h * h * k * 0.25F;
        };
        const float sphere = -(std::hypot(0.21F, 0.09F, 0.01F) - 0.2F) / v;
        const float above = -(0.19F - 0.1F) / v;
        const float expected = sculpt_density_of(blended(sphere, above, 10.F));
        require(std::abs(soft.density({10, 9, 0}) - expected) < 0.03F);
        require(soft.density({10, 9, 0}) < 0.5F);
        // Carving: the rim is rounded away.
        SparseVoxelVolume cut = slab(), round = slab();
        (void)apply_stamp(cut, ball(0.F, true));
        (void)apply_stamp(round, ball(1.F, true));
        require(cut.density({11, 4, 0}) > 0.5F);
        require(round.density({11, 4, 0}) < 0.5F);
        // A saved stamp of the same ball blends the same way.
        SparseVoxelVolume own(v);
        ShapeStamp alone = ball(0.F, false);
        alone.center = {};
        (void)apply_stamp(own, alone);
        ShapeStamp saved = ball(1.F, false);
        saved.source = capture_voxel_stamp(own);
        saved.extent = {saved.source->half_size, saved.source->half_size,
                        saved.source->half_size};
        SparseVoxelVolume kit = slab();
        (void)apply_stamp(kit, saved);
        require(kit.density({11, 6, 0}) > 0.5F);
    }
    {
        // Kitbash parts: a mesh, or an OBJ on disk, becomes a voxel stamp
        // sized to the part, which stamps into clay like a captured one.
        const auto box_mesh = [](Vec3 h) {
            Mesh m{MeshId{1}, "part"};
            for (int k = 0; k < 8; ++k)
                m.vertices.push_back({{k & 1 ? h.x : -h.x, k & 2 ? h.y : -h.y,
                                       k & 4 ? h.z : -h.z},
                                      {}});
            m.indices = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
                         2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
            return m;
        };
        const auto part = voxel_stamp_from_mesh(box_mesh({0.3F, 0.1F, 0.1F}));
        // Its longest side, 0.6, spans the default resolution.
        require(std::abs(part->volume.voxel_size() -
                         0.6F / static_cast<float>(kStampImportResolution)) <
                1e-6F);
        require(std::abs(part->half_size - 0.3F) < 0.02F);
        // It reaches 0.1 below its centre along its own up, so it can stand
        // on a surface.
        require(std::abs(part->below - 0.1F) < 0.01F);
        require(part->volume.active_voxel_count() > 0);
        const auto obj = std::filesystem::temp_directory_path() /
                         "formwright_stamp_import_test.obj";
        {
            std::ofstream out(obj);
            const auto m = box_mesh({0.2F, 0.2F, 0.4F});
            for (const auto &vertex : m.vertices)
                out << "v " << vertex.position.x << ' ' << vertex.position.y
                    << ' ' << vertex.position.z << '\n';
            for (std::size_t i = 0; i < m.indices.size(); i += 3)
                out << "f " << m.indices[i] + 1 << ' ' << m.indices[i + 1] + 1
                    << ' ' << m.indices[i + 2] + 1 << '\n';
        }
        const auto imported = import_voxel_stamp(obj, 64);
        std::filesystem::remove(obj);
        require(imported->volume.active_voxel_count() > 0);
        SparseVoxelVolume clay(0.02F);
        ShapeStamp kit;
        kit.source = imported;
        kit.extent = {0.2F, 0.2F, 0.2F};
        kit.blend = 0.3F;
        require(!apply_stamp(clay, kit).changes.empty());
        require(clay.density({0, 0, 0}) > 0.5F);
        // The library's thumbnail: the solid in the middle, lit from one
        // side, nothing in the corners.
        const auto thumb = render_stamp_thumbnail(*imported, 32);
        require(thumb.size() == 32U * 32U * 4U);
        const auto pixel = [&](int x, int y) {
            return &thumb[static_cast<std::size_t>((y * 32 + x) * 4)];
        };
        require(pixel(16, 16)[3] == 255 && pixel(16, 16)[0] > 40);
        require(pixel(0, 0)[3] == 0 && pixel(31, 31)[3] == 0);
        int lit = 0, dark = 255;
        for (int y = 4; y < 28; ++y)
            for (int x = 4; x < 28; ++x)
                if (pixel(x, y)[3] == 255) {
                    lit = std::max(lit, int(pixel(x, y)[0]));
                    dark = std::min(dark, int(pixel(x, y)[0]));
                }
        require(lit - dark > 40);
        // Saved as a library file and read back, it is the same stamp.
        const auto gvs = std::filesystem::temp_directory_path() /
                         "formwright_stamp_import_test.gvs";
        {
            const auto bytes = imported->volume.encode();
            std::ofstream out(gvs, std::ios::binary);
            out.write(reinterpret_cast<const char *>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto reread = read_voxel_stamp_file(gvs);
        std::filesystem::remove(gvs);
        require(reread->volume.active_voxel_count() ==
                    imported->volume.active_voxel_count() &&
                std::abs(reread->half_size - imported->half_size) < 1e-6F);
        bool refused = false;
        try {
            (void)voxel_stamp_from_mesh(Mesh{MeshId{1}, "empty"});
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused);
        refused = false;
        try {
            (void)import_voxel_stamp("not_a_part.txt");
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused);
    }
    {
        // Stamp credits: the sidecar format, badges, licence detection from
        // the files kits ship, and the attribution an export carries.
        StampCredit c;
        c.title = "Horn";
        c.author = "Someone (https://example.org/someone)";
        c.licence = "CC-BY-4.0";
        c.url = "https://example.org/horn";
        c.source = "horn.glb";
        require(parse_stamp_credit(stamp_credit_text(c)) == c);
        const std::vector<StampCredit> two{c, StampCredit{}};
        const auto back = parse_stamp_credits(stamp_credits_text(two));
        require(back.size() == 1 || (back.size() == 2 && back[0] == c));
        require(stamp_licence_badge("CC0-1.0") == "CC0");
        require(stamp_licence_badge("CC-BY-4.0") == "BY");
        require(stamp_licence_badge("CC-BY-NC-SA-4.0") == "BY-NC-SA");
        require(stamp_licence_badge("Own work") == "Own");
        require(stamp_licence_badge("Unknown") == "?");
        require(c.needs_attribution());
        StampCredit free = c;
        free.licence = "CC0-1.0";
        require(!free.needs_attribution());
        free.licence = "Own work";
        require(!free.needs_attribution());
        require(licence_in_text("License: Creative Commons Zero") ==
                "CC0-1.0");
        require(licence_in_text("CC BY-NC-SA 4.0") == "CC-BY-NC-SA-4.0");
        require(licence_in_text("Attribution-ShareAlike 4.0") ==
                "CC-BY-SA-4.0");
        require(licence_in_text("licensed CC-BY 4.0") == "CC-BY-4.0");
        require(licence_in_text("all rights reserved").empty());
        // A Sketchfab download: its license.txt beside the model.
        const auto root =
            std::filesystem::temp_directory_path() / "formwright_credit_test";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "sketchfab");
        std::filesystem::create_directories(root / "kenney" / "Models" /
                                            "OBJ");
        {
            std::ofstream(root / "sketchfab" / "license.txt")
                << "Model Information:\n"
                   "* title:\tEldritch Horn\n"
                   "* source:\thttps://sketchfab.com/3d-models/horn\n"
                   "* author:\tSomeone (https://sketchfab.com/someone)\n\n"
                   "Model License:\n"
                   "* license type:\tCC-BY-4.0 "
                   "(http://creativecommons.org/licenses/by/4.0/)\n";
            std::ofstream(root / "sketchfab" / "scene.gltf") << "{}";
            std::ofstream(root / "kenney" / "License.txt")
                << "Created/distributed by Kenney (www.kenney.nl)\n"
                   "License: (Creative Commons Zero, CC0)\n";
        }
        const auto sketch =
            detect_stamp_credit(root / "sketchfab" / "scene.gltf");
        require(sketch.title == "Eldritch Horn");
        require(sketch.author == "Someone (https://sketchfab.com/someone)");
        require(sketch.url == "https://sketchfab.com/3d-models/horn");
        require(sketch.licence == "CC-BY-4.0");
        require(sketch.source == "scene.gltf");
        // A Kenney pack: the licence two folders up.
        const auto kenney = detect_stamp_credit(root / "kenney" / "Models" /
                                                "OBJ" / "spike.obj");
        require(kenney.licence == "CC0-1.0" && kenney.author == "Kenney");
        require(kenney.title == "spike");
        // Nothing to go on.
        const auto none = detect_stamp_credit(root / "loose.obj");
        require(none.licence == "Unknown" && none.author.empty());
        // A sidecar beside a library stamp.
        const auto gvs = root / "Horn.gvs";
        write_stamp_credit(gvs, sketch);
        require(read_stamp_credit(gvs) == sketch);
        require(read_stamp_credit(root / "Nothing.gvs").licence == "Unknown");
        // The export's credits: the BY part and the unknown one, not CC0.
        const std::vector<StampCredit> used{sketch, kenney, none};
        const auto text = stamp_attribution_text(used);
        require(text.find("Eldritch Horn") != std::string::npos);
        require(text.find("CC-BY-4.0") != std::string::npos);
        require(text.find("spike") == std::string::npos);
        require(text.find("check its terms") != std::string::npos);
        std::filesystem::remove_all(root);
    }
    require(near(volume_of(stamped(StampShape::torus, {0.3F, 0.1F, 0})),
                 2.0 * pi * pi * 0.3 * 0.01, 0.05, "torus"));

    // Orientation: a thin box stood along the surface normal and turned 45
    // degrees.
    {
        SparseVoxelVolume v(voxel);
        auto s = orient_stamp(StampShape::box, {0, 0, 0}, {0, 0, 1}, 0.6F,
                              static_cast<float>(pi / 4.0), false);
        s.extent.y = 0.3F;  // tall along the normal, which is world z
        s.extent.z = 0.04F; // thin across
        (void)apply_stamp(v, s);
        // The box is two voxels thick, so its inside sits in the distance
        // band: solid means at or past the isovalue, not saturated.
        require(at(v, {0, 0, 0.25F}) >= 0.5F); // along the normal
        const auto scaled = [](Vec3 a, float k) {
            return Vec3{a.x * k, a.y * k, a.z * k};
        };
        require(at(v, scaled(s.axis_x, 0.2F)) >=
                0.5F); // along the turned x axis
        require(at(v, scaled(s.axis_z, 0.2F)) < 0.5F); // not across it
        // The frame is the unturned one, turned 45 degrees about the normal.
        const auto dot = [](Vec3 a, Vec3 b) {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        };
        const auto flat = orient_stamp(StampShape::box, {0, 0, 0}, {0, 0, 1},
                                       0.6F, 0.F, false);
        require(std::abs(dot(s.axis_y, {0, 0, 1}) - 1.F) < 1e-6F);
        require(std::abs(dot(flat.axis_x, s.axis_x) -
                         std::cos(static_cast<float>(pi / 4.0))) < 1e-5F);
        require(std::abs(dot(s.axis_x, s.axis_y)) < 1e-6F &&
                std::abs(dot(s.axis_x, s.axis_z)) < 1e-6F);
    }

    // Subtraction carves exactly what the same stamp would add.
    {
        auto v = stamped(StampShape::box, {0.3F, 0.3F, 0.3F});
        ShapeStamp hole;
        hole.shape = StampShape::cylinder;
        hole.extent = {0.1F, 0.4F, 0};
        hole.subtract = true;
        (void)apply_stamp(v, hole);
        require(near(volume_of(v), 0.216 - pi * 0.01 * 0.6, 0.06,
                     "box minus cylinder"));
        require(at(v, {0, 0, 0}) == 0.0F && at(v, {0.25F, 0, 0}) >= 0.5F);
    }

    // The live preview replaces itself exactly: preview small, preview large,
    // commit, and the volume is the large stamp alone; undo restores the
    // start; cancel leaves nothing behind.
    {
        SculptSession session;
        const auto original = session.volume().cells();
        ShapeStamp small = orient_stamp(StampShape::sphere, {0.45F, 0, 0},
                                        {1, 0, 0}, 0.2F, 0, false);
        ShapeStamp large = orient_stamp(StampShape::sphere, {0.45F, 0, 0},
                                        {1, 0, 0}, 0.4F, 0, false);
        require(session.stamp_preview(small) && session.stamp_open());
        require(session.stamp_preview(large));
        SculptSession reference;
        require(reference.stamp_preview(large));
        require(session.volume().cells() == reference.volume().cells());
        require(session.stamp_commit() && !session.stamp_open());
        require(session.undo() && session.volume().cells() == original);
        require(session.redo() &&
                session.volume().cells() == reference.volume().cells());
        require(session.undo());
        require(session.stamp_preview(large));
        session.stamp_cancel();
        require(!session.stamp_open() && session.volume().cells() == original);
    }

    // Mirror symmetry reaches stamps and tubes as it does brush strokes, about
    // the brush's frame: here an object whose origin sits at x = 1.
    {
        SculptBrush mirror;
        mirror.symmetry_x = true;
        mirror.symmetry_frame.origin = {1.0F, 0, 0};
        SculptSession mirror_stamp{SparseVoxelVolume(voxel)};
        const auto off = orient_stamp(StampShape::sphere, {1.3F, 0, 0},
                                      {1, 0, 0}, 0.2F, 0, false);
        require(mirror_stamp.stamp_preview(off, &mirror));
        require(at(mirror_stamp.volume(), {1.3F, 0, 0}) >= 0.5F);
        require(at(mirror_stamp.volume(), {0.7F, 0, 0}) >= 0.5F);
        require(at(mirror_stamp.volume(), {-1.3F, 0, 0}) < 0.5F);
        require(mirror_stamp.stamp_commit());
        require(mirror_stamp.undo() &&
                mirror_stamp.volume().active_voxel_count() == 0);

        SculptSession mirror_tube{SparseVoxelVolume(voxel)};
        mirror_tube.begin();
        for (int i = 0; i <= 10; ++i)
            (void)mirror_tube.tube_to(
                {1.3F, -0.15F + 0.03F * static_cast<float>(i), 0}, 0.1F, false,
                1.0F, &mirror);
        mirror_tube.finish();
        require(at(mirror_tube.volume(), {1.3F, 0, 0}) >= 0.5F);
        require(at(mirror_tube.volume(), {0.7F, 0, 0}) >= 0.5F);
        require(at(mirror_tube.volume(), {-1.3F, 0, 0}) < 0.5F);
        require(mirror_tube.undo() &&
                mirror_tube.volume().active_voxel_count() == 0);
    }

    // Tubes: a straight tube encloses a cylinder plus its two end caps, and
    // half pressure draws half the radius.
    {
        // Radii of 10 and 5 voxels: a tube a couple of voxels across is mostly
        // discretization -- 2.5 voxels encloses 16 cell centres where the
        // circle holds 19.6.
        const auto tube = [&](float pressure) {
            SculptSession session{SparseVoxelVolume(voxel)};
            session.begin();
            for (int i = 0; i <= 20; ++i)
                (void)session.tube_to(
                    {-0.3F + 0.03F * static_cast<float>(i), 0, 0}, 0.2F, false,
                    pressure);
            session.finish();
            return session;
        };
        const auto capsule = [&](double r) {
            return pi * r * r * 0.6 + 4.0 / 3.0 * pi * r * r * r;
        };
        const auto full = tube(1.0F);
        require(near(volume_of(full.volume()), capsule(0.2), 0.04, "tube"));
        const auto light = tube(0.5F);
        require(near(volume_of(light.volume()), capsule(0.1), 0.05,
                     "tube at half pressure"));
        auto undone = tube(1.0F);
        require(undone.undo() && undone.volume().active_voxel_count() ==
                                     0); // one drag, one record
        // Lifting the pen draws the tube out to a point: pressure falling to
        // nothing over the last stretch ends in a spike, not a cap of a
        // third of the radius.
        SculptSession lifted{SparseVoxelVolume(voxel)};
        lifted.begin();
        for (int i = 0; i <= 40; ++i) {
            const float x = -0.3F + 0.03F * static_cast<float>(i);
            const float pressure =
                i < 20
                    ? 1.F
                    : std::max(0.F, 1.F - static_cast<float>(i - 20) / 15.F);
            (void)lifted.tube_to({x, 0, 0}, 0.2F, false, pressure);
        }
        lifted.finish();
        // Full thickness mid-stroke...
        require(at(lifted.volume(), {0.F, 0.15F, 0}) >= 0.5F);
        // ...and near the end it is far thinner than a 35% cap would be.
        require(at(lifted.volume(), {0.78F, 0.05F, 0}) < 0.5F);
        require(at(lifted.volume(), {0.7F, 0, 0}) >= 0.5F);
    }
    // Tapered tubes are the envelope of spheres along the segment. Splitting
    // one into collinear pieces must leave exactly the same distance field.
    {
        SparseVoxelVolume whole(voxel), pieces(voxel);
        (void)apply_tube(whole, {0, 0, 0}, 0.2F, {0.4F, 0, 0}, 0.04F, false);
        for (int i = 0; i < 4; ++i) {
            const float step = static_cast<float>(i);
            (void)apply_tube(pieces, {0.1F * step, 0, 0}, 0.2F - 0.04F * step,
                             {0.1F * (step + 1.F), 0, 0},
                             0.2F - 0.04F * (step + 1.F), false);
        }
        for (const auto &[cell, density] : whole.cells())
            require(std::abs(density - pieces.density(cell)) < 2e-5F);
        // When one end sphere contains the other, no conical tip protrudes.
        SparseVoxelVolume contained(voxel), sphere(voxel);
        (void)apply_tube(contained, {0, 0, 0}, 0.2F, {0.05F, 0, 0}, 0.01F,
                         false);
        (void)apply_tube(sphere, {0, 0, 0}, 0.2F, {0, 0, 0}, 0.2F, false);
        for (const auto &[cell, density] : contained.cells())
            require(std::abs(density - sphere.density(cell)) < 2e-5F);
    }
    // A sudden pressure drop narrows the tube at half the distance it moves
    // -- a 60 degree point, down to the thinnest brush the voxels resolve --
    // so a lifted pen ends in a spike. Preview and writer agree, stationary
    // pressure changes leave the field untouched, and the complete tapered
    // stroke remains one undo/redo operation.
    {
        SculptSession s{SparseVoxelVolume(voxel)};
        s.begin();
        require(s.tube_to({0, 0, 0}, 0.2F, false));
        const auto initial = s.volume().cells();
        require(!s.tube_to({0, 0, 0}, 0.2F, false, 0.F));
        require(s.volume().cells() == initial);
        require(std::abs(s.tube_radius({0.1F, 0, 0}, 0.2F, 0.F) - 0.15F) <
                1e-6F);
        for (int i = 1; i <= 10; ++i) {
            const Vec3 p{0.1F * static_cast<float>(i), 0, 0};
            const float predicted = s.tube_radius(p, 0.2F, 0.F);
            require(s.tube_to(p, 0.2F, false, 0.F));
            require(std::abs(s.tube_tip()->second - predicted) < 1e-6F);
            require(predicted >= s.brush_min() - 1e-6F);
        }
        s.finish();
        require(std::abs(s.tube_radius({1.F, 0, 0}, 0.2F) - 0.2F) < 1e-6F);
        const auto final = s.volume().cells();
        require(s.undo() && s.volume().active_voxel_count() == 0);
        require(s.redo() && s.volume().cells() == final);
    }
    // A tube meshes like any other surface: incremental matches from-scratch.
    {
        SculptSession session;
        session.begin();
        for (int i = 0; i <= 10; ++i)
            (void)session.tube_to(
                {0.45F, 0.05F * static_cast<float>(i) - 0.25F, 0.1F}, 0.08F,
                false);
        session.finish();
        const auto a = session.mesh(), b = session.mesh_full();
        require(a.indices == b.indices &&
                a.vertices.size() == b.vertices.size());
    }
    // Tight rotated bounds and parallel evaluation agree with an exhaustive
    // analytic write, including anisotropic shapes and subtraction.
    for (const auto shape :
         {StampShape::sphere, StampShape::box, StampShape::cylinder,
          StampShape::cone, StampShape::torus})
        for (const bool subtracting : {false, true}) {
            SparseVoxelVolume actual(0.04F), expected(0.04F);
            auto stamp =
                orient_stamp(shape, {0.08F, -0.12F, 0.04F}, {0.3F, 0.8F, 0.5F},
                             0.6F, 0.7F, subtracting);
            stamp.extent = {0.28F, 0.12F, 0.18F};
            if (subtracting) {
                ShapeStamp base;
                base.extent = {0.7F, 0.7F, 0.7F};
                (void)apply_stamp(actual, base);
                expected = actual;
            }
            const auto project = [](Vec3 a, Vec3 b) {
                return a.x * b.x + a.y * b.y + a.z * b.z;
            };
            for (int z = -25; z <= 25; ++z)
                for (int y = -25; y <= 25; ++y)
                    for (int x = -25; x <= 25; ++x) {
                        const VoxelCoord c{x, y, z};
                        const Vec3 d{(static_cast<float>(x) + 0.5F) * 0.04F -
                                         stamp.center.x,
                                     (static_cast<float>(y) + 0.5F) * 0.04F -
                                         stamp.center.y,
                                     (static_cast<float>(z) + 0.5F) * 0.04F -
                                         stamp.center.z};
                        const float inside =
                            -stamp_distance(shape,
                                            {project(d, stamp.axis_x),
                                             project(d, stamp.axis_y),
                                             project(d, stamp.axis_z)},
                                            stamp.extent) /
                            0.04F;
                        const float before =
                            sculpt_distance_of(expected.density(c));
                        const float after = subtracting
                                                ? std::min(before, -inside)
                                                : std::max(before, inside);
                        if (after != before)
                            expected.set_density(c, sculpt_density_of(after));
                    }
            auto serial = actual;
            set_sculpt_threads(1);
            (void)apply_stamp(serial, stamp);
            set_sculpt_threads(4);
            (void)apply_stamp(actual, stamp);
            require(actual.cells() == expected.cells());
            require(serial.cells() == actual.cells());
        }
    // Capture normalizes a translated asymmetric sculpt and keeps a snapshot.
    {
        SparseVoxelVolume source(0.04F);
        ShapeStamp original;
        original.shape = StampShape::box;
        original.center = {2.F, -1.F, 3.F};
        original.extent = {0.4F, 0.2F, 0.1F};
        (void)apply_stamp(source, original);
        const auto captured = capture_voxel_stamp(source);
        const auto encoded = captured->volume.encode();
        const auto loaded =
            capture_voxel_stamp(SparseVoxelVolume::decode(encoded));
        source = SparseVoxelVolume(0.04F);
        auto stamp =
            orient_stamp(StampShape::sphere, {}, {0, 1, 0}, 0.8F, 0.F, false);
        stamp.source = captured;
        SparseVoxelVolume target(0.04F);
        (void)apply_stamp(target, stamp);
        require(at(target, {0.3F, 0, 0}) >= 0.5F);
        require(at(target, {0, 0.3F, 0}) < 0.5F);
        require(at(target, {0, 0, 0.2F}) < 0.5F);
        require(near(volume_of(target), 8.0 * 0.4 * 0.2 * 0.1, 0.1,
                     "captured box"));
        SparseVoxelVolume restored(0.04F);
        stamp.source = loaded;
        (void)apply_stamp(restored, stamp);
        require(restored.cells() == target.cells());
        set_sculpt_threads(1);
        SparseVoxelVolume serial(0.04F);
        (void)apply_stamp(serial, stamp);
        set_sculpt_threads(4);
        require(serial.cells() == restored.cells());
        stamp.subtract = true;
        (void)apply_stamp(target, stamp);
        require(volume_of(target) == 0.0);
        stamp.subtract = false;
        stamp.axis_x = {0, 0, 1};
        stamp.axis_z = {-1, 0, 0};
        stamp.extent = {0.8F, 0.4F, 0.4F};
        SparseVoxelVolume rotated(0.04F);
        (void)apply_stamp(rotated, stamp);
        require(at(rotated, {0, 0, 0.6F}) >= 0.5F);
        require(at(rotated, {0.3F, 0, 0}) < 0.5F);
        bool refused = false;
        try {
            (void)capture_voxel_stamp(source);
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused);
    }
    // Live PBR is reversible, respects channel masks and shares geometry's
    // history entry. Moving/changing a preview never leaves old paint behind.
    {
        SculptSession session{SparseVoxelVolume(0.04F)};
        const auto geometry = session.volume().encode();
        const auto material = session.material().encode();
        VoxelPbr gold;
        gold.metallic = 255;
        gold.roughness = 5;
        session.set_clay_material(gold, 1U << 4); // metallic only
        auto stamp =
            orient_stamp(StampShape::sphere, {}, {0, 1, 0}, 0.4F, 0.F, false);
        require(session.stamp_preview(stamp));
        require(session.material_at({}).metallic == 255);
        require(session.material_at({}).roughness ==
                session.base_material().roughness);
        stamp.center.x = 0.6F;
        require(session.stamp_preview(stamp));
        require(session.material_at({}).metallic ==
                session.base_material().metallic);
        session.stamp_cancel();
        require(session.volume().encode() == geometry);
        require(session.material().encode() == material);
        require(session.stamp_preview(stamp));
        auto invalid = stamp;
        invalid.extent.x = NAN;
        bool refused = false;
        try {
            (void)session.stamp_preview(invalid);
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused && !session.stamp_open());
        session.stamp_cancel();
        require(session.volume().encode() == geometry);
        require(session.material().encode() == material);
        require(session.stamp_preview(stamp));
        require(session.stamp_commit());
        const auto painted = session.material().encode();
        const auto shaped = session.volume().encode();
        require(session.undo());
        require(session.material().encode() == material);
        require(session.volume().encode() == geometry);
        require(session.redo());
        require(session.material().encode() == painted);
        require(session.volume().encode() == shaped);
    }
    std::cout << "shape tool tests passed\n";
}
