// UV islands, the unwrap, seam marks and the seam path tool.
#include "viewport_app.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace formwright_viewport {

// Which object the island views describe. A live session pins it to the
// object being painted; otherwise the outliner cursor chooses, which is the
// same rule that decides what a session would open on.
int Viewport::uv_layout_target() {
    if (paint.painting())
        return paint.object;
    return cursor >= 0 && cursor < object_count() ? cursor : -1;
}

// --- the atlas view --------------------------------------------------------
// Off, docked beside the viewport, or nearly the whole window. The mode opens
// it docked; I cycles it from there.
void Viewport::cycle_atlas_view() {
    atlas_view = atlas_view == AtlasView::off      ? AtlasView::docked
                 : atlas_view == AtlasView::docked ? AtlasView::large
                                                   : AtlasView::off;
    if (atlas_view != AtlasView::off) {
        ensure_uv_layout();
        if (uv_layout.textured_triangles == 0) {
            atlas_view = AtlasView::off;
            say("No UV layout: mark seams then U, or use Alt+U Smart UV "
                "Project");
            return;
        }
        say(uv_layout_summary());
    } else {
        say("UV atlas off");
    }
}

void Viewport::atlas_reset_view() {
    atlas_zoom = 1.F;
    atlas_centre = {0.5F, 0.5F, 0.F};
}

// The packed triangles and the island borders, uploaded once per layout. The
// panel then draws them at any zoom with no CPU work per frame.
void Viewport::ensure_atlas_geometry() {
    ensure_uv_layout();
    if (uv_visualization != dcc::UvVisualization::islands)
        ensure_uv_diagnostics();
    if (atlas_geometry_ready) {
        if (!uv_diagnostics_uploaded)
            upload_atlas_diagnostics();
        return;
    }
    auto atlas = dcc::build_uv_atlas_geometry(
        uv_vertices, uv_path_indices, uv_layout,
        std::span<const std::array<dcc::Vec3, 2>>{});
    for (auto &corner : atlas.fill)
        if (uv_island_selected(static_cast<std::uint32_t>(corner[2])))
            corner[2] = -corner[2] - 1.F;
    for (std::size_t e = 0;
         e < uv_layout.edges.size() && e * 2 + 1 < atlas.lines.size(); ++e)
        if (uv_island_selected(uv_layout.edges[e].island)) {
            atlas.lines[e * 2][2] += 3.F;
            atlas.lines[e * 2 + 1][2] += 3.F;
        }
    if (atlas_vao == 0) {
        glGenVertexArrays(1, &atlas_vao);
        glGenBuffers(1, &atlas_vbo);
        glGenVertexArrays(1, &atlas_line_vao);
        glGenBuffers(1, &atlas_line_vbo);
    }
    const auto upload = [](GLuint array, GLuint buffer,
                           const std::vector<std::array<float, 3>> &data) {
        glBindVertexArray(array);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(data.size() *
                                             sizeof(std::array<float, 3>)),
                     data.empty() ? nullptr : data.data(), GL_DYNAMIC_DRAW);
        // A UV and a key: the island for the fill, the kind of border for the
        // lines.
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE,
                              sizeof(std::array<float, 3>), nullptr);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE,
                              sizeof(std::array<float, 3>),
                              reinterpret_cast<void *>(2 * sizeof(float)));
        glEnableVertexAttribArray(1);
    };
    upload(atlas_vao, atlas_vbo, atlas.fill);
    upload(atlas_line_vao, atlas_line_vbo, atlas.lines);
    glBindVertexArray(0);
    atlas_fill_vertices = static_cast<GLsizei>(atlas.fill.size());
    atlas_line_vertices = static_cast<GLsizei>(atlas.lines.size());
    atlas_geometry_ready = true;
    upload_atlas_diagnostics();
}

void Viewport::release_atlas_geometry() {
    uv_diagnostics_uploaded = false;
    if (atlas_vbo != 0)
        glDeleteBuffers(1, &atlas_vbo);
    if (atlas_line_vbo != 0)
        glDeleteBuffers(1, &atlas_line_vbo);
    if (atlas_gizmo_vbo != 0)
        glDeleteBuffers(1, &atlas_gizmo_vbo);
    if (atlas_vao != 0)
        glDeleteVertexArrays(1, &atlas_vao);
    if (atlas_line_vao != 0)
        glDeleteVertexArrays(1, &atlas_line_vao);
    if (atlas_segment_vao != 0)
        glDeleteVertexArrays(1, &atlas_segment_vao);
    atlas_segment_vao = 0;
    atlas_gizmo_vbo = 0;
    atlas_vbo = atlas_line_vbo = atlas_vao = atlas_line_vao = 0;
    atlas_fill_vertices = 0;
    atlas_line_vertices = 0;
    atlas_geometry_ready = false;
}

bool Viewport::atlas_hit(float px, float py) {
    return atlas_view != AtlasView::off && atlas_side > 0.F && px >= atlas_x &&
           py >= atlas_y && px <= atlas_x + atlas_side &&
           py <= atlas_y + atlas_side;
}

// The panel's centre shows atlas_centre, and one UV unit spans atlas_zoom
// panels' worth of pixels. v runs up in UV where the panel's y runs down.
void Viewport::atlas_uv_at(float px, float py, float &u, float &v) {
    const float side = std::max(atlas_side, 1.F);
    const float x = (px - atlas_x) / side, y = (py - atlas_y) / side;
    u = (x - 0.5F) / atlas_zoom + atlas_centre.x;
    v = ((1.F - y) - 0.5F) / atlas_zoom + atlas_centre.y;
}

// Zoom about the pointer: the UV under it stays under it.
void Viewport::atlas_wheel(float px, float py, float steps) {
    float u = 0.F, v = 0.F;
    atlas_uv_at(px, py, u, v);
    const float before = atlas_zoom;
    atlas_zoom = std::clamp(atlas_zoom * std::exp(steps * 0.2F), 1.F, 64.F);
    if (atlas_zoom == before)
        return;
    float after_u = 0.F, after_v = 0.F;
    atlas_uv_at(px, py, after_u, after_v);
    atlas_centre.x += u - after_u;
    atlas_centre.y += v - after_v;
}

void Viewport::atlas_pan_by(float dx, float dy) {
    const float side = std::max(atlas_side, 1.F);
    atlas_centre.x -= dx / (side * atlas_zoom);
    atlas_centre.y += dy / (side * atlas_zoom);
}

bool Viewport::uv_island_selected(std::uint32_t island) const {
    return selected_uv_islands.empty() ? island == selected_island
                                       : selected_uv_islands.contains(island);
}

std::array<float, 2> Viewport::uv_selection_centre() const {
    double area_sum{}, u_sum{}, v_sum{};
    float lo_u = std::numeric_limits<float>::max(), lo_v = lo_u;
    float hi_u = -lo_u, hi_v = -lo_u;
    bool any = false;
    for (std::size_t t = 0; t < uv_layout.triangle_islands.size(); ++t) {
        if (!uv_island_selected(uv_layout.triangle_islands[t]))
            continue;
        const auto &a = uv_vertices[uv_path_indices[t * 3]];
        const auto &b = uv_vertices[uv_path_indices[t * 3 + 1]];
        const auto &c = uv_vertices[uv_path_indices[t * 3 + 2]];
        const double area = std::abs(double(b.u - a.u) * (c.v - a.v) -
                                     double(b.v - a.v) * (c.u - a.u));
        area_sum += area;
        u_sum += area * (double(a.u) + b.u + c.u) / 3.0;
        v_sum += area * (double(a.v) + b.v + c.v) / 3.0;
        for (const auto *point : {&a, &b, &c}) {
            lo_u = std::min(lo_u, point->u);
            hi_u = std::max(hi_u, point->u);
            lo_v = std::min(lo_v, point->v);
            hi_v = std::max(hi_v, point->v);
            any = true;
        }
    }
    if (area_sum > 1e-12)
        return {static_cast<float>(u_sum / area_sum),
                static_cast<float>(v_sum / area_sum)};
    return any ? std::array<float, 2>{(lo_u + hi_u) * .5F, (lo_v + hi_v) * .5F}
               : std::array<float, 2>{};
}

