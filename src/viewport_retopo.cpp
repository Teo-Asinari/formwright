// Retopo mode: draw a clean quad mesh over the selected high-poly. The
// shelf walks through it -- start (automatic or by hand), build, check,
// finish -- and a hint over the status bar always says what the pointer
// will do next. Everything lives in the high-poly's own space and snaps to
// its surface; Done writes "<name>_retopo" beside it, ready to unwrap and
// bake onto.
#include "viewport_app.hpp"

#include "dcc/obj_io.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>

namespace formwright_viewport {
namespace {

using Control = Viewport::WorkspaceControl;
using dcc::retopo::npos;
using Tool = Viewport::RetopoSession::Tool;

Control shelf_button(std::string label, std::function<void()> action) {
    Control c;
    c.label = std::move(label);
    c.press = std::move(action);
    return c;
}
Control shelf_note(std::string text, Rgb ink) {
    Control c;
    c.label = std::move(text);
    c.note = true;
    c.enabled = false;
    c.icon_tint = ink;
    return c;
}

Control shelf_step(int step, std::string text) {
    Control c;
    c.label = std::move(text);
    c.note = true;
    c.heading = true;
    c.section_step = step;
    c.enabled = false;
    return c;
}

constexpr float kPickPx = 12.F;

const char *tool_name(Tool tool) {
    switch (tool) {
    case Tool::draw:
        return "Draw";
    case Tool::tweak:
        return "Tweak";
    case Tool::relax:
        return "Relax";
    case Tool::erase:
        return "Erase";
    }
    return "";
}

} // namespace

void Viewport::enter_retopo() {
    if (retopo.on)
        return;
    if (cursor < 0 || cursor >= object_count() ||
        object_deleted[static_cast<std::size_t>(cursor)] != 0 ||
        scene.objects[static_cast<std::size_t>(cursor)].type !=
            dcc::PreviewObjectType::mesh ||
        scene.objects[static_cast<std::size_t>(cursor)].draw_count == 0) {
        say("Retopo: select the high-poly mesh to trace over first");
        return;
    }
    if (edit_mode)
        set_edit_mode(false);
    if (mesh_edit)
        leave_mesh_edit();
    if (models_dirty)
        rebuild_models();
    int reference = cursor;
    const auto &picked = scene.objects[static_cast<std::size_t>(cursor)];
    // Selecting a retopo object continues it, over its own reference.
    if (picked.name.size() > 7 && picked.name.ends_with("_retopo"))
        for (int o = 0; o < object_count(); ++o)
            if (scene.objects[static_cast<std::size_t>(o)].name ==
                    picked.name.substr(0, picked.name.size() - 7) &&
                object_deleted[static_cast<std::size_t>(o)] == 0)
                reference = o;
    // The reference in its own space: its raw vertices, compacted.
    const auto gather = [this](int object, std::vector<dcc::Vec3> &positions,
                               std::vector<std::uint32_t> &indices) {
        std::unordered_map<std::uint32_t, std::uint32_t> remap;
        for (const auto index : object_indices(scene, object)) {
            if (index >= scene.vertices.size())
                continue;
            const auto [it, fresh] = remap.try_emplace(
                index, static_cast<std::uint32_t>(positions.size()));
            if (fresh)
                positions.push_back(scene.vertices[index].position);
            indices.push_back(it->second);
        }
        indices.resize(indices.size() / 3 * 3);
    };
    std::vector<dcc::Vec3> positions;
    std::vector<std::uint32_t> indices;
    gather(reference, positions, indices);
    if (indices.empty()) {
        say("Retopo: the mesh has no triangles");
        return;
    }
    retopo = RetopoSession{};
    retopo.ref =
        std::make_shared<const dcc::retopo::Reference>(positions, indices);
    retopo.reference = reference;
    // An earlier retopo of this mesh comes back to be continued.
    const auto name =
        scene.objects[static_cast<std::size_t>(reference)].name + "_retopo";
    for (int o = 0; o < object_count(); ++o)
        if (scene.objects[static_cast<std::size_t>(o)].name == name &&
            object_deleted[static_cast<std::size_t>(o)] == 0) {
            std::vector<dcc::Vec3> p;
            std::vector<std::uint32_t> i;
            gather(o, p, i);
            // Its quads as Done marked them, else as they pair best.
            std::vector<std::uint8_t> flags;
            const auto &node = scene.objects[static_cast<std::size_t>(o)];
            for (std::size_t d = node.first_draw;
                 d < node.first_draw + node.draw_count &&
                 d < scene.draws.size();
                 ++d) {
                const auto &draw = scene.draws[d];
                if (draw.quad_second.size() != draw.index_count / 3U) {
                    flags.clear();
                    break;
                }
                flags.insert(flags.end(), draw.quad_second.begin(),
                             draw.quad_second.end());
            }
            retopo.mesh = flags.size() == i.size() / 3
                              ? dcc::retopo::Mesh::from_triangles(p, i, flags)
                              : dcc::retopo::Mesh::from_triangles_paired(p, i);
            retopo.output = o;
        }
    retopo.entered = retopo.mesh;
    retopo.on = true;
    cursor = reference;
    selected_objects = {reference};
    say(retopo.output >= 0
            ? "Retopo: continuing " + name
            : "Retopo over " +
                  scene.objects[static_cast<std::size_t>(reference)].name +
                  ": Auto Retopo to start, or click 4 points for a quad");
}

void Viewport::leave_retopo(bool keep) {
    if (!retopo.on)
        return;
    retopo_cancel_job();
    retopo.on = false;
    auto mesh = keep ? retopo.mesh : retopo.entered;
    mesh.compact();
    if (!keep || mesh.faces.empty() || !retopo.changed) {
        // Leaving untouched still lands on the retopo object, if there is
        // one: it is what the next step (UV Edit) works on.
        const int existing = retopo.output;
        say(keep ? "Left retopo" : "Retopo cancelled; nothing changed");
        retopo = RetopoSession{};
        if (existing >= 0 && existing < object_count()) {
            cursor = existing;
            selected_objects = {existing};
        }
        return;
    }
    // Triangles for the scene, with smooth normals.
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> second;
    mesh.triangulate(indices, second);
    std::vector<dcc::Vec3> normals(mesh.positions.size());
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const auto a = mesh.positions[indices[t]];
        const auto n = cross(sub(mesh.positions[indices[t + 1]], a),
                             sub(mesh.positions[indices[t + 2]], a));
        for (int k = 0; k < 3; ++k)
            normals[indices[t + static_cast<std::size_t>(k)]] =
                add(normals[indices[t + static_cast<std::size_t>(k)]], n);
    }
    dcc::EditableMesh out;
    for (std::size_t v = 0; v < mesh.positions.size(); ++v) {
        dcc::PreviewVertex vertex;
        vertex.position = mesh.positions[v];
        vertex.normal = normalize(normals[v]);
        out.vertices.push_back(vertex);
    }
    out.indices = indices;
    out.face_draw.assign(indices.size() / 3, 0);
    for (std::uint32_t t = 0; t < indices.size() / 3; ++t)
        out.face_source.push_back(t);

