// Voxel and surface sculpting: sessions, GPU upload, dabs, commit and keys.
#include "dcc/rotation.hpp"
#include "dcc/surface_relief.hpp"
#include "dcc/texture_set.hpp"
#include "parallel_for.hpp"
#include "viewport_app.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <unordered_map>

namespace formwright_viewport {

void Viewport::set_sculpt_remesh_voxel(float value) {
    std::optional<std::pair<dcc::Vec3, dcc::Vec3>> bounds;
    if (surface_mode && surface)
        bounds = surface->surface().bounds();
    else if (sculpt) {
        if (const auto cells = sculpt->volume().cell_bounds()) {
            const float step = sculpt->volume().voxel_size();
            bounds = std::pair{
                dcc::Vec3{static_cast<float>(cells->first.x) * step,
                          static_cast<float>(cells->first.y) * step,
                          static_cast<float>(cells->first.z) * step},
                dcc::Vec3{static_cast<float>(cells->second.x + 1) * step,
                          static_cast<float>(cells->second.y + 1) * step,
                          static_cast<float>(cells->second.z + 1) * step}};
        }
    }
    if (!bounds || !std::isfinite(value) || value <= 0.F)
        return;
    const auto extent = sub(bounds->second, bounds->first);
    const float longest = std::max({extent.x, extent.y, extent.z});
    if (!(longest > 0.F))
        return;
    // Preview can go beyond the old 384-cell ceiling. Execution separately
    // rejects unsafe workloads before allocating a replacement grid.
    sculpt_voxel_size = std::max(value, longest / 1'000'000.F);
    sculpt_density_explicit = true;
    sculpt_resolution = std::max(
        1, static_cast<int>(std::lround(longest / sculpt_voxel_size)));
    remesh_armed_voxel = 0.F;
    remesh_armed_object = -2;
}

void Viewport::apply_voxel_remesh() {
    if (!sculpt_on || surface_mode || !sculpt)
        return;
    if (gesture.dragging || sculpt->stamp_open()) {
        say("Apply or cancel the live stamp before remeshing");
        return;
    }
    end_sculpt_stroke();
    const auto bounds = sculpt->volume().cell_bounds();
    if (!bounds) {
        say("Remesh needs a nonempty volume");
        return;
    }
    const float old_voxel = sculpt->volume().voxel_size();
    if (std::abs(sculpt_voxel_size - old_voxel) <= old_voxel * 1e-6F) {
        say("The active grid already has this voxel size");
        return;
    }
    const dcc::Vec3 extent{
        static_cast<float>(static_cast<std::int64_t>(bounds->second.x) -
                           bounds->first.x + 1) *
            old_voxel,
        static_cast<float>(static_cast<std::int64_t>(bounds->second.y) -
                           bounds->first.y + 1) *
            old_voxel,
        static_cast<float>(static_cast<std::int64_t>(bounds->second.z) -
                           bounds->first.z + 1) *
            old_voxel};
    const float dimensions[]{extent.x, extent.y, extent.z};
    const auto cost =
        dcc::estimate_remesh(dimensions, sculpt_voxel_size, 0.F, 10);
    show_remesh_guide = true;
    if (!cost.valid || cost.bounding_cells > 64'000'000ULL) {
        say("Remesh refused: over 64 million padded working cells. Choose a "
            "coarser preview");
        return;
    }
    const bool armed = remesh_armed_object == -3 &&
                       remesh_armed_revision == sculpt->revision() &&
                       remesh_armed_voxel == sculpt_voxel_size;
    const auto advice = remesh_advice_for(extent);
    if ((dcc::remesh_needs_confirm(advice) ||
         cost.bounding_cells > 8'000'000ULL) &&
        !armed) {
        remesh_armed_object = -3;
        remesh_armed_revision = sculpt->revision();
        remesh_armed_voxel = sculpt_voxel_size;
        say(std::string(dcc::remesh_advice_text(advice)) + " -- " +
            std::to_string(cost.bounding_cells) +
            " working cells; press Apply Voxel Remesh again to confirm");
        return;
    }
    try {
        auto material =
            sculpt->material().resampled(old_voxel, sculpt_voxel_size);
        // In the grid's own frame, where the new volume goes too.
        const auto mesh = sculpt->local_mesh();
        auto volume =
            dcc::SparseVoxelVolume::voxelize(mesh, sculpt_voxel_size);
        if (!volume.cell_bounds()) {
            say("Remesh produced an empty volume; kept the original");
            return;
        }
        const float brush_voxels = sculpt_brush.radius / old_voxel;
        if (!sculpt->replace_volume(std::move(volume), std::move(material)))
            return;
        sculpt_brush_voxels = brush_voxels;
        size_voxel_brush(sculpt->volume().voxel_size());
        sculpt_uploaded = kSculptNoUpload;
        sculpt_unsaved = true;
        remesh_armed_object = -2;
        remesh_armed_voxel = 0.F;
        show_remesh_guide = false;
        say("Voxel remesh applied; spatial paint transferred. Ctrl+Z restores "
            "the exact old grid and paint");
    } catch (const std::exception &error) {
        say(std::string("Remesh kept the original: ") + error.what());
    }
}

// The session's own brush band, in world units. A local clamp that disagreed
// with the session is how the readout once said one radius while the dab used
// another.
void Viewport::update_stencil_projection() {
    int w{}, h{};
    drawable_size(w, h);
    if (w <= 0 || h <= 0)
        return;
    const auto offset = orbit_offset();
    const auto camera = add(target, offset);
    const auto forward = normalize(scale(offset, -1.F));
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const float half = std::tan(std::max(view_half, 0.01F));
    auto &m = sculpt_screen.m;
    for (float &e : m)
        e = 0.F;
    const auto set_row = [&](int row, dcc::Vec3 axis, float addend) {
        m[row * 4 + 0] = axis.x;
        m[row * 4 + 1] = axis.y;
        m[row * 4 + 2] = axis.z;
        m[row * 4 + 3] = addend;
    };
    if (ortho) {
        const float frame = ortho_frame_half();
        const float sx = 1.F / (aspect * frame);
        const float sy = 1.F / frame;
        set_row(0, scale(right, 0.5F * sx),
                0.5F - 0.5F * sx * dot(right, camera));
        set_row(1, scale(up, 0.5F * sy), 0.5F - 0.5F * sy * dot(up, camera));
        m[15] = 1.F;
    } else {
        const float ax = aspect * half;
        set_row(0, add(scale(right, 0.5F), scale(forward, 0.5F * ax)),
                -0.5F * dot(right, camera) - 0.5F * ax * dot(forward, camera));
        set_row(1, add(scale(up, 0.5F), scale(forward, 0.5F * half)),
                -0.5F * dot(up, camera) - 0.5F * half * dot(forward, camera));
        set_row(3, scale(forward, ax), -ax * dot(forward, camera));
    }
    // The off-axis shift: screen = 0.5 (ndc + shift) + 0.5, so each row
    // gains half the shift times w (row 3, or 1 under ortho).
    for (int row = 0; row < 2; ++row)
        for (int k = 0; k < 4; ++k)
            m[row * 4 + k] +=
                0.5F * view_shift[static_cast<std::size_t>(row)] * m[12 + k];
}

void Viewport::bind_sculpt_stencil() {
    update_stencil_projection();
    const dcc::SculptStencil *stencil =
        sculpt_stencil.visible && !sculpt_stencil.empty() ? &sculpt_stencil
                                                          : nullptr;
    if (sculpt)
        sculpt->set_stencil(stencil, &sculpt_screen);
    if (surface)
        surface->set_stencil(stencil, &sculpt_screen);
}

void Viewport::load_sculpt_stencil_file() {
    const auto chosen = ask_for_image_file();
    if (chosen.empty())
        return;
    try {
        load_brush_image_file(chosen, true);
    } catch (const std::exception &error) {
        say(std::string("Stencil load failed: ") + error.what());
    }
}

void Viewport::update_stencil_transform(int mx, int my) {
    int w{}, h{};
    drawable_size(w, h);
    const float dx = static_cast<float>(mx - stencil_anchor_x) /
                     static_cast<float>(std::max(w, 1));
    const float dy = static_cast<float>(stencil_anchor_y - my) /
                     static_cast<float>(std::max(h, 1));
    if (stencil_xf == StencilXf::move) {
        sculpt_stencil.center_x = std::clamp(stencil_start_cx + dx, 0.F, 1.F);
        sculpt_stencil.center_y = std::clamp(stencil_start_cy + dy, 0.F, 1.F);
    } else if (stencil_xf == StencilXf::scale) {
        const float factor = std::exp(dy * 3.F);
        sculpt_stencil.scale =
            std::clamp(stencil_start_scale * factor, 0.05F, 4.F);
        if (paint.painting())
            paint_stencil_height =
                std::clamp(stencil_start_height * factor, 0.05F, 4.F);
    } else if (stencil_xf == StencilXf::rotate) {
        sculpt_stencil.rotation = stencil_start_rot + dx * 6.F;
    }
    bind_sculpt_stencil();
}

void Viewport::load_sculpt_alpha_file() {
    const auto chosen = ask_for_image_file();
    if (chosen.empty())
        return;
    try {
        load_brush_image_file(chosen, false);
    } catch (const std::exception &error) {
        say(std::string("Alpha load failed: ") + error.what());
    }
}

std::pair<float, float> Viewport::sculpt_radius_limits() {
    const float voxel =
        sculpt ? sculpt->volume().voxel_size() : sculpt_voxel_size;
    return std::pair{dcc::kSculptBrushMinVoxels * voxel,
                     dcc::kSculptBrushMaxVoxels * voxel};
}

// Keep the brush the same size in voxels, so a new object or density does
// not leave it a speck or a boulder.
void Viewport::size_voxel_brush(float voxel_size) {
    sculpt_brush.radius =
        std::clamp(sculpt_brush_voxels, dcc::kSculptBrushMinVoxels,
                   dcc::kSculptBrushMaxVoxels) *
        voxel_size;
}

// Right-drag sizes the brush the way 3D-Coat does. Measured from where the
// drag began rather than event to event, so going back to the start puts
// both values back exactly. Across is multiplicative -- a doubling every
// 140 pixels -- so the same flick suits a speck and a boulder; up and down
// moves strength linearly, 300 pixels end to end.
void Viewport::begin_brush_drag(int x, int y) {
    brush_drag.x = x;
    brush_drag.y = y;
    if (paint.painting()) {
        brush_drag.radius = brush_radius;
        brush_drag.strength = brush_opacity;
    } else if (surface_mode && surface) {
        brush_drag.radius = surface_brush.radius;
        brush_drag.strength = surface_brush.strength;
    } else {
        brush_drag.radius = sculpt_brush.radius;
        brush_drag.strength = sculpt_brush.strength;
    }
}

void Viewport::brush_drag_motion(int x, int y) {
    const float across = static_cast<float>(x - brush_drag.x);
    const float up = static_cast<float>(brush_drag.y - y);
    const float scale_by = std::exp2(across / 140.F);
    const float strength = brush_drag.strength + up / 300.F;
    char buffer[96];
    if (paint.painting()) {
        brush_radius = std::clamp(brush_drag.radius * scale_by, 2.F, 512.F);
        brush_opacity = std::clamp(strength, 0.05F, 1.F);
        std::snprintf(buffer, sizeof buffer,
                      "Paint radius %.0f px  opacity %.2f",
                      static_cast<double>(brush_radius),
                      static_cast<double>(brush_opacity));
    } else if (surface_mode && surface) {
        const auto [low, high] = surface_radius_limits();
        surface_brush.radius =
            std::clamp(brush_drag.radius * scale_by, low, high);
        surface_brush.strength = std::clamp(strength, 0.02F, 1.F);
        // Remembered on screen, as , and . remember it.
        if (const auto box = surface->surface().bounds()) {
            const float per_pixel =
                world_per_pixel_at(scale(add(box->first, box->second), 0.5F));
            if (per_pixel > 0.F)
                surface_brush_pixels = surface_brush.radius / per_pixel;
        }
        std::snprintf(buffer, sizeof buffer,
                      "Surface radius %.3g  strength %.2f",
                      static_cast<double>(surface_brush.radius),
                      static_cast<double>(surface_brush.strength));
    } else if (sculpt) {
        const auto [low, high] = sculpt_radius_limits();
        sculpt_brush.radius =
            std::clamp(brush_drag.radius * scale_by, low, high);
        sculpt_brush.strength = std::clamp(strength, 0.02F, 1.F);
        if (low > 0.F)
            sculpt_brush_voxels =
                sculpt_brush.radius * dcc::kSculptBrushMinVoxels / low;
        std::snprintf(buffer, sizeof buffer,
                      "Sculpt radius %.3g  strength %.2f",
                      static_cast<double>(sculpt_brush.radius),
                      static_cast<double>(sculpt_brush.strength));
    } else {
        return;
    }
    // The toast only: one log line per motion event would push everything
    // else out of the agent's message list.
    paint_note = buffer;
    paint_note_until = formwright_sdl::ticks() + 2600;
}

// Where brush cursors are drawn: the pointer, except while a right-drag is
// sizing the brush, when the ring stays where the drag began.
void Viewport::brush_cursor(int &raw_x, int &raw_y) const {
    if (drag == Drag::brush) {
        raw_x = brush_drag.x;
        raw_y = brush_drag.y;
        return;
    }
    formwright_sdl::mouse_state(&raw_x, &raw_y);
}

std::pair<float, float> Viewport::surface_radius_limits() {
    float extent = 1.F;
    if (surface)
        if (const auto box = surface->surface().bounds())
            extent = std::max({box->second.x - box->first.x,
                               box->second.y - box->first.y,
                               box->second.z - box->first.z});
    return std::pair{extent * 0.002F, extent * 0.5F};
}

// Shared by the Ctrl+E binding and the discard guard, so "Export first" and
// the key press cannot drift apart. Reports success: a failed export must not
// be mistaken for saved work.
bool Viewport::export_sculpt() {
    if (!sculpt)
        return false;
    try {
        dcc::export_obj_file(surface_mode && surface ? surface->mesh()
                                                     : sculpt->mesh(),
                             sculpt_export_path);
        sculpt_unsaved = false;
        say("Exported " + sculpt_export_path.filename().string());
        return true;
    } catch (const std::exception &error) {
        say(std::string("Export failed: ") + error.what());
        return false;
    }
}

void Viewport::delete_sculpt_chunk(SculptGpuChunk &chunk) {
    glDeleteBuffers(1, &chunk.mbo);
    glDeleteBuffers(1, &chunk.vbo);
    glDeleteBuffers(1, &chunk.ebo);
    glDeleteVertexArrays(1, &chunk.vao);
    sculpt_index_count -= chunk.count;
}

// Per chunk: a dab re-extracts and re-uploads only the bricks it moved, so a
// stroke costs the same on a sculpt of any size. Uploading the welded whole
// mesh instead measured 30 ms and 16 MB per dab at 250 voxels across, and
// 80 ms and 41 MB at 400 -- the lag that made big sculpts unusable. The
// revision gate still makes a refused dab cost nothing at all.
dcc::VoxelPbr Viewport::voxel_paint_material() const {
    const auto rgb = dcc::hsv_to_rgb(channel_hsv[kChBase]);
    const auto byte = [](float v) {
        return static_cast<std::uint8_t>(
            std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
    };
    dcc::VoxelPbr out{{byte(rgb.r), byte(rgb.g), byte(rgb.b), 255},
                      byte(channel_scalar[kChMetallic]),
                      byte(channel_scalar[kChRoughness])};
    const auto emission = dcc::hsv_to_rgb(channel_hsv[kChEmissive]);
    out.emission = {byte(emission.r), byte(emission.g), byte(emission.b)};
    out.emission_strength = byte(channel_scalar[kChEmissionStrength]);
    out.subsurface = byte(channel_scalar[kChSubsurface]);
    const auto radius = dcc::hsv_to_rgb(channel_hsv[kChSubsurfaceRadius]);
    out.subsurface_radius = {byte(radius.r), byte(radius.g), byte(radius.b)};
    out.subsurface_scale = byte(channel_scalar[kChSubsurfaceScale]);
    out.detail =
        voxel_detail >= 2 ? static_cast<std::uint8_t>(voxel_detail - 1) : 0;
    out.detail_strength = byte(voxel_detail_depth);
    out.detail_scale = byte(voxel_detail_size);
    return out;
}

dcc::VoxelPbrMask Viewport::voxel_paint_mask() const {
    // The armed paint channels, as the material bytes they cover.
    constexpr std::pair<std::size_t, dcc::VoxelPbrMask> kBits[]{
        {kChBase, 0x000F},
        {kChMetallic, 0x0010},
        {kChRoughness, 0x0020},
        {kChEmissive, 0x01C0},
        {kChEmissionStrength, 0x0200},
        {kChSubsurface, 0x0400},
        {kChSubsurfaceRadius, 0x3800},
        {kChSubsurfaceScale, 0x4000}};
    dcc::VoxelPbrMask mask = 0;
    for (const auto &[channel, bits] : kBits)
        if (channel_armed[channel])
            mask = static_cast<dcc::VoxelPbrMask>(mask | bits);
    // Detail is armed by choosing a pattern, or smoothing it away.
    if (voxel_detail > 0)
        mask |= dcc::kVoxelPbrDetail;
    return mask;
}

namespace {
// Paint moved from one grid and transform to another: each sample's cell
// centre, out of its grid's frame into the world, through the old model's
// inverse into the object and out through the new model, into the new
// grid's frame, splatted over the new cells it spans.
dcc::SparseVoxelMaterial resample_paint(const dcc::SparseVoxelMaterial &from,
                                        float from_voxel,
                                        const Mat4 &from_model,
                                        const dcc::SymmetryFrame &from_grid,
                                        float to_voxel, const Mat4 &to_model,
                                        const dcc::SymmetryFrame &to_grid) {
    dcc::SparseVoxelMaterial out;
    const auto to_local = inverse_affine(from_model);
    const int spread = std::max(
        0, static_cast<int>(std::ceil(from_voxel / to_voxel * 0.5F)) - 1);
    from.each([&](dcc::VoxelCoord cell, const dcc::VoxelPbr &value) {
        const dcc::Vec3 world = from_grid.world_point(
            {(static_cast<float>(cell.x) + 0.5F) * from_voxel,
             (static_cast<float>(cell.y) + 0.5F) * from_voxel,
             (static_cast<float>(cell.z) + 0.5F) * from_voxel});
        const auto moved = to_grid.local_point(
            mat4_point(to_model, mat4_point(to_local, world)));
        const dcc::VoxelCoord centre{
            static_cast<std::int32_t>(std::floor(moved.x / to_voxel)),
            static_cast<std::int32_t>(std::floor(moved.y / to_voxel)),
            static_cast<std::int32_t>(std::floor(moved.z / to_voxel))};
        for (int dz = -spread; dz <= spread; ++dz)
            for (int dy = -spread; dy <= spread; ++dy)
                for (int dx = -spread; dx <= spread; ++dx)
                    out.put({centre.x + dx, centre.y + dy, centre.z + dz},
                            value);
    });
    return out;
}

// Where a grid sculpted on an object whose model was `then` sits now that it
// is `now`, when all that happened between them is a move, a turn and an
// even scale: the frame carried along, and the factor the voxels scale by.
// A squash, a shear or a mirror needs new voxels instead.
std::optional<std::pair<dcc::SymmetryFrame, float>>
carried_grid(const Mat4 &then, const Mat4 &now,
             const dcc::SymmetryFrame &grid) {
    const auto column = [](const Mat4 &m, std::size_t c) {
        return dcc::Vec3{m.m[c * 4], m.m[c * 4 + 1], m.m[c * 4 + 2]};
    };
    const auto det3 = [&](const Mat4 &m) {
        return dot(column(m, 0), cross(column(m, 1), column(m, 2)));
    };
    if (!(std::abs(det3(then)) > 1e-12F))
        return std::nullopt;
    const Mat4 motion = mat4_multiply(now, inverse_affine(then));
    const float det = det3(motion);
    if (!(det > 0.F) || !std::isfinite(det))
        return std::nullopt;
    const float k = std::cbrt(det);
    for (std::size_t i = 0; i < 3; ++i)
        for (std::size_t j = 0; j < 3; ++j) {
            const float want = i == j ? k * k : 0.F;
            if (std::abs(dot(column(motion, i), column(motion, j)) - want) >
                1e-4F * k * k)
                return std::nullopt;
        }
    dcc::SymmetryFrame out;
    out.origin = mat4_point(motion, grid.origin);
    // Turned as the object turned, then made orthonormal again so float
    // error cannot creep in over many moves.
    const auto x = normalize(mat4_vector(motion, grid.axes[0]));
    auto y = mat4_vector(motion, grid.axes[1]);
    y = normalize(sub(y, scale(x, dot(x, y))));
    out.axes = {x, y, cross(x, y)};
    return std::pair{out, k};
}
} // namespace

std::array<float, 8> Viewport::object_shape(int object, bool local) const {
    std::array<float, 8> out{};
    if (object < 0 || object >= static_cast<int>(scene.objects.size()) ||
        static_cast<std::size_t>(object) >= object_model.size())
        return out;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    const auto &model = object_model[static_cast<std::size_t>(object)];
    dcc::Vec3 low{1e30F, 1e30F, 1e30F}, high{-1e30F, -1e30F, -1e30F};
    std::size_t indices = 0;
    const auto first = static_cast<std::size_t>(node.first_draw);
    for (std::size_t d = first;
         d < first + node.draw_count && d < scene.draws.size(); ++d) {
        const auto &draw = scene.draws[d];
        indices += draw.index_count;
        for (std::size_t i = draw.first_index;
             i < draw.first_index + draw.index_count &&
             i < scene.indices.size();
             ++i) {
            const auto v = scene.indices[i];
            if (v >= scene.vertices.size())
                continue;
            const auto p = local
                               ? scene.vertices[v].position
                               : mat4_point(model, scene.vertices[v].position);
            low = {std::min(low.x, p.x), std::min(low.y, p.y),
                   std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y),
                    std::max(high.z, p.z)};
        }
    }
    out = {static_cast<float>(indices),
           0.F,
           low.x,
           low.y,
           low.z,
           high.x,
           high.y,
           high.z};
    return out;
}

const dcc::SurfaceRelief *Viewport::object_relief(int object) const {
    if (object < 0 ||
        static_cast<std::size_t>(object) >= scene.objects.size() ||
        !dcc::has_vertex_materials(scene))
        return nullptr;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    for (std::uint32_t d = node.first_draw;
         d < node.first_draw + node.draw_count && d < scene.draws.size();
         ++d) {
        const auto &draw = scene.draws[d];
        for (std::uint32_t k = draw.first_index;
             k < draw.first_index + draw.index_count &&
             k < scene.indices.size();
             ++k) {
            const auto v = scene.indices[k];
            if (v >= scene.vertex_materials.size())
                continue;
            const auto layer =
                scene.vertex_materials[v][dcc::kVertexReliefByte];
            if (layer != 0 && layer <= scene.reliefs.size())
                return scene.reliefs[layer - 1U].field.get();
        }
    }
    return nullptr;
}

dcc::ReliefFrame Viewport::relief_frame_for(int object) const {
    const auto index = static_cast<std::size_t>(object);
    const Mat4 into = inverse_affine(object >= 0 && index < object_model.size()
                                         ? object_model[index]
                                         : Mat4{});
    dcc::ReliefFrame frame;
    // Mat4 is column-major; the frame is row-major 3x4.
    for (std::size_t r = 0; r < 3; ++r)
        for (std::size_t c = 0; c < 4; ++c)
            frame.m[r * 4 + c] = into.m[c * 4 + r];
    return frame;
}

void Viewport::stash_voxel_record() {
    if (!sculpt || surface_mode || sculpt_object < 0 ||
        sculpt_object >= object_count())
        return;
    auto &record =
        voxel_records[scene.objects[static_cast<std::size_t>(sculpt_object)]
                          .name];
    record.volume = sculpt->volume().encode();
    record.material = sculpt->material().empty() ? std::vector<std::uint8_t>{}
                                                 : sculpt->material().encode();
    record.relief = sculpt->relief().empty() ? std::vector<std::uint8_t>{}
                                             : sculpt->relief().encode();
    // The object's matrix now, not at entry: the grid's place in the world
    // is fixed, and a transform made during the session (R, G and S still
    // reach the object) changed how the object relates to it.
    if (models_dirty)
        rebuild_models();
    record.model = object_model[static_cast<std::size_t>(sculpt_object)];
    record.grid = sculpt->frame();
    record.framed = true;
    record.shape = object_shape(sculpt_object, true);
}

std::optional<Viewport::MatchedVolume>
Viewport::matching_voxel_record(int object) const {
    if (object < 0 || object >= static_cast<int>(scene.objects.size()))
        return std::nullopt;
    const auto found = voxel_records.find(
        scene.objects[static_cast<std::size_t>(object)].name);
    if (found == voxel_records.end() || found->second.volume.empty())
        return std::nullopt;
    const auto &record = found->second;
    const auto &model = object_model[static_cast<std::size_t>(object)];
    const auto decoded = [&](float factor) -> std::optional<MatchedVolume> {
        try {
            auto bytes = record.volume;
            // The encoding's voxel size (bytes 4..7): scaling it scales the
            // whole grid about its frame's origin, distances being stored
            // in voxels.
            if (bytes.size() >= 8 && std::abs(factor - 1.F) > 1e-5F) {
                const auto voxel = std::bit_cast<std::uint32_t>(
                    std::bit_cast<float>(static_cast<std::uint32_t>(
                        bytes[4] | bytes[5] << 8U | bytes[6] << 16U |
                        bytes[7] << 24U)) *
                    factor);
                for (std::size_t b = 0; b < 4; ++b)
                    bytes[4 + b] =
                        static_cast<std::uint8_t>(voxel >> (8U * b));
            }
            return MatchedVolume{dcc::SparseVoxelVolume::decode(bytes),
                                 record.grid};
        } catch (const std::exception &) {
            return std::nullopt;
        }
    };
    if (record.framed) {
        // The object's own geometry is what must be unchanged; where it
        // stands is the grid's to follow.
        const auto now = object_shape(object, true);
        const float extent = std::max(
            {now[5] - now[2], now[6] - now[3], now[7] - now[4], 1e-6F});
        if (now[0] != record.shape[0])
            return std::nullopt;
        for (std::size_t i = 2; i < 8; ++i)
            if (std::abs(now[i] - record.shape[i]) > extent * 0.02F)
                return std::nullopt;
        const auto carried = carried_grid(record.model, model, record.grid);
        if (!carried)
            return std::nullopt;
        auto out = decoded(carried->second);
        if (out)
            out->grid = carried->first;
        return out;
    }
    // A record from before grids had frames: in the world, so only an object
    // that has not moved at all can use it.
    const auto now = object_shape(object);
    const float extent =
        std::max({now[5] - now[2], now[6] - now[3], now[7] - now[4], 1e-6F});
    // Committing rebases the object's pivot while preserving its world
    // transform. Rebuilding that matrix can round its translation by a few
    // float ULPs; exact equality would discard the grid and resample paint
    // on an otherwise unchanged object.
    float basis_scale = 0.F;
    for (std::size_t i = 0; i < 12; ++i)
        basis_scale = std::max(basis_scale, std::abs(record.model.m[i]));
    for (std::size_t i = 0; i < 16; ++i) {
        const float tolerance = i >= 12 && i < 15
                                    ? extent * 1e-6F
                                    : std::max(basis_scale, 1e-6F) * 1e-6F;
        if (std::abs(record.model.m[i] - model.m[i]) > tolerance)
            return std::nullopt;
    }
    if (now[0] != record.shape[0])
        return std::nullopt;
    for (std::size_t i = 2; i < 8; ++i)
        if (std::abs(now[i] - record.shape[i]) > extent * 0.02F)
            return std::nullopt;
    return decoded(1.F);
}

// "sculpt.voxel_records": one line per object -- its name, then the 16
// model numbers and 8 shape numbers, then for a framed grid its origin and
// three axes (12 numbers), tab separated. The volumes and their
// paint are Project::volumes entries "voxel/<name>" and
// "voxel_paint/<name>".
void Viewport::load_voxel_records(const dcc::Project &project) {
    voxel_records.clear();
    voxel_smart_materials.clear();
    if (const auto smart = project.extensions.find("sculpt.voxel_smart");
        smart != project.extensions.end()) {
        std::istringstream lines(
            std::string(smart->second.begin(), smart->second.end()));
        std::string line;
        while (std::getline(lines, line)) {
            const auto tab = line.find('\t');
            if (tab != std::string::npos && tab > 0)
                voxel_smart_materials[line.substr(0, tab)] =
                    line.substr(tab + 1);
        }
    }
    const auto found = project.extensions.find("sculpt.voxel_records");
    if (found == project.extensions.end())
        return;
    std::istringstream lines(
        std::string(found->second.begin(), found->second.end()));
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string name;
        if (!std::getline(fields, name, '\t') || name.empty())
            continue;
        VoxelRecord record;
        bool ok = true;
        for (auto &v : record.model.m)
            ok = ok && static_cast<bool>(fields >> v);
        for (auto &v : record.shape)
            ok = ok && static_cast<bool>(fields >> v);
        // Then, for a framed grid, its origin and three axes.
        std::array<float, 12> grid{};
        bool framed = ok;
        for (auto &v : grid)
            framed = framed && static_cast<bool>(fields >> v);
        if (framed) {
            record.framed = true;
            record.grid.origin = {grid[0], grid[1], grid[2]};
            for (std::size_t a = 0; a < 3; ++a)
                record.grid.axes[a] = {grid[3 + a * 3], grid[4 + a * 3],
                                       grid[5 + a * 3]};
        }
        const auto volume = project.volumes.find("voxel/" + name);
        if (!ok || volume == project.volumes.end())
            continue;
        record.volume = volume->second;
        if (const auto stored = project.volumes.find("voxel_paint/" + name);
            stored != project.volumes.end())
            record.material = stored->second;
        if (const auto stored = project.volumes.find("voxel_relief/" + name);
            stored != project.volumes.end())
            record.relief = stored->second;
        voxel_records.emplace(name, std::move(record));
    }
}