// The handles: cardinal arrows move, the square scales, curved arrows turn.
// Measured in pixels and converted to UV, so they stay the same size on screen
// however far in the view is zoomed.
Viewport::UvXf Viewport::atlas_handle_at(float px, float py) {
    if (selected_island == std::numeric_limits<std::uint32_t>::max())
        return UvXf::none;
    ensure_uv_layout();
    const auto centre = uv_selection_centre();
    float u = 0.F, v = 0.F;
    atlas_uv_at(px, py, u, v);
    const float arm = kAtlasGizmoArmPx * theme.atlas.gizmo_size /
                      std::max(atlas_side, 1.F) / atlas_zoom;
    const float grab = arm * 0.45F;
    const auto over = [&](float hu, float hv) {
        return std::abs(u - hu) <= grab && std::abs(v - hv) <= grab;
    };
    if (over(centre[0] + arm, centre[1]))
        return UvXf::scale;
    if (over(centre[0], centre[1] + arm))
        return UvXf::rotate;
    if (over(centre[0], centre[1]))
        return UvXf::move;
    return UvXf::none;
}

void Viewport::select_island_at(float px, float py) {
    ensure_uv_layout();
    float u = 0.F, v = 0.F;
    atlas_uv_at(px, py, u, v);
    const auto picked = dcc::uv_island_at(uv_vertices, uv_path_indices,
                                          uv_layout.triangle_islands, u, v);
    const bool extend = (SDL_GetModState() & KMOD_SHIFT) != 0;
    if (!extend)
        selected_uv_islands.clear();
    else if (selected_uv_islands.empty() &&
             selected_island < uv_layout.islands)
        selected_uv_islands.insert(selected_island);
    if (picked < uv_layout.islands) {
        if (extend && selected_uv_islands.contains(picked))
            selected_uv_islands.erase(picked);
        else
            selected_uv_islands.insert(picked);
    }
    selected_island = selected_uv_islands.empty()
                          ? std::numeric_limits<std::uint32_t>::max()
                      : selected_uv_islands.contains(picked)
                          ? picked
                          : *std::min_element(selected_uv_islands.begin(),
                                              selected_uv_islands.end());
    atlas_geometry_ready = false;
    if (selected_island == std::numeric_limits<std::uint32_t>::max()) {
        say("No island selected; Shift+click adds or removes islands");
        return;
    }
    const auto centre = uv_selection_centre();
    char buffer[128];
    std::snprintf(buffer, sizeof buffer,
                  "Island %u selected at %.3f, %.3f   Shift+click adds; G/R/S "
                  "transforms",
                  selected_island, static_cast<double>(centre[0]),
                  static_cast<double>(centre[1]));
    say(buffer);
}

// --- moving an island ------------------------------------------------------
// Modal, like the viewport's own G/R/S: the drag is live, Enter or a click
// keeps it, Esc puts it back, and the whole gesture is one undo step.
void Viewport::begin_island_transform(UvXf kind) {
    ensure_uv_layout();
    if (selected_island == std::numeric_limits<std::uint32_t>::max()) {
        say("Click an island in the atlas first");
        return;
    }
    const auto centre = uv_selection_centre();
    uv_xf_metrics_before = uv_island_metrics;
    uv_xf_centre = {centre[0], centre[1], 0.F};
    uv_xf = kind;
    uv_xf_axis = -1;
    uv_xf_numeric.clear();
    uv_xf_angle = 0.F;
    uv_handle_drag = false;
    int mx = 0, my = 0;
    formwright_sdl::mouse_state(&mx, &my);
    int sx = 0, sy = 0;
    scale_mouse(mx, my, sx, sy);
    atlas_uv_at(static_cast<float>(sx), static_cast<float>(sy), uv_xf_anchor_u,
                uv_xf_anchor_v);
    uv_xf_pointer_angle = std::atan2(uv_xf_anchor_v - uv_xf_centre.y,
                                     uv_xf_anchor_u - uv_xf_centre.x);
    // What the selected islands' UVs were, so Esc and undo restore them
    // exactly.
    uv_xf_before = {};
    std::vector<char> used(uv_vertices.size(), 0);
    for (std::size_t t = 0; t < uv_layout.triangle_islands.size(); ++t) {
        if (!uv_island_selected(uv_layout.triangle_islands[t]))
            continue;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto index = uv_path_indices[t * 3 + k];
            if (index < used.size())
                used[index] = 1;
        }
    }
    for (std::uint32_t i = 0; i < used.size(); ++i)
        if (used[i] != 0) {
            uv_xf_before.vertices.push_back(i);
            uv_xf_before.uvs.push_back({uv_vertices[i].u, uv_vertices[i].v});
        }
    say("Transform UV islands -- X/U or Y/V constrains; type a value; "
        "Enter keeps, Esc cancels. Ctrl snaps; Shift is precise");
}

void Viewport::update_island_transform(float px, float py) {
    if (uv_xf == UvXf::none || uv_xf_before.vertices.empty())
        return;
    float u = 0.F, v = 0.F;
    atlas_uv_at(px, py, u, v);
    dcc::UvIslandTransform transform;
    const auto mods = SDL_GetModState();
    const float precision = (mods & KMOD_SHIFT) != 0 ? .1F : 1.F;
    const bool snap = (mods & KMOD_CTRL) != 0;
    char *end{};
    const float typed = std::strtof(uv_xf_numeric.c_str(), &end);
    const bool numeric = !uv_xf_numeric.empty() &&
                         end != uv_xf_numeric.c_str() && *end == '\0' &&
                         std::isfinite(typed);
    float scale_u = 1.F, scale_v = 1.F;
    if (uv_xf == UvXf::move) {
        transform.move_u = (u - uv_xf_anchor_u) * precision;
        transform.move_v = (v - uv_xf_anchor_v) * precision;
        if (uv_xf_axis == 0)
            transform.move_v = 0;
        if (uv_xf_axis == 1)
            transform.move_u = 0;
        if (numeric) {
            transform.move_u = uv_xf_axis == 1 ? 0.F : typed;
            transform.move_v = uv_xf_axis == 1 ? typed : 0.F;
        } else if (snap) {
            transform.move_u = std::round(transform.move_u * 100.F) / 100.F;
            transform.move_v = std::round(transform.move_v * 100.F) / 100.F;
        }
    } else if (uv_xf == UvXf::rotate) {
        const float now = std::atan2(v - uv_xf_centre.y, u - uv_xf_centre.x);
        if (std::hypot(v - uv_xf_centre.y, u - uv_xf_centre.x) > 1e-6F) {
            float step = now - uv_xf_pointer_angle;
            step -= 6.2831853F * std::round(step / 6.2831853F);
            uv_xf_angle += step * precision;
            uv_xf_pointer_angle = now;
        }
        transform.turns = numeric ? typed * .017453292F : uv_xf_angle;
        if (snap && !numeric)
            transform.turns =
                std::round(transform.turns / .2617994F) * .2617994F;
    } else {
        const float from = std::hypot(uv_xf_anchor_u - uv_xf_centre.x,
                                      uv_xf_anchor_v - uv_xf_centre.y);
        const float to = std::hypot(u - uv_xf_centre.x, v - uv_xf_centre.y);
        float factor =
            numeric ? std::clamp(typed, -100.F, 100.F)
            : from > 1e-6F
                ? std::clamp(1.F + (to / from - 1.F) * precision, .01F, 100.F)
                : 1.F;
        if (snap && !numeric)
            factor = std::max(.1F, std::round(factor * 10.F) / 10.F);
        scale_u = uv_xf_axis == 1 ? 1.F : factor;
        scale_v = uv_xf_axis == 0 ? 1.F : factor;
    }
    const float cosine = std::cos(transform.turns),
                sine = std::sin(transform.turns);
    // Transform the union once: islands can share a corner at a single point.
    for (std::size_t i = 0; i < uv_xf_before.vertices.size(); ++i) {
        auto &vertex = uv_vertices[uv_xf_before.vertices[i]];
        const float du = (uv_xf_before.uvs[i][0] - uv_xf_centre.x) * scale_u;
        const float dv = (uv_xf_before.uvs[i][1] - uv_xf_centre.y) * scale_v;
        vertex.u = uv_xf_centre.x + du * cosine - dv * sine + transform.move_u;
        vertex.v = uv_xf_centre.y + du * sine + dv * cosine + transform.move_v;
    }
    uv_island_metrics = uv_xf_metrics_before;
    if (uv_xf == UvXf::scale)
        for (std::size_t i = 0; i < uv_island_metrics.size(); ++i)
            if (uv_island_selected(static_cast<std::uint32_t>(i)))
                uv_island_metrics[i].uv_area *=
                    std::abs(double(scale_u) * scale_v);
    apply_uv_vertices(uv_xf_before.vertices.front(),
                      uv_xf_before.vertices.back());
}