    const int reference = retopo.reference;
    const auto ref_index = static_cast<std::size_t>(reference);
    // Its pose keeps the raw positions where the reference's are: the same
    // transform, moved for the new mesh's own pivot (as a split does).
    const auto ref_xform = object_xform[ref_index];
    const auto original =
        local_matrix(ref_xform, object_frames[ref_index].center);
    dcc::Vec3 low = mesh.positions.front(), high = low;
    for (const auto &p : mesh.positions) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y),
               std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y),
                std::max(high.z, p.z)};
    }
    auto pose = ref_xform;
    const auto local = local_matrix(pose, scale(add(low, high), 0.5F));
    pose.translation = add(pose.translation, {original.m[12] - local.m[12],
                                              original.m[13] - local.m[13],
                                              original.m[14] - local.m[14]});
    const auto saved_draws = std::move(mesh_edit_draws);
    dcc::PreviewDraw look;
    look.roughness = dcc::kStartingRoughness;
    mesh_edit_draws = {look};
    const auto name = scene.objects[ref_index].name + "_retopo";
    // Which triangle pairs are quads, on the draw that now holds them, so
    // the project and OBJ export keep them.
    const auto keep_quads = [&](int object) {
        if (object < 0 || object >= object_count())
            return;
        const auto &node = scene.objects[static_cast<std::size_t>(object)];
        if (node.draw_count == 1 && node.first_draw < scene.draws.size() &&
            scene.draws[node.first_draw].index_count / 3U == second.size())
            scene.draws[node.first_draw].quad_second = second;
    };
    int output = retopo.output;
    if (output >= 0 && output < object_count() &&
        object_deleted[static_cast<std::size_t>(output)] == 0) {
        begin_undo_group();
        const auto at = static_cast<std::size_t>(output);
        if (pose != object_xform[at]) {
            const auto id = bridge.id_at(at);
            dcc::Transaction change;
            change.commands.emplace_back(dcc::SetObjectTransform{id, pose});
            if (id && bridge.commit(change)) {
                note_scene_edit();
                object_xform[at] = pose;
            }
        }
        install_edited_mesh(output, out, true);
        end_undo_group();
        keep_quads(output);
    } else {
        auto node = scene.objects[ref_index];
        node.name = name;
        node.first_draw = 0;
        node.draw_count = 0;
        node.persistent_id = 0;
        scene.objects.push_back(std::move(node));
        const auto slot = scene.objects.size() - 1;
        if (object_xform.size() < scene.objects.size())
            object_xform.resize(scene.objects.size());
        object_xform[slot] = pose;
        begin_undo_group();
        output = register_new_object(name, &pose, false, true);
        install_edited_mesh(output, out, false);
        end_undo_group();
        keep_quads(output);
    }
    mesh_edit_draws = saved_draws;
    models_dirty = true;
    paint_unsaved = true;
    refresh_window_title();
    const auto stats = mesh.stats();
    char text[200];
    std::snprintf(text, sizeof text,
                  "%s: %zu quads, %zu triangles. Next: UV Edit (Tab) to mark "
                  "seams and unwrap, then Ctrl+Alt+B to bake",
                  name.c_str(), stats.quads, stats.triangles);
    retopo = RetopoSession{};
    if (output >= 0) {
        cursor = output;
        selected_objects = {output};
    }
    say(text);
}

void Viewport::retopo_push_undo() {
    retopo.undo.push_back(retopo.mesh);
    if (retopo.undo.size() > 200)
        retopo.undo.erase(retopo.undo.begin());
    retopo.redo.clear();
    retopo.changed = true;
}

void Viewport::retopo_step_history(bool redo) {
    auto &from = redo ? retopo.redo : retopo.undo;
    auto &to = redo ? retopo.undo : retopo.redo;
    if (from.empty()) {
        say(redo ? "Nothing to redo" : "Nothing to undo");
        return;
    }
    to.push_back(retopo.mesh);
    retopo.mesh = std::move(from.back());
    from.pop_back();
    retopo.pending.clear();
    retopo.changed = true;
    say(redo ? "Redo" : "Undo");
}

