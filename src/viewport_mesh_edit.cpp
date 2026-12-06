// Mesh component edit: gather one object's triangles, select them, and
// split the selection into a new object.
#include "dcc/detail/weld.hpp"
#include "dcc/uv_overlay_style.hpp"
#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>
#include <string>
#include <unordered_map>

namespace formwright_viewport {
namespace {

const char *mode_name(dcc::SelectMode mode) {
    if (mode == dcc::SelectMode::vertex)
        return "vertices";
    if (mode == dcc::SelectMode::edge)
        return "edges";
    return "faces";
}

} // namespace

void Viewport::leave_mesh_edit() {
    mesh_edit = false;
    plane_cut = false;
    mesh_select_down = false;
}

void Viewport::sync_mesh_edit_history() {
    if (!mesh_edit)
        return;
    const auto mode = mesh_selection.mode;
    const float radius = mesh_select_radius;
    const bool gone =
        mesh_edit_object < 0 || mesh_edit_object >= object_count() ||
        (static_cast<std::size_t>(mesh_edit_object) < object_deleted.size() &&
         object_deleted[static_cast<std::size_t>(mesh_edit_object)] != 0);
    if (gone || !load_edited_mesh()) {
        leave_mesh_edit();
        return;
    }
    mesh_selection = dcc::make_selection(mesh_edit_data, mode);
    mesh_select_radius = radius;
}

void Viewport::toggle_mesh_edit() {
    if (sculpt_on || paint.painting()) {
        say("Leave sculpt or paint before editing a mesh");
        return;
    }
    if (mesh_edit) {
        leave_mesh_edit();
        say("Mesh edit off");
        return;
    }
    if (cursor < 0 || cursor >= object_count() ||
        scene.objects[static_cast<std::size_t>(cursor)].type !=
            dcc::PreviewObjectType::mesh) {
        say("Select a mesh before editing it");
        return;
    }
    if (edit_mode)
        set_edit_mode(false);
    mesh_edit_object = cursor;
    if (!load_edited_mesh()) {
        say("That mesh has no triangles");
        return;
    }
    mesh_edit = true;
    say(std::string("Mesh edit, ") + mode_name(mesh_selection.mode) +
        "   drag paints   P splits");
}

bool Viewport::load_edited_mesh() {
    if (mesh_edit_object < 0 || mesh_edit_object >= object_count())
        return false;
    const auto index = static_cast<std::size_t>(mesh_edit_object);
    const auto &node = scene.objects[index];
    if (node.draw_count == 0 || node.first_draw >= scene.draws.size())
        return false;
    dcc::EditableMesh mesh;
    mesh_edit_draws.clear();
    std::map<std::uint32_t, std::uint32_t> remap;
    const auto first = static_cast<std::size_t>(node.first_draw);
    const auto last = std::min(first + node.draw_count, scene.draws.size());
    for (std::size_t draw_index = first; draw_index < last; ++draw_index) {
        const auto &draw = scene.draws[draw_index];
        mesh_edit_draws.push_back(draw);
        const auto begin = static_cast<std::size_t>(draw.first_index);
        const auto end =
            std::min(begin + draw.index_count, scene.indices.size());
        for (std::size_t index_index = begin; index_index < end;
             ++index_index) {
            const auto source = scene.indices[index_index];
            if (source >= scene.vertices.size())
                continue;
            const auto mapped =
                static_cast<std::uint32_t>(mesh.vertices.size());
            const auto [slot, inserted] = remap.emplace(source, mapped);
            if (inserted)
                mesh.vertices.push_back(scene.vertices[source]);
            mesh.indices.push_back(slot->second);
            if ((index_index - begin) % 3 == 2) {
                mesh.face_draw.push_back(
                    static_cast<std::uint32_t>(draw_index - first));
                mesh.face_source.push_back(
                    static_cast<std::uint32_t>((index_index - begin) / 3));
            }
        }
    }
    if (mesh.indices.size() < 3 || mesh.indices.size() % 3 != 0)
        return false;
    dcc::Vec3 low = mesh.vertices.front().position;
    dcc::Vec3 high = low;
    for (const auto &vertex : mesh.vertices) {
        low.x = std::min(low.x, vertex.position.x);
        low.y = std::min(low.y, vertex.position.y);
        low.z = std::min(low.z, vertex.position.z);
        high.x = std::max(high.x, vertex.position.x);
        high.y = std::max(high.y, vertex.position.y);
        high.z = std::max(high.z, vertex.position.z);
    }
    const float span =
        std::max({high.x - low.x, high.y - low.y, high.z - low.z});
    mesh_select_radius = std::max(span * 0.08F, 0.02F);
    mesh_edit_data = std::move(mesh);
    mesh_selection =
        dcc::make_selection(mesh_edit_data, dcc::SelectMode::face);
    return true;
}

bool Viewport::edited_mesh_ray(int x, int y, dcc::Vec3 &origin,
                               dcc::Vec3 &direction) {
    if (mesh_edit_object < 0 ||
        static_cast<std::size_t>(mesh_edit_object) >= object_model.size())
        return false;
    pointer_ray(x, y, origin, direction);
    const auto inverse = inverse_affine(
        object_model[static_cast<std::size_t>(mesh_edit_object)]);
    const dcc::Vec3 local_origin = mat4_point(inverse, origin);
    const dcc::Vec3 local_end = mat4_point(inverse, add(origin, direction));
    origin = local_origin;
    direction = sub(local_end, local_origin);
    return dot(direction, direction) > 1.0e-12F;
}

float Viewport::edited_brush_radius(dcc::Vec3 world_point) {
    if (mesh_edit_object < 0 ||
        static_cast<std::size_t>(mesh_edit_object) >= object_model.size())
        return mesh_select_radius;
    const auto inverse = inverse_affine(
        object_model[static_cast<std::size_t>(mesh_edit_object)]);
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const dcc::Vec3 local_center = mat4_point(inverse, world_point);
    const dcc::Vec3 local_edge = mat4_point(
        inverse, add(world_point, scale(right, mesh_select_radius)));
    const auto delta = sub(local_edge, local_center);
    return std::sqrt(dot(delta, delta));
}

void Viewport::paint_edited_mesh(int x, int y, bool subtract) {
    dcc::Vec3 origin{}, direction{};
    if (!edited_mesh_ray(x, y, origin, direction))
        return;
    const auto hit = dcc::pick_mesh_face(mesh_edit_data, origin, direction);
    if (!hit)
        return;
    const float radius = edited_brush_radius(mat4_point(
        object_model[static_cast<std::size_t>(mesh_edit_object)], hit->point));
    dcc::paint_select(mesh_edit_data, mesh_selection, hit->point, radius,
                      subtract);
}

void Viewport::click_edited_mesh(int x, int y, bool add, bool subtract) {
    dcc::Vec3 origin{}, direction{};
    if (!edited_mesh_ray(x, y, origin, direction))
        return;
    const auto hit = dcc::pick_mesh_face(mesh_edit_data, origin, direction);
    if (!hit) {
        if (!add && !subtract)
            dcc::select_all(mesh_selection, false);
        return;
    }
    const auto op = subtract ? dcc::SelectOp::subtract
                    : add    ? dcc::SelectOp::add
                             : dcc::SelectOp::replace;
    dcc::select_hit(mesh_edit_data, mesh_selection, *hit, op);
}

void Viewport::mesh_edit_press(int x, int y, bool shift, bool ctrl) {
    mesh_select_down = true;
    mesh_select_moved = false;
    mesh_select_add = shift;
    mesh_select_subtract = ctrl;
    mesh_select_x = x;
    mesh_select_y = y;
    if (plane_cut)
        plane_cut_ready = false;
}

void Viewport::mesh_edit_drag(int x, int y) {
    if (!mesh_edit || !mesh_select_down)
        return;
    if (plane_cut) {
        update_plane_cut(x, y);
        return;
    }
    const float moved = std::hypot(static_cast<float>(x - mesh_select_x),
                                   static_cast<float>(y - mesh_select_y));
    if (moved < 4.F)
        return;
    if (!mesh_select_moved && !mesh_select_add && !mesh_select_subtract)
        dcc::select_all(mesh_selection, false);
    mesh_select_moved = true;
    paint_edited_mesh(x, y, mesh_select_subtract);
}

void Viewport::mesh_edit_release(int x, int y) {
    if (!mesh_select_down)
        return;
    mesh_select_down = false;
    if (plane_cut) {
        update_plane_cut(x, y);
        return;
    }
    if (!mesh_select_moved)
        click_edited_mesh(x, y, mesh_select_add, mesh_select_subtract);
}

bool Viewport::mesh_edit_key(SDL_Keycode key, bool ctrl, bool shift,
                             bool alt) {
    if (plane_cut) {
        if (ctrl || alt)
            return true;
        if (key == SDLK_ESCAPE) {
            plane_cut = false;
            mesh_select_down = false;
            say("Planar cut cancelled");
        } else if (key == SDLK_c) {
            plane_cut_cap = !plane_cut_cap;
            say(plane_cut_cap ? "Cut caps on" : "Cut caps off");
        } else if (key == SDLK_x || key == SDLK_y || key == SDLK_z) {
            const int axis = key == SDLK_x ? 0 : key == SDLK_y ? 1 : 2;
            plane_cut_axis = plane_cut_axis == axis ? -1 : axis;
            if (plane_cut_ready)
                update_plane_cut(plane_cut_end_x, plane_cut_end_y);
            say(plane_cut_axis < 0 ? "View-aligned cutting plane"
                                   : "Cut normal constrained to global axis");
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            if (!plane_cut_ready) {
                say("Drag a cut line across the mesh first");
                return true;
            }
            std::string error;
            std::optional<dcc::SplitMeshes> split;
            run_blocking(
                "Planar Cut",
                [&](LoadState &state) {
                    const dcc::PlaneCutControl control{
                        &state.cancel, [&](const char *stage, float fraction) {
                            state.set_stage(stage, fraction, fraction);
                        }};
                    split = dcc::split_by_plane(
                        mesh_edit_data, plane_cut_point, plane_cut_normal,
                        plane_cut_cap, &error, &control);
                },
                true);
            if (!split) {
                say(error);
                return true;
            }
            plane_cut = false;
            mesh_select_down = false;
            commit_mesh_split(*split);
        }
        return true;
    }
    if (key == SDLK_k && !ctrl && !alt && !shift) {
        begin_plane_cut();
        return true;
    }
    if (key == SDLK_1 || key == SDLK_2 || key == SDLK_3) {
        const auto mode = key == SDLK_1   ? dcc::SelectMode::vertex
                          : key == SDLK_2 ? dcc::SelectMode::edge
                                          : dcc::SelectMode::face;
        mesh_selection = dcc::make_selection(mesh_edit_data, mode);
        say(std::string("Select ") + mode_name(mode));
        return true;
    }
    if (key == SDLK_a && alt && !ctrl) {
        dcc::select_all(mesh_selection, false);
        say("Selection cleared");
        return true;
    }
    if (key == SDLK_a && !ctrl && !shift) {
        dcc::select_all(mesh_selection, true);
        say("Selected all");
        return true;
    }
    if (key == SDLK_i && ctrl && !shift && !alt) {
        dcc::invert_selection(mesh_selection);
        say("Selection inverted");
        return true;
    }
    if (key == SDLK_l && !ctrl && !alt) {
        int raw_x = 0, raw_y = 0, mx = 0, my = 0;
        formwright_sdl::mouse_state(&raw_x, &raw_y);
        scale_mouse(raw_x, raw_y, mx, my);
        dcc::Vec3 origin{}, direction{};
        if (!edited_mesh_ray(mx, my, origin, direction))
            return true;
        const auto hit =
            dcc::pick_mesh_face(mesh_edit_data, origin, direction);
        if (!hit) {
            say("Point at the mesh to select linked");
            return true;
        }
        dcc::select_linked(mesh_edit_data, mesh_selection, hit->face,
                           dcc::SelectOp::replace);
        say("Selected linked");
        return true;
    }
    if ((key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) && !ctrl) {
        const float factor = key == SDLK_LEFTBRACKET ? 0.8F : 1.25F;
        mesh_select_radius =
            std::clamp(mesh_select_radius * factor, 0.001F, 100.F);
        char radius[48];
        std::snprintf(radius, sizeof radius, "Select radius %.3g",
                      static_cast<double>(mesh_select_radius));
        say(radius);
        return true;
    }
    if (key == SDLK_p && !ctrl && !alt) {
        separate_edited_mesh();
        return true;
    }
    return false;
}

void Viewport::install_edited_mesh(int object, const dcc::EditableMesh &mesh,
                                   bool record_undo) {
    if (object < 0 || object >= object_count() || mesh.indices.empty())
        return;
    const auto index = static_cast<std::size_t>(object);
    auto &node = scene.objects[index];
    const auto old_first = node.first_draw;
    const auto old_count = node.draw_count;
    const auto vertex_base = static_cast<std::uint32_t>(scene.vertices.size());
    scene.vertices.insert(scene.vertices.end(), mesh.vertices.begin(),
                          mesh.vertices.end());
    const auto new_first = static_cast<std::uint32_t>(scene.draws.size());
    const auto slots = std::max(std::size_t{1}, mesh_edit_draws.size());
    for (std::size_t slot = 0; slot < slots; ++slot) {
        auto draw = slot < mesh_edit_draws.size() ? mesh_edit_draws[slot]
                                                  : dcc::PreviewDraw{};
        const auto sets = draw.face_sets;
        const auto hidden = draw.hidden;
        const auto hand = draw.hand;
        draw.face_sets.clear();
        draw.hidden.clear();
        draw.hand.clear();
        draw.quad_second.clear();
        draw.first_index = static_cast<std::uint32_t>(scene.indices.size());
        for (std::size_t face = 0; face < mesh.face_count(); ++face) {
            const auto material =
                face < mesh.face_draw.size() ? mesh.face_draw[face] : 0;
            if (material != slot)
                continue;
            for (std::size_t corner = 0; corner < 3; ++corner)
                scene.indices.push_back(vertex_base +
                                        mesh.indices[3 * face + corner]);
            const auto source =
                face < mesh.face_source.size() ? mesh.face_source[face] : face;
            if (!sets.empty())
                draw.face_sets.push_back(source < sets.size() ? sets[source]
                                                              : 0);
            if (!hidden.empty())
                draw.hidden.push_back(source < hidden.size() ? hidden[source]
                                                             : 0);
            if (!hand.empty())
                draw.hand.push_back(source < hand.size() ? hand[source] : 0);
        }
        draw.index_count = static_cast<std::uint32_t>(scene.indices.size()) -
                           draw.first_index;
        if (draw.index_count > 0)
            scene.draws.push_back(std::move(draw));
    }
    if (record_undo && old_count > 0) {
        geometry_undo.push_back(DrawBinding{object, old_first, old_count});
        geometry_redo.clear();
        split_redo.clear();
        undo_kinds.push_back(UndoKind::geometry);
        redo_kinds.clear();
    }
    node.first_draw = new_first;
    node.draw_count =
        static_cast<std::uint32_t>(scene.draws.size()) - new_first;
    upload_preview_geometry();
}

void Viewport::separate_edited_mesh() {
    const auto split = dcc::split_selected(mesh_edit_data, mesh_selection);
    if (!split) {
        say("Select part of the mesh, not all or none");
        return;
    }
    commit_mesh_split(*split);
}

namespace {
// The mesh's connected parts as face lists, largest first. Faces join
// through welded positions, not indices: an imported mesh splits its
// vertices at UV seams and hard edges, and those are not separate parts.
std::vector<std::vector<std::uint32_t>>
loose_parts(const dcc::EditableMesh &mesh) {
    std::vector<dcc::Vec3> points;
    points.reserve(mesh.vertices.size());
    for (const auto &v : mesh.vertices)
        points.push_back(v.position);
    dcc::Vec3 low = points.front(), high = low;
    for (const auto &p : points) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y),
               std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y),
                std::max(high.z, p.z)};
    }
    const float span =
        std::max({high.x - low.x, high.y - low.y, high.z - low.z, 1e-6F});
    const auto weld = dcc::detail::weld_points(points, span * 1e-6F);
    const auto faces = mesh.face_count();
    std::vector<std::uint32_t> parent(faces);
    std::iota(parent.begin(), parent.end(), 0U);
    const auto root = [&](std::uint32_t i) {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    };
    std::unordered_map<std::uint32_t, std::uint32_t> first_face;
    for (std::uint32_t f = 0; f < faces; ++f)
        for (std::uint32_t k = 0; k < 3; ++k) {
            const auto [it, inserted] =
                first_face.try_emplace(weld[mesh.indices[f * 3 + k]], f);
            if (!inserted) {
                const auto a = root(f), b = root(it->second);
                if (a != b)
                    parent[std::max(a, b)] = std::min(a, b);
            }
        }
    std::unordered_map<std::uint32_t, std::size_t> part_of;
    std::vector<std::vector<std::uint32_t>> parts;
    for (std::uint32_t f = 0; f < faces; ++f) {
        const auto [it, inserted] = part_of.try_emplace(root(f), parts.size());
        if (inserted)
            parts.emplace_back();
        parts[it->second].push_back(f);
    }
    std::stable_sort(
        parts.begin(), parts.end(),
        [](const auto &a, const auto &b) { return a.size() > b.size(); });
    return parts;
}
} // namespace