void Viewport::finish_island_transform(bool keep) {
    if (uv_xf == UvXf::none)
        return;
    if (keep) {
        record_uv_edit(uv_xf_before);
        // The islands themselves are unchanged by a rigid move, but where they
        // sit
        // -- and so the coverage and any overlap -- is not, so the layout is
        // asked for again on the next frame.
        uv_layout_ready = false;
        atlas_geometry_ready = false;
        say("Island placed   Ctrl+Z puts it back");
    } else {
        for (std::size_t i = 0; i < uv_xf_before.vertices.size(); ++i) {
            auto &vertex = uv_vertices[uv_xf_before.vertices[i]];
            vertex.u = uv_xf_before.uvs[i][0];
            vertex.v = uv_xf_before.uvs[i][1];
        }
        if (!uv_xf_before.vertices.empty())
            apply_uv_vertices(uv_xf_before.vertices.front(),
                              uv_xf_before.vertices.back());
        uv_island_metrics = uv_xf_metrics_before;
        say("Island put back");
    }
    uv_xf = UvXf::none;
    uv_handle_drag = false;
    uv_xf_before = {};
    uv_xf_metrics_before.clear();
}

void Viewport::record_uv_edit(UvEdit edit) {
    uv_undo.push_back(std::move(edit));
    uv_redo.clear();
    undo_kinds.push_back(UndoKind::uv);
    redo_kinds.clear();
    ++geometry_revision;
    uv_layout_ready = false;
    atlas_geometry_ready = false;
    paint_unsaved = true;
    adjust_open = false;
    adjust_object = -1;
    refresh_window_title();
}