void Viewport::retopo_auto() {
    if (!retopo.on || !retopo.ref || retopo.job.valid())
        return;
    dcc::retopo::AutoOptions options;
    options.target_faces = static_cast<std::uint32_t>(
        std::clamp(retopo.target_faces, 24.F, 200000.F));
    options.mirror = retopo.mirror;
    options.follow_forms = retopo.follow_forms;
    retopo.job_progress = std::make_shared<std::atomic<float>>(0.F);
    retopo.job_cancel = std::make_shared<std::atomic<bool>>(false);
    options.progress = retopo.job_progress.get();
    options.cancel = retopo.job_cancel.get();
    retopo.job_started = formwright_sdl::ticks();
    // The worker owns what it reads: the reference (shared, immutable) and
    // the progress and cancel flags.
    retopo.job =
        std::async(std::launch::async,
                   [ref = retopo.ref, options, progress = retopo.job_progress,
                    cancel = retopo.job_cancel] {
                       return dcc::retopo::auto_retopo(*ref, options);
                   });
    say("Auto Retopo running -- Esc or Cancel stops it");
}

void Viewport::retopo_cancel_job() {
    if (!retopo.job.valid())
        return;
    retopo.job_cancel->store(true);
    try {
        static_cast<void>(retopo.job.get());
    } catch (const std::exception &) {
    }
    retopo.job_progress.reset();
    retopo.job_cancel.reset();
}

// Once a frame: a finished Auto Retopo replaces the mesh (one undo step).
void Viewport::retopo_poll() {
    if (!retopo.job.valid() || retopo.job.wait_for(std::chrono::seconds(0)) !=
                                   std::future_status::ready)
        return;
    try {
        auto mesh = retopo.job.get();
        retopo_push_undo();
        retopo.mesh = std::move(mesh);
        retopo.pending.clear();
        const auto stats = retopo.mesh.stats();
        char text[160];
        std::snprintf(
            text, sizeof text,
            "Auto Retopo: %zu quads in %.1f s. Refine with Tweak "
            "(2) and Relax (3)",
            stats.quads,
            static_cast<double>(formwright_sdl::ticks() - retopo.job_started) /
                1000.0);
        say(text);
    } catch (const dcc::retopo::Cancelled &) {
        say("Auto Retopo cancelled; nothing changed");
    } catch (const std::exception &error) {
        say_error(std::string("Auto Retopo failed: ") + error.what());
    }
    retopo.job_progress.reset();
    retopo.job_cancel.reset();
}

bool Viewport::retopo_key(SDL_Keycode key, bool ctrl, bool shift, bool alt) {
    if (!retopo.on)
        return false;
    if (key == SDLK_z && ctrl && !alt) {
        retopo_step_history(shift);
        return true;
    }
    if (ctrl || alt)
        return false;
    const auto set_tool = [this](Tool tool) {
        retopo.tool = tool;
        retopo.pending.clear();
        say(std::string("Retopo: ") + tool_name(tool));
    };
    switch (key) {
    case SDLK_1:
        set_tool(Tool::draw);
        return true;
    case SDLK_2:
        set_tool(Tool::tweak);
        return true;
    case SDLK_3:
        set_tool(Tool::relax);
        return true;
    case SDLK_4:
        set_tool(Tool::erase);
        return true;
    case SDLK_m:
        retopo.mirror.on = !retopo.mirror.on;
        say(retopo.mirror.on ? "Mirror X on: edits are mirrored across the "
                               "high-poly's own X"
                             : "Mirror X off");
        return true;
    case SDLK_BACKSPACE:
        if (!retopo.pending.empty())
            retopo.pending.pop_back();
        return true;
    case SDLK_ESCAPE:
        if (retopo.job.valid()) {
            retopo_cancel_job();
            say("Auto Retopo cancelled; nothing changed");
        } else if (!retopo.pending.empty()) {
            retopo.pending.clear();
            say("Points cleared");
        } else {
            say("Done (Enter) keeps the retopo; Cancel in the shelf drops "
                "it");
        }
        return true;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        leave_retopo(true);
        return true;
    case SDLK_TAB:
        // Tab leaves for UV Edit with the result selected.
        leave_retopo(true);
        set_edit_mode(true);
        return true;
    default:
        static_cast<void>(shift);
        return false;
    }
}

// --- pointer ---------------------------------------------------------------

namespace {
struct Screen {
    float x{}, y{};
    bool ok{};
};
} // namespace

