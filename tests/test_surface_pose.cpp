// Pose marking and deformation: transient weights, guarded modal transforms,
// lifecycle invalidation, undo/redo, and the renderer-facing weight channel.
#include "dcc/surface_sculpt.hpp"
#include "scratch_path.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition) {
        // MSVC's terminate does not print what(), so say it first.
        std::cerr << "surface pose test failed at line " << where.line()
                  << '\n';
        throw std::runtime_error("surface pose test failed at line " +
                                 std::to_string(where.line()));
    }
}

dcc::SurfaceSculptSession sheet() {
    auto session = dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_sheet(3.0F, 3.0F, 0.2F));
    session.detail().mode = dcc::DetailMode::off;
    return session;
}

dcc::SurfaceBrush pose_brush() {
    dcc::SurfaceBrush brush;
    brush.mode = dcc::SurfaceBrushMode::pose;
    brush.radius = 1.0F;
    brush.strength = 1.0F;
    brush.spacing = 0.2F;
    return brush;
}

void mark(dcc::SurfaceSculptSession &session, dcc::SurfaceBrush brush,
          int passes = 1) {
    for (int pass = 0; pass < passes; ++pass) {
        session.begin();
        (void)session.dab({0.0F, 0.0F, 0.0F}, brush);
        session.finish();
    }
}

std::uint32_t nearest(const dcc::SurfaceMesh &mesh, dcc::Vec3 point) {
    return mesh.nearest_vertex(point, 10.0F);
}

float distance(dcc::Vec3 a, dcc::Vec3 b) {
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return std::sqrt(x * x + y * y + z * z);
}
} // namespace