bool Viewport::step_uv_edit(bool redo) {
    auto &from = redo ? uv_redo : uv_undo;
    auto &to = redo ? uv_undo : uv_redo;
    if (from.empty())
        return false;
    const auto &pending = from.back();
    if (pending.vertices.size() != pending.uvs.size() ||
        pending.slots.size() != pending.indices.size())
        return false;
    for (auto vertex : pending.vertices)
        if (vertex >= scene.vertices.size())
            return false;
    for (std::size_t i = 0; i < pending.slots.size(); ++i)
        if (pending.slots[i] >= scene.indices.size() ||
            pending.indices[i] >= scene.vertices.size())
            return false;
    auto edit = std::move(from.back());
    from.pop_back();
    for (std::size_t i = 0; i < edit.vertices.size(); ++i) {
        auto &vertex = scene.vertices[edit.vertices[i]];
        std::swap(vertex.u, edit.uvs[i][0]);
        std::swap(vertex.v, edit.uvs[i][1]);
    }
    for (std::size_t i = 0; i < edit.slots.size(); ++i)
        std::swap(scene.indices[edit.slots[i]], edit.indices[i]);
    if (!edit.vertices.empty()) {
        const auto [first, last] =
            std::minmax_element(edit.vertices.begin(), edit.vertices.end());
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferSubData(
            GL_ARRAY_BUFFER,
            static_cast<GLintptr>(*first * sizeof(dcc::PreviewVertex)),
            static_cast<GLsizeiptr>((*last - *first + 1) *
                                    sizeof(dcc::PreviewVertex)),
            scene.vertices.data() + *first);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    if (!edit.slots.empty()) {
        const auto [first, last] =
            std::minmax_element(edit.slots.begin(), edit.slots.end());
        glBindVertexArray(vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER,
                        static_cast<GLintptr>(*first * sizeof(std::uint32_t)),
                        static_cast<GLsizeiptr>((*last - *first + 1) *
                                                sizeof(std::uint32_t)),
                        scene.indices.data() + *first);
        glBindVertexArray(0);
    }
    for (const auto &seam : edit.seams_added)
        persist_seam(seam.p0, seam.p1, true);
    for (const auto &seam : edit.seams_removed)
        persist_seam(seam.p0, seam.p1, false);
    if (!edit.seams_added.empty() || !edit.seams_removed.empty()) {
        std::swap(edit.seams_added, edit.seams_removed);
        marked_uv_seams.clear();
        uv_path_preview.clear();
        uv_path_segments.clear();
        uv_path_has_anchor = false;
    }
    to.push_back(std::move(edit));
    ++geometry_revision;
    uv_layout_ready = false;
    atlas_geometry_ready = false;
    selected_island = std::numeric_limits<std::uint32_t>::max();
    selected_uv_islands.clear();
    paint_unsaved = true;
    refresh_window_title();
    return true;
}

void Viewport::clear_selected_uvs() {
    if (sculpt_on || paint.painting()) {
        say("Leave Sculpt or Paint before clearing UVs");
        return;
    }
    if (cursor < 0 || cursor >= object_count()) {
        say("Select a mesh before clearing UVs");
        return;
    }
    const auto source = static_cast<std::size_t>(cursor);
    const auto node = scene.objects[source];
    if (!node.draw_count || object_deleted[source]) {
        say("Select a mesh before clearing UVs");
        return;
    }
    cancel_uv_unwrap();
    finish_island_transform(false);
    set_seam_tool(false);
    uv_path_segments.clear();
    dcc::PreviewScene part;
    std::vector<dcc::PreviewSeam> removed_seams, remaining_seams;
    bool changed = false, aborted = false;
    // A private draw/vertex copy preserves other objects that share mesh data.
    run_blocking(
        "Clear UVs",
        [&](LoadState &state) {
            state.set_stage("Clearing the selected mesh's UV layout");
            std::unordered_map<std::uint32_t, std::uint32_t> remap;
            for (std::size_t d = node.first_draw;
                 d < node.first_draw + node.draw_count; ++d) {
                auto draw = scene.draws[d];
                const auto start = draw.first_index;
                draw.first_index =
                    static_cast<std::uint32_t>(part.indices.size());
                for (std::size_t i = 0; i < draw.index_count; ++i) {
                    if (i % 8192 == 0 && state.cancel) {
                        aborted = true;
                        return;
                    }
                    const auto original = scene.indices[start + i];
                    const auto [at, inserted] = remap.emplace(
                        original,
                        static_cast<std::uint32_t>(part.vertices.size()));
                    if (inserted) {
                        auto v = scene.vertices[original];
                        changed = changed || v.u != 0 || v.v != 0;
                        v.u = 0;
                        v.v = 0;
                        part.vertices.push_back(v);
                    }
                    part.indices.push_back(at->second);
                }
                part.draws.push_back(std::move(draw));
            }
            if (!scene.seams.empty()) {
                std::unordered_set<MarkedUvEdge, MarkedUvEdgeHash> edges;
                edges.reserve(part.indices.size());
                for (std::size_t t = 0; t + 2 < part.indices.size(); t += 3)
                    for (std::size_t c = 0; c < 3; ++c)
                        edges.insert(marked_uv_edge(
                            part.vertices[part.indices[t + c]].position,
                            part.vertices[part.indices[t + (c + 1) % 3]]
                                .position));
                for (const auto &seam : scene.seams) {
                    if (edges.contains(marked_uv_edge(seam.p0, seam.p1)))
                        removed_seams.push_back(seam);
                    else
                        remaining_seams.push_back(seam);
                }
            }
            aborted = state.cancel.load();
        },
        true);
    if (aborted) {
        say("UV clearing cancelled; mesh unchanged");
        return;
    }
    if (!changed && removed_seams.empty()) {
        say("This mesh has no UV layout or seam marks to clear");
        return;
    }
    begin_undo_group();
    if (changed) {
        GeometryMark mark{};
        bool valid = false;
        if (!write_object_geometry(cursor, part, mark, valid, false)) {
            end_undo_group();
            return;
        }
        geometry_undo.push_back({cursor, node.first_draw, node.draw_count});
        geometry_redo.clear();
        undo_kinds.push_back(UndoKind::geometry);
        redo_kinds.clear();
    }
    if (!removed_seams.empty()) {
        UvEdit edit;
        edit.seams_removed = std::move(removed_seams);
        scene.seams = std::move(remaining_seams);
        seam_marks_dirty = true;
        displayed_seams_dirty = true;
        record_uv_edit(std::move(edit));
    }
    end_undo_group();
    uv_redo.clear();
    marked_uv_seams.clear();
    uv_path_preview.clear();
    uv_path_segments.clear();
    uv_layout_ready = false;
    atlas_geometry_ready = false;
    selected_island = std::numeric_limits<std::uint32_t>::max();
    selected_uv_islands.clear();
    paint_unsaved = true;
    adjust_open = false;
    adjust_object = -1;
    refresh_window_title();
    say("Cleared UVs of " + node.name +
        " and seam marks; texture mapping reset. Ctrl+Z undoes");
}

// The working UVs go to the scene and to the GPU. Only the span the edit
// touched is re-uploaded, so dragging an island on a dense mesh does not push
// the whole vertex buffer every frame.
void Viewport::apply_uv_vertices(std::uint32_t first, std::uint32_t last) {
    if (uv_vertices.size() != scene.vertices.size() || first > last ||
        last >= scene.vertices.size())
        return;
    for (std::uint32_t i = first; i <= last; ++i) {
        scene.vertices[i].u = uv_vertices[i].u;
        scene.vertices[i].v = uv_vertices[i].v;
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferSubData(GL_ARRAY_BUFFER,
                    static_cast<GLintptr>(first * sizeof(dcc::PreviewVertex)),
                    static_cast<GLsizeiptr>((last - first + 1) *
                                            sizeof(dcc::PreviewVertex)),
                    scene.vertices.data() + first);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    uv_diagnostics_ready = false;
    uv_diagnostics_uploaded = false;
    // The atlas draws from its own buffers, so they follow the same edit.
    if (atlas_vbo != 0 && atlas_geometry_ready) {
        auto atlas = dcc::build_uv_atlas_geometry(
            uv_vertices, uv_path_indices, uv_layout,
            std::span<const std::array<dcc::Vec3, 2>>{});
        for (std::size_t e = 0;
             e < uv_layout.edges.size() && e * 2 + 1 < atlas.lines.size(); ++e)
            if (uv_island_selected(uv_layout.edges[e].island)) {
                atlas.lines[e * 2][2] += 3.F;
                atlas.lines[e * 2 + 1][2] += 3.F;
            }
        glBindBuffer(GL_ARRAY_BUFFER, atlas_line_vbo);
        glBufferSubData(GL_ARRAY_BUFFER, 0,
                        static_cast<GLsizeiptr>(
                            std::min<std::size_t>(atlas.lines.size(),
                                                  static_cast<std::size_t>(
                                                      atlas_line_vertices)) *
                            sizeof(std::array<float, 3>)),
                        atlas.lines.data());
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
}

void Viewport::ensure_uv_layout() {
    const int object = uv_layout_target();
    if (uv_layout_ready && uv_layout_object == object &&
        uv_layout_revision == geometry_revision)
        return;
    displayed_seams_dirty = true;
    uv_layout = {};
    uv_island_metrics.clear();
    uv_diagnostics_ready = false;
    uv_diagnostics_uploaded = false;
    uv_seams = {};
    marked_uv_seams.clear();
    uv_layout_coverage = 0.F;
    uv_coverage_grid.clear();
    if (uv_layout_object != object) {
        selected_island = std::numeric_limits<std::uint32_t>::max();
        selected_uv_islands.clear();
    }
    uv_layout_object = object;
    uv_layout_revision = geometry_revision;
    uv_layout_ready = true;
    // The atlas view draws this layout, so it is rebuilt with the layout
    // rather than every frame.
    atlas_geometry_ready = false;
    uv_path_graph = {};
    uv_path_graph_ready = false;
    uv_path_indices.clear();
    uv_vertices.clear();
    uv_path_hover_valid = false;
    auto indices = object_indices(scene, object);
    if (indices.size() < 3)
        return;
    // A mark belongs to the object it was made on. They are stored as bare
    // position pairs with no owner, so "belongs to" is decided here: a mark
    // counts only where this object actually has that edge. Without it, the
    // marks of a deleted object were adopted by whichever object came next.
    std::unordered_set<MarkedUvEdge, MarkedUvEdgeHash> object_edges;
    object_edges.reserve(indices.size());
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
        for (std::size_t k = 0; k < 3; ++k) {
            const auto a = indices[t + k], b = indices[t + (k + 1) % 3];
            if (a < scene.vertices.size() && b < scene.vertices.size())
                object_edges.insert(marked_uv_edge(
                    scene.vertices[a].position, scene.vertices[b].position));
        }
    for (const auto &seam : scene.seams) {
        const auto key = marked_uv_edge(seam.p0, seam.p1);
        if (object_edges.contains(key))
            marked_uv_seams.insert(key);
    }
    // Kept rather than rebuilt per query: picking an island, moving one and
    // drawing the atlas all read these, and each copy of a dense mesh is
    // megabytes.
    uv_vertices = scene_seam_vertices(scene);
    try {
        // The layout alone. The seam map pairs the two sides of every cut,
        // which nothing on this path needs -- the layout already says which
        // borders are cuts and where they run in 3D -- and deriving it here
        // cost as much again as the layout itself, which is what made entering
        // the mode stall.
        uv_layout = dcc::build_uv_island_layout(uv_vertices, indices);
    } catch (const std::exception &error) {
        say(std::string("UV layout unavailable: ") + error.what());
        return;
    }
    uv_layout_coverage = uv_atlas_coverage(scene, indices, &uv_coverage_grid);
    uv_path_indices = std::move(indices);
    uv_island_metrics =
        dcc::measure_uv_islands(uv_vertices, uv_path_indices,
                                uv_layout.triangle_islands, uv_layout.islands);
}

// A conformal unwrap on its worker. The inputs are copies, so the scene can
// change underneath; the result is applied only if the object and the
// geometry revision are still the ones it was taken from.
struct UvUnwrapJob {
    int object = -1;
    std::uint64_t revision = 0;
    std::string name;
    std::string method_name;
    std::vector<dcc::PreviewSeam> seams;
    std::vector<std::size_t> slots;
    std::vector<std::uint32_t> local_of;
    dcc::ChartUnwrap result;
    // Said after the chart count: which start a "both" run kept.
    std::string detail;
    std::string error;
    std::atomic<int> permille{0};
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    int shown_percent = -1;
    std::chrono::steady_clock::time_point started{};
    std::jthread worker; // last, so it is joined before the rest goes
};

namespace {
// The selected object's triangles over its own vertex list, which is what an
// unwrap takes; `local_of` maps back to the scene's vertices, and `slots`
// says which scene indices the triangles came from.
struct UnwrapInput {
    std::vector<std::size_t> slots;
    std::vector<dcc::SeamVertex> vertices;
    std::vector<std::uint32_t> local_indices;
    std::vector<std::uint32_t> local_of;
    std::vector<std::array<dcc::Vec3, 2>> cuts;
};
} // namespace

// The merged unwrap from one start, or from both with the one with fewer
// islands kept (a tie keeps the smooth start, the quicker). `progress` sees
// 0..1 across both runs; a cancelled run comes back empty, as every unwrap
// does.
dcc::ChartUnwrap
Viewport::run_merged_unwrap(std::span<const dcc::SeamVertex> vertices,
                            std::span<const std::uint32_t> indices,
                            std::span<const std::array<dcc::Vec3, 2>> cuts,
                            std::uint32_t resolution, UnwrapSeeds seeds,
                            const std::function<bool(float)> &progress,
                            std::string &detail) {
    using Seeds = dcc::MergedUnwrapOptions::Seeds;
    const auto run = [&](Seeds from, float lo, float hi) {
        dcc::MergedUnwrapOptions options;
        options.seeds = from;
        return dcc::unwrap_merged(
            vertices, indices, cuts, resolution,
            [&](float f) { return progress(lo + (hi - lo) * f); }, options);
    };
    if (seeds == Viewport::UnwrapSeeds::smooth)
        return run(Seeds::axis, 0.F, 1.F);
    if (seeds == Viewport::UnwrapSeeds::bumpy)
        return run(Seeds::xatlas, 0.F, 1.F);
    auto smooth = run(Seeds::axis, 0.F, 0.4F);
    auto bumpy = run(Seeds::xatlas, 0.4F, 1.F);
    if (smooth.charts == 0 || bumpy.charts == 0) {
        detail = smooth.charts != 0  ? " (smooth start)"
                 : bumpy.charts != 0 ? " (bumpy start)"
                                     : "";
        return smooth.charts != 0 ? std::move(smooth) : std::move(bumpy);
    }
    const bool keep_smooth = smooth.charts <= bumpy.charts;
    char said[96];
    std::snprintf(said, sizeof said, " (kept the %s start; the %s gave %zu)",
                  keep_smooth ? "smooth" : "bumpy",
                  keep_smooth ? "bumpy" : "smooth",
                  keep_smooth ? bumpy.charts : smooth.charts);
    detail = said;
    return keep_smooth ? std::move(smooth) : std::move(bumpy);
}
void Viewport::ask_unwrap_seeds(bool for_export) {
    if (uv_unwrap_job) {
        say("An unwrap is still running -- Esc cancels it");
        return;
    }
    if (cursor < 0 || cursor >= object_count()) {
        say("Select a mesh object before unwrapping");
        return;
    }
    confirm_open = true;
    confirm_unwrap = true;
    confirm_for_export = for_export;
    // A copy already made is refreshed in place, and the dialog says so --
    // with its paint layers, which the refresh replaces.
    std::string refresh;
    if (for_export && engine_into_scene && engine_refresh_target >= 0) {
        const auto &copy =
            scene.objects[static_cast<std::size_t>(engine_refresh_target)]
                .name;
        refresh = copy + " exists: this refreshes it in place, and Ctrl+Z "
                         "restores it. ";
        if (const auto layers = game_copy_layers(engine_refresh_target);
            layers > 0)
            refresh +=
                "Its " + std::to_string(layers) +
                (layers == 1 ? " paint layer is" : " paint layers are") +
                " carried onto its new UVs; on Base the new bake shows "
                "wherever Base was not painted. ";
    }
    confirm_reason =
        refresh +
        std::string(!for_export ? "Merges automatic charts into far fewer "
                                  "islands. "
                    : engine_into_scene && engine_refresh_target >= 0
                        ? "Decimates to the triangle budget below, unwraps "
                          "with Fewer-Islands Unwrap, bakes colour, "
                          "roughness, metallic and normals at the texture "
                          "size below, and puts the result in the copy, "
                          "ready to paint. "
                    : engine_into_scene
                        ? "Decimates to the triangle budget below, unwraps "
                          "with Fewer-Islands Unwrap, bakes colour, "
                          "roughness, metallic and normals at the texture "
                          "size below, and adds the result beside the "
                          "original, ready to paint. "
                        : "Decimates to the triangle budget below, unwraps "
                          "with Fewer-Islands Unwrap, bakes colour, "
                          "roughness, metallic, normals, AO and height at "
                          "the texture size below, and writes glTF. ") +
        "A size per metre (256/m and on) picks the texture size that "
        "gives the surface that many texels per metre. " +
        "Smooth shapes start best from Smart UV's charts and finish "
        "quickest; bumpy ones from xatlas's. Try both runs the two and "
        "keeps the one with fewer islands, taking about twice as long.";
    confirm_note.clear();
    confirm_focus = 0;
    confirm_hover = -1;
}

void Viewport::unwrap_selected(dcc::UvUnwrapMethod method,
                               std::optional<UnwrapSeeds> merged) {
    if (uv_unwrap_job) {
        say("An unwrap is still running -- Esc cancels it");
        return;
    }
    if (cursor < 0 || cursor >= object_count()) {
        say("Select a mesh object before unwrapping");
        return;
    }
    UnwrapInput in;
    auto &slots = in.slots;
    const auto &node = scene.objects[static_cast<std::size_t>(cursor)];
    for (std::size_t di = node.first_draw;
         di < std::min<std::size_t>(node.first_draw + node.draw_count,
                                    scene.draws.size());
         ++di) {
        const auto &draw = scene.draws[di];
        const auto first =
            std::min<std::size_t>(draw.first_index, scene.indices.size());
        const auto count = std::min<std::size_t>(draw.index_count,
                                                 scene.indices.size() - first);
        for (std::size_t i = 0; i < count; ++i)
            slots.push_back(first + i);
    }
    if (slots.size() < 3 || slots.size() % 3 != 0) {
        say("Selected object has no triangles to unwrap");
        return;
    }
    auto &vertices = in.vertices;
    auto &local_indices = in.local_indices;
    auto &local_of = in.local_of;
    std::map<std::uint32_t, std::uint32_t> local_index;
    local_indices.reserve(slots.size());
    for (const auto slot : slots) {
        const auto source = scene.indices[slot];
        if (source >= scene.vertices.size()) {
            say("Selected object references a vertex it does not have");
            return;
        }
        const auto [it, inserted] = local_index.emplace(
            source, static_cast<std::uint32_t>(vertices.size()));
        if (inserted) {
            const auto &vertex = scene.vertices[source];
            vertices.push_back({vertex.position, vertex.u, vertex.v});
            local_of.push_back(source);
        }
        local_indices.push_back(it->second);
    }
    // Only this object's own marks cut it, for the reason ensure_uv_layout
    // gives: a seam is a bare pair of positions, and the mesh that has that
    // edge is what makes it this object's.
    std::unordered_set<MarkedUvEdge, MarkedUvEdgeHash> object_edges;
    object_edges.reserve(local_indices.size());
    for (std::size_t t = 0; t + 2 < local_indices.size(); t += 3)
        for (std::size_t k = 0; k < 3; ++k)
            object_edges.insert(marked_uv_edge(
                vertices[local_indices[t + k]].position,
                vertices[local_indices[t + (k + 1) % 3]].position));
    for (const auto &mark : scene.seams)
        if (object_edges.contains(marked_uv_edge(mark.p0, mark.p1)))
            in.cuts.push_back({mark.p0, mark.p1});

    if (merged || method != dcc::UvUnwrapMethod::smart_project) {
        auto job = std::make_shared<UvUnwrapJob>();
        job->object = cursor;
        job->revision = geometry_revision;
        job->seams = scene.seams;
        job->name = node.name;
        job->method_name = merged ? "Fewer-Islands Unwrap"
                           : method == dcc::UvUnwrapMethod::strict_seams
                               ? "Unwrap Along Seams"
                               : "Auto Chart Unwrap";
        job->slots = std::move(in.slots);
        job->local_of = std::move(in.local_of);
        job->started = std::chrono::steady_clock::now();
        const auto resolution = static_cast<std::uint32_t>(
            kPaintResolutions[static_cast<std::size_t>(
                paint_resolution_choice)]);
        // The worker holds the job's state by plain pointer: the jthread is
        // the job's last member, so it is joined before any of that goes.
        auto *state = job.get();
        job->worker = std::jthread([state, resolution, method, merged,
                                    input = std::move(in)] {
            try {
                const auto progress = [state](float fraction) {
                    state->permille.store(static_cast<int>(fraction * 1000.F));
                    return !state->cancel.load();
                };
                if (merged) {
                    state->result = run_merged_unwrap(
                        input.vertices, input.local_indices, input.cuts,
                        resolution, *merged, progress, state->detail);
                } else
                    state->result =
                        method == dcc::UvUnwrapMethod::strict_seams
                            ? dcc::unwrap_seams_strict(
                                  input.vertices, input.local_indices,
                                  input.cuts, resolution, progress)
                            : dcc::unwrap_xatlas(
                                  input.vertices, input.local_indices,
                                  input.cuts, resolution, progress);
            } catch (const std::exception &error) {
                state->error = error.what();
            }
            state->done.store(true);
        });
        uv_unwrap_job = std::move(job);
        say(uv_unwrap_job->method_name + ": " + uv_unwrap_job->name +
            "...   Esc cancels");
        return;
    }
    dcc::ChartUnwrap unwrap;
    try {
        unwrap = dcc::unwrap_charts(vertices, local_indices, in.cuts);
    } catch (const std::exception &error) {
        say(std::string("Unwrap failed: ") + error.what());
        return;
    }
    if (unwrap.charts == 0 || unwrap.indices.size() != slots.size()) {
        say("Selected object is degenerate; could not unwrap");
        return;
    }
    apply_unwrap(unwrap, slots, local_of);
    say("Unwrapped " + node.name + " into " + std::to_string(unwrap.charts) +
        " chart(s)");
}

void Viewport::cancel_uv_unwrap() {
    if (!uv_unwrap_job)
        return;
    uv_unwrap_job->cancel.store(true);
    uv_unwrap_job.reset(); // joins the worker, which stops at its next report
    say("Unwrap cancelled");
}

void Viewport::poll_uv_unwrap() {
    if (!uv_unwrap_job)
        return;
    auto &job = *uv_unwrap_job;
    if (!job.done.load()) {
        const int percent = job.permille.load() / 10;
        if (percent != job.shown_percent) {
            job.shown_percent = percent;
            say(job.method_name + ": " + job.name + "... " +
                std::to_string(percent) + "%   Esc cancels");
        }
        return;
    }
    const auto job_owner = std::move(uv_unwrap_job);
    const auto seconds = std::chrono::duration<double>(
                             std::chrono::steady_clock::now() - job.started)
                             .count();
    if (!job.error.empty()) {
        say("Unwrap failed: " + job.error);
        return;
    }
    // The scene may have moved on while the worker ran: a sculpt committed,
    // an object deleted. The slots and vertex numbers would then name
    // something else.
    if (job.object >= object_count() || job.revision != geometry_revision ||
        job.seams != scene.seams ||
        scene.objects[static_cast<std::size_t>(job.object)].name != job.name) {
        say(job.method_name + " discarded: " + job.name +
            " changed while it ran");
        return;
    }
    if (job.result.charts == 0 ||
        job.result.indices.size() != job.slots.size()) {
        say(job.method_name + " could not unwrap " + job.name);
        return;
    }
    apply_unwrap(job.result, job.slots, job.local_of);
    char took[32];
    std::snprintf(took, sizeof took, "%.1f", seconds);
    say(job.method_name + ": " + job.name + " into " +
        std::to_string(job.result.charts) + " chart(s) in " + took + " s" +
        job.detail);
}

void Viewport::apply_unwrap(const dcc::ChartUnwrap &unwrap,
                            const std::vector<std::size_t> &slots,
                            const std::vector<std::uint32_t> &local_of) {
    UvEdit before;
    before.vertices = local_of;
    before.slots = slots;
    for (auto vertex : local_of)
        before.uvs.push_back(
            {scene.vertices[vertex].u, scene.vertices[vertex].v});
    for (auto slot : slots)
        before.indices.push_back(scene.indices[slot]);
    // The first output vertex for a scene vertex takes it over; the rest are
    // copies, because a vertex on a cut carries one UV per chart it belongs
    // to.
    std::vector<std::uint32_t> scene_of(unwrap.vertices.size(), 0);
    std::vector<char> claimed(scene.vertices.size(), 0);
    for (std::size_t i = 0; i < unwrap.vertices.size(); ++i) {
        const auto source = local_of[unwrap.source[i]];
        if (claimed[source] == 0) {
            claimed[source] = 1;
            scene.vertices[source].u = unwrap.vertices[i].u;
            scene.vertices[source].v = unwrap.vertices[i].v;
            scene_of[i] = source;
        } else {
            auto copy = scene.vertices[source];
            copy.u = unwrap.vertices[i].u;
            copy.v = unwrap.vertices[i].v;
            scene_of[i] = static_cast<std::uint32_t>(scene.vertices.size());
            scene.vertices.push_back(copy);
            // A seam's copy keeps its vertex's voxel paint.
            if (!scene.vertex_materials.empty()) {
                dcc::fit_vertex_materials(scene);
                scene.vertex_materials.back() =
                    source < scene.vertex_materials.size()
                        ? scene.vertex_materials[source]
                        : dcc::PreviewVertexMaterial{};
            }
        }
    }
    for (std::size_t i = 0; i < slots.size(); ++i)
        scene.indices[slots[i]] = scene_of[unwrap.indices[i]];
    // Both buffers: the copies above are new vertices, and the triangles now
    // name them. Re-uploading only the positions would leave the GPU drawing
    // the old indices, so the model and the atlas would disagree.
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(scene.vertices.size() *
                                         sizeof(dcc::PreviewVertex)),
                 scene.vertices.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(vao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(scene.indices.size() * sizeof(std::uint32_t)),
        scene.indices.data(), GL_STATIC_DRAW);
    glBindVertexArray(0);
    uv_layout_ready = false;
    selected_island = std::numeric_limits<std::uint32_t>::max();
    selected_uv_islands.clear();
    record_uv_edit(std::move(before));
}

// The seam path's edge graph, built on first use of the tool rather than with
// the layout above. `I` is a display toggle and most of the time nobody
// follows it with a path, so the overlay should not pay for a graph it does
// not read -- on a 25.6k-triangle mesh that is 26ms of the layout's 418.
// ensure_uv_layout clears the ready flag whenever the object or the geometry
// revision moves, so a change mid-tool still rebuilds before the next query.
void Viewport::ensure_uv_path_graph() {
    ensure_uv_layout();
    if (uv_path_graph_ready)
        return;
    uv_path_graph_ready = true;
    if (uv_path_indices.size() < 3)
        return;
    try {
        // Use only this object's vertices. The scene can contain millions of
        // unrelated corners; welding them is costly and can choose another
        // object's coincident position as this mesh's seam endpoint.
        auto used = uv_path_indices;
        std::sort(used.begin(), used.end());
        used.erase(std::unique(used.begin(), used.end()), used.end());
        uv_path_local.assign(scene.vertices.size(),
                             std::numeric_limits<std::uint32_t>::max());
        std::vector<dcc::SeamVertex> vertices;
        vertices.reserve(used.size());
        for (auto raw : used) {
            uv_path_local[raw] = static_cast<std::uint32_t>(vertices.size());
            const auto &v = scene.vertices[raw];
            vertices.push_back({v.position, v.u, v.v});
        }
        std::vector<std::uint32_t> indices;
        indices.reserve(uv_path_indices.size());
        for (auto raw : uv_path_indices)
            indices.push_back(uv_path_local[raw]);
        uv_path_graph = dcc::UvPathGraph(vertices, indices);
    } catch (const std::exception &error) {
        uv_path_graph = {};
        uv_path_local.clear();
        say(std::string("Seam path unavailable: ") + error.what());
    }
}

std::vector<dcc::UvPathEdge>
Viewport::seam_path_between(std::uint32_t start,
                            std::uint32_t destination) const {
    if (start >= uv_path_local.size() || destination >= uv_path_local.size())
        return {};
    return uv_path_graph.shortest_path(uv_path_local[start],
                                       uv_path_local[destination]);
}

void Viewport::persist_seam(dcc::Vec3 p0, dcc::Vec3 p1, bool clear) {
    displayed_seams_dirty = true;
    const auto key = marked_uv_edge(p0, p1);
    const auto same = [&](const dcc::PreviewSeam &seam) {
        return marked_uv_edge(seam.p0, seam.p1) == key;
    };
    scene.seams.erase(
        std::remove_if(scene.seams.begin(), scene.seams.end(), same),
        scene.seams.end());
    if (!clear)
        scene.seams.push_back({p0, p1});
    seam_marks_dirty = true;
}

void Viewport::flush_seam_marks() {
    if (!seam_marks_dirty)
        return;
    seam_marks_dirty = false;
    try {
        dcc::Project marks;
        marks.seams = scene.seams;
        marks.seam_source = seam_source;
        dcc::save_project_atomic(seam_path, marks);
    } catch (const std::exception &error) {
        say(std::string("Seam mark not saved: ") + error.what());
    }
}

// What the unwrap is, in one line. A mesh with no UVs has to say so: an empty
// overlay and a broken overlay look identical on screen.
std::string Viewport::uv_layout_summary() {
    if (uv_layout_object < 0)
        return std::string("No object selected");
    const auto &name =
        scene.objects[static_cast<std::size_t>(uv_layout_object)].name;
    if (uv_layout.textured_triangles == 0)
        return name + " has no UV layout to show";
    std::size_t open = 0, cut_sides = 0;
    std::set<std::uint32_t> bordered;
    for (const auto &edge : uv_layout.edges) {
        if (edge.seam)
            ++cut_sides;
        else
            ++open;
        bordered.insert(edge.island);
    }
    char buffer[224];
    // A cut has a border on each island it separates, so the count of cuts is
    // half the borders that are seams.
    std::snprintf(buffer, sizeof buffer,
                  "%s: %zu island(s), %zu seam edges, %zu open edges, %.0f%% "
                  "of the atlas",
                  name.c_str(), uv_layout.islands, cut_sides / 2, open,
                  static_cast<double>(uv_layout_coverage) * 100.0);
    std::string note{buffer};
    // Islands whose borders are covered by an overlapping twin. Worth naming:
    // it is why the atlas view will show fewer outlines than there are
    // islands.
    if (bordered.size() < uv_layout.islands)
        note += "  (" + std::to_string(uv_layout.islands - bordered.size()) +
                " overlapped, borders hidden)";
    return note;
}

bool Viewport::mark_uv_edge_at(int mx, int my) {
    ensure_uv_layout();
    if (uv_layout_object < 0 || uv_layout.edges.empty())
        return false;
    if (models_dirty)
        rebuild_models();
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    const auto &model =
        object_model[static_cast<std::size_t>(uv_layout_object)];
    float best = std::numeric_limits<float>::max();
    dcc::Vec3 best_a{}, best_b{};
    for (const auto &edge : uv_layout.edges) {
        const auto a = mat4_point(model, edge.p0),
                   b = mat4_point(model, edge.p1);
        const auto delta = sub(b, a);
        const float length = std::sqrt(dot(delta, delta));
        if (!(length > 1e-6F))
            continue;
        constexpr int samples = 16;
        for (int i = 0; i <= samples; ++i) {
            const float t =
                static_cast<float>(i) / static_cast<float>(samples);
            const auto point = add(a, scale(delta, t));
            const float ray_t = dot(sub(point, origin), direction);
            if (ray_t < 0.F)
                continue;
            const auto miss = sub(point, add(origin, scale(direction, ray_t)));
            const float miss_distance = std::sqrt(dot(miss, miss));
            if (miss_distance < best) {
                best = miss_distance;
                best_a = edge.p0;
                best_b = edge.p1;
            }
        }
    }
    if (!(best < 0.20F))
        return false;
    const auto key = marked_uv_edge(best_a, best_b);
    const auto [it, inserted] = marked_uv_seams.insert(key);
    if (!inserted) {
        marked_uv_seams.erase(it);
        persist_seam(best_a, best_b, true);
    } else
        persist_seam(best_a, best_b, false);
    say(inserted ? "UV seam marked (Ctrl+Shift-click to toggle)"
                 : "UV seam mark cleared");
    show_uv_islands = true;
    return true;
}

bool Viewport::uv_path_vertex_at(int mx, int my, std::uint32_t &picked,
                                 dcc::Vec3 *world) {
    ensure_uv_path_graph();
    if (uv_layout_object < 0 || uv_path_indices.size() < 3 ||
        uv_path_graph.empty())
        return false;
    if (models_dirty)
        rebuild_models();
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    const auto &model =
        object_model[static_cast<std::size_t>(uv_layout_object)];
    if (uv_path_world.size() != uv_path_graph.corner_count() ||
        uv_path_world_revision != geometry_revision ||
        uv_path_world_object != uv_layout_object ||
        uv_path_world_model.m != model.m) {
        uv_path_world.assign(uv_path_graph.corner_count(), {});
        for (const auto raw : uv_path_indices)
            if (raw < scene.vertices.size())
                uv_path_world[uv_path_local[raw]] =
                    mat4_point(model, scene.vertices[raw].position);
        uv_path_world_revision = geometry_revision;
        uv_path_world_object = uv_layout_object;
        uv_path_world_model = model;
    }
    const auto &world_of = uv_path_world;
    const auto vertex_world = [&](std::uint32_t raw) {
        return world_of[uv_path_local[raw]];
    };
    // One sweep over the object's triangles answers both questions: which
    // triangle the pointer is over, and how far away the surface is along
    // every candidate's own ray (the occlusion test below).
    float hit_t = std::numeric_limits<float>::max();
    std::size_t hit_tri = std::numeric_limits<std::size_t>::max();
    for (std::size_t t = 0; t + 2 < uv_path_indices.size(); t += 3) {
        const auto i0 = uv_path_indices[t], i1 = uv_path_indices[t + 1],
                   i2 = uv_path_indices[t + 2];
        if (i0 >= scene.vertices.size() || i1 >= scene.vertices.size() ||
            i2 >= scene.vertices.size())
            continue;
        float surface_t = 0.F;
        if (ray_hits_triangle(origin, direction, vertex_world(i0),
                              vertex_world(i1), vertex_world(i2), surface_t) &&
            surface_t < hit_t) {
            hit_t = surface_t;
            hit_tri = t;
        }
    }
    const float radius_sq = kUvPickRadiusPx * kUvPickRadiusPx;
    const auto screen_distance_sq = [&](std::uint32_t raw, float &out) {
        float sx = 0.F, sy = 0.F;
        if (!project_to_screen(vertex_world(raw), sx, sy))
            return false;
        const float dx = sx - static_cast<float>(mx),
                    dy = sy - static_cast<float>(my);
        out = dx * dx + dy * dy;
        return true;
    };
    if (hit_tri != std::numeric_limits<std::size_t>::max()) {
        // On the surface: the cursor-nearest corner of the triangle it is
        // over. No radius applies -- clicking the middle of a huge face still
        // has to mean one of its corners, the way it does in Blender.
        float best = std::numeric_limits<float>::max();
        std::uint32_t best_index = 0;
        bool found = false;
        for (int k = 0; k < 3; ++k) {
            const auto raw =
                uv_path_indices[hit_tri + static_cast<std::size_t>(k)];
            float d = 0.F;
            if (!screen_distance_sq(raw, d) || d >= best)
                continue;
            best = d;
            best_index = raw;
            found = true;
        }
        if (found) {
            picked = best_index;
            if (world != nullptr)
                *world = vertex_world(best_index);
            return true;
        }
    }
    // Off the silhouette. Nearest on screen wins, but only among vertices the
    // surface does not stand in front of; the eye-to-vertex ray may not meet
    // the mesh meaningfully closer than the vertex itself, with a relative
    // tolerance so a vertex's own faces never occlude it.
    struct Candidate {
        float distance_sq;
        std::uint32_t index;
    };
    std::vector<Candidate> candidates;
    for (const auto raw : uv_path_indices) {
        if (raw >= scene.vertices.size())
            continue;
        float d = 0.F;
        if (screen_distance_sq(raw, d) && d <= radius_sq)
            candidates.push_back({d, raw});
    }
    if (candidates.empty())
        return false;
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate &a, const Candidate &b) {
                  return a.distance_sq != b.distance_sq
                             ? a.distance_sq < b.distance_sq
                             : a.index < b.index;
              });
    for (const auto &candidate : candidates) {
        const auto point = vertex_world(candidate.index);
        const auto to_vertex = sub(point, origin);
        const float span = std::sqrt(dot(to_vertex, to_vertex));
        if (span > 1e-6F) {
            const auto ray = scale(to_vertex, 1.F / span);
            const float epsilon = std::max(1e-5F, span * 1e-3F);
            bool blocked = false;
            for (std::size_t t = 0; t + 2 < uv_path_indices.size() && !blocked;
                 t += 3) {
                const auto i0 = uv_path_indices[t],
                           i1 = uv_path_indices[t + 1],
                           i2 = uv_path_indices[t + 2];
                if (i0 >= scene.vertices.size() ||
                    i1 >= scene.vertices.size() || i2 >= scene.vertices.size())
                    continue;
                float blocker_t = 0.F;
                if (ray_hits_triangle(origin, ray, vertex_world(i0),
                                      vertex_world(i1), vertex_world(i2),
                                      blocker_t) &&
                    blocker_t < span - epsilon)
                    blocked = true;
            }
            if (blocked)
                continue;
        }
        picked = candidate.index;
        if (world != nullptr)
            *world = point;
        return true;
    }
    return false;
}

bool Viewport::commit_uv_path_click(int mx, int my, bool clearing) {
    std::uint32_t picked_vertex = 0;
    dcc::Vec3 picked_point{};
    if (!uv_path_vertex_at(mx, my, picked_vertex, &picked_point))
        return false;
    if (!uv_path_has_anchor) {
        uv_path_active = true;
        uv_path_has_anchor = true;
        uv_path_anchor = picked_vertex;
        uv_path_anchor_point = picked_point;
        uv_path_preview.clear();
        uv_path_segments.clear();
        show_uv_islands = true;
        say("Seam anchored -- click another vertex");
        return true;
    }
    const auto path = seam_path_between(uv_path_anchor, picked_vertex);
    if (path.empty() && picked_vertex != uv_path_anchor) {
        say("No connected edge path; holes or separate pieces can block the "
            "route");
        return true;
    }
    std::vector<dcc::Vec3> segment;
    for (const auto &edge : path) {
        const auto key = marked_uv_edge(edge.p0, edge.p1);
        if (clearing)
            marked_uv_seams.erase(key);
        else
            marked_uv_seams.insert(key);
        persist_seam(edge.p0, edge.p1, clearing);
        if (segment.empty())
            segment.push_back(edge.p0);
        segment.push_back(edge.p1);
    }
    if (!segment.empty())
        uv_path_segments.push_back(std::move(segment));
    uv_path_anchor = picked_vertex;
    uv_path_anchor_point = picked_point;
    uv_path_preview.clear();
    // The pointer has not moved, so the hover cache would otherwise keep the
    // finished preview alive on top of the segment just committed.
    uv_path_hover_valid = false;
    say(clearing ? "Seam segment cleared"
                 : "Seam marked. U unwraps along your marked seams; E stops "
                   "marking");
    return true;
}

// One place decides what the seam tool being on or off entails. Three call
// sites -- its binding, Tab, and Esc -- each used to decide it slightly
// differently, which is most of why the tool felt like it had no state.
void Viewport::set_seam_tool(bool on) {
    if (!on) {
        const bool was_on = uv_path_active;
        uv_path_active = false;
        uv_path_has_anchor = false;
        uv_path_hover_valid = false;
        uv_path_preview.clear();
        if (was_on)
            say("Mark Seams off -- E turns it back on; U unwraps along the "
                "seams");
        return;
    }
    // Arming the tool is where the graph gets built, so the one-off cost lands
    // on the keypress rather than partway through the first drag.
    ensure_uv_path_graph();
    if (uv_layout_object < 0 || uv_path_indices.size() < 3) {
        uv_path_active = false;
        say("Seam Path needs a triangle mesh selected");
        return;
    }
    edit_mode = true;
    show_uv_islands = true;
    uv_path_active = true;
    uv_path_has_anchor = false;
    uv_path_hover_valid = false;
    uv_path_preview.clear();
    uv_path_segments.clear();
    say("Mark Seams on -- click vertices to mark a seam path, Ctrl+click "
        "erases; U unwraps along the seams, E stops marking");
}

// Tab is the mode switch and nothing else. UV editing is what this mode is
// for -- marking seams, unwrapping, and arranging the atlas -- so the atlas
// and the island overlay belong to it and go away with it. They used to be
// toggles that outlived every mode, which is why the atlas followed the user
// into sculpting and painting.
void Viewport::set_edit_mode(bool on) {
    if (edit_mode == on)
        return;
    edit_mode = on;
    if (on) {
        leave_mesh_edit();
        ensure_uv_layout();
        show_uv_islands = true;
        atlas_view = AtlasView::docked;
        atlas_reset_view();
        say(uv_layout.textured_triangles == 0
                ? std::string("UV Edit: mark seams then U, or Alt+U for Smart "
                              "UV Project")
                : "Mode: UV Edit -- " + uv_layout_summary());
    } else {
        finish_island_transform(false);
        set_seam_tool(false);
        selected_island = std::numeric_limits<std::uint32_t>::max();
        selected_uv_islands.clear();
        show_uv_islands = false;
        atlas_view = AtlasView::off;
        say("Mode: Object");
    }
}

} // namespace formwright_viewport