std::function<std::optional<std::array<float, 8>>(dcc::Vec3, dcc::Vec3)>
Viewport::voxel_paint_sampler(int object) {
    if (object < 0 || object >= object_count())
        return {};
    // The voxels' paint, then the relief's laid over it by coverage, as the
    // renderers lay it -- the bake then carries detail finer than the
    // voxels into the textures.
    auto voxels = voxel_volume_paint_sampler(object);
    const dcc::SurfaceRelief *relief = nullptr;
    if (sculpt && sculpt_on && !surface_mode && object == sculpt_object)
        relief = &sculpt->relief();
    else
        relief = object_relief(object);
    if (relief == nullptr || !relief->maybe_painted())
        return voxels;
    const dcc::SurfaceRelief *layers[]{relief};
    const auto fine =
        std::make_shared<const dcc::ReliefSampler>(dcc::pack_reliefs(layers));
    const auto into = relief_frame_for(object);
    return [voxels = std::move(voxels), fine,
            into](dcc::Vec3 point,
                  dcc::Vec3 normal) -> std::optional<std::array<float, 8>> {
        auto out = voxels ? voxels(point, normal) : std::nullopt;
        const auto read =
            fine->paint(1, into.point(point), into.normal(normal));
        const float c = read.coverage;
        if (!(c > 0.F))
            return out;
        if (!out) {
            // Only the relief holds paint here: its own, unglowing.
            return std::array<float, 8>{
                read.color.x,  read.color.y, read.color.z, read.roughness,
                read.metallic, 0.F,          0.F,          0.F};
        }
        auto &v = *out;
        const float to[5]{read.color.x, read.color.y, read.color.z,
                          read.roughness, read.metallic};
        for (std::size_t k = 0; k < 5; ++k)
            v[k] += (to[k] - v[k]) * c;
        return out;
    };
}

std::function<std::optional<std::array<float, 8>>(dcc::Vec3, dcc::Vec3)>
Viewport::voxel_volume_paint_sampler(int object) {
    if (object < 0 || object >= object_count())
        return {};
    // A session still open on the object is the newest paint.
    if (object == sculpt_object)
        stash_voxel_record();
    const auto found = voxel_records.find(
        scene.objects[static_cast<std::size_t>(object)].name);
    if (found == voxel_records.end() || found->second.material.empty() ||
        found->second.volume.size() < 8)
        return {};
    auto material = std::make_shared<dcc::SparseVoxelMaterial>();
    try {
        *material = dcc::SparseVoxelMaterial::decode(found->second.material);
    } catch (const std::exception &) {
        return {};
    }
    const auto &bytes = found->second.volume;
    const float voxel = std::bit_cast<float>(static_cast<std::uint32_t>(
        bytes[4] | bytes[5] << 8U | bytes[6] << 16U | bytes[7] << 24U));
    // The paint is keyed where the object stood when it was sculpted; a
    // point on it now goes back through its current transform.
    const Mat4 then = found->second.model;
    const Mat4 now_inverse =
        inverse_affine(object_model[static_cast<std::size_t>(object)]);
    const auto grid = found->second.grid;
    return [material, voxel, then, now_inverse,
            grid](dcc::Vec3 point,
                  dcc::Vec3 normal) -> std::optional<std::array<float, 8>> {
        // Into the object, out where it stood then, into the grid.
        const auto p =
            grid.local_point(mat4_point(then, mat4_point(now_inverse, point)));
        const auto n = normalize(grid.local_vector(
            mat4_vector(then, mat4_vector(now_inverse, normal))));
        // The surface a bake hits sits within a voxel or so of the painted
        // shell: look a few voxels in if the point itself reads nothing.
        for (int step = 0; step <= 3; ++step) {
            const dcc::Vec3 at{p.x - n.x * voxel * static_cast<float>(step),
                               p.y - n.y * voxel * static_cast<float>(step),
                               p.z - n.z * voxel * static_cast<float>(step)};
            if (const auto m = material->painted_at(at, voxel)) {
                // Emission as colour times strength (of 10), unclipped: a
                // Game-Ready Copy divides its map by the peak and keeps that
                // as the material's strength; 8-bit maps clip it on writing.
                const float glow =
                    static_cast<float>(m->emission_strength) / 255.F * 10.F;
                const auto lit = [&](std::uint8_t c) {
                    return static_cast<float>(c) / 255.F * glow;
                };
                return std::array<float, 8>{
                    static_cast<float>(m->color[0]) / 255.F,
                    static_cast<float>(m->color[1]) / 255.F,
                    static_cast<float>(m->color[2]) / 255.F,
                    static_cast<float>(m->roughness) / 255.F,
                    static_cast<float>(m->metallic) / 255.F,
                    lit(m->emission[0]),
                    lit(m->emission[1]),
                    lit(m->emission[2])};
            }
        }
        return std::nullopt;
    };
}

std::function<dcc::Vec3(dcc::Vec3, dcc::Vec3)>
Viewport::relief_sampler(int object) {
    const dcc::SurfaceRelief *relief = nullptr;
    if (sculpt && sculpt_on && !surface_mode && object == sculpt_object)
        relief = &sculpt->relief();
    else
        relief = object_relief(object);
    if (relief == nullptr || relief->empty())
        return {};
    const dcc::SurfaceRelief *layers[]{relief};
    const auto sampler =
        std::make_shared<const dcc::ReliefSampler>(dcc::pack_reliefs(layers));
    const auto into = relief_frame_for(object);
    const auto out = into.inverse();
    return [sampler, into, out](dcc::Vec3 point, dcc::Vec3 normal) {
        const auto n = into.normal(normal);
        const auto bent = sampler->bend(1, into.point(point), n);
        return out.normal(bent);
    };
}

void Viewport::save_voxel_records(dcc::Project &project) {
    // An open voxel session is saved as it stands, committed or not.
    stash_voxel_record();
    std::erase_if(project.volumes, [](const auto &entry) {
        return entry.first.starts_with("voxel/") ||
               entry.first.starts_with("voxel_paint/") ||
               entry.first.starts_with("voxel_relief/");
    });
    std::ostringstream text;
    text.precision(9);
    for (const auto &[name, record] : voxel_records) {
        // Records for objects since deleted or renamed are dropped.
        bool present = false;
        for (const auto &object : scene.objects)
            present = present || object.name == name;
        if (!present || record.volume.empty())
            continue;
        text << name;
        for (const float v : record.model.m)
            text << '\t' << v;
        for (const float v : record.shape)
            text << '\t' << v;
        if (record.framed) {
            const auto &g = record.grid;
            for (const auto p : {g.origin, g.axes[0], g.axes[1], g.axes[2]})
                text << '\t' << p.x << '\t' << p.y << '\t' << p.z;
        }
        text << '\n';
        project.volumes["voxel/" + name] = record.volume;
        if (!record.material.empty())
            project.volumes["voxel_paint/" + name] = record.material;
        if (!record.relief.empty())
            project.volumes["voxel_relief/" + name] = record.relief;
    }
    // "sculpt.voxel_smart": each object's remembered smart material, a
    // "name<TAB>path" line each.
    std::string smart;
    for (const auto &[name, path] : voxel_smart_materials) {
        bool present = false;
        for (const auto &object : scene.objects)
            present = present || object.name == name;
        if (present && !path.empty())
            smart += name + '\t' + path + '\n';
    }
    if (smart.empty())
        project.extensions.erase("sculpt.voxel_smart");
    else
        project.extensions["sculpt.voxel_smart"] =
            std::vector<std::uint8_t>(smart.begin(), smart.end());
    const auto block = text.str();
    if (block.empty())
        project.extensions.erase("sculpt.voxel_records");
    else
        project.extensions["sculpt.voxel_records"] =
            std::vector<std::uint8_t>(block.begin(), block.end());
}

dcc::Vec3 Viewport::view_back_direction() const {
    return {std::cos(pitch) * std::sin(yaw), std::sin(pitch),
            std::cos(pitch) * std::cos(yaw)};
}

bool Viewport::picker_available() const {
    return paint.painting() ||
           (sculpt_on && !surface_mode &&
            (sculpt_tool == SculptTool::paint || voxel_paint_clay));
}

std::shared_ptr<const dcc::PaintPattern> Viewport::voxel_paint_pattern() {
    if (voxel_pattern <= 0)
        return nullptr;
    const auto library = material_library();
    if (static_cast<std::size_t>(voxel_pattern) > library.size()) {
        // An imported texture set, numbered after the graphs.
        const auto sets = texture_set_library();
        const auto k =
            static_cast<std::size_t>(voxel_pattern) - library.size() - 1;
        if (k >= sets.size())
            return nullptr;
        auto &cached = paint_patterns[sets[k].string()];
        if (!cached) {
            try {
                auto set = dcc::load_texture_set(sets[k]);
                cached = std::make_shared<const dcc::PaintPattern>(
                    dcc::PaintPattern::from_images(std::move(set.name),
                                                   std::move(set.images)));
            } catch (const std::exception &e) {
                say(std::string("Pattern: ") + e.what());
                return nullptr;
            }
        }
        return cached;
    }
    const auto path = library[static_cast<std::size_t>(voxel_pattern - 1)];
    auto &cached = paint_patterns[path.string()];
    if (!cached) {
        try {
            std::ifstream file(path, std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            cached = std::make_shared<const dcc::PaintPattern>(
                dcc::PaintPattern::from_graph(
                    dcc::material_graph_from_json(text.str()), 512));
        } catch (const std::exception &e) {
            say(std::string("Pattern: ") + e.what());
            return nullptr;
        }
    }
    return cached;
}

float Viewport::voxel_pattern_tile() const {
    if (sculpt_object < 0 ||
        static_cast<std::size_t>(sculpt_object) >= scene.objects.size())
        return 1.F;
    const auto shape = object_shape(sculpt_object);
    const float extent = std::max(
        {shape[5] - shape[2], shape[6] - shape[3], shape[7] - shape[4]});
    return std::max(extent, 1e-4F) *
           std::clamp(voxel_pattern_size, 0.01F, 4.F);
}

std::optional<dcc::SculptSession::ReliefBrush>
Viewport::voxel_relief_brush() const {
    if (!sculpt_on || surface_mode || sculpt_tool != SculptTool::paint)
        return std::nullopt;
    if (voxel_relief_erase)
        return dcc::SculptSession::ReliefBrush{dcc::ReliefStamp::Mode::erase,
                                               0.F, paint_image_coverage};
    // A pattern lays its own height, a twenty-fifth of a tile deep at
    // relief 1.
    if (voxel_pattern > 0 && voxel_pattern_height &&
        voxel_pattern_relief > 0.F) {
        dcc::SculptSession::ReliefBrush brush{
            dcc::ReliefStamp::Mode::raise,
            voxel_pattern_relief * 0.04F * voxel_pattern_tile(), true};
        brush.pattern = true;
        return brush;
    }
    const auto usage = paint_image_usage;
    if (!paint_image_enabled ||
        (usage != dcc::BrushImageUsage::normal_relief &&
         usage != dcc::BrushImageUsage::height_profile &&
         usage != dcc::BrushImageUsage::normal_height))
        return std::nullopt;
    // Full white stands a tenth of the brush radius proud at strength 1:
    // relief the size of the stamp, whatever the object's scale.
    return dcc::SculptSession::ReliefBrush{
        paint_profile_invert ? dcc::ReliefStamp::Mode::lower
                             : dcc::ReliefStamp::Mode::raise,
        std::max(paint_profile_strength, 0.F) * 0.1F * sculpt_brush.radius,
        paint_image_coverage};
}

void Viewport::sync_clay_material() {
    if (sculpt)
        sculpt->set_relief_brush(voxel_relief_brush());
    if (sculpt) {
        // The voxel Paint tool's pattern, its tile in the object's own
        // units (the relief's frame).
        const bool painting =
            sculpt_on && !surface_mode && sculpt_tool == SculptTool::paint;
        auto pattern = painting ? voxel_paint_pattern() : nullptr;
        // The tile is only read with a pattern, and measuring it walks the
        // whole object: not paid at every stroke start without one.
        const float tile = pattern
                               ? voxel_pattern_tile() *
                                     relief_frame_for(sculpt_object).scale()
                               : 1.F;
        sculpt->set_paint_pattern(std::move(pattern), tile);
    }
    if (sculpt)
        sculpt->set_clay_material(voxel_paint_clay
                                      ? std::optional(voxel_paint_material())
                                      : std::nullopt,
                                  voxel_paint_mask());
}

bool Viewport::sculpt_material_live() const {
    return sculpt && (!sculpt->material().empty() || voxel_paint_clay ||
                      !sculpt->relief().empty() || voxel_relief_painting());
}

void Viewport::upload_sculpt_material(dcc::VoxelCoord key,
                                      SculptGpuChunk &chunk) {
    const auto *brick = sculpt->chunk(key);
    if (brick == nullptr || chunk.mbo == 0)
        return;
    // PreviewVertexMaterial's layout, every vertex all paint (the shader's
    // mode 1 reads no weight): what a commit carries onto the mesh.
    // Chunk vertices are in the grid's own frame, as the paint is: read it
    // there directly (material_at takes a world point).
    std::vector<dcc::PreviewVertexMaterial> bytes(brick->vertices.size());
    const float voxel = sculpt->volume().voxel_size();
    for (std::size_t i = 0; i < brick->vertices.size(); ++i) {
        bytes[i] = vertex_paint(
            {sculpt->material().at(brick->vertices[i].position, voxel,
                                   sculpt->base_material()),
             1.F});
        // Every live vertex reads the session's relief (layer 1 of its own
        // pack); where there is none the lookup leaves the normal be.
        bytes[i][dcc::kVertexReliefByte] = 1;
    }
    glBindBuffer(GL_ARRAY_BUFFER, chunk.mbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(bytes.size() * sizeof(bytes[0])),
                 bytes.data(), GL_DYNAMIC_DRAW);
}

void Viewport::upload_sculpt_mesh() {
    if (!sculpt)
        return;
    // Paint alone recolours the chunks it reached; no shape to re-extract.
    if (sculpt_uploaded == sculpt->revision()) {
        if (sculpt_material_uploaded != sculpt->material_revision()) {
            for (const auto key : sculpt->take_material_chunks())
                if (auto found = sculpt_gpu.find(key);
                    found != sculpt_gpu.end())
                    upload_sculpt_material(key, found->second);
            sculpt_material_uploaded = sculpt->material_revision();
        }
        return;
    }
    // A new session, a changed voxel size, or a commit drops every buffer; the
    // volume's own report covers everything after that.
    const bool fresh = sculpt_uploaded == kSculptNoUpload;
    auto changes = sculpt->take_chunk_changes();
    if (fresh || changes.rebuilt) {
        for (auto &[key, chunk] : sculpt_gpu) {
            static_cast<void>(key);
            delete_sculpt_chunk(chunk);
        }
        sculpt_gpu.clear();
        sculpt_index_count = 0;
        if (!changes.rebuilt)
            changes.keys = sculpt->chunk_keys();
    }
    for (const auto key : changes.keys) {
        const auto *brick = sculpt->chunk(key);
        auto found = sculpt_gpu.find(key);
        if (brick == nullptr || brick->empty()) {
            if (found != sculpt_gpu.end()) {
                delete_sculpt_chunk(found->second);
                sculpt_gpu.erase(found);
            }
            continue;
        }
        if (found == sculpt_gpu.end()) {
            found = sculpt_gpu.emplace(key, SculptGpuChunk{}).first;
            auto &created = found->second;
            glGenVertexArrays(1, &created.vao);
            glGenBuffers(1, &created.vbo);
            glGenBuffers(1, &created.ebo);
            glGenBuffers(1, &created.mbo);
            glBindVertexArray(created.vao);
            glBindBuffer(GL_ARRAY_BUFFER, created.vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, created.ebo);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE,
                                  sizeof(dcc::Vertex), nullptr);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE,
                                  sizeof(dcc::Vertex),
                                  reinterpret_cast<void *>(sizeof(dcc::Vec3)));
            glEnableVertexAttribArray(1);
            // The surface carries no UVs. A disabled array reads the current
            // generic value, which the draw sets, rather than whatever the
            // last VAO left.
            glDisableVertexAttribArray(2);
            glBindBuffer(GL_ARRAY_BUFFER, created.mbo);
            for (GLuint a = 4; a <= 8; ++a) {
                glVertexAttribPointer(
                    a, 4, GL_UNSIGNED_BYTE, GL_TRUE,
                    sizeof(dcc::PreviewVertexMaterial),
                    reinterpret_cast<void *>(
                        static_cast<std::uintptr_t>((a - 4) * 4)));
                glEnableVertexAttribArray(a);
            }
            glBindBuffer(GL_ARRAY_BUFFER, created.vbo);
        }
        auto &gpu = found->second;
        glBindVertexArray(gpu.vao);
        glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(brick->vertices.size() *
                                             sizeof(dcc::Vertex)),
                     brick->vertices.data(), GL_DYNAMIC_DRAW);
        // The element binding is VAO state, so this lands in this chunk's
        // buffer.
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(brick->indices.size() *
                                             sizeof(std::uint32_t)),
                     brick->indices.data(), GL_DYNAMIC_DRAW);
        const auto count = static_cast<GLsizei>(brick->indices.size());
        sculpt_index_count += count - gpu.count;
        gpu.count = count;
        upload_sculpt_material(key, gpu);
    }
    // Paint-only changes in chunks the shape left alone.
    for (const auto key : sculpt->take_material_chunks())
        if (auto found = sculpt_gpu.find(key); found != sculpt_gpu.end())
            upload_sculpt_material(key, found->second);
    glBindVertexArray(0);
    sculpt_uploaded = sculpt->revision();
    sculpt_material_uploaded = sculpt->material_revision();
}

void Viewport::delete_surface_gpu() {
    for (auto &[id, chunk] : surface_gpu) {
        static_cast<void>(id);
        glDeleteBuffers(1, &chunk.vbo);
        glDeleteBuffers(1, &chunk.ebo);
        glDeleteVertexArrays(1, &chunk.vao);
    }
    surface_gpu.clear();
    surface_index_count = 0;
}

// The surface's leaves are its chunks: a dab re-uploads the leaves it
// touched. Position, normal, and the mask in the UV slot's first component.
void Viewport::upload_surface_mesh() {
    if (!surface || surface_uploaded == surface->revision())
        return;
    auto changes = surface->take_chunk_changes();
    if (surface_uploaded == kSculptNoUpload || changes.rebuilt) {
        delete_surface_gpu();
        if (!changes.rebuilt)
            changes.ids = surface->chunk_ids();
    }
    for (const auto id : changes.ids) {
        const auto *chunk = surface->chunk(id);
        auto found = surface_gpu.find(id);
        if (chunk == nullptr || chunk->empty()) {
            if (found != surface_gpu.end()) {
                glDeleteBuffers(1, &found->second.vbo);
                glDeleteBuffers(1, &found->second.ebo);
                glDeleteVertexArrays(1, &found->second.vao);
                surface_index_count -= found->second.count;
                surface_gpu.erase(found);
            }
            continue;
        }
        if (found == surface_gpu.end()) {
            found = surface_gpu.emplace(id, SculptGpuChunk{}).first;
            auto &created = found->second;
            glGenVertexArrays(1, &created.vao);
            glGenBuffers(1, &created.vbo);
            glGenBuffers(1, &created.ebo);
            glBindVertexArray(created.vao);
            glBindBuffer(GL_ARRAY_BUFFER, created.vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, created.ebo);
            constexpr auto stride =
                static_cast<GLsizei>(sizeof(dcc::SurfaceVertex));
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, nullptr);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride,
                                  reinterpret_cast<void *>(
                                      offsetof(dcc::SurfaceVertex, normal)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(
                2, 2, GL_FLOAT, GL_FALSE, stride,
                reinterpret_cast<void *>(offsetof(dcc::SurfaceVertex, mask)));
            glEnableVertexAttribArray(2);
            glVertexAttribIPointer(3, 1, GL_UNSIGNED_INT, stride,
                                   reinterpret_cast<void *>(offsetof(
                                       dcc::SurfaceVertex, face_set)));
            glEnableVertexAttribArray(3);
        }
        auto &gpu = found->second;
        glBindVertexArray(gpu.vao);
        glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(chunk->vertices.size() *
                                             sizeof(dcc::SurfaceVertex)),
                     chunk->vertices.data(), GL_DYNAMIC_DRAW);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(chunk->indices.size() *
                                             sizeof(std::uint32_t)),
                     chunk->indices.data(), GL_DYNAMIC_DRAW);
        const auto count = static_cast<GLsizei>(chunk->indices.size());
        surface_index_count += count - gpu.count;
        gpu.count = count;
    }
    glBindVertexArray(0);
    surface_uploaded = surface->revision();
}