void Viewport::separate_loose_parts() {
    if (cursor < 0 || cursor >= object_count() ||
        scene.objects[static_cast<std::size_t>(cursor)].type !=
            dcc::PreviewObjectType::mesh) {
        say("Select a mesh to separate");
        return;
    }
    if (sculpt_on || paint.painting() || retopo.on) {
        say("Leave Sculpt, Paint or Retopo first");
        return;
    }
    const bool was_editing = mesh_edit;
    const int source = cursor;
    mesh_edit_object = source;
    if (!load_edited_mesh()) {
        say("This object has no mesh to separate");
        return;
    }
    const auto source_name =
        scene.objects[static_cast<std::size_t>(source)].name;
    auto parts = loose_parts(mesh_edit_data);
    if (parts.size() <= 1) {
        mesh_edit = was_editing;
        say(source_name + " is one part: nothing to separate");
        return;
    }
    // Hundreds of parts are scrap, not parts: each split re-uploads the
    // scene, so say so rather than hang.
    constexpr std::size_t kMostParts = 256;
    if (parts.size() > kMostParts) {
        mesh_edit = was_editing;
        say(source_name + " has " + std::to_string(parts.size()) +
            " parts -- too many to make objects of; remove scrap first "
            "(Voxel Sculpt Ctrl+L)");
        return;
    }
    const auto total = parts.size();
    std::size_t made = 0;
    // The smallest goes first: each split takes one part out and the
    // largest stays with the original object and its name.
    begin_undo_group();
    while (parts.size() > 1 && made < kMostParts) {
        mesh_selection =
            dcc::make_selection(mesh_edit_data, dcc::SelectMode::face);
        for (const auto f : parts.back())
            mesh_selection.face[f] = 1;
        const auto split = dcc::split_selected(mesh_edit_data, mesh_selection);
        if (!split)
            break;
        commit_mesh_split(*split);
        ++made;
        mesh_edit_object = source;
        if (!load_edited_mesh())
            break;
        parts = loose_parts(mesh_edit_data);
    }
    end_undo_group();
    mesh_edit = was_editing;
    if (was_editing) {
        mesh_edit_object = source;
        static_cast<void>(load_edited_mesh());
    }
    cursor = source;
    say("Separated " + source_name + " into " + std::to_string(made + 1) +
        " objects (" + std::to_string(total) +
        " loose parts) -- Ctrl+Z joins them back");
}