void Viewport::retopo_motion(int mx, int my, bool shift) {
    if (!retopo.on || !retopo.ref)
        return;
    retopo.pointer_x = mx;
    retopo.pointer_y = my;
    if (models_dirty)
        rebuild_models();
    const auto ref_index = static_cast<std::size_t>(retopo.reference);
    if (ref_index >= object_model.size())
        return;
    const auto &model = object_model[ref_index];
    const auto inverse = inverse_affine(model);
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    const auto local_origin = mat4_point(inverse, origin);
    const auto local_dir =
        sub(mat4_point(inverse, add(origin, direction)), local_origin);
    const auto hit = retopo.ref->raycast(local_origin, local_dir);
    retopo.hover_hit = hit.has_value();
    if (hit) {
        retopo.hover_point = hit->point;
        retopo.hover_normal = hit->normal;
    }
    // Where each vertex lands on screen, and whether the high-poly hides it.
    const dcc::Vec3 eye_local = local_origin;
    const auto screen = [&](dcc::Vec3 p) {
        Screen s;
        s.ok = project_to_screen(mat4_point(model, p), s.x, s.y);
        if (s.ok) {
            const auto to = sub(p, eye_local);
            const float d = std::sqrt(dot(to, to));
            const auto block = retopo.ref->raycast(eye_local, to);
            if (block && block->distance < d - retopo.ref->size() * 0.002F)
                s.ok = false;
        }
        return s;
    };
    const auto &mesh = retopo.mesh;

    // A drag in progress acts instead of hovering.
    if (retopo.pressed) {
        const int dx = mx - retopo.press_x, dy = my - retopo.press_y;
        if (dx * dx + dy * dy > 16)
            retopo.moved = true;
        if (!retopo.moved || !hit)
            return;
        if (retopo.drag_vertex != npos) {
            retopo.mesh.move_vertex(*retopo.ref, retopo.drag_vertex,
                                    hit->point);
            if (retopo.mirror.on) {
                auto &p = retopo.mesh.positions[retopo.drag_vertex];
                if (retopo.drag_partner == retopo.drag_vertex) {
                    // On the centre line: it stays there.
                    p.x = 0.F;
                } else if (retopo.drag_partner != npos) {
                    const dcc::Vec3 across{-p.x, p.y, p.z};
                    retopo.mesh.move_vertex(*retopo.ref, retopo.drag_partner,
                                            across);
                }
            }
            return;
        }
        if (retopo.tool == Tool::relax) {
            // The brush's on-screen radius, in the reference's own units.
            const float world_radius =
                retopo.relax_radius_px *
                world_per_pixel_at(mat4_point(model, hit->point));
            const float unit =
                std::sqrt(model.m[0] * model.m[0] + model.m[1] * model.m[1] +
                          model.m[2] * model.m[2]);
            const float scale_len = world_radius / std::max(unit, 1e-12F);
            retopo.mesh.relax(*retopo.ref, hit->point, scale_len, 0.35F, 1,
                              retopo.mirror);
            return;
        }
        if (retopo.strip && retopo.hover_edge[0] != npos) {
            // Shift-drag: each time the pointer is an edge length past the
            // strip's far edge, the strip grows another quad.
            const auto a = retopo.hover_edge[0], b = retopo.hover_edge[1];
            const auto pa = mesh.positions[a], pb = mesh.positions[b];
            const auto mid = scale(add(pa, pb), 0.5F);
            const auto offset = sub(hit->point, mid);
            const float edge = std::sqrt(dot(sub(pb, pa), sub(pb, pa)));
            if (std::sqrt(dot(offset, offset)) < edge * 0.9F)
                return;
            // Step by one edge length toward the pointer.
            const auto step = scale(normalize(offset), edge);
            const auto face = retopo.mesh.extend_edge(
                *retopo.ref, a, b, add(pa, step), add(pb, step));
            if (face != npos) {
                if (retopo.mirror.on)
                    retopo.mesh.mirror_face(*retopo.ref, face, retopo.mirror);
                // The new far edge is where the next quad grows from.
                const auto &f = retopo.mesh.faces[face];
                for (std::uint8_t k = 0; k < f.n; ++k) {
                    const auto u = f.v[k], w = f.v[(k + 1U) % f.n];
                    if (u != a && u != b && w != a && w != b)
                        retopo.hover_edge = {u, w};
                }
                retopo.changed = true;
            }
        }
        return;
    }

    // Hovering: the vertex, else (with Shift) the open edge, under the
    // pointer.
    retopo.hover_vertex = npos;
    retopo.hover_edge = {npos, npos};
    const auto fx = static_cast<float>(mx), fy = static_cast<float>(my);
    float best = kPickPx * kPickPx;
    for (std::uint32_t v = 0; v < mesh.positions.size(); ++v) {
        const auto s = screen(mesh.positions[v]);
        if (!s.ok)
            continue;
        const float d = (s.x - fx) * (s.x - fx) + (s.y - fy) * (s.y - fy);
        if (d < best) {
            best = d;
            retopo.hover_vertex = v;
        }
    }
    if (retopo.tool == Tool::draw && shift) {
        float best_edge = kPickPx * 1.5F;
        for (const auto &e : mesh.boundary_edges()) {
            const auto a = screen(mesh.positions[e[0]]);
            const auto b = screen(mesh.positions[e[1]]);
            if (!a.ok || !b.ok)
                continue;
            const float vx = b.x - a.x, vy = b.y - a.y;
            const float len2 = std::max(vx * vx + vy * vy, 1e-6F);
            const float t = std::clamp(
                ((fx - a.x) * vx + (fy - a.y) * vy) / len2, 0.F, 1.F);
            const float px = a.x + vx * t - fx, py = a.y + vy * t - fy;
            const float d = std::sqrt(px * px + py * py);
            if (d < best_edge) {
                best_edge = d;
                retopo.hover_edge = e;
            }
        }
        if (retopo.hover_edge[0] != npos)
            retopo.hover_vertex = npos;
    }
}

void Viewport::retopo_press(int mx, int my, bool shift, bool ctrl) {
    static_cast<void>(ctrl);
    if (!retopo.on || !retopo.ref)
        return;
    retopo_motion(mx, my, shift);
    retopo.pressed = true;
    retopo.moved = false;
    retopo.strip = false;
    retopo.press_x = mx;
    retopo.press_y = my;
    retopo.drag_vertex = npos;
    retopo.drag_partner = npos;
    const auto &ref = *retopo.ref;
    switch (retopo.tool) {
    case Tool::draw:
        if (shift && retopo.hover_edge[0] != npos) {
            retopo_push_undo();
            retopo.strip = true;
            // A click alone adds one quad, toward the pointer.
            return;
        }
        if (retopo.hover_vertex != npos && retopo.pending.empty()) {
            // Dragging a vertex moves it; a click adds it to the next face.
            retopo_push_undo();
            retopo.drag_vertex = retopo.hover_vertex;
            if (retopo.mirror.on)
                retopo.drag_partner = retopo.mesh.mirror_partner(
                    ref, retopo.hover_vertex, retopo.mirror);
        }
        return;
    case Tool::tweak:
        if (retopo.hover_vertex != npos) {
            retopo_push_undo();
            retopo.drag_vertex = retopo.hover_vertex;
            if (retopo.mirror.on)
                retopo.drag_partner = retopo.mesh.mirror_partner(
                    ref, retopo.hover_vertex, retopo.mirror);
        }
        return;
    case Tool::relax:
        retopo_push_undo();
        return;
    case Tool::erase:
        return;
    }
}