// Flat clay through the same seven channel slots every other draw uses, so the
// sculpt reads under the same lighting rig with no branch in the shader.
void Viewport::ensure_sculpt_channels() {
    if (sculpt_channels[kChBase] != 0)
        return;
    const Rgb values[kChannelCount]{{dcc::kSculptClayAlbedo,
                                     dcc::kSculptClayAlbedo,
                                     dcc::kSculptClayAlbedo},
                                    {0.62F, 0.62F, 0.62F},
                                    {0.F, 0.F, 0.F},
                                    {0.5F, 0.5F, 1.F},
                                    {0.F, 0.F, 0.F},
                                    {0.F, 0.F, 0.F},
                                    {0.F, 0.F, 0.F},
                                    {0.F, 0.F, 0.F},
                                    {1.F, 0.2F, 0.1F},
                                    {0.F, 0.F, 0.F}};
    for (std::size_t c = 0; c < kChannelCount; ++c)
        sculpt_channels[c] =
            constants.get(pack_rgba(to_byte(values[c].r), to_byte(values[c].g),
                                    to_byte(values[c].b), 255));
}

// Add or subtract, held until toggled again, for voxel and surface brushes
// alike: a Ctrl tap, V, or the pill on the sculpt panel. Ctrl used to invert
// only while held, which a long stroke made tiring.
void Viewport::toggle_sculpt_invert() {
    sculpt_invert = !sculpt_invert;
    sculpt_brush.invert = sculpt_invert;
    surface_brush.invert = sculpt_invert;
    say(sculpt_invert ? "Subtract   (tap Ctrl, V or the pill to add)"
                      : "Add   (tap Ctrl, V or the pill to subtract)");
}

void Viewport::set_voxel_brush_mode(dcc::SculptBrushMode mode) {
    const auto from = static_cast<std::size_t>(sculpt_brush.mode);
    const auto to = static_cast<std::size_t>(mode);
    if (from < voxel_brush_strength.size())
        voxel_brush_strength[from] = sculpt_brush.strength;
    sculpt_brush.mode = mode;
    if (to < voxel_brush_strength.size())
        sculpt_brush.strength = voxel_brush_strength[to];
}

void Viewport::set_surface_brush_mode(dcc::SurfaceBrushMode mode) {
    const auto from = static_cast<std::size_t>(surface_brush.mode);
    const auto to = static_cast<std::size_t>(mode);
    if (from < surface_brush_strength.size())
        surface_brush_strength[from] = surface_brush.strength;
    surface_brush.mode = mode;
    if (to < surface_brush_strength.size())
        surface_brush.strength = surface_brush_strength[to];
}

void Viewport::sync_shift_smooth(bool shift_down) {
    const bool typing = renaming || searching || fixture_typing ||
                        adjust_typing || picker_typing || command_palette.open;
    const bool want = shift_down && sculpt_on && !replay && !typing;
    if (want == shift_smooth.on)
        return;
    if (sculpt_stroke || stamp_dragging || height_dragging || trail.active ||
        stroke_path_open)
        return; // this stroke keeps its brush
    if (want) {
        shift_smooth.voxel = sculpt_brush.mode;
        shift_smooth.surface = surface_brush.mode;
        shift_smooth.tool = static_cast<std::uint8_t>(sculpt_tool);
        set_voxel_brush_mode(dcc::SculptBrushMode::smooth);
        set_surface_brush_mode(dcc::SurfaceBrushMode::smooth);
        sculpt_tool = SculptTool::brush;
    } else {
        set_voxel_brush_mode(shift_smooth.voxel);
        set_surface_brush_mode(shift_smooth.surface);
        sculpt_tool = static_cast<SculptTool>(shift_smooth.tool);
    }
    shift_smooth.on = want;
}

// A tap is Ctrl down then up with no other key, click or scroll between, so
// Ctrl+Z, Ctrl+S and Ctrl+drag keep their meaning and never flip the brush.
// Only while sculpting, and not while text is being typed.
void Viewport::ctrl_tap(const SDL_Event &event) {
    const auto is_ctrl = [&] {
        const auto key = formwright_sdl::key_sym(event);
        return key == SDLK_LCTRL || key == SDLK_RCTRL;
    };
    if (event.type == SDL_KEYDOWN) {
        if (!is_ctrl())
            ctrl_tap_armed = false;
        else if (!event.key.repeat)
            ctrl_tap_armed = true;
        return;
    }
    if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEWHEEL) {
        ctrl_tap_armed = false;
        return;
    }
    if (event.type != SDL_KEYUP || !is_ctrl() || !ctrl_tap_armed)
        return;
    ctrl_tap_armed = false;
    const bool typing = renaming || searching || fixture_typing ||
                        adjust_typing || picker_typing || command_palette.open;
    if (sculpt_on && !replay && !typing)
        toggle_sculpt_invert();
}

// The stamp just dragged out becomes the live one: in the clay as a preview,
// not yet history.
void Viewport::make_stamp_live() {
    stamp_dragging = false;
    if (!sculpt || !stamp_ghost)
        return;
    stamp_live = *stamp_ghost;
    stamp_ghost.reset();
    try {
        sync_clay_material();
        preview_stamp(*stamp_live, true);
        if (!stamp_outline_active)
            say(std::string(stamp_live->subtract ? "Carve" : "Stamp") +
                " placed: handles adjust it, Enter applies, Esc drops it");
    } catch (const std::exception &error) {
        sculpt->stamp_cancel();
        stamp_live.reset();
        say(std::string("Stamp: ") + error.what());
    }
}

void Viewport::finish_live_stamp(bool apply) {
    if (!stamp_live)
        return;
    stamp_handle.active = false;
    if (sculpt) {
        try {
            if (apply) {
                sync_clay_material();
                sculpt->stamp_preview(*stamp_live, &sculpt_brush);
                if (sculpt->stamp_commit()) {
                    sculpt_unsaved = true;
                    note_stamp_credit(*stamp_live);
                }
            } else {
                sculpt->stamp_cancel();
                say("Stamp dropped");
            }
        } catch (const std::exception &error) {
            sculpt->stamp_cancel();
            say(std::string("Stamp: ") + error.what());
        }
    }
    stamp_live.reset();
    stamp_outline_active = false;
}

std::optional<Viewport::XfHandleLayout> Viewport::stamp_handle_layout() {
    if (!stamp_live || !sculpt_on || surface_mode)
        return std::nullopt;
    XfHandleLayout layout;
    layout.pivot = stamp_live->center;
    const float pixel = world_per_pixel_at(layout.pivot);
    if (!(pixel > 0.F) || !std::isfinite(pixel))
        return std::nullopt;
    layout.arm = kXfHandleArmPx * pixel;
    layout.move_axes = {stamp_live->axis_x, stamp_live->axis_y,
                        stamp_live->axis_z};
    layout.scale_axes = layout.move_axes;
    return layout;
}

bool Viewport::press_stamp_handle(int mx, int my) {
    const auto layout = stamp_handle_layout();
    if (!layout)
        return false;
    const auto handle =
        handle_at(*layout, static_cast<float>(mx), static_cast<float>(my));
    if (handle.op == Xf::none)
        return false;
    stamp_handle = {};
    stamp_handle.active = true;
    stamp_handle.op = handle.op;
    stamp_handle.axis = handle.axis;
    stamp_handle.plane = handle.plane;
    stamp_handle.start = *stamp_live;
    stamp_handle.press_x = static_cast<float>(mx);
    stamp_handle.press_y = static_cast<float>(my);
    float cx{}, cy{};
    if (project_to_screen(stamp_live->center, cx, cy)) {
        stamp_handle.press_px =
            std::hypot(stamp_handle.press_x - cx, stamp_handle.press_y - cy);
        stamp_handle.pointer_angle =
            std::atan2(stamp_handle.press_y - cy, stamp_handle.press_x - cx);
    }
    return true;
}

// The live stamp, from where it was at the press: moved along an axis or in
// the view, turned about an axis, or sized along one. Grid stamping or Ctrl
// snaps it, to the grid step and 15 degrees.
void Viewport::drag_stamp_handle(int mx, int my) {
    if (!stamp_handle.active || !stamp_live)
        return;
    const auto &start = stamp_handle.start;
    auto next = start;
    const float px = static_cast<float>(mx), py = static_cast<float>(my);
    if (std::hypot(px - stamp_handle.press_x, py - stamp_handle.press_y) > 3.F)
        stamp_handle.moved = true;
    if (stamp_handle.right) {
        // Twice as big for every 140 pixels right, as the brush sizes.
        const float factor = std::exp2((px - stamp_handle.press_x) / 140.F);
        next.extent = {start.extent.x * factor, start.extent.y * factor,
                       start.extent.z * factor};
        stamp_live = next;
        preview_stamp(next, false);
        return;
    }
    const bool snapping = stamp_grid != ((SDL_GetModState() & KMOD_CTRL) != 0);
    const float step = snap_step_units(start.center);
    const auto snap = [&](float v) {
        return snapping ? std::round(v / step) * step : v;
    };
    const std::array<dcc::Vec3, 3> axes{start.axis_x, start.axis_y,
                                        start.axis_z};
    float cx{}, cy{};
    if (!project_to_screen(start.center, cx, cy))
        return;
    const float pixel = world_per_pixel_at(start.center);
    if (stamp_handle.op == Xf::grab && stamp_handle.axis < 0) {
        dcc::Vec3 right{}, up{};
        camera_basis(right, up);
        const auto moved =
            add(scale(right, (px - stamp_handle.press_x) * pixel),
                scale(up, -(py - stamp_handle.press_y) * pixel));
        next.center =
            add(start.center, {snap(moved.x), snap(moved.y), snap(moved.z)});
    } else if (stamp_handle.op == Xf::grab) {
        // Along the axis as it lies on screen: so many pixels that way is
        // so far along it.
        const auto axis = axes[static_cast<std::size_t>(stamp_handle.axis)];
        float ex{}, ey{};
        if (!project_to_screen(add(start.center, scale(axis, pixel * 100.F)),
                               ex, ey))
            return;
        const float sx = ex - cx, sy = ey - cy;
        const float length = std::hypot(sx, sy);
        if (length < 1e-3F)
            return;
        const float along = ((px - stamp_handle.press_x) * sx +
                             (py - stamp_handle.press_y) * sy) /
                            length;
        next.center = add(start.center,
                          scale(axis, snap(along * 100.F * pixel / length)));
    } else if (stamp_handle.op == Xf::rotate) {
        const float now = std::atan2(py - cy, px - cx);
        float turn = now - stamp_handle.pointer_angle;
        turn -= 6.2831853F * std::round(turn / 6.2831853F);
        stamp_handle.pointer_angle = now;
        const auto axis = axes[static_cast<std::size_t>(stamp_handle.axis)];
        const auto into = normalize(scale(orbit_offset(), -1.F));
        stamp_handle.angle += dot(axis, into) < 0.F ? -turn : turn;
        constexpr float kTurn = 15.F * 0.01745329252F;
        const float angle =
            snapping ? std::round(stamp_handle.angle / kTurn) * kTurn
                     : stamp_handle.angle;
        const auto r = dcc::axis_rotation(axis, angle);
        const auto rotate = [&r](dcc::Vec3 v) {
            return dcc::Vec3{r[0] * v.x + r[1] * v.y + r[2] * v.z,
                             r[3] * v.x + r[4] * v.y + r[5] * v.z,
                             r[6] * v.x + r[7] * v.y + r[8] * v.z};
        };
        next.axis_x = rotate(start.axis_x);
        next.axis_y = rotate(start.axis_y);
        next.axis_z = rotate(start.axis_z);
    } else if (stamp_handle.op == Xf::scale && stamp_handle.press_px > 1.F) {
        const float factor = std::max(0.02F, std::hypot(px - cx, py - cy) /
                                                 stamp_handle.press_px);
        // Sizes snap to whole steps across, so half steps of extent.
        const auto sized = [&](float extent) {
            const float e = extent * factor;
            return snapping
                       ? std::max(0.5F * step,
                                  std::round(e / (0.5F * step)) * 0.5F * step)
                       : e;
        };
        // A cylinder, cone or torus has a radius (x and z alike) and a
        // height or tube; a box and a sphere size each axis on its own.
        const bool round = !start.source &&
                           start.shape != dcc::StampShape::box &&
                           start.shape != dcc::StampShape::sphere;
        // Shift, or the centre cube, sizes every axis; a planar square
        // the two it lies across.
        const bool all = (SDL_GetModState() & KMOD_SHIFT) != 0 ||
                         (stamp_handle.axis < 0 && stamp_handle.plane < 0);
        const int plane = stamp_handle.plane;
        if (plane >= 0) {
            // Every plane reaches x or z, which a round stamp sizes together.
            if (plane != 0 || round)
                next.extent.x = sized(start.extent.x);
            if (plane != 1)
                next.extent.y = sized(start.extent.y);
            if (plane != 2 || round)
                next.extent.z = sized(start.extent.z);
        }
        const int a = plane >= 0 ? -2 : stamp_handle.axis;
        if (all || a == 0 || (round && a == 2))
            next.extent.x = sized(start.extent.x);
        if (all || a == 1)
            next.extent.y = sized(start.extent.y);
        if (all || a == 2 || (round && a == 0))
            next.extent.z = sized(start.extent.z);
    }
    stamp_live = next;
    preview_stamp(next, false);
}

void Viewport::release_stamp_handle() {
    if (!stamp_handle.active)
        return;
    stamp_handle.active = false;
    stamp_preview_pending.reset();
    if (stamp_handle.right && !stamp_handle.moved) {
        finish_live_stamp(false);
        return;
    }
    if (stamp_live)
        preview_stamp(*stamp_live, true);
}

// A right press on a live stamp: a drag sizes it, a click drops it.
void Viewport::press_stamp_resize(int mx, int my) {
    if (!stamp_live)
        return;
    stamp_handle = {};
    stamp_handle.active = true;
    stamp_handle.right = true;
    stamp_handle.op = Xf::scale;
    stamp_handle.start = *stamp_live;
    stamp_handle.press_x = static_cast<float>(mx);
    stamp_handle.press_y = static_cast<float>(my);
}

// One drag is one undo record, so a stroke that is still open has to be
// closed before anything reads the history.
void Viewport::end_sculpt_stroke() {
    // A live stamp is applied before anything reads the history.
    finish_live_stamp(true);
    end_height_stamp(true);
    end_stamp_trail();
    if (stamp_dragging) {
        stamp_dragging = false;
        if (sculpt && stamp_ghost) {
            try {
                sync_clay_material();
                sculpt->stamp_preview(*stamp_ghost, &sculpt_brush);
                if (sculpt->stamp_commit()) {
                    sculpt_unsaved = true;
                    note_stamp_credit(*stamp_ghost);
                }
            } catch (const std::exception &error) {
                sculpt->stamp_cancel();
                say(std::string("Stamp: ") + error.what());
            }
        }
        stamp_ghost.reset();
    }
    if (!sculpt_stroke)
        return;
    // Letting go means the tube arrives: the clay trails the pointer while the
    // stroke runs, and a stroke that ended the moment the pen lifted would
    // stop wherever the lag had left it, short of the ghost the whole stroke
    // was pointing at.
    flush_tube();
    advance_grab();
    sculpt_stroke = false;
    if (surface_mode && surface)
        surface->finish();
    else if (sculpt)
        sculpt->finish();
    // Ctrl inverted this stroke only; V is what holds an inversion.
    sculpt_brush.invert = sculpt_invert;
    surface_brush.invert = sculpt_invert;
    // A Shift pressed or released mid-stroke takes effect now.
    sync_shift_smooth((SDL_GetModState() & KMOD_SHIFT) != 0);
}

// The pointer's ray where it meets the stroke's plane -- the plane through the
// tube's first hit, facing the camera as it faced then. Nothing comes back for
// a ray that runs along the plane or meets it behind the eye, neither of which
// a stroke inside the frustum produces.
std::optional<dcc::Vec3>
Viewport::tube_plane_point(dcc::Vec3 origin, dcc::Vec3 direction) const {
    const float facing = dot(direction, tube_plane);
    if (std::abs(facing) < 1e-6F)
        return std::nullopt;
    const float t = dot(sub(tube_anchor, origin), tube_plane) / facing;
    if (!(t > 0.F))
        return std::nullopt;
    return add(origin, scale(direction, t));
}

// One capsule of a tube stroke. The shape writer refuses a span that covers
// more cells than it will take, and says so by throwing -- a wide brush over
// fine voxels can reach that. Report it the way a refused stamp is reported
// rather than letting it out of the event loop.
float Viewport::tube_sizing_pressure(float pressure) const {
    return tube_pressure_taper
               ? std::pow(std::clamp(std::isfinite(pressure) ? pressure : 1.F,
                                     0.F, 1.F),
                          std::max(sculpt_brush.pressure_gamma, 0.05F))
               : 1.F;
}

void Viewport::tube_step(dcc::Vec3 point, float pressure) {
    if (!sculpt)
        return;
    try {
        if (sculpt->tube_to(point, sculpt_brush.radius, tube_subtract,
                            tube_sizing_pressure(pressure), &sculpt_brush))
            sculpt_unsaved = true;
    } catch (const std::exception &error) {
        say(std::string("Tube: ") + error.what());
    }
}

// The tube's own clock. The pointer only says where the tube is headed; what
// closes the distance is this, once a frame, so a held pen goes on drawing
// while it is still and a stroke's smoothing does not change with the frame
// rate or with how often the tablet reports.
// The grab's pull, once a frame: each pull rebuilds the held region, so
// pointer events between frames would only repeat work the next one undoes.
void Viewport::advance_grab() {
    if (!grab_pending || !sculpt || !sculpt_stroke)
        return;
    grab_pending = false;
    if (sculpt->grab_to(grab_target))
        sculpt_unsaved = true;
}

void Viewport::advance_tube() {
    if (!tube_following || !sculpt_stroke || sculpt_tool != SculptTool::tube)
        return;
    const auto now = PaintClock::now();
    const float wall =
        std::chrono::duration<float>(now - tube_advanced).count();
    tube_advanced = now;
    // A frame lost to a file dialog or a first frame after a stall must not
    // teleport the tube through everything the pointer crossed meanwhile. A
    // frame being captured to video is a fixed slice of the video's time,
    // however long it took to render.
    const float dt = frame_capture && capture_fps > 0.0
                         ? static_cast<float>(1.0 / capture_fps)
                         : std::min(wall, 0.1F);
    follow_tube_trail(dt);
}

// The frame's advance, cut into steps no longer than a fraction of the brush:
// each step aims at the point the pointer had reached by then along the path
// it reported, so the clay follows that path's curve and not the chord to
// wherever the pointer ended up.
namespace {
float span_length(dcc::Vec3 v) {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}
} // namespace

void Viewport::follow_tube_trail(float dt) {
    const float radius = std::max(sculpt_brush.radius, 1e-4F);
    std::vector<std::pair<dcc::Vec3, float>> path;
    path.reserve(tube_trail.size() + 1);
    path.emplace_back(tube_aim, tube_trail.empty()
                                    ? tube_pressure
                                    : tube_trail.front().second);
    for (const auto &p : tube_trail)
        path.push_back(p);
    tube_trail.clear();
    tube_aim = tube_target;
    std::vector<float> at(path.size(), 0.F);
    for (std::size_t i = 1; i < path.size(); ++i)
        at[i] = at[i - 1] + span_length(sub(path[i].first, path[i - 1].first));
    const float total = at.back();
    const float gap = span_length(sub(tube_target, tube_end));
    const int steps = std::clamp(
        static_cast<int>(std::ceil((total + gap) / (0.4F * radius))), 1, 96);
    std::size_t seg = 1;
    for (int k = 1; k <= steps; ++k) {
        const float want =
            total * static_cast<float>(k) / static_cast<float>(steps);
        dcc::Vec3 aim = path.back().first;
        float pressure = path.back().second;
        while (seg < path.size() && at[seg] < want)
            ++seg;
        if (seg < path.size() && total > 0.F) {
            const float span = std::max(at[seg] - at[seg - 1], 1e-9F);
            const float f = std::clamp((want - at[seg - 1]) / span, 0.F, 1.F);
            aim = add(path[seg - 1].first,
                      scale(sub(path[seg].first, path[seg - 1].first), f));
            pressure = path[seg - 1].second +
                       (path[seg].second - path[seg - 1].second) * f;
        }
        const auto next = dcc::tube_follow_advance(
            tube_end, aim, sculpt_brush.radius, dt / static_cast<float>(steps),
            tube_follow);
        if (span_length(sub(next, tube_end)) <= 0.F && k < steps)
            continue;
        tube_end = next;
        tube_step(tube_end, pressure);
    }
}

// Everything still owed to the target, written at once. Used when the stroke
// ends: there is no more pointer to converge on, so the remaining span is the
// stroke's last segment rather than a gap to keep closing.
void Viewport::flush_tube() {
    if (!tube_following)
        return;
    if (sculpt_stroke && sculpt_tool == SculptTool::tube) {
        if (!tube_trail.empty())
            follow_tube_trail(0.F);
        // The last span in short steps, at the pressure from before the pen
        // began to lift, easing to the last report over one radius at the
        // end (dcc::tube_release_pressure).
        const float radius = std::max(sculpt_brush.radius, 1e-4F);
        const auto from = tube_end;
        const auto span = sub(tube_target, from);
        const float length = span_length(span);
        const float held = tube_held_pressure();
        const int steps = std::clamp(
            static_cast<int>(std::ceil(length / (0.4F * radius))), 1, 96);
        for (int k = 1; k <= steps; ++k) {
            const float f = static_cast<float>(k) / static_cast<float>(steps);
            tube_end = add(from, scale(span, f));
            tube_step(tube_end,
                      dcc::tube_release_pressure(length * (1.F - f), radius,
                                                 held, tube_pressure));
        }
    }
    tube_following = false;
    tube_trail.clear();
}

void Viewport::note_tube_pressure(float pressure, bool first) {
    if (first)
        tube_recent_count = 0;
    auto &recent = tube_recent_pressure;
    if (tube_recent_count < recent.size()) {
        recent[tube_recent_count++] = pressure;
        return;
    }
    std::rotate(recent.begin(), recent.begin() + 1, recent.end());
    recent.back() = pressure;
}

float Viewport::tube_held_pressure() const {
    if (tube_recent_count == 0)
        return tube_pressure;
    return *std::max_element(
        tube_recent_pressure.begin(),
        tube_recent_pressure.begin() +
            static_cast<std::ptrdiff_t>(tube_recent_count));
}

// Where the pointer is, for a path being placed: on the surface if it is over
// one, and otherwise on the plane the path was started on -- the same rule the
// tube follows once it leaves the mesh, so a line can be drawn off the
// silhouette exactly as a tube can.
std::optional<dcc::Vec3> Viewport::stroke_plane_point_at(int mx, int my) {
    if (!sculpt)
        return std::nullopt;
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    if (stroke_path_open)
        if (const auto on_plane = tube_plane_point(origin, direction))
            return on_plane;
    return sculpt->stroke_point(origin, direction, sculpt_brush.radius);
}

// Opens a path, or adds a control to the one already open. The first hit fixes
// the plane, as a tube's first hit does; every control after it is read on
// that plane, so a spline does not step in depth each time the pointer wanders
// off the model.
bool Viewport::begin_stroke_path(int mx, int my) {
    if (!sculpt)
        return false;
    if (!stroke_path_open) {
        dcc::Vec3 origin{}, direction{};
        pointer_ray(mx, my, origin, direction);
        const auto hit =
            sculpt->stroke_point(origin, direction, sculpt_brush.radius);
        if (!hit) {
            say("No surface under the pointer");
            return false;
        }
        tube_anchor = *hit;
        tube_plane = direction;
        stroke_path_open = true;
        stroke_controls.clear();
    }
    const auto point = stroke_plane_point_at(mx, my);
    if (!point)
        return false;
    stroke_controls.push_back(*point);
    stroke_preview = *point;
    return true;
}