void Viewport::commit_mesh_split(const dcc::SplitMeshes &split) {
    const int source = mesh_edit_object;
    if (source < 0 || source >= object_count())
        return;
    const auto source_index = static_cast<std::size_t>(source);
    const auto source_name = scene.objects[source_index].name;
    const auto source_xform = object_xform[source_index];
    auto new_object = scene.objects[source_index];
    const auto old_first = scene.objects[source_index].first_draw;
    const auto old_count = scene.objects[source_index].draw_count;
    const auto mode = mesh_selection.mode;
    // Mesh pivots come from bounds. Preserve the original local matrix as
    // each half acquires a different pivot, including under scaled parents.
    const auto original =
        local_matrix(source_xform, object_frames[source_index].center);
    const auto pose_for = [&](const dcc::EditableMesh &mesh, bool children) {
        auto low = mesh.vertices[mesh.indices.front()].position, high = low;
        const auto include = [&](dcc::Vec3 p) {
            low = {std::min(low.x, p.x), std::min(low.y, p.y),
                   std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y),
                    std::max(high.z, p.z)};
        };
        for (auto index : mesh.indices)
            include(mesh.vertices[index].position);
        if (children)
            for (std::size_t i = 0; i < scene.objects.size(); ++i)
                if (scene.objects[i].parent == source &&
                    object_frames[i].has_bounds) {
                    include(object_frames[i].lo);
                    include(object_frames[i].hi);
                }
        auto pose = source_xform;
        const auto local = local_matrix(pose, scale(add(low, high), 0.5F));
        pose.translation =
            add(pose.translation,
                {original.m[12] - local.m[12], original.m[13] - local.m[13],
                 original.m[14] - local.m[14]});
        return pose;
    };
    const auto kept_pose = pose_for(split.kept, true);
    const auto moved_pose = pose_for(split.moved, false);
    begin_undo_group();
    if (kept_pose != source_xform) {
        const auto id = bridge.id_at(source_index);
        dcc::Transaction change;
        change.commands.emplace_back(dcc::SetObjectTransform{id, kept_pose});
        if (!id || !bridge.commit(change)) {
            end_undo_group();
            say("Could not preserve the cut object's transform; mesh "
                "unchanged");
            return;
        }
        note_scene_edit();
        object_xform[source_index] = kept_pose;
    }
    install_edited_mesh(source, split.kept, false);
    std::string name;
    for (int extra = 1; extra < 1000; ++extra) {
        char suffix[8];
        std::snprintf(suffix, sizeof suffix, ".%03d", extra);
        name = source_name + suffix;
        bool taken = false;
        for (const auto &object : scene.objects)
            if (object.name == name)
                taken = true;
        if (!taken)
            break;
    }
    new_object.name = name;
    new_object.first_draw = 0;
    new_object.draw_count = 0;
    new_object.persistent_id = 0;
    scene.objects.push_back(std::move(new_object));
    const auto slot = scene.objects.size() - 1;
    if (object_xform.size() < scene.objects.size())
        object_xform.resize(scene.objects.size());
    object_xform[slot] = moved_pose;
    const int created = register_new_object(name, &moved_pose, false, true);
    if (!undo_kinds.empty() && undo_kinds.back() == UndoKind::scene) {
        undo_kinds.back() = UndoKind::split;
        split_undo.push_back(DrawBinding{source, old_first, old_count});
        split_redo.clear();
    } else if (old_count > 0) {
        geometry_undo.push_back(DrawBinding{source, old_first, old_count});
        geometry_redo.clear();
        split_redo.clear();
        undo_kinds.push_back(UndoKind::geometry);
        redo_kinds.clear();
    }
    install_edited_mesh(created, split.moved, false);
    end_undo_group();
    cursor = source;
    selected_objects.clear();
    selected_objects.insert(source);
    mesh_edit_object = source;
    if (!load_edited_mesh())
        mesh_edit = false;
    else
        mesh_selection = dcc::make_selection(mesh_edit_data, mode);
    models_dirty = true;
    paint_unsaved = true;
    refresh_window_title();
    const bool journalled =
        created >= 0 && bridge.id_at(static_cast<std::size_t>(created));
    say(journalled ? "Split " + name + " from the selection"
                   : "Split " + name + " for this session only");
}