void Viewport::retopo_release(int mx, int my) {
    if (!retopo.on || !retopo.pressed)
        return;
    retopo.pressed = false;
    const auto &ref = *retopo.ref;
    if (retopo.moved) {
        // A drag already did its work; strip and vertex drags end here.
        retopo.strip = false;
        retopo.drag_vertex = npos;
        retopo_motion(mx, my, false);
        return;
    }
    // A click.
    if (retopo.tool == Tool::draw && retopo.strip &&
        retopo.hover_edge[0] != npos && retopo.hover_hit) {
        const auto a = retopo.hover_edge[0], b = retopo.hover_edge[1];
        const auto pa = retopo.mesh.positions[a];
        const auto pb = retopo.mesh.positions[b];
        const auto mid = scale(add(pa, pb), 0.5F);
        const auto offset = sub(retopo.hover_point, mid);
        const auto face = retopo.mesh.extend_edge(ref, a, b, add(pa, offset),
                                                  add(pb, offset));
        if (face != npos && retopo.mirror.on)
            retopo.mesh.mirror_face(ref, face, retopo.mirror);
        retopo.strip = false;
        return;
    }
    retopo.strip = false;
    if (retopo.tool == Tool::draw) {
        // A vertex dragged nowhere was a click: it goes to the next face.
        if (retopo.drag_vertex != npos) {
            if (!retopo.undo.empty())
                retopo.undo.pop_back();
            retopo.drag_vertex = npos;
        }
        RetopoSession::Point point;
        if (retopo.hover_vertex != npos) {
            // The first point again closes a triangle.
            if (retopo.pending.size() == 3 &&
                retopo.pending.front().vertex == retopo.hover_vertex) {
                point = retopo.pending.front();
            } else {
                for (const auto &p : retopo.pending)
                    if (p.vertex == retopo.hover_vertex)
                        return; // already chosen
                point.vertex = retopo.hover_vertex;
            }
        } else if (retopo.hover_hit) {
            point.at = retopo.hover_point;
        } else {
            say("Click on the high-poly, or on a retopo vertex");
            return;
        }
        const bool closes = retopo.pending.size() == 3 &&
                            point.vertex != npos &&
                            point.vertex == retopo.pending.front().vertex;
        if (!closes)
            retopo.pending.push_back(point);
        if (retopo.pending.size() == 4 || closes) {
            retopo_push_undo();
            std::vector<std::uint32_t> verts;
            for (const auto &p : retopo.pending)
                verts.push_back(p.vertex != npos
                                    ? p.vertex
                                    : retopo.mesh.add_vertex(ref, p.at));
            if (retopo.mirror.on) {
                retopo.mesh.weld_to_plane(ref, retopo.mirror);
            }
            const auto face = retopo.mesh.add_face(ref, verts);
            if (face == npos) {
                retopo.mesh = retopo.undo.back();
                retopo.undo.pop_back();
                say("That face would overlap one already there; points "
                    "cleared");
            } else if (retopo.mirror.on) {
                retopo.mesh.mirror_face(ref, face, retopo.mirror);
            }
            retopo.pending.clear();
        }
        return;
    }
    if (retopo.tool == Tool::erase) {
        if (retopo.hover_vertex != npos) {
            retopo_push_undo();
            const auto v = retopo.hover_vertex;
            const auto partner =
                retopo.mirror.on
                    ? retopo.mesh.mirror_partner(ref, v, retopo.mirror)
                    : npos;
            retopo.mesh.remove_vertex(v);
            if (partner != npos && partner != v)
                retopo.mesh.remove_vertex(partner);
            retopo.mesh.compact();
            retopo.hover_vertex = npos;
            return;
        }
        if (!retopo.hover_hit)
            return;
        // The face whose centre is nearest the point clicked.
        std::uint32_t best = npos;
        float best_d = 1e30F;
        for (std::uint32_t f = 0; f < retopo.mesh.faces.size(); ++f) {
            const auto &face = retopo.mesh.faces[f];
            dcc::Vec3 c{};
            for (std::uint8_t k = 0; k < face.n; ++k)
                c = add(c, retopo.mesh.positions[face.v[k]]);
            c = scale(c, 1.F / face.n);
            const auto d = sub(c, retopo.hover_point);
            if (dot(d, d) < best_d) {
                best_d = dot(d, d);
                best = f;
            }
        }
        if (best == npos)
            return;
        retopo_push_undo();
        retopo.mesh.remove_face(best);
        retopo.mesh.compact();
    }
}

// --- shelf, hint and overlay ---------------------------------------------

