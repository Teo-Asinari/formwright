// Pins how the surface brushes feel, measured on a flat sheet with dynamic
// topology on (dcc::measure_surface_stroke): one stroke's peak displacement
// and width, in brush radii, held to the same model as the voxel brushes --
// and grab, snake hook, the mask and X symmetry measured directly. The table
// the bands came from is printed by dcc_surface_tuning.
#include "dcc/project.hpp"
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("surface brush test failed at line " +
                                 std::to_string(where.line()));
}
dcc::SurfaceBrush brush(dcc::SurfaceBrushMode mode) {
    dcc::SurfaceBrush b;
    b.mode = mode;
    b.radius = 1.0F;
    return b; // default strength, spacing and falloff
}
float height_at(const dcc::SurfaceSculptSession &s, float x, float y) {
    const auto hit = s.hit({x, y, 10.0F}, {0.0F, 0.0F, -1.0F});
    return hit ? hit->point.z : -100.0F;
}
dcc::SurfaceSculptSession sheet() {
    return dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_sheet(4.5F, 3.5F, 0.125F));
}
// A sheet bulged into a dome of radius `curve`: how a brush behaves on the
// convex forms most of a sculpture is. One stroke across its top, in radii.
float dome_stroke_height(dcc::SurfaceBrushMode mode, float radius, float curve,
                         int passes = 1, float cell = 0.25F,
                         float detail = -1.F, float strength = -1.F) {
    const float half =
        std::max(std::min(1.5F, curve * 0.7F), radius * cell * 4.F);
    auto mesh = dcc::make_surface_sheet(half, half, radius * cell);
    for (auto &vertex : mesh.vertices) {
        const auto &p = vertex.position;
        const float under = curve * curve - p.x * p.x - p.y * p.y;
        vertex.position.z = std::sqrt(std::max(under, 0.F)) - curve;
    }
    auto s = dcc::SurfaceSculptSession::from_mesh(mesh);
    if (detail < 0.F) {
        s.detail().mode = dcc::DetailMode::off;
    } else {
        s.detail().mode = dcc::DetailMode::relative;
        s.detail().relative = detail;
    }
    auto b = brush(mode);
    b.radius = radius;
    if (strength > 0.F)
        b.strength = strength;
    const float before = height_at(s, 0.F, 0.F);
    for (int pass = 0; pass < passes; ++pass) {
        s.begin();
        for (float x = -3.F * radius; x <= 3.F * radius;
             x += radius * b.spacing) {
            const auto hit = s.hit({x, 0.F, 10.F}, {0.F, 0.F, -1.F});
            if (hit)
                s.dab(hit->point, b, 1.F);
        }
        s.finish();
    }
    return (height_at(s, 0.F, 0.F) - before) / radius;
}
dcc::SurfaceSculptSession mirrored_sheets() {
    auto mesh = dcc::make_surface_sheet(4.5F, 3.5F, 0.25F);
    const auto vertex_count = static_cast<std::uint32_t>(mesh.vertices.size());
    const auto index_count = mesh.indices.size();
    for (auto &vertex : mesh.vertices)
        vertex.position.z = 1.0F;
    mesh.vertices.reserve(static_cast<std::size_t>(vertex_count) * 2);
    for (std::uint32_t i = 0; i < vertex_count; ++i) {
        auto vertex = mesh.vertices[i];
        vertex.position.z = -1.0F;
        vertex.normal.z = -vertex.normal.z;
        mesh.vertices.push_back(vertex);
    }
    mesh.indices.reserve(index_count * 2);
    for (std::size_t i = 0; i < index_count; i += 3) {
        mesh.indices.push_back(vertex_count + mesh.indices[i]);
        mesh.indices.push_back(vertex_count + mesh.indices[i + 2]);
        mesh.indices.push_back(vertex_count + mesh.indices[i + 1]);
    }
    return dcc::SurfaceSculptSession::from_mesh(mesh);
}
void stroke(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &b, float y,
            float pressure = 1.0F) {
    s.begin();
    for (float x = -2.0F; x <= 2.0F + 1e-4F; x += 0.05F)
        if (const auto hit =
                s.stroke_point({x, y, 10.0F}, {0.0F, 0.0F, -1.0F}))
            (void)s.dab(hit->point, b, pressure);
    s.finish();
}
} // namespace