void Viewport::update_stroke_path(int mx, int my) {
    if (!stroke_path_open)
        return;
    if (const auto point = stroke_plane_point_at(mx, my))
        stroke_preview = point;
}

void Viewport::cancel_stroke_path() {
    stroke_path_open = false;
    stroke_controls.clear();
    stroke_preview.reset();
}

// Lay the path. It becomes the same stream of points a drag would have fed,
// so the session spaces its own dabs along it and a line dab is a dab like any
// other -- and the tube writer takes it unchanged, which is what lets a tube
// be drawn straight.
void Viewport::apply_stroke_path() {
    if (!sculpt || !stroke_path_open)
        return;
    auto controls = stroke_controls;
    // A line is two points: the one it was started at and the one the pointer
    // is on now. A spline keeps every click, and the pointer's position is not
    // one of them until it is clicked.
    if (sculpt_stroke_mode == SculptStroke::line && stroke_preview) {
        controls.resize(1);
        controls.push_back(*stroke_preview);
    }
    cancel_stroke_path();
    if (controls.size() < 2)
        return;
    // Fine enough not to cut a corner; the session still spaces the dabs.
    const auto path =
        dcc::stroke_path_samples(controls, sculpt_brush.radius * 0.25F,
                                 sculpt_stroke_mode == SculptStroke::spline);
    if (path.empty())
        return;
    if (sculpt_tool == SculptTool::stamp) {
        // The path lies on the plane through its first hit; each point is
        // looked up on the surface along the ray through its pixel, so the
        // row wraps round the form instead of floating on the plane.
        begin_stamp_trail(path.front(), sculpt_brush.invert);
        bool started = false;
        for (const auto &point : path) {
            float sx{}, sy{};
            if (!project_to_screen(point, sx, sy))
                continue;
            dcc::Vec3 origin{}, direction{};
            pointer_ray(static_cast<int>(std::lround(sx)),
                        static_cast<int>(std::lround(sy)), origin, direction);
            const auto on =
                sculpt->stroke_point(origin, direction, sculpt_brush.radius);
            if (!on)
                continue;
            if (!started) {
                trail.start = trail.last = *on;
                started = true;
            } else {
                stamp_trail_to(*on);
            }
        }
        if (started) {
            end_stamp_trail();
        } else {
            trail.active = false;
            sculpt->finish();
        }
        return;
    }
    float pressure = 1.F;
#if FORMWRIGHT_HAS_PEN
    if (tablet.pen)
        pressure = tablet.pressure;
#endif
    sync_clay_material();
    sculpt->begin();
    sculpt_stroke = true;
    ++stroke_serial;
    if (sculpt_tool == SculptTool::paint) {
        bind_sculpt_stencil();
        // Soaked in along the view, as a freehand stroke is.
        const auto back = view_back_direction();
        for (const auto &point : path)
            if (sculpt->paint_to(point, sculpt_brush.radius,
                                 voxel_paint_depth * sculpt_brush.radius,
                                 voxel_paint_material(),
                                 sculpt_brush.strength * pressure,
                                 &sculpt_brush, back, voxel_paint_mask(),
                                 voxel_paint_surface, voxel_paint_alpha(),
                                 voxel_paint_stencil()))
                sculpt_unsaved = true;
    } else if (sculpt_tool == SculptTool::tube) {
        tube_subtract = sculpt_brush.invert;
        tube_airborne = false;
        tube_following = false;
        for (const auto &point : path)
            tube_step(point, pressure);
    } else {
        for (const auto &point : path)
            if (sculpt->dab(point, sculpt_brush, pressure))
                sculpt_unsaved = true;
    }
    end_sculpt_stroke();
}

void Viewport::sculpt_dab_at(int mx, int my) {
    if (!sculpt)
        return;
    bind_sculpt_stencil();
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    float pressure = 1.F;
#if FORMWRIGHT_HAS_PEN
    if (tablet.pen)
        pressure = tablet.pressure;
#endif
    if (surface_mode && surface) {
        // Brushes that carry what they hold follow the pointer across the
        // plane the stroke began on, not the surface they are moving.
        const auto mode = surface_brush.mode;
        if (mode == dcc::SurfaceBrushMode::grab ||
            mode == dcc::SurfaceBrushMode::snake_hook ||
            mode == dcc::SurfaceBrushMode::rotate ||
            mode == dcc::SurfaceBrushMode::elastic) {
            // The pointer where its ray meets the stroke's plane.
            const float facing = dot(direction, surface_plane);
            if (std::abs(facing) < 1e-6F)
                return;
            const float t =
                dot(sub(surface_anchor, origin), surface_plane) / facing;
            if (surface->dab(add(origin, scale(direction, t)), surface_brush,
                             pressure) &&
                surface_brush.mode != dcc::SurfaceBrushMode::pose)
                sculpt_unsaved = true;
        } else if (const auto hit = surface->stroke_point(origin, direction)) {
            // Screen detail follows the depth the stroke has reached.
            surface->detail().world_per_pixel = world_per_pixel_at(hit->point);
            if (surface->dab(hit->point, surface_brush, pressure) &&
                surface_brush.mode != dcc::SurfaceBrushMode::pose)
                sculpt_unsaved = true;
        }
        return;
    }
    // Grab holds the plane it took hold in, as surface grab does.
    if (sculpt_tool == SculptTool::grab) {
        if (sculpt_stroke && sculpt->grab_open())
            if (const auto on_plane = tube_plane_point(origin, direction)) {
                // Push: as far into the view as the pointer has travelled.
                grab_target = grab_push ? [&] {
                    const auto pull = sub(*on_plane, tube_anchor);
                    return add(tube_anchor, scale(normalize(tube_plane),
                                                  std::sqrt(dot(pull, pull))));
                }()
                                        : *on_plane;
                grab_pending = true;
            }
        return;
    }
    auto point = sculpt->stroke_point(origin, direction, sculpt_brush.radius);
    // A tube that can only follow existing surface cannot extend anything: the
    // stroke died at the silhouette, because a ray past the mesh hits nothing.
    // The first miss puts the stroke in the air, and from there it draws on
    // the plane through its first hit -- the depth a tube is drawn at is the
    // depth it began at, which is how grab and snake_hook hold one plane for a
    // whole stroke in surface mode. Unlike them it starts out following the
    // surface, and it does not go back to it: crossing in over the silhouette
    // again would otherwise snap the tube to surface depth and leave a strut
    // spanning the jump -- and a jump long enough is a span the shape writer
    // will refuse.
    if (sculpt_tool == SculptTool::tube && sculpt_stroke) {
        if (!point)
            tube_airborne = true;
        if (tube_airborne)
            if (const auto on_plane = tube_plane_point(origin, direction))
                point = on_plane;
    }
    if (point) {
        if (sculpt_tool == SculptTool::tube) {
            // The pointer aims the tube; advance_tube is what lays the clay.
            tube_target = *point;
            tube_pressure = pressure;
            note_tube_pressure(pressure, false);
            tube_trail.emplace_back(*point, pressure);
        } else if (sculpt_tool == SculptTool::paint) {
            if (sculpt->paint_to(*point, sculpt_brush.radius,
                                 voxel_paint_depth * sculpt_brush.radius,
                                 voxel_paint_material(),
                                 sculpt_brush.strength * pressure,
                                 &sculpt_brush, scale(direction, -1.F),
                                 voxel_paint_mask(), voxel_paint_surface,
                                 voxel_paint_alpha(), voxel_paint_stencil()))
                sculpt_unsaved = true;
        } else if (sculpt->dab(*point, sculpt_brush, pressure)) {
            sculpt_unsaved = true;
        }
    }
}

// Dragging only changes the ghost. The voxel transaction is written once,
// on release, so pointer motion never remeshes a dense stamp.
void Viewport::update_stamp(int mx, int my) {
    if (!sculpt || !stamp_dragging)
        return;
    const float dx = static_cast<float>(mx - stamp_press_x),
                dy = static_cast<float>(my - stamp_press_y);
    const float drag_px = std::sqrt(dx * dx + dy * dy);
    const float size =
        stamp_scale *
        std::max(2.F * sculpt_brush.radius,
                 2.F * drag_px * world_per_pixel_at(stamp_point));
    const float angle = stamp_rotation * 0.01745329252F +
                        (drag_px > 4.F ? std::atan2(-dy, dx) : 0.F);
    stamp_ghost =
        place_stamp(stamp_point, stamp_normal, size, angle, stamp_subtract);
    // Dragging out only moves the outline; past the preview size, say so
    // now, before release writes it.
    stamp_outline_active = stamp_outline_only(*stamp_ghost);
    preview_stamp(*stamp_ghost, false);
}

// The Height Stamp under drag: radius from the drag's length on screen at
// the press point's depth, the alpha turned to the drag's direction. Each
// preview rewrites the clay, so it is spaced as preview_stamp spaces shape
// stamps; the last position waits for the next frame.
void Viewport::update_height_stamp(int mx, int my, bool now) {
    if (!sculpt || !height_dragging)
        return;
    height_x = mx;
    height_y = my;
    const auto clock = PaintClock::now();
    const float gap_ms = std::max(30.F, 2.F * stamp_preview_ms);
    if (!now &&
        std::chrono::duration<float, std::milli>(clock - stamp_previewed)
                .count() < gap_ms) {
        height_preview_pending = true;
        return;
    }
    height_preview_pending = false;
    const float dx = static_cast<float>(mx - stamp_press_x),
                dy = static_cast<float>(my - stamp_press_y);
    const float drag_px = std::sqrt(dx * dx + dy * dy);
    auto brush = sculpt_brush;
    if (drag_px > 4.F) {
        brush.radius = drag_px * world_per_pixel_at(stamp_point);
        brush.alpha.rotation += std::atan2(-dy, dx);
    }
    try {
        sync_clay_material();
        bind_sculpt_stencil();
        sculpt->height_stamp_preview(stamp_point, brush);
    } catch (const std::exception &error) {
        sculpt->stamp_cancel();
        say(std::string("Height Stamp: ") + error.what());
    }
    const auto done = PaintClock::now();
    stamp_preview_ms =
        std::chrono::duration<float, std::milli>(done - clock).count();
    stamp_previewed = done;
}

void Viewport::end_height_stamp(bool keep) {
    if (!height_dragging)
        return;
    if (keep && sculpt)
        update_height_stamp(height_x, height_y, true);
    height_dragging = false;
    height_preview_pending = false;
    if (!sculpt)
        return;
    if (keep && sculpt->stamp_commit())
        sculpt_unsaved = true;
    else
        sculpt->stamp_cancel();
    // Ctrl inverted this stamp only; V is what holds an inversion.
    sculpt_brush.invert = sculpt_invert;
}

bool Viewport::stamp_outline_only(const dcc::ShapeStamp &stamp) const {
    return sculpt && dcc::stamp_reach(stamp) > sculpt->stamp_preview_max();
}

float Viewport::stamp_trail_size() const {
    return std::max(stamp_scale, 0.01F) * 2.F * sculpt_brush.radius;
}

void Viewport::begin_stamp_trail(dcc::Vec3 at, bool subtract) {
    if (!sculpt)
        return;
    sync_clay_material();
    sculpt->begin();
    ++stroke_serial;
    trail = {};
    trail.active = true;
    trail.subtract = subtract;
    trail.start = at;
    trail.last = at;
}

// The first stamp waits for the drag to show which way it is heading, so it
// lines up with the rest; from there one lands every spacing step, carrying
// the distance travelled across pointer events as a brush's dabs do.
void Viewport::stamp_trail_to(dcc::Vec3 at) {
    if (!trail.active || !sculpt)
        return;
    const float size = stamp_trail_size();
    const float step = std::max(size * stamp_trail_spacing, 1e-4F);
    if (!trail.placed) {
        const auto lead = sub(at, trail.start);
        if (std::sqrt(dot(lead, lead)) < std::min(0.25F * size, step))
            return;
        lay_trail_stamp(trail.start, lead);
        trail.placed = true;
        trail.travelled = 0.F;
        trail.last = trail.start;
    }
    const auto from = trail.last;
    const auto d = sub(at, from);
    const float gap = std::sqrt(dot(d, d));
    if (!(gap > 0.F))
        return;
    float t = step - trail.travelled;
    int laid = 0;
    for (; t <= gap && laid < 256; ++laid, t += step)
        lay_trail_stamp(add(from, scale(d, t / gap)), d);
    // A jump too long to fill is cut short, and spacing starts afresh.
    trail.travelled = t <= gap ? 0.F : gap - (t - step);
    trail.last = at;
}

void Viewport::lay_trail_stamp(dcc::Vec3 at, dcc::Vec3 heading) {
    const auto normal = sculpt->surface_normal(at);
    const float angle = stamp_rotation * 0.01745329252F +
                        dcc::stamp_angle_toward(normal, heading);
    const auto stamp =
        place_stamp(at, normal, stamp_trail_size(), angle, trail.subtract);
    try {
        if (sculpt->stamp_in_stroke(stamp, &sculpt_brush)) {
            sculpt_unsaved = true;
            if (!trail.credited)
                trail.credited = stamp;
        }
    } catch (const std::exception &error) {
        say(std::string("Stamp: ") + error.what());
    }
}

void Viewport::end_stamp_trail() {
    if (!trail.active)
        return;
    // A click that never moved still stamps, turned by Rotation alone.
    if (sculpt && !trail.placed)
        lay_trail_stamp(trail.start, {});
    trail.active = false;
    if (sculpt)
        sculpt->finish();
    if (trail.credited)
        note_stamp_credit(*trail.credited);
    trail.credited.reset();
}

void Viewport::preview_stamp(const dcc::ShapeStamp &shape, bool now) {
    if (!sculpt)
        return;
    // Too big to rewrite on every move: the clay drops the last preview and
    // the outline stands in for it.
    stamp_outline_active = stamp_outline_only(shape);
    if (stamp_outline_active) {
        stamp_preview_pending.reset();
        if (sculpt->stamp_open())
            sculpt->stamp_cancel();
        return;
    }
    const auto clock = PaintClock::now();
    // At least a frame or two apart, and never more than about a third of
    // the time spent rewriting, so the pointer keeps moving smoothly.
    const float gap_ms = std::max(30.F, 2.F * stamp_preview_ms);
    if (!now &&
        std::chrono::duration<float, std::milli>(clock - stamp_previewed)
                .count() < gap_ms) {
        stamp_preview_pending = shape;
        return;
    }
    stamp_preview_pending.reset();
    try {
        sync_clay_material();
        sculpt->stamp_preview(shape, &sculpt_brush);
    } catch (const std::exception &error) {
        sculpt->stamp_cancel();
        say(std::string("Stamp: ") + error.what());
    }
    const auto done = PaintClock::now();
    stamp_preview_ms =
        std::chrono::duration<float, std::milli>(done - clock).count();
    stamp_previewed = done;
}

void Viewport::set_stamp_blend(float blend) {
    stamp_blend = std::clamp(std::isfinite(blend) ? blend : 0.F, 0.F, 1.F);
    // A live stamp takes it at once.
    if (stamp_live) {
        stamp_live->blend = stamp_blend;
        preview_stamp(*stamp_live, true);
    }
}

void Viewport::flush_stamp_preview() {
    // The warning stays up for as long as only the outline shows.
    if (stamp_outline_active && (stamp_live || stamp_dragging)) {
        char buffer[200];
        std::snprintf(
            buffer, sizeof buffer,
            "Large stamp (over %.0f voxels across): outline only, "
            "no live preview. Applying writes it once and may "
            "take a few seconds",
            static_cast<double>(2.F * dcc::kSculptStampPreviewVoxels));
        paint_note = buffer;
        paint_note_until = formwright_sdl::ticks() + 400;
    } else {
        stamp_outline_active = false;
    }
    if (height_dragging && height_preview_pending)
        update_height_stamp(height_x, height_y, false);
    if (!stamp_preview_pending)
        return;
    if (!stamp_dragging && !stamp_handle.active) {
        stamp_preview_pending.reset();
        return;
    }
    const auto shape = *stamp_preview_pending;
    preview_stamp(shape, false);
}

dcc::ShapeStamp Viewport::place_stamp(dcc::Vec3 point, dcc::Vec3 normal,
                                      float size, float angle, bool subtract) {
    const auto attach = [&](dcc::ShapeStamp stamp) {
        if (saved_stamp_index >= 0)
            if (auto source = saved_stamp_source(
                    static_cast<std::size_t>(saved_stamp_index))) {
                stamp.source = std::move(source);
                const float r = std::max(size, 0.001F) * 0.5F;
                stamp.extent = {r, r, r};
            }
        stamp.blend = stamp_blend;
        return stamp;
    };
    // A saved or imported part stands on the surface point, its own up
    // along the normal, its base sunk a tenth of its reach below the
    // centre, as a cone stands; centred, half of it would be buried.
    const auto stand = [](dcc::ShapeStamp &stamp, dcc::Vec3 on) {
        if (!stamp.source || !(stamp.source->half_size > 0.F))
            return;
        const float lift = 0.8F * stamp.source->below * stamp.extent.y /
                           stamp.source->half_size;
        stamp.center = add(on, scale(stamp.axis_y, lift));
    };
    if (!stamp_grid) {
        auto stamp = attach(dcc::orient_stamp(stamp_shape, point, normal, size,
                                              angle, subtract));
        stand(stamp, point);
        return stamp;
    }
    const float step = snap_step_units(point);
    // Whole steps across, at least one. An odd count puts the centre half a
    // step off the grid, so a box's faces, not its middle, sit on the lines.
    const float steps = std::max(1.F, std::round(size / step));
    const float offset = std::fmod(steps, 2.F) != 0.F ? 0.5F * step : 0.F;
    const auto snap = [&](float v) {
        return std::round((v - offset) / step) * step + offset;
    };
    constexpr float kTurn = 15.F * 0.01745329252F;
    auto stamp = dcc::orient_stamp(
        stamp_shape, {snap(point.x), snap(point.y), snap(point.z)},
        {0.F, 1.F, 0.F}, steps * step, std::round(angle / kTurn) * kTurn,
        subtract);
    const dcc::Vec3 on{snap(point.x), snap(point.y), snap(point.z)};
    stamp = attach(std::move(stamp));
    if (stamp.source)
        stamp.extent = {steps * step * 0.5F, steps * step * 0.5F,
                        steps * step * 0.5F};
    stand(stamp, on);
    return stamp;
}

std::optional<dcc::Mesh>
Viewport::sculpt_mesh_for_cursor(dcc::SurfaceRegions *regions) {
    return world_mesh_of(cursor, regions);
}

// An object's triangles in world space, as one Mesh, with its face sets and
// hidden triangles when `regions` asks for them.
std::optional<dcc::Mesh>
Viewport::world_mesh_of(int object, dcc::SurfaceRegions *regions) {
    if (object < 0 || object >= object_count())
        return std::nullopt;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    if (node.draw_count == 0)
        return std::nullopt;
    dcc::Mesh source{dcc::MeshId{1}, node.name};
    std::map<std::uint32_t, std::uint32_t> remap;
    const auto first_draw = static_cast<std::size_t>(node.first_draw);
    const auto last_draw =
        std::min(first_draw + node.draw_count, scene.draws.size());
    const auto &model = object_model[static_cast<std::size_t>(object)];
    for (std::size_t di = first_draw; di < last_draw; ++di) {
        const auto &draw = scene.draws[di];
        const auto first = static_cast<std::size_t>(draw.first_index);
        const auto last =
            std::min(first + draw.index_count, scene.indices.size());
        if (regions != nullptr)
            // Triangle for triangle with the indices gathered below.
            for (std::size_t t = 0; t < (last - first) / 3; ++t) {
                regions->face_sets.push_back(
                    t < draw.face_sets.size() ? draw.face_sets[t] : 0U);
                regions->hidden.push_back(
                    t < draw.hidden.size() ? draw.hidden[t] : 0U);
                regions->hand.push_back(t < draw.hand.size() ? draw.hand[t]
                                                             : 0U);
            }
        for (std::size_t ii = first; ii < last; ++ii) {
            const auto source_index = scene.indices[ii];
            if (source_index >= scene.vertices.size())
                continue;
            auto [mapped, inserted] = remap.emplace(
                source_index,
                static_cast<std::uint32_t>(source.vertices.size()));
            if (inserted) {
                const auto &vertex = scene.vertices[source_index];
                source.vertices.push_back(
                    {mat4_point(model, vertex.position), vertex.normal});
            }
            source.indices.push_back(mapped->second);
        }
    }
    if (source.indices.empty())
        return std::nullopt;
    if (regions != nullptr) {
        const auto none = [](const auto &values) {
            return std::all_of(values.begin(), values.end(),
                               [](auto value) { return value == 0; });
        };
        if (none(regions->face_sets))
            regions->face_sets.clear();
        if (none(regions->hidden))
            regions->hidden.clear();
        if (none(regions->hand))
            regions->hand.clear();
    }
    return source;
}

std::optional<dcc::SparseVoxelVolume> Viewport::sculpt_volume_for_cursor() {
    auto source = sculpt_mesh_for_cursor();
    if (!source)
        return std::nullopt;
    dcc::Vec3 low{std::numeric_limits<float>::max(),
                  std::numeric_limits<float>::max(),
                  std::numeric_limits<float>::max()};
    dcc::Vec3 high{-low.x, -low.y, -low.z};
    for (const auto &vertex : source->vertices) {
        low = {std::min(low.x, vertex.position.x),
               std::min(low.y, vertex.position.y),
               std::min(low.z, vertex.position.z)};
        high = {std::max(high.x, vertex.position.x),
                std::max(high.y, vertex.position.y),
                std::max(high.z, vertex.position.z)};
    }
    const float extent =
        std::max({high.x - low.x, high.y - low.y, high.z - low.z});
    if (!(extent > 0.F) || !std::isfinite(extent))
        return std::nullopt;
    sculpt_voxel_size = extent / static_cast<float>(sculpt_resolution);
    size_voxel_brush(sculpt_voxel_size);
    try {
        return dcc::SparseVoxelVolume::voxelize(*source, sculpt_voxel_size);
    } catch (const std::exception &error) {
        say(std::string("Cannot sculpt this object: ") + error.what());
        return std::nullopt;
    }
}

// SparseVoxelMaterial::Blend in PreviewVertexMaterial's layout.
dcc::PreviewVertexMaterial
vertex_paint(const dcc::SparseVoxelMaterial::Blend &b) {
    dcc::PreviewVertexMaterial v{};
    if (!(b.weight > 0.F))
        return v;
    const auto &m = b.value;
    for (std::size_t k = 0; k < 4; ++k)
        v[k] = m.color[k];
    v[4] = m.metallic;
    v[5] = m.roughness;
    v[dcc::kVertexPaintWeight] = static_cast<std::uint8_t>(
        std::lround(std::clamp(b.weight, 0.F, 1.F) * 255.F));
    v[7] = m.subsurface_scale;
    for (std::size_t k = 0; k < 3; ++k)
        v[8 + k] = m.emission[k];
    v[11] = m.emission_strength;
    v[12] = m.subsurface;
    for (std::size_t k = 0; k < 3; ++k)
        v[13 + k] = m.subsurface_radius[k];
    v[dcc::kVertexDetailByte] = m.detail;
    v[dcc::kVertexDetailByte + 1] = m.detail_strength;
    v[dcc::kVertexDetailByte + 2] = m.detail_scale;
    return v;
}