void Viewport::retopo_shelf(std::vector<WorkspaceControl> &tools) {
    const auto &ref_name =
        scene.objects[static_cast<std::size_t>(retopo.reference)].name;
    tools.push_back(shelf_note("Over " + ref_name, kMuted));
    tools.push_back(shelf_step(1, "Start"));
    {
        if (retopo.job.valid()) {
            const int percent = static_cast<int>(
                std::lround(100.F * retopo.job_progress->load()));
            auto stop = shelf_button(
                "Cancel Auto Retopo (" + std::to_string(percent) + "%)",
                [this] {
                    retopo_cancel_job();
                    say("Auto Retopo cancelled; nothing changed");
                });
            stop.hint = "Stop it; nothing changes.";
            tools.push_back(std::move(stop));
        }
        auto c = shelf_button("Auto Retopo", [this] { retopo_auto(); });
        c.enabled = !retopo.job.valid();
        c.hint = "An even all-quad mesh over the high-poly at the face count "
                 "below; with Mirror X on, exactly symmetric across X. It "
                 "replaces what is drawn (Ctrl+Z restores). Edge flow is "
                 "even, not feature-aligned: refine by hand after.";
        tools.push_back(std::move(c));
        Control faces;
        faces.label = "Faces";
        faces.value = retopo.target_faces;
        faces.minimum = 24.F;
        faces.maximum = 200000.F;
        faces.step = 50.F;
        faces.hint = "How many quads Auto Retopo aims for.";
        faces.set = [this](float value) {
            retopo.target_faces =
                std::clamp(std::round(value), 24.F, 200000.F);
        };
        tools.push_back(std::move(faces));
        auto flow = shelf_button("Follow forms", [this] {
            retopo.follow_forms = !retopo.follow_forms;
        });
        flow.toggle = true;
        flow.active = retopo.follow_forms;
        flow.hint = "On: Auto Retopo's loops follow the sculpt's forms (its "
                    "curvature), with fewer poles; takes a second or two. "
                    "Off: an even mesh whose loops go anywhere, faster.";
        tools.push_back(std::move(flow));
    }
    tools.push_back(shelf_step(2, "Build"));
    for (const auto tool :
         {Tool::draw, Tool::tweak, Tool::relax, Tool::erase}) {
        auto c = shelf_button(tool_name(tool), [this, tool] {
            retopo.tool = tool;
            retopo.pending.clear();
        });
        c.active = retopo.tool == tool;
        c.shortcut = std::to_string(static_cast<int>(tool) + 1);
        c.hint = tool == Tool::draw
                     ? "Click 4 points on the high-poly for a quad (click "
                       "existing vertices to share them). Shift+drag an open "
                       "edge to grow a strip. Drag a vertex to move it."
                 : tool == Tool::tweak ? "Drag vertices along the surface."
                 : tool == Tool::relax
                     ? "Drag over the mesh to even out its spacing."
                     : "Click a vertex or face to delete it.";
        tools.push_back(std::move(c));
    }
    {
        auto c = shelf_button(
            "Mirror X", [this] { retopo.mirror.on = !retopo.mirror.on; });
        c.toggle = true;
        c.active = retopo.mirror.on;
        c.shortcut = "M";
        c.hint = "Mirror every edit across the high-poly's own X axis; "
                 "vertices on the centre line are shared.";
        tools.push_back(std::move(c));
    }
    tools.push_back(shelf_step(3, "Check"));
    const auto stats = retopo.mesh.stats();
    char line[96];
    std::snprintf(line, sizeof line, "%zu quads  %zu tris  %zu verts",
                  stats.quads, stats.triangles, stats.vertices);
    tools.push_back(shelf_note(line, kFg));
    std::snprintf(line, sizeof line, "%zu poles  %zu open edges", stats.poles,
                  stats.boundary_edges);
    tools.push_back(shelf_note(line, kMuted));
    if (stats.nonmanifold_edges > 0) {
        std::snprintf(line, sizeof line, "%zu edges with 3+ faces",
                      stats.nonmanifold_edges);
        tools.push_back(shelf_note(line, kCaution));
    }
    tools.push_back(shelf_step(4, "Finish"));
    {
        auto done = shelf_button("Done", [this] { leave_retopo(true); });
        done.shortcut = "Enter";
        done.enabled = !retopo.mesh.faces.empty();
        done.hint = "Write the mesh as " + ref_name +
                    "_retopo and leave. Next: UV Edit to unwrap it, then "
                    "Ctrl+Alt+B to bake the high-poly onto it.";
        tools.push_back(std::move(done));
        auto cancel = shelf_button("Cancel", [this] { leave_retopo(false); });
        cancel.hint = "Leave without keeping this session's edits.";
        tools.push_back(std::move(cancel));
    }
}

void Viewport::draw_retopo_hint(std::vector<UiVertex> &ui, int width,
                                int height) {
    if (!retopo.on)
        return;
    std::string text;
    switch (retopo.tool) {
    case Tool::draw:
        text = retopo.pending.empty()
                   ? "Draw: click 4 points for a quad   Shift+drag an open "
                     "edge: strip   drag a vertex: move"
                   : "Draw: " + std::to_string(retopo.pending.size()) +
                         " of 4 points   click the first again for a "
                         "triangle   Backspace undoes a point   Esc clears";
        break;
    case Tool::tweak:
        text = "Tweak: drag vertices along the surface";
        break;
    case Tool::relax:
        text = "Relax: drag over the mesh to even it out";
        break;
    case Tool::erase:
        text = "Erase: click a vertex or a face";
        break;
    }
    const bool auto_running = retopo.job.valid();
    if (auto_running)
        text = "Auto Retopo auto_running...   Esc cancels";
    text += retopo.mirror.on ? "   [Mirror X]" : "";
    if (!auto_running)
        text += "   Enter: Done";
    const float w = std::min(text_width(text, 0.8F) + 28.F,
                             static_cast<float>(width) - 32.F);
    const float x = (static_cast<float>(width) - w) * 0.5F;
    const float y = static_cast<float>(height) - kStatusH - 84.F;
    ui_round_rect(ui, x, y, w, auto_running ? 38.F : 30.F, 8.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.92F, 2.F);
    ui_text(ui, x + 14.F, y + 7.F, clip_text(text, w - 28.F, 0.8F), kFg.r,
            kFg.g, kFg.b, 1.F, 0.8F);
    if (auto_running) {
        // The progress bar, along the hint's bottom edge.
        const float done = std::clamp(retopo.job_progress->load(), 0.F, 1.F);
        ui_rect(ui, x + 14.F, y + 29.F, w - 28.F, 4.F, kBorder.r, kBorder.g,
                kBorder.b, 1.F);
        ui_rect(ui, x + 14.F, y + 29.F, (w - 28.F) * done, 4.F, kAccent.r,
                kAccent.g, kAccent.b, 1.F);
    }
}