void Viewport::begin_plane_cut() {
    if (!mesh_edit)
        toggle_mesh_edit();
    if (!mesh_edit)
        return;
    if (xf != Xf::none)
        cancel_transform();
    node_editor.open = false;
    console_open = false;
    adjust_open = false;
    fixture_focused = -1;
    plane_cut = true;
    plane_cut_ready = false;
    plane_cut_cap = true;
    plane_cut_axis = -1;
    mesh_select_down = false;
    dcc::select_all(mesh_selection, false);
    say("Planar Cut: drag line, Enter cuts, Esc cancels; C caps, X/Y/Z axis");
}

void Viewport::update_plane_cut(int x, int y) {
    plane_cut_end_x = x;
    plane_cut_end_y = y;
    if (std::hypot(float(x - mesh_select_x), float(y - mesh_select_y)) < 4.F)
        return;
    if (models_dirty)
        rebuild_models();
    const auto &model =
        object_model[static_cast<std::size_t>(mesh_edit_object)];
    dcc::Vec3 a{}, da{}, b{}, db{};
    pointer_ray(mesh_select_x, mesh_select_y, a, da);
    pointer_ray(x, y, b, db);
    dcc::Vec3 low = mesh_edit_data.vertices.front().position, high = low;
    for (const auto &vertex : mesh_edit_data.vertices) {
        const auto p = vertex.position;
        low = {std::min(low.x, p.x), std::min(low.y, p.y),
               std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y),
                std::max(high.z, p.z)};
    }
    const auto center = mat4_point(model, scale(add(low, high), 0.5F));
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const auto forward = cross(right, up);
    const float ad = dot(da, forward), bd = dot(db, forward);
    if (std::abs(ad) < 1.e-8F || std::abs(bd) < 1.e-8F)
        return;
    const auto pa = add(a, scale(da, dot(sub(center, a), forward) / ad));
    const auto pb = add(b, scale(db, dot(sub(center, b), forward) / bd));
    auto normal = cross(da, db);
    if (dot(normal, normal) < 1.e-10F)
        normal = cross(sub(pb, pa), da);
    if (plane_cut_axis >= 0)
        normal = shown_axis_direction(plane_cut_axis);
    const auto inverse = inverse_affine(model);
    plane_cut_point = mat4_point(inverse, scale(add(pa, pb), 0.5F));
    // A plane normal is a covector, including for nonuniform object scale.
    plane_cut_normal = {
        model.m[0] * normal.x + model.m[1] * normal.y + model.m[2] * normal.z,
        model.m[4] * normal.x + model.m[5] * normal.y + model.m[6] * normal.z,
        model.m[8] * normal.x + model.m[9] * normal.y +
            model.m[10] * normal.z};
    plane_cut_ready = dot(plane_cut_normal, plane_cut_normal) > 1.e-20F;
}