// Puts `mesh`, in world space, in as `object`'s geometry: one draw keeping
// its first draw's material, `carried` paint per vertex when given, and a
// surface's face sets and hidden triangles. One undo step, with every pivot
// the new bounds move rebased so nothing shifts on screen.
bool Viewport::replace_object_mesh(
    int object, const dcc::Mesh &mesh,
    std::span<const dcc::PreviewVertexMaterial> carried,
    dcc::SurfaceRegions regions) {
    if (object < 0 || object >= object_count() || mesh.vertices.empty() ||
        mesh.indices.empty())
        return false;
    const auto object_index = static_cast<std::size_t>(object);
    auto &node = scene.objects[object_index];
    if (node.draw_count == 0 || node.first_draw >= scene.draws.size())
        return false;
    const auto source_draw = scene.draws[node.first_draw];
    if (models_dirty)
        rebuild_models();
    const auto old_frames = object_frames;
    const DrawBinding before{object, node.first_draw, node.draw_count};
    const auto inverse = inverse_affine(object_model[object_index]);
    const auto &model = object_model[object_index];
    const auto voff = static_cast<std::uint32_t>(scene.vertices.size());
    const auto ioff = static_cast<std::uint32_t>(scene.indices.size());
    scene.vertices.reserve(scene.vertices.size() + mesh.vertices.size());
    for (const auto &vertex : mesh.vertices) {
        const auto n = dcc::Vec3{
            model.m[0] * vertex.normal.x + model.m[1] * vertex.normal.y +
                model.m[2] * vertex.normal.z,
            model.m[4] * vertex.normal.x + model.m[5] * vertex.normal.y +
                model.m[6] * vertex.normal.z,
            model.m[8] * vertex.normal.x + model.m[9] * vertex.normal.y +
                model.m[10] * vertex.normal.z};
        scene.vertices.push_back(
            {mat4_point(inverse, vertex.position), normalize(n), 0.F, 0.F});
    }
    if (!carried.empty()) {
        scene.vertex_materials.resize(voff, dcc::PreviewVertexMaterial{});
        scene.vertex_materials.insert(scene.vertex_materials.end(),
                                      carried.begin(), carried.end());
    }
    dcc::fit_vertex_materials(scene);
    scene.indices.reserve(scene.indices.size() + mesh.indices.size());
    for (const auto index : mesh.indices)
        scene.indices.push_back(voff + index);
    scene.draws.push_back({ioff,
                           static_cast<std::uint32_t>(mesh.indices.size()),
                           source_draw.base_color, source_draw.roughness,
                           source_draw.metallic, source_draw.textures});
    scene.draws.back().face_sets = std::move(regions.face_sets);
    scene.draws.back().hidden = std::move(regions.hidden);
    scene.draws.back().hand = std::move(regions.hand);
    node.first_draw = static_cast<std::uint32_t>(scene.draws.size() - 1);
    node.draw_count = 1;
    draw_owner.assign(scene.draws.size(), -1);
    for (std::size_t oi = 0; oi < scene.objects.size(); ++oi)
        for (std::uint32_t d = 0; d < scene.objects[oi].draw_count; ++d) {
            const auto di =
                static_cast<std::size_t>(scene.objects[oi].first_draw) + d;
            if (di < draw_owner.size())
                draw_owner[di] = static_cast<int>(oi);
        }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(scene.vertices.size() *
                                         sizeof(dcc::PreviewVertex)),
                 scene.vertices.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(scene.indices.size() * sizeof(std::uint32_t)),
        scene.indices.data(), GL_STATIC_DRAW);
    object_frames = compute_object_frames(scene);
    // Bounds are also transform pivots, including each ancestor's union.
    // Rebase every changed pivot so its local matrix (and all children) stays
    // in place. Geometry and compensation form one chronological undo step.
    dcc::Transaction rebased;
    for (std::size_t i = 0; i < object_frames.size(); ++i) {
        if (object_frames[i].center == old_frames[i].center ||
            is_identity(object_xform[i]))
            continue;
        const auto local = local_matrix(object_xform[i], old_frames[i].center);
        const auto held = dcc::outliner_rebase_pivot(object_xform[i], local.m,
                                                     object_frames[i].center);
        if (const auto id = bridge.id_at(i); id && held != object_xform[i])
            rebased.commands.emplace_back(dcc::SetObjectTransform{id, held});
    }
    if (!rebased.commands.empty() && !bridge.commit(rebased)) {
        node.first_draw = before.first_draw;
        node.draw_count = before.draw_count;
        upload_preview_geometry();
        say("The new geometry could not preserve transforms: " +
            bridge.last_error());
        return false;
    }
    undo_kinds.push_back(UndoKind::group_begin);
    geometry_undo.push_back(before);
    geometry_redo.clear();
    undo_kinds.push_back(UndoKind::geometry);
    redo_kinds.clear();
    if (!rebased.commands.empty()) {
        note_scene_edit();
    }
    undo_kinds.push_back(UndoKind::group_end);
    rebuild_channels();
    ++geometry_revision;
    models_dirty = true;
    if (!rebased.commands.empty())
        sync_from_scene();
    return true;
}

bool Viewport::commit_sculpt_to_scene() {
    if (!sculpt || sculpt_object < 0 || sculpt_object >= object_count())
        return false;
    end_sculpt_stroke();
    const bool from_surface = surface_mode && surface;
    if (from_surface && !sculpt_unsaved) {
        sculpt_on = false;
        delete_surface_gpu();
        // The buffers are gone, so nothing counts as uploaded: a new session
        // can start at the revision this one had, and would otherwise skip
        // its upload and show nothing where the hidden object was.
        surface_uploaded = kSculptNoUpload;
        surface.reset();
        surface_mode = false;
        voxel_selection_source.reset();
        sculpt.reset();
        return false;
    }
    // Paint and relief go onto the mesh too, so a session that only painted
    // still owes a commit: skipping it left the mesh showing older paint.
    const std::uint64_t paint_revision =
        from_surface ? 0
                     : sculpt->material_revision() + sculpt->relief_revision();
    if (!from_surface && sculpt->revision() == sculpt_committed_revision &&
        paint_revision == sculpt_committed_paint_revision) {
        // Nothing changed since the last commit: just keep the record.
        stash_voxel_record();
        sculpt_on = false;
        return false;
    }
    const auto mesh = from_surface ? surface->mesh() : sculpt->mesh();
    // A surface's face sets and hidden triangles go with it into the scene,
    // triangle for triangle, so the next session and a saved project keep
    // them. Voxels have none.
    auto regions = from_surface ? surface->regions() : dcc::SurfaceRegions{};
    if (mesh.vertices.empty() || mesh.indices.empty())
        return false;
    std::vector<dcc::PreviewVertexMaterial> carried;
    // The voxel paint goes with the shape: each vertex takes what the voxels
    // under it hold, so the committed mesh shows it in every shading and
    // both path tracers -- not only while voxel sculpting.
    if (!from_surface && !sculpt->material().empty()) {
        carried.reserve(mesh.vertices.size());
        const float voxel = sculpt->volume().voxel_size();
        // The mesh is in the world; the paint is keyed in the grid's frame.
        for (const auto &vertex : mesh.vertices)
            carried.push_back(vertex_paint(sculpt->material().painted_blend(
                sculpt->frame().local_point(vertex.position), voxel)));
    }
    // Its relief too, as a scene layer every new vertex names: the same
    // layer again when the relief has not changed since it was last
    // committed, so committing does not pile up copies.
    if (!from_surface && !sculpt->relief().empty()) {
        std::size_t layer = 0;
        if (sculpt_relief_layer != 0 &&
            sculpt_relief_layer <= scene.reliefs.size() &&
            sculpt_relief_layer_revision == sculpt->relief_revision()) {
            layer = sculpt_relief_layer;
        } else {
            if (scene.reliefs.size() >= dcc::kMaxPreviewReliefs) {
                dcc::compact_preview_reliefs(scene);
                vertex_paint_uploaded = ~std::uint64_t{0};
            }
            if (scene.reliefs.size() < dcc::kMaxPreviewReliefs) {
                scene.reliefs.push_back(
                    {scene.objects[static_cast<std::size_t>(sculpt_object)]
                         .name,
                     std::make_shared<const dcc::SurfaceRelief>(
                         sculpt->relief())});
                layer = scene.reliefs.size();
            } else {
                say("Too many relief layers in this scene: relief not kept");
            }
        }
        if (layer != 0) {
            carried.resize(mesh.vertices.size(), dcc::PreviewVertexMaterial{});
            for (auto &bytes : carried)
                bytes[dcc::kVertexReliefByte] =
                    static_cast<std::uint8_t>(layer);
            sculpt_relief_layer = layer;
            sculpt_relief_layer_revision = sculpt->relief_revision();
        }
    }
    if (!replace_object_mesh(sculpt_object, mesh, carried, std::move(regions)))
        return false;
    const auto object_index = static_cast<std::size_t>(sculpt_object);
    sculpt_scene_revision = geometry_revision;
    sculpt_committed_revision = sculpt->revision();
    sculpt_committed_paint_revision = paint_revision;
    sculpt_on = false;
    sculpt_stroke = false;
    sculpt_uploaded = kSculptNoUpload;
    sculpt_unsaved = false;
    paint_unsaved = true;
    if (!from_surface) {
        if (models_dirty)
            rebuild_models();
        stash_voxel_record();
    } else if (const auto found =
                   voxel_records.find(scene.objects[object_index].name);
               found != voxel_records.end()) {
        // The surface changed the shape: the stored volume is stale, its
        // paint is carried onto the next voxelization.
        found->second.volume.clear();
    }
    if (from_surface) {
        // The voxel session underneath no longer matches the mesh; the next
        // sculpt starts from the committed surface instead of reusing it.
        delete_surface_gpu();
        surface.reset();
        surface_mode = false;
        voxel_selection_source.reset();
        surface_uploaded = kSculptNoUpload;
        sculpt.reset();
    }
    say("Sculpt committed to the selected mesh");
    return true;
}

void Viewport::begin_pose_transform(PoseXf operation, int axis) {
    if (!surface_mode || !surface || operation == PoseXf::none)
        return;
    end_sculpt_stroke();
    if (!surface->begin_pose_transform()) {
        say("Pose has no marked vertices -- drag with the Pose brush first");
        return;
    }
    pose_xf = operation;
    pose_axis = axis;
    pose_was_unsaved = sculpt_unsaved;
    int raw_x{}, raw_y{};
    formwright_sdl::mouse_state(&raw_x, &raw_y);
    scale_mouse(raw_x, raw_y, pose_anchor_x, pose_anchor_y);
    switch (operation) {
    case PoseXf::move:
        say("Move pose -- X/Y/Z constrains, click confirms, Esc cancels");
        break;
    case PoseXf::rotate:
        say("Rotate pose -- X/Y/Z sets axis, click confirms, Esc cancels");
        break;
    case PoseXf::bend:
        say("Bend pose -- drag bends toward the pointer, X/Y/Z bends toward "
            "an axis, click confirms, Esc cancels");
        break;
    case PoseXf::twist:
        say("Twist pose -- drag twists along the marked length, click "
            "confirms, Esc cancels");
        break;
    case PoseXf::warp:
        say("Warp pose -- drag tapers or flares toward the tip, click "
            "confirms, Esc cancels");
        break;
    default:
        say("Scale pose -- click confirms, Esc cancels");
        break;
    }
}

void Viewport::update_pose_transform(int raw_x, int raw_y) {
    if (pose_xf == PoseXf::none || !surface)
        return;
    int mx{}, my{};
    scale_mouse(raw_x, raw_y, mx, my);
    const float dx = static_cast<float>(mx - pose_anchor_x);
    const float dy = static_cast<float>(my - pose_anchor_y);
    const auto pivot = surface->pose_centroid();
    if (!pivot)
        return;
    const dcc::Vec3 axes[3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    if (pose_xf == PoseXf::move) {
        dcc::Vec3 offset{};
        if (pose_axis >= 0) {
            const auto axis = axes[static_cast<std::size_t>(pose_axis)];
            const float arm = world_per_pixel_at(*pivot) * 64.F;
            float x0{}, y0{}, x1{}, y1{};
            if (project_to_screen(*pivot, x0, y0) &&
                project_to_screen(add(*pivot, scale(axis, arm)), x1, y1)) {
                const float sx = x1 - x0, sy = y1 - y0;
                const float length2 = sx * sx + sy * sy;
                const float along =
                    length2 > 1e-4F ? (dx * sx + dy * sy) / std::sqrt(length2)
                                    : 0.F;
                offset = scale(axis, along * world_per_pixel_at(*pivot));
            }
        } else {
            dcc::Vec3 right{}, up{};
            camera_basis(right, up);
            const float world = world_per_pixel_at(*pivot);
            offset = add(scale(right, dx * world), scale(up, -dy * world));
        }
        static_cast<void>(surface->update_pose_translation(offset));
    } else if (pose_xf == PoseXf::rotate) {
        dcc::Vec3 axis{};
        if (pose_axis >= 0)
            axis = axes[static_cast<std::size_t>(pose_axis)];
        else
            axis = normalize(orbit_offset());
        static_cast<void>(
            surface->update_pose_rotation(axis, (dx - dy) * 0.01F));
    } else if (pose_xf == PoseXf::bend) {
        // Toward the drag on screen, a radian per 100 pixels of it; along an
        // axis, the drag's sign says which way.
        dcc::Vec3 toward{};
        float radians = 0.F;
        if (pose_axis >= 0) {
            toward = axes[static_cast<std::size_t>(pose_axis)];
            radians = (dx - dy) * 0.01F;
        } else {
            dcc::Vec3 right{}, up{};
            camera_basis(right, up);
            toward = add(scale(right, dx), scale(up, -dy));
            radians = std::sqrt(dx * dx + dy * dy) * 0.01F;
        }
        static_cast<void>(surface->update_pose_bend(toward, radians));
    } else if (pose_xf == PoseXf::twist) {
        static_cast<void>(surface->update_pose_twist((dx - dy) * 0.01F));
    } else if (pose_xf == PoseXf::warp) {
        static_cast<void>(surface->update_pose_warp(
            std::clamp(std::exp((dx - dy) * 0.01F), 0.02F, 50.F)));
    } else {
        const float factor =
            std::clamp(std::exp((dx - dy) * 0.01F), 0.02F, 50.F);
        static_cast<void>(surface->update_pose_scale(factor));
    }
    sculpt_unsaved = true;
}

void Viewport::finish_pose_transform(bool keep) {
    if (pose_xf == PoseXf::none || !surface)
        return;
    const bool changed = surface->finish_pose_transform(keep);
    pose_xf = PoseXf::none;
    pose_axis = -1;
    if (!keep || !changed)
        sculpt_unsaved = pose_was_unsaved;
    if (changed && keep) {
        sculpt_unsaved = true;
        say("Pose transformed -- Ctrl+Z undoes it");
    } else if (!keep) {
        say("Pose transform cancelled");
    } else {
        say("Pose transform made no change");
    }
}

// A polyline closes when its corner is placed this close to the first.
constexpr float kGestureCloseRadius = 10.F;

// What a gesture does, named for messages: mask (Ctrl erases), hide (Ctrl
// reveals), or a new face set.
std::string Viewport::gesture_name() const {
    static constexpr const char *kActions[]{" mask", " hide", " face set",
                                            " project"};
    return std::string(dcc::kGestureShapeNames[static_cast<std::size_t>(
               gesture.shape)]) +
           kActions[static_cast<std::size_t>(gesture.action)];
}

void Viewport::finish_gesture(bool keep) {
    if (!gesture.dragging)
        return;
    gesture.dragging = false;
    gesture.armed = false;
    const std::string name = gesture_name();
    const auto points = std::move(gesture.points);
    gesture.points.clear();
    if (!keep || !surface) {
        say(name + " cancelled");
        return;
    }
    int width{}, height{};
    drawable_size(width, height);
    const auto polygon =
        dcc::gesture_polygon(gesture.shape, points, width, height);
    if (polygon.empty()) {
        say(name + " needs a larger gesture");
        return;
    }
    update_stencil_projection();
    bool changed = false;
    std::string done;
    switch (gesture.action) {
    case GestureAction::mask:
        changed =
            surface->apply_mask_gesture(sculpt_screen, polygon, gesture.erase);
        done = gesture.erase ? " erased" : " applied";
        break;
    case GestureAction::hide:
        changed = surface->hide_gesture(sculpt_screen, polygon, gesture.erase);
        done = gesture.erase ? ": revealed" : ": hidden (Alt+H shows all)";
        break;
    case GestureAction::face_set:
        changed = surface->face_set_gesture(sculpt_screen, polygon);
        done = " made";
        break;
    case GestureAction::project: {
        if (gesture.shape != dcc::GestureShape::line) {
            say("Project flattens against a line -- Shift+M to the line "
                "shape");
            return;
        }
        // The plane the line sweeps along the view: it holds the rays
        // through both ends.
        const auto ray_at = [&](float x, float y, dcc::Vec3 &origin,
                                dcc::Vec3 &direction) {
            pointer_ray(static_cast<int>(x), static_cast<int>(y), origin,
                        direction);
        };
        const auto cross = [](dcc::Vec3 a, dcc::Vec3 b) {
            return dcc::Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                             a.x * b.y - a.y * b.x};
        };
        const auto dot = [](dcc::Vec3 a, dcc::Vec3 b) {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        };
        const auto first = points.front();
        const auto last = points.back();
        dcc::Vec3 oa{}, da{}, ob{}, db{};
        ray_at(first.x, first.y, oa, da);
        ray_at(last.x, last.y, ob, db);
        const dcc::Vec3 across{ob.x - oa.x, ob.y - oa.y, ob.z - oa.z};
        // Orthographic rays are parallel and differ in origin; perspective
        // rays share the eye and differ in direction.
        dcc::Vec3 normal =
            dot(across, across) > 1e-12F ? cross(da, across) : cross(da, db);
        // Toward the side the line takes: its left as drawn.
        const float dx = last.x - first.x, dy = last.y - first.y;
        const float length = std::hypot(dx, dy);
        dcc::Vec3 os{}, ds{};
        ray_at((first.x + last.x) * 0.5F + dy / length * 20.F,
               (first.y + last.y) * 0.5F - dx / length * 20.F, os, ds);
        const dcc::Vec3 toward{os.x + ds.x - oa.x - da.x,
                               os.y + ds.y - oa.y - da.y,
                               os.z + ds.z - oa.z - da.z};
        if (dot(toward, normal) < 0.F)
            normal = {-normal.x, -normal.y, -normal.z};
        changed = surface->project_gesture(sculpt_screen, polygon, oa, normal);
        done = ": flattened onto the line";
        break;
    }
    }
    if (changed) {
        surface_uploaded = kSculptNoUpload;
        sculpt_unsaved = true;
    }
    say(name + (changed ? done : " changed nothing"));
}

void Viewport::gesture_press(float x, float y, bool ctrl) {
    const dcc::GesturePixel point{x, y};
    if (gesture.dragging && gesture.shape == dcc::GestureShape::polyline) {
        const auto first = gesture.points.front();
        // Three corners placed, plus the rubber band.
        if (gesture.points.size() >= 4 &&
            std::hypot(x - first.x, y - first.y) < kGestureCloseRadius) {
            gesture.points.pop_back();
            finish_gesture(true);
            return;
        }
        gesture.points.back() = point;
        gesture.points.push_back(point);
        return;
    }
    gesture.dragging = true;
    gesture.erase = ctrl;
    gesture.points.assign(2, point);
    if (gesture.shape == dcc::GestureShape::polyline)
        say("Polyline: click corners, click the first or Enter to close, "
            "Backspace removes one, Esc cancels");
}

void Viewport::gesture_motion(float x, float y) {
    if (!gesture.dragging)
        return;
    auto &last = gesture.points.back();
    if (gesture.shape == dcc::GestureShape::lasso) {
        // A new point every few pixels: enough to follow the hand without
        // piling up thousands of them.
        if (std::hypot(x - last.x, y - last.y) >= 3.F)
            gesture.points.push_back({x, y});
    } else {
        last = {x, y};
    }
}

// Keys a gesture takes while it is armed or being drawn; false passes the key
// on.
bool Viewport::gesture_key(SDL_Keycode key, bool shift) {
    if (key == SDLK_ESCAPE) {
        if (gesture.dragging) {
            finish_gesture(false);
        } else {
            gesture.armed = false;
            say("Gesture disarmed");
        }
        return true;
    }
    // Plain M, while a gesture is armed, steps what it does.
    if (key == SDLK_m && !shift && gesture.armed && !gesture.dragging) {
        gesture.action = static_cast<GestureAction>(
            (static_cast<int>(gesture.action) + 1) % 4);
        static constexpr const char *kHow[]{
            "Ctrl erases", "Ctrl reveals instead",
            "each gesture makes a new face set",
            "drag a line: what lies past it goes flat against it"};
        say(gesture_name() + " -- " +
            kHow[static_cast<std::size_t>(gesture.action)] +
            "; M next action, Shift+M next shape");
        return true;
    }
    if (!gesture.dragging || gesture.shape != dcc::GestureShape::polyline)
        return false;
    if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        gesture.points.pop_back();
        finish_gesture(true);
        return true;
    }
    if (key == SDLK_BACKSPACE) {
        if (gesture.points.size() > 2)
            gesture.points.erase(gesture.points.end() - 2);
        else
            finish_gesture(false);
        return true;
    }
    return false;
}

void Viewport::step_gesture_shape() {
    finish_filter_drag(false);
    filter_tool.armed = false;
    if (gesture.dragging)
        finish_gesture(false);
    if (!gesture.armed) {
        gesture.armed = true;
    } else if (gesture.shape == dcc::GestureShape::polyline) {
        gesture.armed = false;
        gesture.shape = dcc::GestureShape::box;
        say("Gesture off");
        return;
    } else {
        gesture.shape = static_cast<dcc::GestureShape>(
            static_cast<int>(gesture.shape) + 1);
    }
    static constexpr const char *kHow[dcc::kGestureShapeCount]{
        "drag a rectangle", "draw around the region",
        "drag a line: its left side is taken", "click the corners"};
    say(gesture_name() + " -- " +
        kHow[static_cast<std::size_t>(gesture.shape)] +
        "; M mask/hide/face set/project, Shift+M next shape");
}

std::optional<std::uint32_t> Viewport::face_set_under_pointer() {
    if (!surface)
        return std::nullopt;
    int mx{}, my{};
    formwright_sdl::mouse_state(&mx, &my);
    scale_mouse(mx, my, mx, my);
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    const auto hit = surface->hit(origin, direction);
    if (!hit)
        return std::nullopt;
    return surface->surface().face_set(hit->triangle);
}

// H hides the face set under the pointer, Shift+H shows only it, Ctrl+H
// inverts what is shown and Alt+H shows everything. K masks the face set
// under the pointer and Ctrl+K unmasks it; Shift+K grows it by a ring of
// triangles and Ctrl+Shift+K shrinks it. Ctrl+Alt+K makes a face set of the
// mask, Alt+Shift+K one per loose part, and Alt+K turns the face-set colours
// on and off.
void Viewport::face_set_key(SDL_Keycode key, bool ctrl, bool shift, bool alt) {
    end_sculpt_stroke();
    bool changed = false;
    std::string message;
    if (key == SDLK_k && alt && ctrl) {
        changed = surface->face_set_from_mask();
        message = changed ? "Face set made from the mask"
                          : "No masked triangles to make a face set of";
    } else if (key == SDLK_k && alt && shift) {
        changed = surface->face_sets_from_parts();
        message =
            changed ? "A face set per loose part" : "The surface is one part";
    } else if (key == SDLK_k && alt) {
        show_face_sets = !show_face_sets;
        say(show_face_sets ? "Face set colours shown"
                           : "Face set colours hidden");
        return;
    } else if (key == SDLK_h && alt) {
        changed = surface->show_all();
        message = changed ? "Everything shown" : "Nothing is hidden";
    } else if (key == SDLK_h && ctrl) {
        changed = surface->invert_visibility();
        message = changed ? "Visibility inverted"
                          : "Nothing to invert -- hide something first";
    } else if (const auto set = face_set_under_pointer()) {
        const std::string name = *set == 0
                                     ? std::string("The unassigned surface")
                                     : "Face set " + std::to_string(*set);
        if (key == SDLK_h) {
            changed = shift ? surface->isolate_face_set(*set)
                            : surface->hide_face_set(*set);
            message =
                changed ? (shift ? "Showing only " + name : name + " hidden") +
                              "   (Alt+H shows all)"
                        : name + " is already so";
        } else if (shift) {
            changed = ctrl ? surface->shrink_face_set(*set)
                           : surface->grow_face_set(*set);
            message = changed ? name + (ctrl ? " shrunk" : " grown")
                              : name + " cannot " + (ctrl ? "shrink" : "grow");
        } else {
            changed = surface->mask_face_set(*set, ctrl);
            message = changed ? name + (ctrl ? " unmasked" : " masked")
                              : name + " unchanged";
        }
    } else {
        message = "No surface under the pointer";
    }
    if (changed) {
        surface_uploaded = kSculptNoUpload;
        sculpt_unsaved = true;
    }
    say(message);
}

// Shift+C steps through the auto-masks one at a time; the brush can carry
// several at once, which the session and a recording keep.
namespace {
enum class AutoMask {
    off,
    topology,
    cavity,
    peaks,
    boundary,
    front,
    visible,
    face_set,
    count
};
AutoMask auto_mask_of(const dcc::SurfaceBrush &b) {
    if (b.auto_mask_topology)
        return AutoMask::topology;
    if (b.auto_mask_face_set)
        return AutoMask::face_set;
    if (b.auto_mask_cavity)
        return b.auto_mask_cavity_invert ? AutoMask::peaks : AutoMask::cavity;
    if (b.auto_mask_boundary)
        return AutoMask::boundary;
    if (b.auto_mask_occlusion)
        return AutoMask::visible;
    if (b.auto_mask_front_faces)
        return AutoMask::front;
    return AutoMask::off;
}
} // namespace