void Viewport::append_retopo_overlay(std::vector<OverlayVertex> &tris,
                                     const Mat4 &model, dcc::Vec3 eye) {
    if (!retopo.on || !retopo.ref)
        return;
    const auto lift = [&](dcc::Vec3 p) {
        const auto to_eye = sub(eye, p);
        const float span = std::sqrt(dot(to_eye, to_eye));
        return span > 1e-6F ? add(p, scale(to_eye, 0.003F)) : p;
    };
    const auto world = [&](dcc::Vec3 p) { return lift(mat4_point(model, p)); };
    const Rgb face_ink = kAccent;
    const Rgb edge_ink{0.82F, 0.9F, 1.F};
    const Rgb open_ink = kCaution;
    const auto &mesh = retopo.mesh;
    // Drawn over the surface without a depth test -- a flat quad spanning a
    // curve sags into it and would be cut up -- so only what faces the eye
    // is drawn: faces turned toward it, and their edges and corners.
    // And of those, only what the high-poly does not hide: a vertex is seen
    // when a ray from the eye reaches it before the surface. Worked out
    // again only when the view or the mesh moves.
    const auto inverse = inverse_affine(model);
    const auto eye_local = mat4_point(inverse, eye);
    std::uint64_t view_key = 1469598103934665603ULL;
    const auto mix = [&view_key](const void *data, std::size_t bytes) {
        const auto *b = static_cast<const unsigned char *>(data);
        for (std::size_t i = 0; i < bytes; ++i)
            view_key = (view_key ^ b[i]) * 1099511628211ULL;
    };
    mix(&eye_local, sizeof eye_local);
    mix(mesh.positions.data(), mesh.positions.size() * sizeof(dcc::Vec3));
    if (view_key != retopo.visible_key ||
        retopo.visible.size() != mesh.positions.size()) {
        retopo.visible.assign(mesh.positions.size(), 1);
        const auto &ref = *retopo.ref;
        const float tolerance = ref.size() * 0.004F;
        auto &seen_flags = retopo.visible;
        dcc::detail::parallel_for(
            mesh.positions.size(), 64, [&](std::size_t b, std::size_t e) {
                for (std::size_t v = b; v < e; ++v) {
                    const auto to = sub(mesh.positions[v], eye_local);
                    const float d = std::sqrt(dot(to, to));
                    const auto hit = ref.raycast(eye_local, to);
                    seen_flags[v] =
                        !hit || hit->distance >= d - tolerance ? 1 : 0;
                }
            });
        retopo.visible_key = view_key;
    }
    std::vector<char> front(mesh.faces.size(), 0);
    std::vector<char> vertex_front(mesh.positions.size(), 0);
    for (std::size_t f = 0; f < mesh.faces.size(); ++f) {
        const auto &face = mesh.faces[f];
        dcc::Vec3 normal{}, centre{};
        for (std::uint8_t k = 0; k < face.n; ++k) {
            const auto p = mat4_point(model, mesh.positions[face.v[k]]);
            const auto q =
                mat4_point(model, mesh.positions[face.v[(k + 1U) % face.n]]);
            normal = add(normal, cross(p, q));
            centre = add(centre, scale(p, 1.F / face.n));
        }
        bool seen = false;
        for (std::uint8_t k = 0; k < face.n; ++k)
            seen = seen || retopo.visible[face.v[k]] != 0;
        if (seen && dot(normal, sub(eye, centre)) > 0.F) {
            front[f] = 1;
            for (std::uint8_t k = 0; k < face.n; ++k)
                vertex_front[face.v[k]] = 1;
        }
    }
    // Faces: a translucent fill.
    for (std::size_t f = 0; f < mesh.faces.size(); ++f) {
        if (!front[f])
            continue;
        const auto &face = mesh.faces[f];
        for (std::uint8_t k = 1; k + 1 < face.n; ++k)
            for (const auto v : {face.v[0], face.v[k], face.v[k + 1]}) {
                const auto p = world(mesh.positions[v]);
                tris.push_back({p.x, p.y, p.z, face_ink.r, face_ink.g,
                                face_ink.b, 0.22F});
            }
    }
    // Edges as ribbons a fixed number of pixels wide; open edges heavier.
    std::map<std::uint64_t, int> uses;
    std::set<std::uint64_t> shown_edges;
    for (std::size_t f = 0; f < mesh.faces.size(); ++f) {
        const auto &face = mesh.faces[f];
        for (std::uint8_t k = 0; k < face.n; ++k) {
            const auto a = face.v[k], b = face.v[(k + 1U) % face.n];
            const auto key =
                (std::uint64_t{std::min(a, b)} << 32) | std::max(a, b);
            ++uses[key];
            if (front[f])
                shown_edges.insert(key);
        }
    }
    const auto ribbon = [&](dcc::Vec3 a, dcc::Vec3 b, Rgb ink, float px,
                            float alpha) {
        overlay_ribbon(tris, a, b, eye, world_per_pixel_at(a) * px * 0.5F,
                       world_per_pixel_at(b) * px * 0.5F, ink, alpha);
    };
    for (const auto &[key, count] : uses) {
        if (!shown_edges.contains(key))
            continue;
        const auto a = world(mesh.positions[key >> 32]);
        const auto b = world(mesh.positions[key & 0xFFFFFFFFU]);
        ribbon(a, b, count == 1 ? open_ink : edge_ink,
               count == 1 ? 2.5F : 1.5F, 0.95F);
    }
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    for (std::uint32_t v = 0; v < mesh.positions.size(); ++v) {
        const bool hot = v == retopo.hover_vertex;
        if ((!vertex_front[v] || retopo.visible[v] == 0) && !hot)
            continue;
        const auto p = world(mesh.positions[v]);
        overlay_square(tris, p, right, up,
                       world_per_pixel_at(p) * (hot ? 5.F : 2.5F),
                       hot ? Rgb{1.F, 1.F, 1.F} : edge_ink, 1.F);
    }
    // The open edge a Shift+drag would grow from.
    if (retopo.hover_edge[0] != npos &&
        retopo.hover_edge[0] < mesh.positions.size() &&
        retopo.hover_edge[1] < mesh.positions.size())
        ribbon(world(mesh.positions[retopo.hover_edge[0]]),
               world(mesh.positions[retopo.hover_edge[1]]), kSuccess, 4.F,
               1.F);
    // The points toward the next face, joined, and on to the pointer.
    std::vector<dcc::Vec3> chain;
    for (const auto &p : retopo.pending)
        chain.push_back(
            world(p.vertex != npos && p.vertex < mesh.positions.size()
                      ? mesh.positions[p.vertex]
                      : p.at));
    if (!chain.empty() && retopo.hover_hit)
        chain.push_back(world(retopo.hover_vertex != npos
                                  ? mesh.positions[retopo.hover_vertex]
                                  : retopo.hover_point));
    for (std::size_t k = 0; k + 1 < chain.size(); ++k)
        ribbon(chain[k], chain[k + 1], kSuccess, 2.F, 0.9F);
    for (std::size_t k = 0; k < retopo.pending.size(); ++k)
        overlay_square(tris, chain[k], right, up,
                       world_per_pixel_at(chain[k]) * 4.5F, kSuccess, 1.F);
    // The relax brush's reach, around the pointer.
    if (retopo.tool == Tool::relax && retopo.hover_hit) {
        const auto c = mat4_point(model, retopo.hover_point);
        const float r = retopo.relax_radius_px * world_per_pixel_at(c);
        for (int k = 0; k < 48; ++k) {
            const float a0 = 6.2831853F * static_cast<float>(k) / 48.F;
            const float a1 = 6.2831853F * static_cast<float>(k + 1) / 48.F;
            ribbon(add(c, add(scale(right, std::cos(a0) * r),
                              scale(up, std::sin(a0) * r))),
                   add(c, add(scale(right, std::cos(a1) * r),
                              scale(up, std::sin(a1) * r))),
                   kFg, 1.5F, 0.8F);
        }
    }
}