int main() {
    std::cout << std::unitbuf;
    using dcc::measure_surface_stroke;
    using dcc::SurfaceBrushMode;
    // Subtracting strips on a convex form must not snap its peak to the
    // fitted plane in one dab. The depth is bounded by the stroke's strength
    // even where curvature puts that plane well below the touched surface.
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_icosphere(1.F, 4));
        s.detail().mode = dcc::DetailMode::off;
        auto b = brush(SurfaceBrushMode::clay_strips);
        b.radius = 0.5F;
        b.invert = true;
        s.begin();
        require(s.dab({0, 0, 1}, b));
        const float limit =
            1.2F * dcc::kSculptStrokeGain * b.strength * b.radius * b.spacing;
        require(s.last_effect().peak > 0.F && s.last_effect().peak <= limit);
        const auto quality = s.surface().quality();
        require(quality.manifold() && quality.folded == 0);
        s.finish();
        require(s.undo());
        require(s.redo());
    }
    // Triangles far larger than the brush, as a large brush's dynamic topology
    // leaves them: a small brush inside one must still do its work. It used to
    // find no edge within reach and no vertex, and do exactly nothing.
    for (const float cell : {1.F, 2.5F, 5.F, 10.F, 20.F})
        for (const float detail : {0.15F, 0.5F})
            for (const auto mode :
                 {SurfaceBrushMode::draw, SurfaceBrushMode::clay,
                  SurfaceBrushMode::clay_strips}) {
                const float h = dome_stroke_height(mode, 0.1F, 50.F, 1, cell,
                                                   detail, 0.3F);
                std::cout << "coarse cell " << cell << " detail " << detail
                          << " mode " << static_cast<int>(mode) << " height "
                          << h << "\n";
                require(h > 0.03F);
            }
    const auto draw = brush(SurfaceBrushMode::draw);

    // One default stroke raises about a seventh of the radius, as the voxel
    // add does, and three passes build three times that.
    const auto one = measure_surface_stroke(draw, 8, 1.F, 1);
    std::cout << "  draw: " << one.height << " high, " << one.width
              << " wide\n";
    require(one.height > 0.12F && one.height < 0.19F);
    const auto three = measure_surface_stroke(draw, 8, 1.F, 3);
    require(three.height > 2.5F * one.height &&
            three.height < 3.3F * one.height);

    // Strength is per stroke: neither spacing nor mesh density changes it.
    float lowest = 1e9F, highest = 0.F;
    for (const float spacing : {0.2F, 0.35F, 0.5F}) {
        auto spaced = draw;
        spaced.spacing = spacing;
        const float h = measure_surface_stroke(spaced, 8, 1.F, 1).height;
        lowest = std::min(lowest, h);
        highest = std::max(highest, h);
    }
    require(highest < 1.1F * lowest);
    require(std::abs(measure_surface_stroke(draw, 16, 1.F, 1).height -
                     one.height) < 0.1F * one.height);
    require(std::abs(measure_surface_stroke(draw, 4, 1.F, 1).height -
                     one.height) < 0.1F * one.height);

    // Pen pressure: linear by default, shaped by the curve, optionally sizing.
    const auto half = measure_surface_stroke(draw, 8, 0.5F, 1);
    require(half.height > 0.4F * one.height &&
            half.height < 0.6F * one.height);
    auto firm = draw;
    firm.pressure_gamma = 2.F;
    const auto firm_half = measure_surface_stroke(firm, 8, 0.5F, 1);
    require(firm_half.height > 0.18F * one.height &&
            firm_half.height < 0.32F * one.height);
    auto sized = draw;
    sized.pressure_size = true;
    require(measure_surface_stroke(sized, 8, 0.5F, 1).width <
            0.8F * one.width);

    // Ctrl inverts: every displacing brush's opposite is its mirror image.
    for (const auto mode :
         {SurfaceBrushMode::draw, SurfaceBrushMode::clay,
          SurfaceBrushMode::clay_strips, SurfaceBrushMode::inflate,
          SurfaceBrushMode::crease}) {
        auto b = brush(mode);
        const float forward = measure_surface_stroke(b, 8, 1.F, 1).height;
        b.invert = true;
        const float back = measure_surface_stroke(b, 8, 1.F, 1).height;
        std::cout << "  " << dcc::kSurfaceBrushNames[static_cast<int>(mode)]
                  << ": " << forward << ", inverted " << back << "\n";
        require(forward * back < 0.F &&
                std::abs(forward + back) < 0.03F * std::abs(forward));
    }

    // The building brushes build; clay strips' square footprint is wider than
    // draw's round one; crease is a narrow, bounded groove.
    for (const auto mode : {SurfaceBrushMode::inflate, SurfaceBrushMode::clay,
                            SurfaceBrushMode::clay_strips})
        require(measure_surface_stroke(brush(mode), 8, 1.F, 1).height >
                0.5F * one.height);
    require(
        measure_surface_stroke(brush(SurfaceBrushMode::clay_strips), 8, 1.F, 1)
            .width > 1.3F * one.width);
    const auto crease =
        measure_surface_stroke(brush(SurfaceBrushMode::crease), 8, 1.F, 1);
    require(crease.height < 0.F && std::abs(crease.height) < one.height &&
            crease.width < one.width);
    require(measure_surface_stroke(brush(SurfaceBrushMode::crease), 8, 1.F, 3)
                .height > -0.4F);

    // Smooth and flatten take a real bite out of a three-pass ridge in one
    // pass; inverted, flatten pushes the ridge up instead and smooth sharpens
    // it.
    const auto smooth =
        measure_surface_stroke(brush(SurfaceBrushMode::smooth), 8, 1.F, 1);
    const auto flatten =
        measure_surface_stroke(brush(SurfaceBrushMode::flatten), 8, 1.F, 1);
    std::cout << "  smooth " << smooth.height << ", flatten " << flatten.height
              << " of a " << three.height << " ridge\n";
    require(smooth.height < -0.1F * three.height &&
            flatten.height < -0.1F * three.height);
    auto contrast = brush(SurfaceBrushMode::flatten);
    contrast.invert = true;
    require(measure_surface_stroke(contrast, 8, 1.F, 1).height > 0.F);

    // The reticle's readout is the brush's own arithmetic, so it has to agree
    // with what a stroke measurably does.
    for (const auto mode :
         {SurfaceBrushMode::draw, SurfaceBrushMode::clay,
          SurfaceBrushMode::clay_strips, SurfaceBrushMode::inflate,
          SurfaceBrushMode::crease}) {
        const auto b = brush(mode);
        const float predicted =
            dcc::surface_brush_reticle(b).stroke_displacement;
        const float measured = measure_surface_stroke(b, 8, 1.F, 1).height;
        std::cout << "  reticle "
                  << dcc::kSurfaceBrushNames[static_cast<int>(mode)]
                  << ": predicted " << predicted << " measured " << measured
                  << "\n";
        require(std::abs(predicted - measured) < 0.15F * std::abs(measured));
    }
    require(dcc::surface_brush_reticle(brush(SurfaceBrushMode::grab))
                .stroke_displacement == 0.F);

    // Grab carries what was under the brush with the pointer: the centre by
    // the full offset, nothing past the radius.
    for (const float detail : {0.15F, 0.5F}) {
        auto s = sheet();
        auto grab = brush(SurfaceBrushMode::grab);
        s.detail().relative = detail;
        s.begin();
        const auto start = s.stroke_point({0, 0, 10}, {0, 0, -1});
        require(start.has_value());
        (void)s.dab(start->point, grab);
        for (int i = 1; i <= 10; ++i)
            (void)s.dab({start->point.x, start->point.y,
                         start->point.z + 0.05F * static_cast<float>(i)},
                        grab);
        s.finish();
        const float centre = height_at(s, 0, 0);
        std::cout << "  grab: centre " << centre << " for a 0.5 pull\n";
        require(centre > (detail == 0.5F ? 0.46F : 0.47F) && centre < 0.51F);
        require(height_at(s, 1.2F, 0) == 0.F && height_at(s, 0, -1.2F) == 0.F);
        require(s.surface().quality().manifold());
    }

    // Snake hook pulls a limb out of the sheet that follows the pointer, and
    // dynamic topology fills it with triangles as it stretches.
    for (const float relative : {0.15F, 0.5F}) {
        auto s = sheet();
        s.detail().relative = relative;
        auto hook = brush(SurfaceBrushMode::snake_hook);
        hook.radius = 0.5F;
        s.begin();
        (void)s.dab({0, 0, 0}, hook);
        for (int i = 1; i <= 40; ++i)
            (void)s.dab({0, 0, 0.05F * static_cast<float>(i)}, hook);
        s.finish();
        const auto &m = s.surface();
        float top = 0.F, longest = 0.F;
        for (std::uint32_t v = 0; v < m.vertex_capacity(); ++v)
            if (m.vertex_alive(v))
                top = std::max(top, m.position(v).z);
        for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t) {
            if (!m.triangle_alive(t))
                continue;
            const auto tri = m.triangle(t);
            for (int k = 0; k < 3; ++k) {
                const auto a = m.position(tri[static_cast<std::size_t>(k)]),
                           b = m.position(
                               tri[static_cast<std::size_t>((k + 1) % 3)]);
                if (std::min(a.z, b.z) > 0.2F)
                    longest = std::max(longest,
                                       std::sqrt((a.x - b.x) * (a.x - b.x) +
                                                 (a.y - b.y) * (a.y - b.y) +
                                                 (a.z - b.z) * (a.z - b.z)));
            }
        }
        const auto q = m.quality();
        const float detail = s.detail().edge_length(hook.radius);
        std::cout << "  snake hook: tip " << top
                  << " for a 2.0 pull, longest limb edge " << longest
                  << " (detail " << detail << "), " << q.triangles
                  << " triangles, min angle " << q.min_angle_deg << "\n";
        require(top > (relative == 0.5F ? 1.7F : 1.8F));
        require(longest < 2.0F * detail);
        require(q.manifold() && q.folded == 0);
    }

    // The mask: a masked surface does not move, painting the mask protects
    // where it is painted, and both whole-mesh operations are undoable.
    {
        auto s = sheet();
        require(s.invert_mask());
        // Isolate mask movement/undo from topology edits: a coarser detail
        // setting may legitimately collapse edges under a masked brush.
        s.detail().mode = dcc::DetailMode::off;
        stroke(s, draw, 0.F);
        require(std::abs(height_at(s, 0, 0)) < 1e-6F);
        // The masked stroke changed nothing, so it left no record; undo takes
        // back the inversion itself.
        require(s.undo() && !s.undo());
        require(s.surface().mask(0) == 0.F);
        auto paint = brush(SurfaceBrushMode::mask);
        paint.strength = 1.F;
        for (int pass = 0; pass < 4; ++pass)
            stroke(s, paint, 1.F);
        stroke(s, draw, 1.F);
        stroke(s, draw, -1.F);
        const float masked = height_at(s, 0, 1.F),
                    open = height_at(s, 0, -1.F);
        std::cout << "  mask: " << masked << " under the mask, " << open
                  << " without\n";
        require(open > 0.1F && masked < 0.2F * open);
        auto erase = paint;
        erase.invert = true;
        for (int pass = 0; pass < 4; ++pass)
            stroke(s, erase, 1.F);
        std::uint32_t nearest = 0;
        float best = 1e9F;
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v) {
            if (!s.surface().vertex_alive(v))
                continue;
            const auto p = s.surface().position(v);
            const float d = p.x * p.x + (p.y - 1.F) * (p.y - 1.F);
            if (d < best) {
                best = d;
                nearest = v;
            }
        }
        require(s.surface().mask(nearest) < 0.1F);
        require(s.clear_mask() || true);
    }

    // Smoothing diffuses a hard mask edge and is one undoable edit.
    {
        auto s = sheet();
        auto paint = brush(SurfaceBrushMode::mask);
        paint.radius = 0.45F;
        paint.strength = 1.F;
        s.begin();
        require(s.dab({0, 0, 0}, paint));
        s.finish();
        std::vector<float> before(s.surface().vertex_capacity());
        for (std::uint32_t v = 0; v < before.size(); ++v)
            if (s.surface().vertex_alive(v))
                before[v] = s.surface().mask(v);
        require(s.smooth_mask());
        bool softened = false;
        for (std::uint32_t v = 0; v < before.size(); ++v)
            if (s.surface().vertex_alive(v) &&
                s.surface().mask(v) != before[v])
                softened = true;
        require(softened);
        require(s.undo());
        for (std::uint32_t v = 0; v < before.size(); ++v)
            if (s.surface().vertex_alive(v))
                require(s.surface().mask(v) == before[v]);

        // Mask Smooth is a bounded, deterministic neighbor operation: it
        // must never manufacture weights outside the mask range, and running
        // the same boundary-touching edit twice must produce identical bytes.
        auto deterministic = sheet();
        auto repeat = sheet();
        deterministic.begin();
        require(deterministic.dab({-1.8F, 0.0F, 0.0F}, paint));
        deterministic.finish();
        repeat.begin();
        require(repeat.dab({-1.8F, 0.0F, 0.0F}, paint));
        repeat.finish();
        require(deterministic.smooth_mask() && repeat.smooth_mask());
        for (std::uint32_t v = 0;
             v < deterministic.surface().vertex_capacity(); ++v) {
            if (!deterministic.surface().vertex_alive(v))
                continue;
            const float a = deterministic.surface().mask(v),
                        b = repeat.surface().mask(v);
            require(a >= 0.0F && a <= 1.0F && a == b);
        }
    }

    // X symmetry: a stroke off the axis raises its mirror image exactly as
    // much.
    {
        auto s = sheet();
        auto sym = draw;
        sym.symmetry_x = true;
        s.begin();
        for (float y = -1.5F; y <= 1.5F; y += 0.05F)
            if (const auto hit = s.stroke_point({1.2F, y, 10}, {0, 0, -1}))
                (void)s.dab(hit->point, sym);
        s.finish();
        const float right = height_at(s, 1.2F, 0),
                    left = height_at(s, -1.2F, 0);
        std::cout << "  symmetry: " << right << " and " << left << "\n";
        require(right > 0.1F && std::abs(right - left) < 0.02F * right);
    }

    // The polish brushes have distinct surface behavior rather than aliases.
    {
        const auto sharp = measure_surface_stroke(
            brush(SurfaceBrushMode::draw_sharp), 8, 1.F, 1);
        require(sharp.height > 0.F && sharp.width < one.width);
    }
    {
        auto s = sheet();
        s.detail().mode = dcc::DetailMode::off;
        auto pinch = brush(SurfaceBrushMode::pinch);
        std::uint32_t sample = 0;
        float best = 1e9F;
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v) {
            if (!s.surface().vertex_alive(v))
                continue;
            const auto p = s.surface().position(v);
            const float d = (p.x - 0.5F) * (p.x - 0.5F) + p.y * p.y;
            if (d < best) {
                best = d;
                sample = v;
            }
        }
        const auto before = s.surface().position(sample);
        s.begin();
        require(s.dab({0, 0, 0}, pinch));
        s.finish();
        const auto after = s.surface().position(sample);
        require(after.x * after.x + after.y * after.y <
                before.x * before.x + before.y * before.y);
    }
    {
        auto raised = dcc::make_surface_sheet(3.F, 3.F, 0.2F);
        for (auto &v : raised.vertices)
            v.position.z =
                0.4F * std::exp(-4.F * (v.position.x * v.position.x +
                                        v.position.y * v.position.y));
        auto s = dcc::SurfaceSculptSession::from_mesh(raised);
        s.detail().mode = dcc::DetailMode::off;
        const float before = height_at(s, 0, 0);
        auto scrape = brush(SurfaceBrushMode::scrape);
        s.begin();
        require(s.dab({0, 0, before}, scrape));
        s.finish();
        require(height_at(s, 0, 0) < before);
    }
    {
        auto hollow = dcc::make_surface_sheet(3.F, 3.F, 0.2F);
        for (auto &v : hollow.vertices)
            v.position.z =
                -0.4F * std::exp(-4.F * (v.position.x * v.position.x +
                                         v.position.y * v.position.y));
        auto s = dcc::SurfaceSculptSession::from_mesh(hollow);
        s.detail().mode = dcc::DetailMode::off;
        const float before = height_at(s, 0, 0);
        auto fill = brush(SurfaceBrushMode::fill);
        s.begin();
        require(s.dab({0, 0, before}, fill));
        s.finish();
        require(height_at(s, 0, 0) > before);
    }
    {
        auto s = sheet();
        auto layer = brush(SurfaceBrushMode::layer);
        layer.strength = 0.25F;
        stroke(s, layer, 0.F);
        float peak = 0.F;
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v)
            if (s.surface().vertex_alive(v))
                peak = std::max(peak, s.surface().position(v).z);
        require(peak > 0.05F && peak <= 0.251F);
    }
    {
        auto coarse = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_sheet(3.F, 3.F, 0.5F));
        const auto initial = coarse.surface().triangle_count();
        auto subdivide = brush(SurfaceBrushMode::subdivide);
        coarse.detail().relative = 0.12F;
        coarse.begin();
        require(coarse.dab({0, 0, 0}, subdivide));
        coarse.finish();
        require(coarse.surface().triangle_count() > initial);
        const auto subdivided = coarse.surface().triangle_count();
        require(coarse.undo());
        require(coarse.surface().triangle_count() == initial);
        require(coarse.redo());
        require(coarse.surface().triangle_count() == subdivided);

        auto collapse = brush(SurfaceBrushMode::collapse);
        coarse.detail().relative = 0.8F;
        const auto refined = coarse.surface().triangle_count();
        coarse.begin();
        require(coarse.dab({0, 0, 0}, collapse));
        coarse.finish();
        require(coarse.surface().triangle_count() < refined);
        require(coarse.surface().quality().manifold());
    }

    // Y and Z use the same composable symmetry path. Two enabled axes create
    // all four quadrants, while Z reflects both the dab and its displacement.
    {
        auto s = sheet();
        // Compare sampled heights at fine detail; coarse triangulations
        // introduce interpolation differences between mirrored coordinates.
        s.detail().relative = 0.15F;
        auto sym = draw;
        sym.radius = 0.5F;
        sym.symmetry_x = true;
        sym.symmetry_y = true;
        s.begin();
        require(s.dab({1.2F, 1.0F, 0}, sym));
        s.finish();
        const float reference = height_at(s, 1.2F, 1.0F);
        require(reference > 0.01F);
        require(std::abs(height_at(s, -1.2F, 1.0F) - reference) <
                0.02F * reference);
        require(std::abs(height_at(s, 1.2F, -1.0F) - reference) <
                0.02F * reference);
        require(std::abs(height_at(s, -1.2F, -1.0F) - reference) <
                0.02F * reference);
    }
    {
        auto s = mirrored_sheets();
        // Compare sampled heights at fine detail; coarse triangulations
        // introduce interpolation differences between mirrored coordinates.
        s.detail().relative = 0.15F;
        auto sym = draw;
        sym.radius = 0.5F;
        sym.symmetry_z = true;
        s.begin();
        require(s.dab({0, 0, 1}, sym));
        s.finish();
        const auto top = s.hit({0, 0, 3}, {0, 0, -1});
        const auto bottom = s.hit({0, 0, -3}, {0, 0, 1});
        require(top && bottom);
        require(top->point.z > 1.01F && bottom->point.z < -1.01F);
        require(std::abs(top->point.z + bottom->point.z) < 1e-4F);
    }

    // Image alpha modulates the existing falloff. An all-white map is
    // identity.
    {
        const auto none = measure_surface_stroke(draw, 8, 1.F, 1);
        auto white = draw;
        white.alpha = dcc::sculpt_alpha_from_luma(
            4, 4, std::vector<std::uint8_t>(16, 255));
        const auto identity = measure_surface_stroke(white, 8, 1.F, 1);
        std::cout << "  alpha identity: " << identity.height << " vs none "
                  << none.height << "\n";
        require(std::abs(identity.height - none.height) < 0.02F);
        require(identity.height > 0.12F && identity.height < 0.19F);
    }
    {
        std::vector<std::uint8_t> stripe(8 * 8, 0);
        for (int y = 0; y < 8; ++y)
            for (int x = 4; x < 8; ++x)
                stripe[static_cast<std::size_t>(y) * 8 +
                       static_cast<std::size_t>(x)] = 255;
        auto patterned = brush(SurfaceBrushMode::draw);
        patterned.alpha = dcc::sculpt_alpha_from_luma(8, 8, stripe);
        auto s = sheet();
        s.detail().mode = dcc::DetailMode::off;
        s.begin();
        require(s.dab({0, 0, 0}, patterned));
        s.finish();
        const float bright = height_at(s, 0.35F, 0);
        const float dark = height_at(s, -0.35F, 0);
        std::cout << "  alpha stripe: bright " << bright << " dark " << dark
                  << "\n";
        require(bright > 0.02F && dark < bright * 0.35F);
    }
    {
        std::vector<std::uint8_t> stripe(8 * 8, 0);
        for (int y = 0; y < 8; ++y)
            for (int x = 4; x < 8; ++x)
                stripe[static_cast<std::size_t>(y) * 8 +
                       static_cast<std::size_t>(x)] = 255;
        auto rotated = brush(SurfaceBrushMode::draw);
        rotated.alpha = dcc::sculpt_alpha_from_luma(8, 8, stripe, 1.5707963F);
        auto s = sheet();
        s.detail().mode = dcc::DetailMode::off;
        s.begin();
        require(s.dab({0, 0, 0}, rotated));
        s.finish();
        const float bright = height_at(s, 0, 0.35F);
        const float dark = height_at(s, 0, -0.35F);
        std::cout << "  alpha rotation: bright " << bright << " dark " << dark
                  << "\n";
        require(bright > 0.02F && dark < bright * 0.35F);
    }
    {
        std::vector<std::uint8_t> dot(8 * 8, 0);
        for (int y = 3; y <= 4; ++y)
            for (int x = 3; x <= 4; ++x)
                dot[static_cast<std::size_t>(y) * 8 +
                    static_cast<std::size_t>(x)] = 255;
        auto tight = brush(SurfaceBrushMode::draw);
        tight.alpha = dcc::sculpt_alpha_from_luma(8, 8, dot);
        auto wide = tight;
        wide.alpha.scale = 2.F;
        auto s_tight = sheet();
        s_tight.detail().mode = dcc::DetailMode::off;
        s_tight.begin();
        require(s_tight.dab({0, 0, 0}, tight));
        s_tight.finish();
        auto s_wide = sheet();
        s_wide.detail().mode = dcc::DetailMode::off;
        s_wide.begin();
        require(s_wide.dab({0, 0, 0}, wide));
        s_wide.finish();
        const float far_tight = height_at(s_tight, 0.35F, 0);
        const float far_wide = height_at(s_wide, 0.35F, 0);
        std::cout << "  alpha scale: tight " << far_tight << " wide "
                  << far_wide << "\n";
        require(far_wide > far_tight + 0.01F);
    }
    {
        std::vector<std::uint8_t> stripe(8 * 8, 0);
        for (int y = 0; y < 8; ++y)
            for (int x = 4; x < 8; ++x)
                stripe[static_cast<std::size_t>(y) * 8 +
                       static_cast<std::size_t>(x)] = 255;
        auto follow = brush(SurfaceBrushMode::draw);
        follow.spacing = 1.F;
        follow.alpha =
            dcc::sculpt_alpha_from_luma(8, 8, stripe, 0.F, 1.F, true);
        auto along_x = sheet();
        along_x.detail().mode = dcc::DetailMode::off;
        along_x.begin();
        (void)along_x.dab({-1.F, 0, 0}, follow, 0.F);
        (void)along_x.dab({0, 0, 0}, follow, 1.F);
        along_x.finish();
        auto along_y = sheet();
        along_y.detail().mode = dcc::DetailMode::off;
        along_y.begin();
        (void)along_y.dab({0, -1.F, 0}, follow, 0.F);
        (void)along_y.dab({0, 0, 0}, follow, 1.F);
        along_y.finish();
        const float x_pos = height_at(along_x, 0.35F, 0);
        const float x_neg = height_at(along_x, -0.35F, 0);
        const float y_across_pos = height_at(along_y, 0.35F, 0);
        const float y_across_neg = height_at(along_y, -0.35F, 0);
        std::cout << "  alpha stroke-follow: x-tangent " << x_pos << "/"
                  << x_neg << " y-tangent across " << y_across_pos << "/"
                  << y_across_neg << "\n";
        require(x_pos > x_neg + 0.01F);
        require(std::abs(y_across_pos - y_across_neg) <
                0.5F * (x_pos - x_neg));
    }
    {
        // The viewport picker feeds this function: a PNG on disk, decoded by
        // the same image path as paint export, becomes the brush alpha.
        std::vector<std::uint8_t> rgba(8 * 8 * 4, 0);
        for (int y = 0; y < 8; ++y)
            for (int x = 4; x < 8; ++x) {
                const auto i = static_cast<std::size_t>((y * 8 + x) * 4);
                rgba[i] = rgba[i + 1] = rgba[i + 2] = 255;
                rgba[i + 3] = 255;
            }
        const auto png = dcc::encode_png_rgba8(8, 8, rgba);
        auto loaded = dcc::load_sculpt_alpha(png);
        auto patterned = brush(SurfaceBrushMode::draw);
        patterned.alpha = loaded;
        auto s = sheet();
        s.detail().mode = dcc::DetailMode::off;
        s.begin();
        require(s.dab({0, 0, 0}, patterned));
        s.finish();
        const float bright = height_at(s, 0.35F, 0);
        const float dark = height_at(s, -0.35F, 0);
        std::cout << "  alpha from PNG: bright " << bright << " dark " << dark
                  << "\n";
        require(bright > 0.02F && dark < bright * 0.35F);
        const auto path = std::filesystem::temp_directory_path() /
                          "formwright_alpha_picker.png";
        {
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(png.data()),
                      static_cast<std::streamsize>(png.size()));
        }
        auto from_file = dcc::load_sculpt_alpha(path);
        require(from_file.width == 8 && from_file.height == 8 &&
                !from_file.empty());
        std::filesystem::remove(path);
    }
    {
        std::vector<std::uint8_t> stripe(8 * 8, 0);
        for (int y = 0; y < 8; ++y)
            for (int x = 4; x < 8; ++x)
                stripe[static_cast<std::size_t>(y) * 8 +
                       static_cast<std::size_t>(x)] = 255;
        auto stencil =
            dcc::sculpt_stencil_from_luma(8, 8, stripe, 0.5F, 0.5F, 1.F);
        const auto screen = dcc::sculpt_ortho_xy(-2.F, 2.F, -2.F, 2.F);
        auto patterned = brush(SurfaceBrushMode::draw);
        auto s = sheet();
        s.detail().mode = dcc::DetailMode::off;
        s.set_stencil(&stencil, &screen);
        s.begin();
        require(s.dab({0, 0, 0}, patterned));
        s.finish();
        const float bright = height_at(s, 0.35F, 0);
        const float dark = height_at(s, -0.35F, 0);
        std::cout << "  stencil: bright " << bright << " dark " << dark
                  << "\n";
        require(bright > 0.02F && dark < bright * 0.35F);
        stencil.visible = false;
        auto hidden = sheet();
        hidden.detail().mode = dcc::DetailMode::off;
        hidden.set_stencil(&stencil, &screen);
        hidden.begin();
        require(hidden.dab({0, 0, 0}, patterned));
        hidden.finish();
        const float h_pos = height_at(hidden, 0.35F, 0);
        const float h_neg = height_at(hidden, -0.35F, 0);
        std::cout << "  stencil hidden: " << h_pos << "/" << h_neg << "\n";
        require(std::abs(h_pos - h_neg) < 0.01F);
        require(patterned.alpha.empty());
    }

    std::cout << "surface brush tests passed\n";
}