std::string Viewport::radial_label() const {
    if (surface_brush.radial_count <= 1)
        return "off";
    return std::to_string(surface_brush.radial_count) + " about " +
           std::string(1, shown_axis_name(
                              std::min<int>(surface_brush.radial_axis, 2)));
}

std::string Viewport::auto_mask_label() const {
    switch (auto_mask_of(surface_brush)) {
    case AutoMask::topology:
        return "connected part";
    case AutoMask::cavity:
        return "cavities";
    case AutoMask::peaks:
        return "peaks";
    case AutoMask::boundary:
        return "open edges held";
    case AutoMask::front:
        return "front faces";
    case AutoMask::visible:
        return "visible faces";
    case AutoMask::face_set:
        return "one face set";
    default:
        return "off";
    }
}

void Viewport::step_auto_mask() {
    auto &b = surface_brush;
    const auto next =
        static_cast<AutoMask>((static_cast<int>(auto_mask_of(b)) + 1) %
                              static_cast<int>(AutoMask::count));
    b.auto_mask_topology = next == AutoMask::topology;
    b.auto_mask_cavity = next == AutoMask::cavity || next == AutoMask::peaks;
    b.auto_mask_cavity_invert = next == AutoMask::peaks;
    b.auto_mask_boundary = next == AutoMask::boundary;
    b.auto_mask_front_faces =
        next == AutoMask::front || next == AutoMask::visible;
    b.auto_mask_occlusion = next == AutoMask::visible;
    b.auto_mask_face_set = next == AutoMask::face_set;
    static constexpr const char *kSays[] = {
        "Auto-mask off",
        "Auto-mask: the connected part under the first dab -- dynamic "
        "topology pauses",
        "Auto-mask: cavities -- strokes act in hollows, spare peaks",
        "Auto-mask: peaks -- strokes act on ridges, spare hollows",
        "Auto-mask: open edges held still",
        "Auto-mask: front faces -- surface facing away is spared",
        "Auto-mask: visible faces -- what the view cannot see is spared",
        "Auto-mask: one face set -- strokes keep to the set they start on"};
    say(kSays[static_cast<std::size_t>(next)]);
}

void Viewport::step_mesh_filter() {
    finish_filter_drag(false);
    if (gesture.dragging)
        finish_gesture(false);
    gesture.armed = false;
    if (!filter_tool.armed) {
        filter_tool.armed = true;
    } else if (static_cast<std::size_t>(filter_tool.filter) + 1 ==
               dcc::kMeshFilterCount) {
        filter_tool.armed = false;
        filter_tool.filter = dcc::MeshFilter::smooth;
        say("Mesh filter off");
        return;
    } else {
        filter_tool.filter = static_cast<dcc::MeshFilter>(
            static_cast<int>(filter_tool.filter) + 1);
    }
    say(std::string(dcc::kMeshFilterNames[static_cast<std::size_t>(
            filter_tool.filter)]) +
        " filter -- drag left or right over the view; Shift+F next filter, "
        "Esc done");
}

void Viewport::filter_press(float x) {
    if (!surface || !surface->begin_filter(filter_tool.filter)) {
        say("Nothing to filter -- the whole surface is masked");
        return;
    }
    filter_tool.dragging = true;
    filter_tool.press_x = x;
}

void Viewport::filter_motion(float x) {
    if (!filter_tool.dragging || !surface)
        return;
    int width{}, height{};
    drawable_size(width, height);
    // Across two fifths of the view is the full amount either way.
    const float amount = std::clamp((x - filter_tool.press_x) /
                                        (0.4F * static_cast<float>(width)),
                                    -1.F, 1.F);
    if (surface->update_filter(amount))
        surface_uploaded = kSculptNoUpload;
    char buffer[64];
    std::snprintf(
        buffer, sizeof buffer, "%s %+.2f",
        dcc::kMeshFilterNames[static_cast<std::size_t>(filter_tool.filter)],
        static_cast<double>(amount));
    say(buffer);
}

void Viewport::finish_filter_drag(bool keep) {
    if (!filter_tool.dragging)
        return;
    filter_tool.dragging = false;
    if (!surface)
        return;
    const std::string name =
        dcc::kMeshFilterNames[static_cast<std::size_t>(filter_tool.filter)];
    const bool changed = surface->finish_filter(keep);
    surface_uploaded = kSculptNoUpload;
    if (changed && keep) {
        sculpt_unsaved = true;
        say(name + " filter applied -- Ctrl+Z undoes it");
    } else {
        say(keep ? name + " filter changed nothing"
                 : name + " filter cancelled");
    }
}

bool Viewport::filter_key(SDL_Keycode key) {
    if (key != SDLK_ESCAPE)
        return false;
    if (filter_tool.dragging) {
        finish_filter_drag(false);
    } else {
        filter_tool.armed = false;
        say("Mesh filter off");
    }
    return true;
}