void Viewport::append_mesh_selection(std::vector<OverlayVertex> &overlay) {
    if (!mesh_edit || mesh_edit_object < 0)
        return;
    if (models_dirty)
        rebuild_models();
    if (static_cast<std::size_t>(mesh_edit_object) >= object_model.size())
        return;
    const auto &model =
        object_model[static_cast<std::size_t>(mesh_edit_object)];
    const auto mark = [&](dcc::Vec3 a, dcc::Vec3 b) {
        const auto style =
            dcc::uv_overlay_style(dcc::UvOverlayRole::selection);
        overlay_line(overlay, a, b,
                     {style.r / 255.F, style.g / 255.F, style.b / 255.F},
                     0.95F);
    };
    const auto world = [&](std::uint32_t vertex) {
        return mat4_point(model, mesh_edit_data.vertices[vertex].position);
    };
    if (plane_cut) {
        if (!plane_cut_ready)
            return;
        for (std::size_t face = 0; face < mesh_edit_data.face_count();
             ++face) {
            std::vector<dcc::Vec3> hits;
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const auto a =
                    mesh_edit_data
                        .vertices[mesh_edit_data.indices[face * 3 + corner]]
                        .position;
                const auto b =
                    mesh_edit_data
                        .vertices[mesh_edit_data
                                      .indices[face * 3 + (corner + 1) % 3]]
                        .position;
                const float da =
                    dot(sub(a, plane_cut_point), plane_cut_normal);
                const float db =
                    dot(sub(b, plane_cut_point), plane_cut_normal);
                if (da == 0.F)
                    hits.push_back(a);
                else if ((da < 0.F && db > 0.F) || (da > 0.F && db < 0.F))
                    hits.push_back(add(a, scale(sub(b, a), da / (da - db))));
            }
            if (hits.size() >= 2)
                mark(mat4_point(model, hits[0]), mat4_point(model, hits[1]));
        }
        return;
    }
    append_select_brush(overlay);
    if (mesh_selection.mode == dcc::SelectMode::vertex) {
        dcc::Vec3 right{}, up{};
        camera_basis(right, up);
        for (std::uint32_t v = 0; v < mesh_selection.vertex.size(); ++v) {
            if (mesh_selection.vertex[v] == 0)
                continue;
            const auto origin = world(v);
            const float arm = world_per_pixel_at(origin) * 5.F;
            mark(sub(origin, scale(right, arm)),
                 add(origin, scale(right, arm)));
            mark(sub(origin, scale(up, arm)), add(origin, scale(up, arm)));
        }
        return;
    }
    if (mesh_selection.mode == dcc::SelectMode::edge) {
        for (std::uint32_t e = 0; e < mesh_selection.edge.size(); ++e) {
            if (mesh_selection.edge[e] == 0)
                continue;
            mark(world(mesh_selection.edge_a[e]),
                 world(mesh_selection.edge_b[e]));
        }
        return;
    }
    const auto faces = static_cast<std::uint32_t>(mesh_edit_data.face_count());
    for (std::uint32_t face = 0; face < faces; ++face) {
        if (face >= mesh_selection.face.size() ||
            mesh_selection.face[face] == 0)
            continue;
        const auto a = mesh_edit_data.indices[face * 3];
        const auto b = mesh_edit_data.indices[face * 3 + 1];
        const auto c = mesh_edit_data.indices[face * 3 + 2];
        mark(world(a), world(b));
        mark(world(b), world(c));
        mark(world(c), world(a));
    }
}