std::string Viewport::retopo_json() {
    const auto stats = retopo.mesh.stats();
    char text[460];
    std::snprintf(
        text, sizeof text,
        "{\"on\":%s,\"reference\":%d,\"output\":%d,\"tool\":\"%s\","
        "\"mirror\":%s,\"pending\":%zu,\"quads\":%zu,\"triangles\":%zu,"
        "\"vertices\":%zu,\"poles\":%zu,\"open_edges\":%zu,"
        "\"nonmanifold\":%zu,\"hover_vertex\":%d,\"hover_edge\":%s,"
        "\"undo\":%zu,\"follow_forms\":%s,\"auto_running\":%s}",
        retopo.on ? "true" : "false", retopo.reference, retopo.output,
        tool_name(retopo.tool), retopo.mirror.on ? "true" : "false",
        retopo.pending.size(), stats.quads, stats.triangles, stats.vertices,
        stats.poles, stats.boundary_edges, stats.nonmanifold_edges,
        retopo.hover_vertex == npos ? -1
                                    : static_cast<int>(retopo.hover_vertex),
        retopo.hover_edge[0] == npos ? "false" : "true", retopo.undo.size(),
        retopo.follow_forms ? "true" : "false",
        retopo.job.valid() ? "true" : "false");
    return text;
}

void Viewport::export_scene_obj() {
    if (retopo.on)
        leave_retopo(true);
    if (sculpt_on)
        static_cast<void>(commit_sculpt_to_scene());
    if (models_dirty)
        rebuild_models();
    std::vector<int> objects;
    for (int o = 0; o < object_count(); ++o) {
        const auto &node = scene.objects[static_cast<std::size_t>(o)];
        if (object_deleted[static_cast<std::size_t>(o)] != 0 ||
            node.type != dcc::PreviewObjectType::mesh || node.draw_count == 0)
            continue;
        if (selected_objects.empty() || selected_objects.contains(o))
            objects.push_back(o);
    }
    if (objects.empty()) {
        say("Export OBJ: no mesh to export");
        return;
    }
    auto suggested = paint_project_path.empty() ? preview : paint_project_path;
    if (objects.size() == 1)
        suggested =
            suggested.parent_path() /
            scene.objects[static_cast<std::size_t>(objects.front())].name;
    suggested.replace_extension(".obj");
    const auto chosen = ask_for_save_obj_file(suggested);
    if (chosen.empty())
        return;
    std::vector<std::array<float, 16>> models;
    for (const auto &m : object_model)
        models.push_back(m.m);
    try {
        const auto text = dcc::export_scene_obj(scene, objects, models);
        std::ofstream file(chosen, std::ios::binary);
        file << text;
        if (!file)
            throw std::runtime_error("could not write the file");
        std::size_t quads = 0;
        for (const int o : objects) {
            const auto &node = scene.objects[static_cast<std::size_t>(o)];
            for (std::size_t d = node.first_draw;
                 d < node.first_draw + node.draw_count &&
                 d < scene.draws.size();
                 ++d)
                for (const auto flag : scene.draws[d].quad_second)
                    quads += flag;
        }
        say("Exported " + std::to_string(objects.size()) + " mesh(es) to " +
            chosen.filename().string() +
            (quads > 0 ? ", " + std::to_string(quads) + " quads kept"
                       : std::string()));
    } catch (const std::exception &error) {
        say_error(std::string("OBJ export failed: ") + error.what());
    }
}

} // namespace formwright_viewport