Viewport::PoseXf Viewport::pose_handle_at(float px, float py, int &axis) {
    axis = -1;
    if (!surface_mode || !surface ||
        (surface_brush.mode != dcc::SurfaceBrushMode::pose &&
         pose_xf == PoseXf::none) ||
        surface->pose_vertex_count() == 0)
        return PoseXf::none;
    const auto pivot = surface->pose_centroid();
    if (!pivot)
        return PoseXf::none;
    float cx{}, cy{};
    if (!project_to_screen(*pivot, cx, cy))
        return PoseXf::none;
    const float centre_distance = std::hypot(px - cx, py - cy);
    if (centre_distance <= 9.F)
        return PoseXf::scale;

    const dcc::Vec3 axes[3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const float arm = world_per_pixel_at(*pivot) * 64.F;
    for (int a = 0; a < 3; ++a) {
        float ex{}, ey{};
        if (project_to_screen(
                add(*pivot, scale(axes[static_cast<std::size_t>(a)], arm)), ex,
                ey) &&
            std::hypot(px - ex, py - ey) <= 11.F) {
            axis = a;
            return PoseXf::move;
        }
    }

    // Three rotation rings, sampled only for picking. Their radius is derived
    // from pixels, just like the rendered gizmo, so zoom never changes its hit
    // target.
    const float ring = arm * 0.68F;
    float best = 1e9F;
    int best_axis = -1;
    for (int a = 0; a < 3; ++a) {
        const auto normal = axes[static_cast<std::size_t>(a)];
        const dcc::Vec3 u = a == 0   ? dcc::Vec3{0, 1, 0}
                            : a == 1 ? dcc::Vec3{1, 0, 0}
                                     : dcc::Vec3{1, 0, 0};
        const auto v = normalize(cross(normal, u));
        float previous_x{}, previous_y{};
        bool have_previous = false;
        for (int i = 0; i <= 48; ++i) {
            const float angle = 6.2831853F * static_cast<float>(i) / 48.F;
            const auto point =
                add(*pivot, add(scale(u, ring * std::cos(angle)),
                                scale(v, ring * std::sin(angle))));
            float sx{}, sy{};
            if (!project_to_screen(point, sx, sy))
                continue;
            if (have_previous) {
                const float vx = sx - previous_x, vy = sy - previous_y;
                const float length2 = vx * vx + vy * vy;
                const float t = length2 > 0.F
                                    ? std::clamp(((px - previous_x) * vx +
                                                  (py - previous_y) * vy) /
                                                     length2,
                                                 0.F, 1.F)
                                    : 0.F;
                const float d = std::hypot(px - (previous_x + t * vx),
                                           py - (previous_y + t * vy));
                if (d < best) {
                    best = d;
                    best_axis = a;
                }
            }
            previous_x = sx;
            previous_y = sy;
            have_previous = true;
        }
    }
    if (best <= 7.F) {
        axis = best_axis;
        return PoseXf::rotate;
    }
    return PoseXf::none;
}

void Viewport::begin_stencil_transform(SDL_Keycode key) {
    int mx{}, my{};
    formwright_sdl::mouse_state(&mx, &my);
    scale_mouse(mx, my, mx, my);
    stencil_xf = key == SDLK_g   ? StencilXf::move
                 : key == SDLK_r ? StencilXf::rotate
                                 : StencilXf::scale;
    stencil_anchor_x = mx;
    stencil_anchor_y = my;
    stencil_start_cx = sculpt_stencil.center_x;
    stencil_start_cy = sculpt_stencil.center_y;
    stencil_start_scale = sculpt_stencil.scale;
    stencil_start_rot = sculpt_stencil.rotation;
    stencil_start_height = paint_stencil_height;
    sculpt_stencil.visible = true;
    say(key == SDLK_g   ? "Move stencil"
        : key == SDLK_r ? "Rotate stencil"
                        : "Scale stencil");
}

void Viewport::toggle_sculpt_isolate() {
    if (sculpt_isolate) {
        end_sculpt_isolate();
        say("All objects shown -- / isolates again");
        return;
    }
    if (!sculpt_on || sculpt_object < 0 ||
        static_cast<std::size_t>(sculpt_object) >= object_frames.size())
        return;
    leave_camera_view(false);
    isolate_target = target;
    isolate_distance = distance;
    sculpt_isolate = true;
    // Centre what is being sculpted as it is now; a surface knows its bounds
    // exactly, and a voxel session is near enough its object's.
    dcc::Vec3 centre{};
    float radius = 0.F;
    std::optional<std::pair<dcc::Vec3, dcc::Vec3>> box;
    if (surface_mode && surface)
        if (const auto b = surface->surface().bounds())
            box = std::pair{b->first, b->second};
    if (box) {
        centre = scale(add(box->first, box->second), 0.5F);
        const auto extent = sub(box->second, box->first);
        radius = 0.5F * std::sqrt(dot(extent, extent));
    } else {
        const auto &frame =
            object_frames[static_cast<std::size_t>(sculpt_object)];
        centre =
            mat4_point(object_model[static_cast<std::size_t>(sculpt_object)],
                       frame.center);
        radius = frame.radius;
    }
    target = centre;
    if (radius > 0.F)
        distance =
            std::clamp(radius / std::sin(std::max(view_half, 0.05F)) * 1.15F,
                       kMinDistance, kMaxDistance);
    say("Only this mesh shown -- / brings the rest back");
}

void Viewport::end_sculpt_isolate() {
    if (!sculpt_isolate)
        return;
    sculpt_isolate = false;
    target = isolate_target;
    distance = isolate_distance;
}

void Viewport::sculpt_key(SDL_Keycode key, bool ctrl, bool shift, bool alt) {
    if (key == SDLK_SLASH && !ctrl && !shift && !alt) {
        toggle_sculpt_isolate();
        return;
    }
    if (pose_xf != PoseXf::none) {
        if (key == SDLK_ESCAPE)
            finish_pose_transform(false);
        else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
            finish_pose_transform(true);
        else if (key == SDLK_x || key == SDLK_y || key == SDLK_z) {
            const int shown = key == SDLK_x ? 0 : key == SDLK_y ? 1 : 2;
            pose_axis = stored_axis(shown);
            say(std::string("Pose constrained to ") + "XYZ"[shown]);
        }
        return;
    }
    if (sculpt_on && !surface_mode && sculpt && ctrl && shift && !alt &&
        key == SDLK_r) {
        show_voxel_size = !show_voxel_size;
        say(show_voxel_size ? "Voxel size overlay on: active cell spacing"
                            : "Voxel size overlay off");
        return;
    }
    if (sculpt_on && sculpt && ctrl &&
        (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET)) {
        const float step = key == SDLK_LEFTBRACKET ? 0.5F : 2.F;
        set_sculpt_remesh_voxel(sculpt_voxel_size * step);
        show_remesh_guide = true;
        say("Remesh voxel " + std::to_string(sculpt_voxel_size) +
            " sculpt/world units");
        return;
    }
    if (sculpt_on && surface_mode && surface && ctrl && shift &&
        key == SDLK_r) {
        show_remesh_guide = !show_remesh_guide;
        say(show_remesh_guide ? "Remesh guide on" : "Remesh guide off");
        return;
    }
    if (sculpt_on && !surface_mode && sculpt && ctrl && !shift && !alt &&
        key == SDLK_r) {
        apply_voxel_remesh();
        return;
    }
    if (sculpt_on && surface_mode && surface && ctrl && !shift &&
        key == SDLK_r) {
        end_sculpt_stroke();
        const auto bounds = surface->surface().bounds();
        if (!bounds) {
            say("Remesh needs a nonempty surface");
            return;
        }
        const auto extent = sub(bounds->second, bounds->first);
        const float dimensions[3]{extent.x, extent.y, extent.z};
        const auto cost = dcc::estimate_remesh(dimensions, sculpt_voxel_size);
        if (!cost.valid) {
            say("Invalid remesh size or bounds");
            return;
        }
        show_remesh_guide = true;
        const auto advice = remesh_advice_for(extent);
        if (dcc::remesh_needs_confirm(advice) &&
            (remesh_armed_voxel != sculpt_voxel_size ||
             remesh_armed_revision != surface->revision() ||
             remesh_armed_object != -1)) {
            remesh_armed_voxel = sculpt_voxel_size;
            remesh_armed_revision = surface->revision();
            remesh_armed_object = -1;
            say(std::string(dcc::remesh_advice_text(advice)) + " -- " +
                format_count(cost.longest_axis_cells) +
                " cells across. Voxel Remesh or Ctrl+R again to proceed");
            return;
        }
        remesh_armed_voxel = 0.F;
        remesh_armed_object = -2;
        try {
            const auto old_mesh = surface->mesh();
            auto volume =
                dcc::SparseVoxelVolume::voxelize(old_mesh, sculpt_voxel_size);
            auto remeshed = volume.remesh(old_mesh.id, old_mesh.name);
            if (remeshed.vertices.empty() || remeshed.indices.empty()) {
                say("Remesh produced no surface");
                return;
            }
            const auto old_count = old_mesh.indices.size() / 3;
            const auto new_count = remeshed.indices.size() / 3;
            if (!surface->replace_mesh(dcc::SurfaceMesh::from_mesh(remeshed),
                                       &surface->surface(),
                                       sculpt_voxel_size * 4.F)) {
                say("Remesh was not recorded");
                return;
            }
            bind_sculpt_stencil();
            surface_uploaded = kSculptNoUpload;
            sculpt_unsaved = true;
            say("Remeshed surface: " + std::to_string(old_count) + " to " +
                std::to_string(new_count) + " triangles (Ctrl+Z undoes)");
        } catch (const std::exception &error) {
            say(std::string("Remesh failed: ") + error.what());
        }
        return;
    }
    if (key == SDLK_a && !ctrl && !shift && sculpt_on) {
        load_sculpt_alpha_file();
        return;
    }
    if (key == SDLK_n && !ctrl && sculpt_on) {
        if (shift) {
            if (sculpt_stencil.empty()) {
                say("No stencil loaded -- N picks an image");
            } else {
                sculpt_stencil.visible = !sculpt_stencil.visible;
                stencil_xf = StencilXf::none;
                bind_sculpt_stencil();
                say(sculpt_stencil.visible ? "Stencil shown"
                                           : "Stencil hidden");
            }
        } else {
            load_sculpt_stencil_file();
        }
        return;
    }
    if (alt && sculpt_on && !sculpt_stencil.empty() &&
        (key == SDLK_g || key == SDLK_r || key == SDLK_s)) {
        begin_stencil_transform(key);
        return;
    }
    if (key == SDLK_ESCAPE && stencil_xf != StencilXf::none) {
        sculpt_stencil.center_x = stencil_start_cx;
        sculpt_stencil.center_y = stencil_start_cy;
        sculpt_stencil.scale = stencil_start_scale;
        sculpt_stencil.rotation = stencil_start_rot;
        paint_stencil_height = stencil_start_height;
        stencil_xf = StencilXf::none;
        bind_sculpt_stencil();
        say("Stencil transform cancelled");
        return;
    }
    if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
        stencil_xf != StencilXf::none) {
        stencil_xf = StencilXf::none;
        say("Stencil placed");
        return;
    }
    if (key == SDLK_b && !ctrl && sculpt_on) {
        sculpt_brush_menu = !sculpt_brush_menu;
        say(sculpt_brush_menu ? "Sculpt brush palette open"
                              : "Sculpt brush palette closed");
        return;
    }
    if (key == SDLK_y && !ctrl) {
        sculpt_opened_by_join = false;
        sculpt_on = !sculpt_on;
        if (sculpt_on) {
            // Sculpting is its own mode, so the atlas and the island overlay
            // leave with the UV mode that owns them rather than following the
            // pointer in.
            leave_mesh_edit();
            set_edit_mode(false);
            if (models_dirty)
                rebuild_models();
            const bool reuse =
                surface && surface_mode && sculpt_object == cursor &&
                sculpt_scene_revision == geometry_revision &&
                sculpt_source_model.m ==
                    object_model[static_cast<std::size_t>(cursor)].m;
            dcc::SurfaceRegions regions;
            const auto source = reuse ? std::optional<dcc::Mesh>{}
                                      : sculpt_mesh_for_cursor(&regions);
            if (!reuse && !source) {
                sculpt_on = false;
                say("Select a mesh object before sculpting");
                return;
            }
            if (!reuse) {
                if (sculpt_object >= 0 && sculpt_object != cursor) {
                    sculpt_resolution = dcc::kDefaultSculptResolution;
                    sculpt_density_explicit = false;
                }
                dcc::Vec3 low{std::numeric_limits<float>::max(),
                              std::numeric_limits<float>::max(),
                              std::numeric_limits<float>::max()};
                dcc::Vec3 high{-low.x, -low.y, -low.z};
                for (const auto &vertex : source->vertices) {
                    low = {std::min(low.x, vertex.position.x),
                           std::min(low.y, vertex.position.y),
                           std::min(low.z, vertex.position.z)};
                    high = {std::max(high.x, vertex.position.x),
                            std::max(high.y, vertex.position.y),
                            std::max(high.z, vertex.position.z)};
                }
                const float extent =
                    std::max({high.x - low.x, high.y - low.y, high.z - low.z});
                if (!(extent > 0.F) || !std::isfinite(extent)) {
                    sculpt_on = false;
                    say("Cannot sculpt a mesh with zero extent");
                    return;
                }
                sculpt_voxel_size =
                    extent / static_cast<float>(sculpt_resolution);
                try {
                    sculpt = std::make_unique<dcc::SculptSession>(
                        dcc::SparseVoxelVolume{sculpt_voxel_size});
                    // Face sets and hidden parts saved with the object come
                    // back with it.
                    surface = std::make_unique<dcc::SurfaceSculptSession>(
                        dcc::SurfaceSculptSession::from_mesh(*source, {},
                                                             &regions));
                } catch (const std::exception &error) {
                    sculpt_on = false;
                    sculpt.reset();
                    surface.reset();
                    say(std::string("Cannot sculpt this object: ") +
                        error.what());
                    return;
                }
                surface_mode = true;
                voxel_selection_source.reset();
                sculpt_committed_revision = 0;
                // A new session is uploaded whole, whatever revision it starts
                // at, and a remesh armed in an earlier one does not carry over
                // to it.
                surface_uploaded = kSculptNoUpload;
                remesh_armed_object = -2;
            }
            const auto [low_radius, high_radius] = surface_radius_limits();
            // A new session sizes the brush on screen, as Blender does: the
            // remembered pixel radius at the object's distance, so it looks
            // the same on any object at any scale instead of a fixed world
            // size.
            if (!reuse)
                if (const auto box = surface->surface().bounds())
                    surface_brush.radius =
                        surface_brush_pixels *
                        world_per_pixel_at(
                            scale(add(box->first, box->second), 0.5F));
            surface_brush.radius =
                std::clamp(surface_brush.radius, low_radius, high_radius);
            sculpt_object = cursor;
            sculpt_source_model =
                object_model[static_cast<std::size_t>(cursor)];
            sculpt_brush.symmetry_frame = surface_brush.symmetry_frame =
                symmetry_frame_of(sculpt_source_model);
            sculpt_scene_revision = geometry_revision;
            // One pointer and one number row. Entering sculpt puts the paint
            // brush down -- it does not end the paint session, so the
            // textures, the layer stack and the paint history all survive the
            // trip.
            publish_painted_material();
            paint.brush_on = false;
            stroke_active = false;
            stroke_end_pending = false;
            pending_dabs.clear();
            picker_open = false;
            sculpt_uploaded = kSculptNoUpload;
            say("Surface sculpt -- drag to edit. D switches to voxels");
            // Voxels are the default: straight on to them, from the stored
            // volume when the object is still what it was left as.
            if (voxel_sculpt_default) {
                use_voxel_record = true;
                sculpt_key(SDLK_d, false, false, false);
                use_voxel_record = false;
            }
        } else {
            if (!commit_sculpt_to_scene())
                say("Sculpt off, no mesh changes to commit");
            sculpt_brush_menu = false;
        }
        return;
    }
    if ((key == SDLK_MINUS || key == SDLK_EQUALS) && !ctrl) {
        if (sculpt_on) {
            set_sculpt_remesh_voxel(sculpt_voxel_size *
                                    (key == SDLK_MINUS ? 1.25F : 0.8F));
            show_remesh_guide = true;
            say("Preview voxel size " + std::to_string(sculpt_voxel_size) +
                " -- Apply Voxel Remesh (Ctrl+R) to change the grid");
        } else {
            const float next = static_cast<float>(sculpt_resolution) *
                               (key == SDLK_MINUS ? 0.8F : 1.25F);
            sculpt_resolution =
                std::clamp(static_cast<int>(std::lround(next)), 1, 4096);
            sculpt_density_explicit = true;
            say("Next sculpt density " + std::to_string(sculpt_resolution) +
                " across");
        }
        return;
    }
    if (!sculpt_on || !sculpt)
        return;
    if (key == SDLK_d && !shift) {
        // Voxels <-> surface, converting what is on screen. Surface to voxels
        // revoxelizes at the size shown in the surface's remesh controls.
        // Either way the session is no longer the volume a join made.
        sculpt_opened_by_join = false;
        end_sculpt_stroke();
        if (gesture.dragging)
            finish_gesture(false);
        gesture.armed = false;
        finish_filter_drag(false);
        filter_tool.armed = false;
        try {
            if (!surface_mode) {
                stash_voxel_record();
                surface = std::make_unique<dcc::SurfaceSculptSession>(
                    dcc::SurfaceSculptSession::from_mesh(sculpt->mesh()));
                if (voxel_selection_source) {
                    surface->reproject_selection_from(*voxel_selection_source,
                                                      sculpt_voxel_size * 4.F);
                    voxel_selection_source.reset();
                }
                surface_mode = true;
                surface_uploaded = kSculptNoUpload;
                // Sized on screen, as a new surface session is, not taken
                // from the voxel brush: a few voxels is smaller than the
                // triangles of a coarse mesh, and Grab under it caught no
                // vertex at all.
                const auto [low, high] = surface_radius_limits();
                if (const auto box = surface->surface().bounds())
                    surface_brush.radius =
                        surface_brush_pixels *
                        world_per_pixel_at(
                            scale(add(box->first, box->second), 0.5F));
                surface_brush.radius =
                    std::clamp(surface_brush.radius, low, high);
                // Each surface brush keeps its own strength, not the voxel
                // brush's.
                surface_brush.strength =
                    surface_brush_strength[static_cast<std::size_t>(
                        surface_brush.mode)];
                surface_brush.spacing = sculpt_brush.spacing;
                surface_brush.falloff = sculpt_brush.falloff;
                surface_brush.symmetry_x = sculpt_brush.symmetry_x;
                surface_brush.symmetry_y = sculpt_brush.symmetry_y;
                surface_brush.symmetry_z = sculpt_brush.symmetry_z;
                surface_brush.pressure_gamma = sculpt_brush.pressure_gamma;
                surface_brush.pressure_size = sculpt_brush.pressure_size;
                surface_brush.alpha = sculpt_brush.alpha;
                say("Surface sculpt, dynamic topology -- " +
                    std::to_string(surface->surface().triangle_count()) +
                    " triangles. D returns to voxels");
            } else {
                // Surface edits can change the bounds before voxel entry.
                // Keep the default workload bounded, but honor typed sizes.
                if (!sculpt_density_explicit) {
                    const auto bounds = surface->surface().bounds();
                    if (!bounds)
                        return;
                    const auto extent = sub(bounds->second, bounds->first);
                    const float dimensions[]{extent.x, extent.y, extent.z};
                    const float voxel =
                        dcc::default_sculpt_voxel_size(dimensions);
                    if (!(voxel > 0.F)) {
                        say("Cannot voxelize a mesh with invalid bounds");
                        return;
                    }
                    sculpt_voxel_size = voxel;
                }
                // The stored volume, on entry, when the object is unchanged;
                // otherwise a fresh voxelization.
                // Join as Voxels hands over the volume it made, which
                // outranks any record the object had before it was joined.
                // The grid sits in the object's rigid frame (its origin and
                // axes), so moving or turning it later leaves the voxels as
                // they are; a stored or joined volume brings its own.
                dcc::SymmetryFrame grid =
                    symmetry_frame_of(sculpt_source_model);
                std::optional<dcc::SparseVoxelVolume> joined;
                if (join_volume && join_volume_object == sculpt_object) {
                    joined = std::move(join_volume);
                    grid = join_volume_frame;
                    sculpt_voxel_size = joined->voxel_size();
                }
                join_volume.reset();
                auto match = use_voxel_record && !joined
                                 ? matching_voxel_record(sculpt_object)
                                 : std::nullopt;
                use_voxel_record = false;
                std::optional<dcc::SparseVoxelVolume> stored;
                if (match) {
                    stored = std::move(match->volume);
                    grid = match->grid;
                }
                // The paint to carry: this session's, else the stored one,
                // with the grid it is keyed on.
                dcc::SparseVoxelMaterial carried;
                float carried_voxel = 0.F;
                Mat4 carried_model = sculpt_source_model;
                dcc::SymmetryFrame carried_grid;
                if (sculpt && !sculpt->material().empty()) {
                    carried = sculpt->material();
                    carried_voxel = sculpt->volume().voxel_size();
                    carried_grid = sculpt->frame();
                } else if (const auto found = voxel_records.find(
                               scene
                                   .objects[static_cast<std::size_t>(
                                       sculpt_object)]
                                   .name);
                           found != voxel_records.end() &&
                           !found->second.material.empty()) {
                    try {
                        carried = dcc::SparseVoxelMaterial::decode(
                            found->second.material);
                        carried_model = found->second.model;
                        carried_grid = found->second.grid;
                        // The grid the paint was keyed on: the record's
                        // volume's, else this session's.
                        carried_voxel =
                            found->second.volume.size() >= 8
                                ? std::bit_cast<float>(
                                      static_cast<std::uint32_t>(
                                          found->second.volume[4] |
                                          found->second.volume[5] << 8U |
                                          found->second.volume[6] << 16U |
                                          found->second.volume[7] << 24U))
                                : sculpt_voxel_size;
                    } catch (const std::exception &) {
                        carried = {};
                    }
                }
                if (stored)
                    sculpt_voxel_size = stored->voxel_size();
                auto next = stored ? std::move(*stored)
                            : joined
                                ? std::move(*joined)
                                : dcc::SparseVoxelVolume::voxelize(
                                      mesh_into_frame(surface->mesh(), grid),
                                      sculpt_voxel_size);
                voxel_selection_source =
                    std::make_unique<dcc::SurfaceMesh>(surface->surface());
                // Relief is in the object's own space, so it carries
                // whatever happened to the voxels: this session's, else the
                // stored record's, else what the mesh was committed with.
                std::optional<dcc::SurfaceRelief> carried_relief;
                if (sculpt && !sculpt->relief().empty())
                    carried_relief = sculpt->relief();
                if (!carried_relief)
                    if (const auto found = voxel_records.find(
                            scene
                                .objects[static_cast<std::size_t>(
                                    sculpt_object)]
                                .name);
                        found != voxel_records.end() &&
                        !found->second.relief.empty()) {
                        try {
                            carried_relief = dcc::SurfaceRelief::decode(
                                found->second.relief);
                        } catch (const std::exception &) {
                            carried_relief.reset();
                        }
                    }
                if (!carried_relief)
                    if (const auto *committed = object_relief(sculpt_object))
                        carried_relief = *committed;
                sculpt = std::make_unique<dcc::SculptSession>(std::move(next));
                sculpt->set_frame(grid);
                sculpt->set_relief(carried_relief ? std::move(*carried_relief)
                                                  : dcc::SurfaceRelief{},
                                   relief_frame_for(sculpt_object));
                sculpt_relief_layer = 0;
                sculpt_relief_layer_revision = ~std::uint64_t{0};
                if (!carried.empty() && carried_voxel > 0.F)
                    sculpt->set_material(
                        stored ? std::move(carried)
                               : resample_paint(carried, carried_voxel,
                                                carried_model, carried_grid,
                                                sculpt->volume().voxel_size(),
                                                sculpt_source_model, grid));
                size_voxel_brush(sculpt->volume().voxel_size());
                const float selection_radius = sculpt_voxel_size * 4.F;
                // The mask is a copy, fixed for the session. With nothing
                // masked there is nothing to sample: the per-voxel nearest
                // vertex search cost tens of ms a dab for no effect.
                bool any_masked = false;
                for (std::uint32_t v = 0;
                     !any_masked && v < voxel_selection_source->vertex_count();
                     ++v)
                    any_masked = voxel_selection_source->mask(v) > 0.F;
                // Each voxel's mask, once looked up: a stroke's dabs overlap
                // and revisit the same cells, and the mask cannot change
                // while the session lasts. Keyed on the exact point, which
                // is a cell's own centre.
                struct PointKey {
                    std::size_t
                    operator()(const std::array<float, 3> &p) const noexcept {
                        std::size_t h = 1469598103934665603ULL;
                        for (const float f : p) {
                            h ^= std::bit_cast<std::uint32_t>(f);
                            h *= 1099511628211ULL;
                        }
                        return h;
                    }
                };
                auto known =
                    std::make_shared<std::unordered_map<std::array<float, 3>,
                                                        float, PointKey>>();
                if (any_masked)
                    sculpt->set_mask_sampler(
                        [this, selection_radius, known](dcc::Vec3 point) {
                            if (!voxel_selection_source)
                                return 0.F;
                            const std::array<float, 3> probe{point.x, point.y,
                                                             point.z};
                            if (const auto at = known->find(probe);
                                at != known->end())
                                return at->second;
                            const auto vertex =
                                voxel_selection_source->nearest_vertex(
                                    point, selection_radius);
                            const float mask =
                                vertex == dcc::SurfaceMesh::npos
                                    ? 0.F
                                    : voxel_selection_source->mask(vertex);
                            // Bounded: a long session starts over rather than
                            // growing without end.
                            if (known->size() > 4'000'000)
                                known->clear();
                            known->emplace(probe, mask);
                            return mask;
                        });
                delete_surface_gpu();
                surface.reset();
                surface_mode = false;
                sculpt_uploaded = kSculptNoUpload;
                sculpt_committed_revision =
                    kSculptNoUpload; // the volume changed: a commit is owed
                sculpt_brush.alpha = surface_brush.alpha;
                say(stored   ? "Voxel sculpt -- as you left it. D switches to "
                               "surface"
                    : joined ? "Voxel sculpt -- the joined volume. D switches "
                               "to surface"
                             : "Voxel sculpt -- the surface revoxelized. D "
                               "switches back");
            }
            sculpt_unsaved = true;
        } catch (const std::exception &error) {
            say(std::string("Cannot switch sculpt mode: ") + error.what());
        }
        return;
    }
    if (surface_mode && surface) {
        char buffer[128];
        if (ctrl && key == SDLK_z) {
            end_sculpt_stroke();
            const bool moved = shift ? surface->redo() : surface->undo();
            if (moved) {
                surface_uploaded = kSculptNoUpload;
                bind_sculpt_stencil();
                sculpt_unsaved = true;
            }
            say(moved ? (shift ? "Redid surface edit" : "Undid surface edit")
                      : (shift ? "Nothing to redo" : "Nothing to undo"));
        } else if (ctrl && key == SDLK_e) {
            end_sculpt_stroke();
            static_cast<void>(export_sculpt());
        } else if (surface_brush.mode == dcc::SurfaceBrushMode::pose &&
                   !ctrl && !shift &&
                   (key == SDLK_g || key == SDLK_r || key == SDLK_s)) {
            begin_pose_transform(key == SDLK_g   ? PoseXf::move
                                 : key == SDLK_r ? PoseXf::rotate
                                                 : PoseXf::scale);
        } else if (surface_brush.mode == dcc::SurfaceBrushMode::pose &&
                   !ctrl && (key == SDLK_t || (shift && key == SDLK_r))) {
            begin_pose_transform(key == SDLK_r ? PoseXf::bend
                                 : shift       ? PoseXf::warp
                                               : PoseXf::twist);
        } else if (shift && key == SDLK_s &&
                   surface_brush.mode == dcc::SurfaceBrushMode::pose) {
            end_sculpt_stroke();
            say(surface->smooth_pose() ? "Pose weights smoothed"
                                       : "Pose weights unchanged");
        } else if (shift && key == SDLK_s) {
            end_sculpt_stroke();
            say(surface->smooth_mask() ? "Mask smoothed" : "Mask unchanged");
        } else if (shift && key == SDLK_m) {
            end_sculpt_stroke();
            step_gesture_shape();
        } else if (shift && key == SDLK_c) {
            end_sculpt_stroke();
            step_auto_mask();
        } else if (key >= SDLK_1 && key <= SDLK_8) {
            set_surface_brush_mode(
                static_cast<dcc::SurfaceBrushMode>(key - SDLK_1));
            say(std::string("Surface brush: ") +
                dcc::kSurfaceBrushNames[static_cast<std::size_t>(
                    surface_brush.mode)] +
                "   (B for snake hook and mask)");
        } else if ((key == SDLK_COMMA || key == SDLK_PERIOD) && shift) {
            auto &detail = surface->detail();
            const float step = key == SDLK_COMMA
                                   ? 0.8F
                                   : 1.25F; // Shift+, finer, Shift+. coarser
            if (detail.mode == dcc::DetailMode::screen) {
                detail.pixels = std::clamp(detail.pixels * step, 2.F, 100.F);
                std::snprintf(buffer, sizeof buffer,
                              "Surface detail %.1f px on screen",
                              static_cast<double>(detail.pixels));
            } else if (detail.mode == dcc::DetailMode::constant) {
                const auto [low, high] = surface_radius_limits();
                detail.constant = std::clamp(detail.constant * step,
                                             low * 0.25F, high * 0.25F);
                std::snprintf(buffer, sizeof buffer,
                              "Surface detail %.3g (constant)",
                              static_cast<double>(detail.constant));
            } else {
                detail.relative =
                    std::clamp(detail.relative * step, 0.01F, 1.F);
                std::snprintf(buffer, sizeof buffer,
                              "Surface detail %.2f of the radius",
                              static_cast<double>(detail.relative));
            }
            say(buffer);
        } else if (key == SDLK_COMMA || key == SDLK_PERIOD) {
            const auto [low, high] = surface_radius_limits();
            surface_brush.radius = std::clamp(
                surface_brush.radius * (key == SDLK_COMMA ? 0.8F : 1.25F), low,
                high);
            // Remembered on screen, for the next session and object.
            if (const auto box = surface->surface().bounds()) {
                const float per_pixel = world_per_pixel_at(
                    scale(add(box->first, box->second), 0.5F));
                if (per_pixel > 0.F)
                    surface_brush_pixels = surface_brush.radius / per_pixel;
            }
            std::snprintf(buffer, sizeof buffer, "Surface radius %.3g",
                          static_cast<double>(surface_brush.radius));
            say(buffer);
        } else if (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) {
            surface_brush.strength =
                std::clamp(surface_brush.strength *
                               (key == SDLK_LEFTBRACKET ? 0.8F : 1.25F),
                           0.02F, 1.F);
            std::snprintf(buffer, sizeof buffer, "Surface strength %.2f",
                          static_cast<double>(surface_brush.strength));
            say(buffer);
        } else if (key == SDLK_SEMICOLON || key == SDLK_QUOTE) {
            surface_brush.spacing = std::clamp(
                surface_brush.spacing * (key == SDLK_SEMICOLON ? 0.8F : 1.25F),
                0.05F, dcc::kSculptMaxSpacing);
            std::snprintf(buffer, sizeof buffer, "Surface spacing %.2f",
                          static_cast<double>(surface_brush.spacing));
            say(buffer);
        } else if (key == SDLK_f && shift) {
            end_sculpt_stroke();
            step_mesh_filter();
        } else if (key == SDLK_f) {
            surface_brush.falloff = static_cast<dcc::SculptFalloff>(
                (static_cast<int>(surface_brush.falloff) + 1) % 3);
            constexpr const char *names[] = {"linear", "smoothstep",
                                             "constant"};
            say(std::string("Surface falloff ") +
                names[static_cast<std::size_t>(surface_brush.falloff)]);
        } else if (alt && !ctrl &&
                   (key == SDLK_x || key == SDLK_y || key == SDLK_z)) {
            // Alt+X/Y/Z mirrors the positive half over the negative one;
            // with Shift, the negative over the positive.
            end_sculpt_stroke();
            const int shown = key == SDLK_x ? 0 : key == SDLK_y ? 1 : 2;
            const std::string name(1, "XYZ"[shown]);
            const std::string from = (shift ? "-" : "+") + name;
            // Shown +Y is stored -Z, so that side flips.
            const int axis = stored_axis(shown);
            const bool positive = shown == 1 ? shift : !shift;
            try {
                if (surface->symmetrize(axis, positive,
                                        surface_brush.symmetry_frame)) {
                    bind_sculpt_stencil();
                    surface_uploaded = kSculptNoUpload;
                    sculpt_unsaved = true;
                    say("Symmetrized " + from + " onto the other side of " +
                        name + " (Ctrl+Z undoes)");
                } else {
                    say("Nothing to symmetrize on the " + from + " side");
                }
            } catch (const std::exception &error) {
                say(std::string("Symmetrize failed: ") + error.what());
            }
        } else if (key == SDLK_m && alt && !shift) {
            // What the hand sculpted, which the agent's strokes leave alone
            // (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4).
            end_sculpt_stroke();
            const auto marked = surface->surface().hand_count();
            if (ctrl) {
                if (surface->clear_hand()) {
                    surface_uploaded = kSculptNoUpload;
                    sculpt_unsaved = true;
                    say("Hand marks cleared on " + format_count(marked) +
                        " triangles (Ctrl+Z restores them)");
                } else {
                    say("Nothing is marked as sculpted by hand");
                }
            } else {
                show_hand_marks = !show_hand_marks;
                say(show_hand_marks
                        ? "Hand marks shown: " + format_count(marked) +
                              " triangles sculpted by hand, kept from the "
                              "agent   (Ctrl+Alt+M clears)"
                        : "Hand marks hidden");
            }
        } else if (key == SDLK_h || key == SDLK_k) {
            face_set_key(key, ctrl, shift, alt);
        } else if (key == SDLK_j && alt && !ctrl) {
            // Mud: Alt+J the amount, Alt+Shift+J the size of a lump.
            if (shift) {
                constexpr float sizes[]{0.25F, 0.5F, 1.F, 2.F};
                std::size_t next = 0;
                while (next < std::size(sizes) &&
                       sizes[next] <= surface_brush.noise_scale + 1e-3F)
                    ++next;
                surface_brush.noise_scale = sizes[next % std::size(sizes)];
                std::snprintf(buffer, sizeof buffer,
                              "Noise lumps %.2f of the radius",
                              static_cast<double>(surface_brush.noise_scale));
            } else {
                constexpr float amounts[]{0.F, 0.25F, 0.5F, 0.75F, 1.F};
                std::size_t next = 0;
                while (next < std::size(amounts) &&
                       amounts[next] <= surface_brush.noise + 1e-3F)
                    ++next;
                surface_brush.noise = amounts[next % std::size(amounts)];
                std::snprintf(
                    buffer, sizeof buffer,
                    surface_brush.noise > 0.F
                        ? "Brush noise %.0f%%  (Alt+Shift+J lump "
                          "size)"
                        : "Brush noise off",
                    static_cast<double>(surface_brush.noise * 100.F));
            }
            say(buffer);
        } else if (key == SDLK_j && !ctrl) {
            float &value =
                shift ? surface_brush.random_rotation : surface_brush.jitter;
            constexpr float steps[]{0.F, 0.25F, 0.5F, 1.F};
            std::size_t next = 0;
            while (next < std::size(steps) && steps[next] <= value + 1e-3F)
                ++next;
            value = steps[next % std::size(steps)];
            std::snprintf(buffer, sizeof buffer,
                          shift ? "Random alpha rotation %.0f%% of a turn"
                                : "Dab jitter %.0f%% of the radius",
                          static_cast<double>(value * 100.F));
            say(buffer);
        } else if (key == SDLK_o && !ctrl) {
            if (shift) {
                surface_brush.radial_axis = static_cast<std::uint8_t>(
                    (surface_brush.radial_axis + 1) % 3);
            } else {
                constexpr std::uint8_t counts[]{1, 2, 3, 4, 5, 6, 8, 12, 16};
                std::size_t next = 0;
                while (next < std::size(counts) &&
                       counts[next] <= surface_brush.radial_count)
                    ++next;
                surface_brush.radial_count = counts[next % std::size(counts)];
            }
            say("Radial symmetry " + radial_label() +
                "   (O count, Shift+O axis)");
        } else if (key == SDLK_x ||
                   ((key == SDLK_y || key == SDLK_z) && shift)) {
            // Shown Y is stored Z, shown Z stored Y.
            bool &axis = key == SDLK_x   ? surface_brush.symmetry_x
                         : key == SDLK_y ? surface_brush.symmetry_z
                                         : surface_brush.symmetry_y;
            axis = !axis;
            const auto axes = shown_mirrors(surface_brush.symmetry_x,
                                            surface_brush.symmetry_y,
                                            surface_brush.symmetry_z);
            say("Surface symmetry " +
                (axes.empty() ? std::string("off") : axes));
        } else if (key == SDLK_9) {
            constexpr float curves[]{0.5F, 1.F, 1.5F, 2.5F};
            std::size_t next = 0;
            while (next < std::size(curves) &&
                   curves[next] <= surface_brush.pressure_gamma + 1e-3F)
                ++next;
            surface_brush.pressure_gamma = curves[next % std::size(curves)];
            std::snprintf(buffer, sizeof buffer, "Pen pressure curve %.1f",
                          static_cast<double>(surface_brush.pressure_gamma));
            say(buffer);
        } else if (key == SDLK_0) {
            surface_brush.pressure_size = !surface_brush.pressure_size;
            say(surface_brush.pressure_size
                    ? "Pen pressure sizes the brush"
                    : "Pen pressure sets strength only");
        } else if (alt && key == SDLK_q) {
            // Detail flood fill at the edge the brush would leave now; screen
            // detail measures that at the view's depth, and with detail off
            // there is no size to fill to.
            end_sculpt_stroke();
            const float edge =
                surface->detail().edge_length(surface_brush.radius);
            if (!(edge > 0.F)) {
                say("Detail is off -- Q picks a detail mode to fill to");
            } else if (surface->surface().hidden_count() > 0) {
                say("Show everything first (Alt+H): flood fill would reshape "
                    "hidden parts unseen");
            } else {
                const auto before = surface->surface().triangle_count();
                if (surface->flood_fill_detail(edge)) {
                    surface_uploaded = kSculptNoUpload;
                    sculpt_unsaved = true;
                    say("Detail flood fill: " + std::to_string(before) +
                        " to " +
                        std::to_string(surface->surface().triangle_count()) +
                        " triangles (Ctrl+Z undoes)");
                } else {
                    say("The surface is already at this detail");
                }
            }
        } else if (shift && key == SDLK_q) {
            auto &refine = surface->detail().refine;
            refine = static_cast<dcc::RefineMode>(
                (static_cast<int>(refine) + 1) % 3);
            say(refine == dcc::RefineMode::split_and_collapse
                    ? "Surface refine: subdivide and collapse"
                : refine == dcc::RefineMode::split_only
                    ? "Surface refine: subdivide only"
                    : "Surface refine: collapse only");
        } else if (key == SDLK_q) {
            auto &detail = surface->detail();
            detail.mode = static_cast<dcc::DetailMode>(
                (static_cast<int>(detail.mode) + 1) % 4);
            if (detail.mode == dcc::DetailMode::constant)
                detail.constant = surface_brush.radius * detail.relative;
            say(detail.mode == dcc::DetailMode::relative
                    ? "Surface detail: relative to the brush"
                : detail.mode == dcc::DetailMode::constant
                    ? "Surface detail: constant"
                : detail.mode == dcc::DetailMode::screen
                    ? "Surface detail: on screen -- zoom in for finer"
                    : "Surface detail: off -- no dynamic topology");
        } else if (key == SDLK_w) {
            end_sculpt_stroke();
            if (surface_brush.mode == dcc::SurfaceBrushMode::pose) {
                const bool changed =
                    shift ? surface->clear_pose() : surface->invert_pose();
                say(shift ? (changed ? "Pose weights cleared"
                                     : "No pose weights to clear")
                          : "Pose weights inverted");
            } else {
                const bool changed =
                    shift ? surface->clear_mask() : surface->invert_mask();
                say(shift ? (changed ? "Mask cleared" : "No mask to clear")
                          : "Mask inverted");
            }
        } else if (key == SDLK_v) {
            toggle_sculpt_invert();
        } else if (key == SDLK_t) {
            // Stamp and tube are voxel tools: T goes there for them,
            // revoxelizing as D does.
            sculpt_key(SDLK_d, false, false);
            if (surface_mode) {
                say("Stamp and tube need voxels, and this could not convert");
            } else {
                sculpt_tool = SculptTool::stamp;
                say("Voxel sculpting, Stamp tool -- T cycles Brush, Stamp, "
                    "Tube; D returns to the surface");
            }
        }
        return;
    }
    if (ctrl && key == SDLK_z) {
        end_sculpt_stroke();
        const float before_voxel = sculpt->volume().voxel_size();
        const bool moved = shift ? sculpt->redo() : sculpt->undo();
        if (!moved && !shift && sculpt_opened_by_join) {
            // Back at the volume the join made, so the next step back is the
            // join itself. Nothing here is the user's yet, so leaving owes no
            // commit. The session goes too: kept, it would be stashed later as
            // the record of an object the undo has just put back.
            sculpt_opened_by_join = false;
            sculpt_on = false;
            sculpt_brush_menu = false;
            sculpt.reset();
            voxel_selection_source.reset();
            sculpt_uploaded = kSculptNoUpload;
            undo_user_edit(false);
            say("Undid the join; sculpt closed");
            return;
        }
        if (moved) {
            sculpt_unsaved = true;
            if (before_voxel != sculpt->volume().voxel_size()) {
                sculpt_brush_voxels = sculpt_brush.radius / before_voxel;
                sculpt_voxel_size = sculpt->volume().voxel_size();
                size_voxel_brush(sculpt_voxel_size);
                sculpt_uploaded = kSculptNoUpload;
            }
            remesh_armed_object = -2;
        }
        say(moved ? (shift ? "Redid sculpt stroke" : "Undid sculpt stroke")
                  : (shift ? "Nothing to redo" : "Nothing to undo"));
    } else if (ctrl && key == SDLK_e) {
        end_sculpt_stroke();
        static_cast<void>(export_sculpt());
    } else if (ctrl && !shift && key == SDLK_l) {
        // Scrap: what a botched stroke or a part-applied subtract stamp
        // leaves floating. Ctrl+L sweeps every small piece; Ctrl+Alt+L the
        // one under the pointer, whatever its size (never the main body).
        end_sculpt_stroke();
        dcc::SculptSession::PieceRemoval r;
        if (alt) {
            int mx{}, my{};
            formwright_sdl::mouse_state(&mx, &my);
            scale_mouse(mx, my, mx, my);
            dcc::Vec3 origin{}, direction{};
            pointer_ray(mx, my, origin, direction);
            const auto hit = sculpt->hit(origin, direction);
            if (!hit) {
                say("Point at the piece to remove, then Ctrl+Alt+L");
                return;
            }
            r = sculpt->remove_piece_near(*hit,
                                          2.F * sculpt->volume().voxel_size());
        } else {
            r = sculpt->remove_small_pieces(loose_piece_fraction);
        }
        if (r.removed > 0) {
            sculpt_unsaved = true;
            char text[160];
            std::snprintf(
                text, sizeof text,
                "Removed %zu loose piece%s of %zu (%.2f%% of the material) "
                "-- Ctrl+Z restores",
                r.removed, r.removed == 1 ? "" : "s", r.pieces,
                100.0 * static_cast<double>(r.cells) /
                    static_cast<double>(
                        std::max<std::size_t>(r.cells + r.kept, 1)));
            say(text);
        } else if (r.pieces <= 1) {
            say("The sculpt is one piece: nothing loose");
        } else if (alt) {
            say("That is the main piece; point at a loose one");
        } else {
            char text[160];
            std::snprintf(text, sizeof text,
                          "%zu pieces, none under %.0f%% of the largest -- "
                          "Ctrl+Alt+L removes the one under the pointer",
                          r.pieces,
                          static_cast<double>(loose_piece_fraction) * 100.0);
            say(text);
        }
    } else if (key >= SDLK_1 && key <= SDLK_8) {
        const auto choice = static_cast<std::size_t>(key - SDLK_1);
        if (sculpt_tool == SculptTool::stamp) {
            if (choice < dcc::kStampShapeCount) {
                stamp_shape = static_cast<dcc::StampShape>(choice);
                saved_stamp_index = -1;
                say(std::string("Stamp shape: ") + kStampShapeNames[choice]);
            }
        } else {
            set_voxel_brush_mode(static_cast<dcc::SculptBrushMode>(choice));
            say(std::string("Sculpt brush: ") + kSculptBrushNames[choice]);
        }
    } else if (key == SDLK_COMMA || key == SDLK_PERIOD) {
        const auto [radius_min, radius_max] = sculpt_radius_limits();
        sculpt_brush.radius = std::clamp(
            sculpt_brush.radius * (key == SDLK_COMMA ? 0.8F : 1.25F),
            radius_min, radius_max);
        if (radius_min > 0.F)
            sculpt_brush_voxels =
                sculpt_brush.radius * dcc::kSculptBrushMinVoxels / radius_min;
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "Sculpt radius %.3g  (%.3g-%.3g)",
                      static_cast<double>(sculpt_brush.radius),
                      static_cast<double>(radius_min),
                      static_cast<double>(radius_max));
        say(buffer);
    } else if (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) {
        sculpt_brush.strength = std::clamp(
            sculpt_brush.strength * (key == SDLK_LEFTBRACKET ? 0.8F : 1.25F),
            0.02F, 1.F);
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "Sculpt strength %.2f",
                      static_cast<double>(sculpt_brush.strength));
        say(buffer);
    } else if (key == SDLK_SEMICOLON || key == SDLK_QUOTE) {
        sculpt_brush.spacing = std::clamp(
            sculpt_brush.spacing * (key == SDLK_SEMICOLON ? 0.8F : 1.25F),
            0.05F, dcc::kSculptMaxSpacing);
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "Sculpt spacing %.2f",
                      static_cast<double>(sculpt_brush.spacing));
        say(buffer);
    } else if (key == SDLK_f) {
        const auto next = (static_cast<int>(sculpt_brush.falloff) + 1) % 3;
        sculpt_brush.falloff = static_cast<dcc::SculptFalloff>(next);
        constexpr const char *names[] = {"linear", "smoothstep", "constant"};
        say(std::string("Sculpt falloff ") + names[next]);
    } else if (key == SDLK_x || ((key == SDLK_y || key == SDLK_z) && shift)) {
        // The dab mirrors on all three axes and always has; only X was ever
        // reachable. Shift names the axis, and plain `x` stays what it was.
        // Shown Y is stored Z, shown Z stored Y.
        bool &axis = key == SDLK_x   ? sculpt_brush.symmetry_x
                     : key == SDLK_y ? sculpt_brush.symmetry_z
                                     : sculpt_brush.symmetry_y;
        axis = !axis;
        say("Sculpt symmetry " + symmetry_names(sculpt_brush));
    } else if (key == SDLK_9) {
        // Effect follows pressure^curve: 1 is linear, higher wants a firmer
        // press.
        constexpr float curves[]{0.5F, 1.F, 1.5F, 2.5F};
        std::size_t next = 0;
        while (next < std::size(curves) &&
               curves[next] <= sculpt_brush.pressure_gamma + 1e-3F)
            ++next;
        sculpt_brush.pressure_gamma = curves[next % std::size(curves)];
        char buffer[96];
        std::snprintf(
            buffer, sizeof buffer,
            "Pen pressure curve %.1f  (1 linear, higher needs a firmer press)",
            static_cast<double>(sculpt_brush.pressure_gamma));
        say(buffer);
    } else if (key == SDLK_v) {
        toggle_sculpt_invert();
    } else if (key == SDLK_m) {
        // Changing how a path is arrived at abandons the one being placed: its
        // controls were clicked for the old shape.
        cancel_stroke_path();
        sculpt_stroke_mode = static_cast<SculptStroke>(
            (static_cast<int>(sculpt_stroke_mode) + 1) % 3);
        say(std::string("Sculpt stroke: ") +
            kSculptStrokeNames[static_cast<std::size_t>(sculpt_stroke_mode)] +
            (sculpt_stroke_mode == SculptStroke::freehand ? " -- drag to draw"
             : sculpt_stroke_mode == SculptStroke::line
                 ? " -- press and drag, release lays it"
                 : " -- click each point, Enter lays it, Escape cancels"));
    } else if (key == SDLK_t) {
        end_sculpt_stroke();
        cancel_stroke_path();
        sculpt_tool = static_cast<SculptTool>(
            (static_cast<int>(sculpt_tool) + 1) % kSculptToolCount);
        if (sculpt_tool == SculptTool::paint)
            paint_channel = kChBase; // the picker edits the paint colour
        say(sculpt_tool == SculptTool::paint
                ? "Sculpt tool: paint -- colour, roughness and metallic soak "
                  "into the clay; carving reveals them"
            : sculpt_tool == SculptTool::stamp
                ? "Sculpt tool: stamp -- 1-5 shape, drag to size and turn, "
                  "Ctrl subtracts"
            : sculpt_tool == SculptTool::tube
                ? "Sculpt tool: tube -- drag to draw, Ctrl carves; 0 toggles "
                  "pressure thickness, with gradual taper; ghost leads clay"
            : sculpt_tool == SculptTool::grab
                ? "Sculpt tool: grab -- drag to pull the clay under the "
                  "brush, Ctrl pushes it away from you; its paint comes along"
                : "Sculpt tool: brush");
    } else if (key == SDLK_0) {
        sculpt_brush.pressure_size = !sculpt_brush.pressure_size;
        say(sculpt_brush.pressure_size ? "Pen pressure sizes the brush"
                                       : "Pen pressure sets strength only");
    }
}