bool Viewport::step_split(bool redo) {
    auto &from = redo ? split_redo : split_undo;
    auto &to = redo ? split_undo : split_redo;
    if (from.empty())
        return false;
    const auto binding = from.back();
    if (binding.object < 0 || binding.object >= object_count())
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

void Viewport::append_select_brush(std::vector<OverlayVertex> &overlay) {
    if (!mesh_edit)
        return;
    int raw_x = 0, raw_y = 0, mx = 0, my = 0;
    formwright_sdl::mouse_state(&raw_x, &raw_y);
    scale_mouse(raw_x, raw_y, mx, my);
    dcc::Vec3 origin{}, direction{};
    if (!edited_mesh_ray(mx, my, origin, direction))
        return;
    const auto hit = dcc::pick_mesh_face(mesh_edit_data, origin, direction);
    if (!hit)
        return;
    if (static_cast<std::size_t>(mesh_edit_object) >= object_model.size())
        return;
    const auto center = mat4_point(
        object_model[static_cast<std::size_t>(mesh_edit_object)], hit->point);
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    constexpr int kSegments = 32;
    const float radius = mesh_select_radius;
    for (int i = 0; i < kSegments; ++i) {
        const float a0 = 6.2831853F * static_cast<float>(i) / kSegments;
        const float a1 = 6.2831853F * static_cast<float>(i + 1) / kSegments;
        const auto p0 = add(center, add(scale(right, std::cos(a0) * radius),
                                        scale(up, std::sin(a0) * radius)));
        const auto p1 = add(center, add(scale(right, std::cos(a1) * radius),
                                        scale(up, std::sin(a1) * radius)));
        overlay_line(overlay, p0, p1, kAccent, 0.7F);
    }
}

} // namespace formwright_viewport