int main() {
    std::cout << std::unitbuf;
    require(offsetof(dcc::SurfaceVertex, pose_weight) ==
            offsetof(dcc::SurfaceVertex, mask) + sizeof(float));

    // Marking accumulates intensity but is not mesh history. The renderer's
    // duplicated chunk vertices receive the transient field as well.
    {
        auto session = sheet();
        auto brush = pose_brush();
        const auto center = nearest(session.surface(), {0, 0, 0});
        const auto outside = nearest(session.surface(), {2, 2, 0});
        mark(session, brush);
        const float once = session.surface().pose_weight(center);
        require(once > 0.0F && once < 1.0F);
        require(session.surface().pose_weight(outside) == 0.0F);
        require(session.history_bytes() == 0);
        mark(session, brush);
        require(session.surface().pose_weight(center) > once);

        bool uploaded = false;
        (void)session.take_chunk_changes();
        for (const auto id : session.chunk_ids())
            for (const auto &vertex : session.chunk(id)->vertices)
                uploaded = uploaded || vertex.pose_weight > 0.0F;
        require(uploaded);

        brush.invert = true;
        const float before_erase = session.surface().pose_weight(center);
        mark(session, brush);
        require(session.surface().pose_weight(center) < before_erase);
        require(session.invert_pose());
        require(session.surface().pose_weight(outside) == 1.0F);
        require(session.clear_pose() && session.pose_vertex_count() == 0);
    }

    // Marking never appends to the sculpt journal, and recovery starts with no
    // transient pose selection even though the geometry is the same.
    {
        const auto path =
            dcc::test::scratch_path("formwright_surface_pose_test");
        const auto source = dcc::make_surface_sheet(3.0F, 3.0F, 0.2F);
        auto session = dcc::SurfaceSculptSession::from_mesh(source, path);
        const auto before = std::filesystem::file_size(path);
        mark(session, pose_brush(), 2);
        require(std::filesystem::file_size(path) == before);
        auto recovered = dcc::SurfaceSculptSession::recover(source, path);
        require(recovered.pose_vertex_count() == 0);
        dcc::test::remove_scratch(path);
    }

    // Smoothing changes a hard boundary without turning pose state into an
    // undoable mesh edit.
    {
        auto session = sheet();
        auto brush = pose_brush();
        brush.falloff = dcc::SculptFalloff::constant;
        mark(session, brush, 8);
        std::vector<float> before;
        for (std::uint32_t v = 0; v < session.surface().vertex_capacity(); ++v)
            before.push_back(session.surface().vertex_alive(v)
                                 ? session.surface().pose_weight(v)
                                 : -1.0F);
        require(session.smooth_pose());
        bool changed = false;
        for (std::uint32_t v = 0; v < session.surface().vertex_capacity(); ++v)
            if (session.surface().vertex_alive(v) &&
                session.surface().pose_weight(v) != before[v])
                changed = true;
        require(changed && session.history_bytes() == 0);
    }

    // A weighted translation follows p' = lerp(p, T(p), w), cancellation is
    // exact, and a kept transform is one undo/redo record.
    {
        auto session = sheet();
        mark(session, pose_brush(), 3);
        const auto center = nearest(session.surface(), {0, 0, 0});
        const auto edge = nearest(session.surface(), {0.8F, 0, 0});
        const auto center_before = session.surface().position(center);
        const auto edge_before = session.surface().position(edge);
        const float center_weight = session.surface().pose_weight(center);
        const float edge_weight = session.surface().pose_weight(edge);
        const auto hash_before = session.surface().state_hash();

        require(session.begin_pose_transform());
        require(session.update_pose_translation({0, 0, 0.05F}));
        require(session.finish_pose_transform(false));
        require(session.surface().state_hash() == hash_before);

        require(session.begin_pose_transform());
        require(session.update_pose_translation({0, 0, 0.05F}));
        require(session.finish_pose_transform(true));
        require(std::abs(session.surface().position(center).z -
                         (center_before.z + 0.05F * center_weight)) < 1e-5F);
        require(std::abs(session.surface().position(edge).z -
                         (edge_before.z + 0.05F * edge_weight)) < 1e-5F);
        const auto hash_after = session.surface().state_hash();
        require(hash_after != hash_before);
        require(session.undo() &&
                session.surface().state_hash() == hash_before);
        require(session.redo() &&
                session.surface().state_hash() == hash_after);
        const auto quality = session.surface().quality();
        require(quality.manifold() && quality.folded == 0);
    }

    // Full-weight rotation and scale preserve the weighted centroid. Both are
    // guarded and independently undoable.
    {
        auto session = sheet();
        require(session.invert_pose());
        const auto pivot = session.pose_centroid();
        require(pivot.has_value());
        const auto picked = nearest(session.surface(), {1, 0, 0});
        const auto start = session.surface().position(picked);
        require(session.begin_pose_transform());
        require(session.update_pose_rotation({0, 0, 1}, 0.2F));
        require(session.finish_pose_transform(true));
        require(distance(session.surface().position(picked), start) > 0.1F);
        require(session.begin_pose_transform());
        require(session.update_pose_scale(1.05F));
        require(session.finish_pose_transform(true));
        const auto quality = session.surface().quality();
        require(quality.manifold() && quality.folded == 0);
        require(session.undo() && session.undo());
    }

    // Dynamic topology and topology-changing history invalidate vertex-indexed
    // pose state instead of allowing a retired id's weight to leak to a new
    // id.
    {
        auto session = sheet();
        session.detail().mode = dcc::DetailMode::relative;
        // Force refinement so this exercises topology invalidation even when
        // the default detail is coarser than the input sheet.
        session.detail().relative = 0.15F;
        mark(session, pose_brush(), 2);
        dcc::SurfaceBrush draw;
        draw.mode = dcc::SurfaceBrushMode::draw;
        draw.radius = 0.45F;
        session.begin();
        (void)session.dab({0, 0, 0}, draw);
        session.finish();
        require(session.pose_vertex_count() == 0);

        mark(session, pose_brush(), 2);
        require(session.pose_vertex_count() > 0);
        require(session.undo());
        require(session.pose_vertex_count() == 0);
    }

    // Bend, twist and warp act along the marked region's length: from the
    // base, where the marking meets unmarked surface, out to the tip. A
    // strip marked over its upper half keeps its lower half, and its tip
    // follows each deformer the way the rigid transforms cannot.
    {
        const auto strip = [] {
            auto session = dcc::SurfaceSculptSession::from_mesh(
                dcc::make_surface_sheet(0.3F, 3.0F, 0.1F));
            session.detail().mode = dcc::DetailMode::off;
            // All of it at full weight, then the lower half erased, so the
            // tip's whole cross-section is fully marked.
            require(session.invert_pose());
            auto brush = pose_brush();
            brush.radius = 0.7F;
            brush.invert = true;
            // Across the whole width, so the edge left behind is straight.
            for (int pass = 0; pass < 8; ++pass)
                for (float y = -3.0F; y <= -0.69F; y += 0.4F)
                    for (const float x : {-0.3F, 0.0F, 0.3F}) {
                        session.begin();
                        (void)session.dab({x, y, 0.0F}, brush);
                        session.finish();
                    }
            return session;
        };
        auto session = strip();
        const auto &mesh = session.surface();
        const auto tip = nearest(mesh, {0.0F, 2.95F, 0.0F});
        const auto tip_edge = nearest(mesh, {0.3F, 2.95F, 0.0F});
        const auto low = nearest(mesh, {0.0F, -1.5F, 0.0F});
        require(mesh.pose_weight(tip) == 1.0F &&
                mesh.pose_weight(tip_edge) == 1.0F &&
                mesh.pose_weight(low) < 0.01F);
        const auto tip_start = mesh.position(tip);
        const auto edge_start = mesh.position(tip_edge);
        const auto low_start = mesh.position(low);
        require(session.begin_pose_transform());
        const auto frame = session.pose_frame();
        // A drag arrives as many small updates, and the move guard refuses
        // any single one that turns a triangle over, so ramp like a drag.
        const auto ramp = [](float from, float to, auto &&update) {
            bool ok = true;
            for (int i = 1; i <= 32; ++i)
                ok = update(from +
                            (to - from) * static_cast<float>(i) / 32.F) &&
                     ok;
            return ok;
        };
        require(frame && frame->axis.y > 0.95F && frame->length > 2.0F &&
                frame->base.y > -0.6F && frame->base.y < 0.8F);

        // A quarter-turn bend toward +z lifts the tip a radius of
        // length / (pi / 2) off the sheet and pulls it in by about as much.
        const float radius = frame->length / 1.5707964F;
        require(ramp(0.F, 1.5707964F, [&](float a) {
            return session.update_pose_bend({0.0F, 0.0F, 1.0F}, a);
        }));
        require(std::abs(mesh.position(tip).z - radius) < 0.25F * radius);
        require(mesh.position(tip).y < tip_start.y - 0.5F * radius);
        require(distance(mesh.position(low), low_start) < 1e-6F);
        require(ramp(1.5707964F, -1.5707964F, [&](float a) {
            return session.update_pose_bend({0.0F, 0.0F, 1.0F}, a);
        }));
        require(mesh.position(tip).z < -0.75F * radius);

        // Half a twist turns the tip's edge to the other side of the axis,
        // and leaves the axis where it was.
        require(ramp(-1.5707964F, 0.F, [&](float a) {
            return session.update_pose_bend({0.0F, 0.0F, 1.0F}, a);
        }));
        require(ramp(0.F, 3.14159265F,
                     [&](float a) { return session.update_pose_twist(a); }));
        require(mesh.position(tip_edge).x < -0.2F);
        require(std::abs(mesh.position(tip_edge).y - edge_start.y) < 0.02F);
        // The tip vertex sits a little off the axis, so it turns a little.
        require(distance(mesh.position(tip), tip_start) < 0.15F);

        // Warp flares and tapers: double the width at the tip, then half. (The
        // move guard will not thin triangles into slivers, so a point is not
        // asked for.)
        require(ramp(3.14159265F, 0.F,
                     [&](float a) { return session.update_pose_twist(a); }));
        require(ramp(1.F, 2.F,
                     [&](float f) { return session.update_pose_warp(f); }));
        require(mesh.position(tip_edge).x > 0.5F);
        require(ramp(2.F, 0.5F,
                     [&](float f) { return session.update_pose_warp(f); }));
        require(mesh.position(tip_edge).x > 0.1F &&
                mesh.position(tip_edge).x < 0.25F);
        require(distance(mesh.position(low), low_start) < 1e-6F);

        // Cancelling restores the start exactly; keeping is one undo step.
        require(session.finish_pose_transform(false));
        require(distance(mesh.position(tip_edge), edge_start) == 0.0F);
        require(!session.pose_frame());
        require(session.begin_pose_transform());
        require(session.update_pose_twist(1.0F));
        require(session.finish_pose_transform(true));
        require(distance(mesh.position(tip_edge), edge_start) > 0.05F);
        require(session.undo());
        require(distance(mesh.position(tip_edge), edge_start) < 1e-6F);

        // Bad input is refused, not applied.
        require(session.begin_pose_transform());
        require(!session.update_pose_warp(-1.0F));
        require(!session.update_pose_twist(std::nanf("")));
        // Nothing moved, so there is nothing to cancel.
        require(!session.finish_pose_transform(false));
        require(!session.pose_transform_open());
        require(!session.update_pose_bend({0.0F, 0.0F, 1.0F}, 1.0F));
    }

    std::cout << "surface pose tests passed\n";
}