void Viewport::bind_detail_maps() {
    glActiveTexture(texture_unit(kUnitDetailMaps));
    if (detail_maps_tex == 0) {
        glGenTextures(1, &detail_maps_tex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, detail_maps_tex);
        const auto n = static_cast<GLsizei>(dcc::kDetailMapSize);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_R8, n, n, dcc::kDetailPatterns,
                     0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (std::uint8_t p = 1; p <= dcc::kDetailPatterns; ++p)
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, p - 1, n, n, 1,
                            GL_RED, GL_UNSIGNED_BYTE,
                            dcc::detail_heights(p).data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER,
                        GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    } else {
        glBindTexture(GL_TEXTURE_2D_ARRAY, detail_maps_tex);
    }
    glActiveTexture(GL_TEXTURE0);
}

namespace {
// A buffer texture over `bo`, made on first use.
void relief_buffer(GLuint &bo, GLuint &tex,
                   std::span<const std::uint32_t> words,
                   std::size_t capacity_words) {
    static const std::uint32_t kNone = 0;
    if (bo == 0) {
        glGenBuffers(1, &bo);
        glGenTextures(1, &tex);
    }
    glBindBuffer(GL_TEXTURE_BUFFER, bo);
    const std::size_t size =
        std::max<std::size_t>({capacity_words, words.size(), std::size_t{1}});
    glBufferData(GL_TEXTURE_BUFFER,
                 static_cast<GLsizeiptr>(size * sizeof(std::uint32_t)),
                 nullptr, GL_DYNAMIC_DRAW);
    glBufferSubData(
        GL_TEXTURE_BUFFER, 0,
        static_cast<GLsizeiptr>((words.empty() ? 1 : words.size()) *
                                sizeof(std::uint32_t)),
        words.empty() ? &kNone : words.data());
    glBindTexture(GL_TEXTURE_BUFFER, tex);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32UI, bo);
    glBindTexture(GL_TEXTURE_BUFFER, 0);
    glBindBuffer(GL_TEXTURE_BUFFER, 0);
}
} // namespace

void Viewport::upload_relief_table(ReliefGpu &gpu,
                                   std::span<const std::uint32_t> table) {
    relief_buffer(gpu.table_bo, gpu.table_tex, table, 0);
}

void Viewport::upload_relief_tiles(ReliefGpu &gpu,
                                   std::span<const std::uint32_t> tiles) {
    relief_buffer(gpu.tile_bo, gpu.tile_tex, tiles, gpu.tile_words);
    gpu.tile_words = std::max<std::size_t>(gpu.tile_words, tiles.size());
}

void Viewport::sync_scene_relief_gpu() {
    std::vector<const dcc::SurfaceRelief *> layers;
    layers.reserve(scene.reliefs.size());
    for (const auto &relief : scene.reliefs)
        layers.push_back(relief.field.get());
    if (layers == relief_scene_uploaded && relief_scene_gpu.table_bo != 0)
        return;
    relief_scene_uploaded = layers;
    const auto pack = dcc::pack_reliefs(layers);
    upload_relief_table(relief_scene_gpu, pack.table);
    relief_scene_gpu.tile_words = 0;
    upload_relief_tiles(relief_scene_gpu, pack.tiles);
}

// The live sculpt's relief as layer 1 of its own pack. Changed cells are
// rewritten in place (their tile and, once painted, their paint block); new
// cells and new paint take the next words and a new cell rebuilds the
// (small) table; a replaced relief, or an outgrown buffer, uploads
// everything.
void Viewport::sync_live_relief_gpu() {
    if (!sculpt)
        return;
    const auto &relief = sculpt->relief();
    const bool fresh = relief_live_generation != sculpt->relief_generation() ||
                       relief_live_gpu.table_bo == 0;
    if (!fresh && relief_live_revision == sculpt->relief_revision())
        return;
    auto changed = sculpt->take_relief_changes();
    if (fresh) {
        relief_live_slots.clear();
        relief_live_words = 0;
        changed.clear();
        relief.each([&](dcc::VoxelCoord c, const dcc::ReliefPatch &) {
            changed.push_back(c);
        });
    }
    std::sort(changed.begin(), changed.end());
    changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
    bool added = fresh;
    for (const auto c : changed) {
        const auto *patch = relief.patch(c);
        if (patch == nullptr)
            continue;
        auto [slot, inserted] = relief_live_slots.try_emplace(c);
        if (inserted) {
            slot->second.tile = static_cast<std::uint32_t>(relief_live_words);
            relief_live_words += dcc::kReliefTileWords;
            added = true;
        }
        if (patch->painted() && slot->second.paint == dcc::kReliefNoTile) {
            slot->second.paint = static_cast<std::uint32_t>(relief_live_words);
            relief_live_words += dcc::kReliefPaintWords;
        }
    }
    // One cell's words: its tile, linked to its paint while it has any, and
    // the paint itself.
    const auto pack_cell = [&](const LiveReliefSlot &slot,
                               const dcc::ReliefPatch *patch,
                               std::uint32_t *tile, std::uint32_t *coat) {
        if (patch == nullptr) {
            // A patch undone away reads flat and unpainted.
            std::fill(tile, tile + dcc::kReliefTileWords, 0U);
            tile[dcc::kReliefSlopeWords] = dcc::kReliefNoTile;
            return;
        }
        auto words = dcc::relief_tile_words(*patch);
        if (patch->painted() && slot.paint != dcc::kReliefNoTile)
            words[dcc::kReliefSlopeWords] = slot.paint;
        std::copy(words.begin(), words.end(), tile);
        if (coat != nullptr && patch->painted()) {
            const auto block = dcc::relief_paint_words(*patch);
            std::copy(block.begin(), block.end(), coat);
        }
    };
    if (fresh || relief_live_words > relief_live_gpu.tile_words) {
        std::vector<std::uint32_t> tiles(relief_live_words, 0);
        for (const auto &[c, slot] : relief_live_slots)
            pack_cell(slot, relief.patch(c), tiles.data() + slot.tile,
                      slot.paint != dcc::kReliefNoTile
                          ? tiles.data() + slot.paint
                          : nullptr);
        // Room to grow without reallocating every stroke.
        relief_live_gpu.tile_words = std::max<std::size_t>(
            relief_live_words * 2, 64 * dcc::kReliefTileWords);
        upload_relief_tiles(relief_live_gpu, tiles);
    } else {
        // The changed cells' words packed in parallel, then sent as runs of
        // consecutive words: a stroke's new cells take consecutive words, so
        // a dab is a few uploads, not one per cell.
        struct Piece {
            std::uint32_t offset;
            std::uint32_t words;
            std::size_t from; // into `packed`
        };
        std::vector<std::pair<dcc::VoxelCoord, LiveReliefSlot>> cells;
        cells.reserve(changed.size());
        for (const auto c : changed)
            if (const auto found = relief_live_slots.find(c);
                found != relief_live_slots.end())
                cells.emplace_back(c, found->second);
        std::vector<std::size_t> at(cells.size() + 1, 0);
        for (std::size_t k = 0; k < cells.size(); ++k) {
            const auto *patch = relief.patch(cells[k].first);
            const bool coated = patch != nullptr && patch->painted() &&
                                cells[k].second.paint != dcc::kReliefNoTile;
            at[k + 1] = at[k] + dcc::kReliefTileWords +
                        (coated ? dcc::kReliefPaintWords : 0);
        }
        std::vector<std::uint32_t> packed(at.back(), 0);
        dcc::detail::parallel_for(
            cells.size(), 64, [&](std::size_t begin, std::size_t end) {
                for (std::size_t k = begin; k < end; ++k) {
                    const auto *patch = relief.patch(cells[k].first);
                    const bool coated =
                        at[k + 1] - at[k] > dcc::kReliefTileWords;
                    pack_cell(cells[k].second, patch, packed.data() + at[k],
                              coated ? packed.data() + at[k] +
                                           dcc::kReliefTileWords
                                     : nullptr);
                }
            });
        std::vector<Piece> pieces;
        pieces.reserve(cells.size() * 2);
        for (std::size_t k = 0; k < cells.size(); ++k) {
            pieces.push_back(
                {cells[k].second.tile,
                 static_cast<std::uint32_t>(dcc::kReliefTileWords), at[k]});
            if (at[k + 1] - at[k] > dcc::kReliefTileWords)
                pieces.push_back(
                    {cells[k].second.paint,
                     static_cast<std::uint32_t>(dcc::kReliefPaintWords),
                     at[k] + dcc::kReliefTileWords});
        }
        std::sort(pieces.begin(), pieces.end(),
                  [](const Piece &a, const Piece &b) {
                      return a.offset < b.offset;
                  });
        glBindBuffer(GL_TEXTURE_BUFFER, relief_live_gpu.tile_bo);
        std::vector<std::uint32_t> run;
        for (std::size_t p = 0; p < pieces.size();) {
            // Pieces that follow one another in the buffer go up together.
            run.assign(
                packed.begin() + static_cast<std::ptrdiff_t>(pieces[p].from),
                packed.begin() + static_cast<std::ptrdiff_t>(pieces[p].from +
                                                             pieces[p].words));
            std::size_t next = p + 1;
            std::uint32_t end = pieces[p].offset + pieces[p].words;
            while (next < pieces.size() && pieces[next].offset == end) {
                run.insert(run.end(),
                           packed.begin() +
                               static_cast<std::ptrdiff_t>(pieces[next].from),
                           packed.begin() +
                               static_cast<std::ptrdiff_t>(
                                   pieces[next].from + pieces[next].words));
                end += pieces[next].words;
                ++next;
            }
            glBufferSubData(
                GL_TEXTURE_BUFFER,
                static_cast<GLintptr>(pieces[p].offset *
                                      sizeof(std::uint32_t)),
                static_cast<GLsizeiptr>(run.size() * sizeof(std::uint32_t)),
                run.data());
            p = next;
        }
        glBindBuffer(GL_TEXTURE_BUFFER, 0);
    }
    if (added) {
        std::vector<std::pair<dcc::VoxelCoord, std::uint32_t>> entries;
        entries.reserve(relief_live_slots.size());
        for (const auto &[c, slot] : relief_live_slots)
            entries.emplace_back(c, slot.tile);
        std::uint32_t mask = 0;
        const auto table = dcc::relief_table_entries(entries, mask);
        std::vector<std::uint32_t> words{
            1, 5, mask, 0, std::bit_cast<std::uint32_t>(relief.cell())};
        words.insert(words.end(), table.begin(), table.end());
        upload_relief_table(relief_live_gpu, words);
    }
    relief_live_generation = sculpt->relief_generation();
    relief_live_revision = sculpt->relief_revision();
}

void Viewport::bind_relief(const ReliefGpu &gpu) {
    glActiveTexture(texture_unit(kUnitReliefTable));
    glBindTexture(GL_TEXTURE_BUFFER, gpu.table_tex);
    glActiveTexture(texture_unit(kUnitReliefTiles));
    glBindTexture(GL_TEXTURE_BUFFER, gpu.tile_tex);
    glActiveTexture(GL_TEXTURE0);
}

void Viewport::sync_vertex_paint_gpu() {
    dcc::fit_vertex_materials(scene);
    if (vertex_paint_uploaded == geometry_revision)
        return;
    vertex_paint_uploaded = geometry_revision;
    scene_vertex_paint = dcc::has_vertex_materials(scene);
    glBindVertexArray(vao);
    if (!scene_vertex_paint) {
        for (GLuint a = 4; a <= 8; ++a)
            glDisableVertexAttribArray(a);
        return;
    }
    if (vertex_paint_bo == 0)
        glGenBuffers(1, &vertex_paint_bo);
    glBindBuffer(GL_ARRAY_BUFFER, vertex_paint_bo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(scene.vertex_materials.size() *
                                         sizeof(dcc::PreviewVertexMaterial)),
                 scene.vertex_materials.data(), GL_STATIC_DRAW);
    constexpr GLsizei kStride = sizeof(dcc::PreviewVertexMaterial);
    for (GLuint a = 4; a <= 8; ++a) {
        glVertexAttribPointer(a, 4, GL_UNSIGNED_BYTE, GL_TRUE, kStride,
                              reinterpret_cast<void *>(
                                  static_cast<std::uintptr_t>((a - 4) * 4)));
        glEnableVertexAttribArray(a);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
}

void Viewport::upload_preview_geometry() {
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(scene.vertices.size() *
                                         sizeof(dcc::PreviewVertex)),
                 scene.vertices.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(scene.indices.size() * sizeof(std::uint32_t)),
        scene.indices.data(), GL_STATIC_DRAW);
    draw_owner.assign(scene.draws.size(), -1);
    for (std::size_t oi = 0; oi < scene.objects.size(); ++oi) {
        const auto &node = scene.objects[oi];
        for (std::uint32_t d = 0; d < node.draw_count; ++d) {
            const auto di = static_cast<std::size_t>(node.first_draw) + d;
            if (di < draw_owner.size())
                draw_owner[di] = static_cast<int>(oi);
        }
    }
    object_frames = compute_object_frames(scene);
    rebuild_channels();
    ++geometry_revision;
    models_dirty = true;
}

void Viewport::note_scene_edit() {
    ++outliner_revision;
    undo_kinds.push_back(UndoKind::scene);
    redo_kinds.clear();
    geometry_redo.clear();
    split_redo.clear();
}

bool Viewport::step_object_draw(bool redo) {
    auto &from = redo ? geometry_redo : geometry_undo;
    auto &to = redo ? geometry_undo : geometry_redo;
    if (from.empty())
        return false;
    const auto binding = from.back();
    if (binding.object < 0 ||
        binding.object >= static_cast<int>(scene.objects.size()))
        return false;
    if (binding.first_draw > scene.draws.size() ||
        binding.draw_count > scene.draws.size() - binding.first_draw)
        return false;
    from.pop_back();
    auto &node = scene.objects[static_cast<std::size_t>(binding.object)];
    to.push_back(
        DrawBinding{binding.object, node.first_draw, node.draw_count});
    node.first_draw = binding.first_draw;
    node.draw_count = binding.draw_count;
    upload_preview_geometry();
    return true;
}

void Viewport::remesh_selected_object() {
    if (cursor < 0 || cursor >= object_count() ||
        object_deleted[static_cast<std::size_t>(cursor)] != 0) {
        say("Select a mesh before remeshing");
        return;
    }
    const auto index = static_cast<std::size_t>(cursor);
    const auto &node = scene.objects[index];
    if (node.kind != dcc::PreviewNodeKind::object ||
        node.type != dcc::PreviewObjectType::mesh || node.draw_count == 0 ||
        node.first_draw >= scene.draws.size()) {
        say("Remesh needs a mesh object");
        return;
    }
    if (index >= object_frames.size() || !object_frames[index].has_bounds) {
        say("Remesh needs a nonempty mesh");
        return;
    }
    const auto extent = sub(object_frames[index].hi, object_frames[index].lo);
    const float dimensions[3]{extent.x, extent.y, extent.z};
    const auto cost = dcc::estimate_remesh(dimensions, remesh_voxel);
    if (!cost.valid) {
        say("Invalid remesh size or bounds");
        return;
    }
    show_remesh_guide = true;
    const bool armed = remesh_armed_voxel == remesh_voxel &&
                       remesh_armed_revision == geometry_revision &&
                       remesh_armed_object == cursor;
    const auto advice = remesh_advice_for(extent);
    if (dcc::remesh_needs_confirm(advice) && !armed) {
        remesh_armed_voxel = remesh_voxel;
        remesh_armed_revision = geometry_revision;
        remesh_armed_object = cursor;
        say(std::string(dcc::remesh_advice_text(advice)) + " -- " +
            format_count(cost.longest_axis_cells) +
            " cells across. Voxel Remesh or Ctrl+Alt+R again to proceed");
        return;
    }
    remesh_armed_voxel = 0.F;
    remesh_armed_object = -2;
    const auto old_first = node.first_draw;
    const auto old_count = node.draw_count;
    const auto name = node.name;
    const auto source_draw = scene.draws[old_first];
    try {
        dcc::Mesh source{dcc::MeshId{1}, name};
        std::map<std::uint32_t, std::uint32_t> remap;
        const auto first_draw = static_cast<std::size_t>(old_first);
        const auto last_draw =
            std::min(first_draw + old_count, scene.draws.size());
        for (std::size_t di = first_draw; di < last_draw; ++di) {
            const auto &draw = scene.draws[di];
            const auto first = static_cast<std::size_t>(draw.first_index);
            const auto last =
                std::min(first + draw.index_count, scene.indices.size());
            for (std::size_t ii = first; ii < last; ++ii) {
                const auto source_index = scene.indices[ii];
                if (source_index >= scene.vertices.size())
                    continue;
                const auto mapped =
                    static_cast<std::uint32_t>(source.vertices.size());
                const auto [slot, inserted] =
                    remap.emplace(source_index, mapped);
                if (inserted) {
                    const auto &vertex = scene.vertices[source_index];
                    source.vertices.push_back(
                        {vertex.position, vertex.normal});
                }
                source.indices.push_back(slot->second);
            }
        }
        if (source.indices.empty()) {
            say("Remesh needs a nonempty mesh");
            return;
        }
        const auto old_tris = source.indices.size() / 3;
        auto volume = dcc::SparseVoxelVolume::voxelize(source, remesh_voxel);
        auto remeshed = volume.remesh(source.id, source.name);
        if (remeshed.vertices.empty() || remeshed.indices.empty()) {
            say("Remesh produced no surface");
            return;
        }
        const auto voff = static_cast<std::uint32_t>(scene.vertices.size());
        const auto ioff = static_cast<std::uint32_t>(scene.indices.size());
        scene.vertices.reserve(scene.vertices.size() +
                               remeshed.vertices.size());
        for (const auto &vertex : remeshed.vertices) {
            auto normal = vertex.normal;
            const float length2 = normal.x * normal.x + normal.y * normal.y +
                                  normal.z * normal.z;
            if (length2 > 1.0e-12F)
                normal = normalize(normal);
            scene.vertices.push_back({vertex.position, normal, 0.F, 0.F});
        }
        scene.indices.reserve(scene.indices.size() + remeshed.indices.size());
        for (const auto vertex_index : remeshed.indices)
            scene.indices.push_back(voff + vertex_index);
        scene.draws.push_back(
            {ioff, static_cast<std::uint32_t>(remeshed.indices.size()),
             source_draw.base_color, source_draw.roughness,
             source_draw.metallic, source_draw.textures});
        auto &written = scene.objects[index];
        written.first_draw =
            static_cast<std::uint32_t>(scene.draws.size() - 1);
        written.draw_count = 1;
        geometry_undo.push_back(DrawBinding{cursor, old_first, old_count});
        geometry_redo.clear();
        split_redo.clear();
        undo_kinds.push_back(UndoKind::geometry);
        redo_kinds.clear();
        upload_preview_geometry();
        say("Remeshed " + name + ": " + std::to_string(old_tris) + " to " +
            std::to_string(remeshed.indices.size() / 3) +
            " triangles (Ctrl+Z undoes)");
    } catch (const std::exception &error) {
        say(std::string("Remesh failed: ") + error.what());
    }
}

} // namespace formwright_viewport
