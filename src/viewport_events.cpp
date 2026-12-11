// Input: the event loop and the viewport's own key bindings.
#include "crash_log.hpp"
#include "dcc/outliner_ops.hpp"
#include "dcc/viewport_keymap.hpp"
#include "viewport_app.hpp"
#include <algorithm>
#include <span>

namespace formwright_viewport {

void Viewport::undo_user_edit(bool redo) {
    // Geometry edits are not transactions, so they share this log with scene
    // commits. Redo never reaches into the journal on its own: a remesh clears
    // the log's redo side, and an orphaned journal redo must not resurface.
    auto &kinds = redo ? redo_kinds : undo_kinds;
    auto &other = redo ? undo_kinds : redo_kinds;
    // Tab, Object mode and P put the paint brush down but keep its session
    // and stroke history, and Ctrl+Z then comes here. With no edit of the
    // viewport's own to take back, it takes back paint strokes rather than
    // reporting nothing to undo while the strokes are still on the layers.
    if (kinds.empty() && paint.active() && !paint_history.stroke_open() &&
        (redo ? paint_history.redo_count() : paint_history.undo_count()) > 0) {
        undo_paint(redo);
        return;
    }
    if (!kinds.empty()) {
        const auto kind = kinds.back();
        if (kind == UndoKind::group_begin || kind == UndoKind::group_end) {
            // A redo meets the group from its other end.
            const auto closer = kind == UndoKind::group_end
                                    ? UndoKind::group_begin
                                    : UndoKind::group_end;
            kinds.pop_back();
            other.push_back(kind);
            while (!kinds.empty() && kinds.back() != closer) {
                const auto left = kinds.size();
                undo_user_edit(redo);
                if (kinds.size() == left)
                    return;
            }
            if (!kinds.empty()) {
                kinds.pop_back();
                other.push_back(closer);
            }
            sync_from_scene();
            say(redo ? "Redo" : "Undo");
            return;
        }
        if (kind == UndoKind::uv) {
            if (!step_uv_edit(redo)) {
                say("UV history could not be restored");
                return;
            }
            kinds.pop_back();
            other.push_back(kind);
            say(redo ? "Redid UV edit" : "Undid UV edit");
            return;
        }
        if (kind == UndoKind::geometry) {
            if (!step_object_draw(redo)) {
                say(redo ? "Nothing to redo" : "Nothing to undo");
                return;
            }
            kinds.pop_back();
            other.push_back(kind);
            sync_mesh_edit_history();
            say(redo ? "Redid geometry change" : "Undid geometry change");
            return;
        }
        if (kind == UndoKind::outliner) {
            step_outliner_history(redo);
            kinds.pop_back();
            other.push_back(kind);
            say(redo ? "Redid outliner move" : "Undid outliner move");
            return;
        }
        if (kind == UndoKind::purge) {
            step_purge(redo);
            kinds.pop_back();
            other.push_back(kind);
            say(redo ? "Purged again" : "Undid purge");
            return;
        }
        if (kind == UndoKind::collection_delete) {
            const bool stepped = redo ? bridge.redo() : bridge.undo();
            if (!stepped) {
                journal_note = bridge.last_error();
                journal_note_until = formwright_sdl::ticks() + 1800;
                return;
            }
            step_outliner_history(redo);
            kinds.pop_back();
            other.push_back(kind);
            sync_from_scene();
            sync_mesh_edit_history();
            say(redo ? "Redid delete" : "Undid delete");
            return;
        }
        if (kind == UndoKind::split) {
            // Swap the source draw first. If the journal step is rejected,
            // swap back so the mesh and the undo log still describe the same
            // edit.
            if (!step_split(redo)) {
                say(redo ? "Nothing to redo" : "Nothing to undo");
                return;
            }
            const bool stepped = redo ? bridge.redo() : bridge.undo();
            if (!stepped) {
                static_cast<void>(step_split(!redo));
                journal_note = bridge.last_error();
                journal_note_until = formwright_sdl::ticks() + 1800;
                return;
            }
            kinds.pop_back();
            other.push_back(kind);
            sync_from_scene();
            sync_mesh_edit_history();
            say(redo ? "Redid split" : "Undid split");
            return;
        }
        const bool stepped = redo ? bridge.redo() : bridge.undo();
        if (!stepped) {
            journal_note = bridge.last_error();
            journal_note_until = formwright_sdl::ticks() + 1800;
            return;
        }
        kinds.pop_back();
        other.push_back(kind);
        // A scene step changes the transactional scene only; geometry has
        // its own undo kinds.
        sync_from_scene(kind == UndoKind::scene);
        sync_mesh_edit_history();
        journal_note = redo ? "Redo" : "Undo";
        journal_note_until = formwright_sdl::ticks() + 1800;
        return;
    }
    if (redo) {
        say("Nothing to redo");
        return;
    }
    const bool stepped = bridge.undo();
    if (stepped) {
        redo_kinds.push_back(UndoKind::scene);
        sync_from_scene(true);
        sync_mesh_edit_history();
    }
    journal_note = stepped ? std::string("Undo") : bridge.last_error();
    journal_note_until = formwright_sdl::ticks() + 1800;
}

// The viewport's own bindings, in one place. Panels call in here for the
// keys they do not bind: an open console or outliner is not a mode, and the
// else-if chain that treated them as one is where three separate "that
// binding does nothing" reports came from. Ownership is decided before this
// runs, so the guards that used to ask "is a panel focused?" are gone.
void Viewport::viewport_key(SDL_Keycode key, bool ctrl, bool shift, bool alt) {
    if (key == SDLK_a && !ctrl && edit_mode && !shift) {
        ensure_uv_layout();
        selected_uv_islands.clear();
        if (!alt)
            for (std::uint32_t i = 0; i < uv_layout.islands; ++i)
                selected_uv_islands.insert(i);
        selected_island = selected_uv_islands.empty()
                              ? std::numeric_limits<std::uint32_t>::max()
                              : 0;
        atlas_geometry_ready = false;
        say(alt ? "UV islands deselected"
                : "All UV islands selected; G/R/S transforms together");
    } else if (key == SDLK_F1) {
        show_help = !show_help;
        say(show_help ? "Help overlay on" : "Help overlay off");
    } else if (key == SDLK_F3 && !ctrl && !alt) {
        toggle_mesh_edit();
    } else if (mesh_edit && mesh_edit_key(key, ctrl, shift, alt)) {
    } else if (key == SDLK_e && !ctrl && !alt && !shift && edit_mode) {
        // Edit mode's tool key. Ctrl+Alt+E below is the same tool from
        // anywhere, for when the mode itself is not open yet.
        set_seam_tool(!uv_path_active);
    } else if (key == SDLK_e && ctrl && alt) {
        set_seam_tool(!uv_path_active);
    } else if (stamp_live && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
        finish_live_stamp(true);
        say("Stamp applied");
    } else if (stroke_path_open &&
               (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
        // A spline is laid when it is said to be finished, not when a drag
        // ends.
        apply_stroke_path();
    } else if (stroke_path_open && key == SDLK_BACKSPACE) {
        // Take back the last control rather than the whole path.
        if (stroke_controls.size() > 1)
            stroke_controls.pop_back();
        else
            cancel_stroke_path();
    } else if (uv_path_active &&
               (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
        set_seam_tool(false);
    } else if (uv_path_active && key == SDLK_BACKSPACE) {
        if (!uv_path_segments.empty()) {
            const auto &segment = uv_path_segments.back();
            for (std::size_t i = 1; i < segment.size(); ++i)
                marked_uv_seams.erase(
                    marked_uv_edge(segment[i - 1], segment[i]));
            uv_path_segments.pop_back();
            say("Last UV seam path segment undone");
        }
    } else if (key == SDLK_a && shift) {
        console_open = true;
        console_kind = 0;
        console_page = 0;
        console_sel = 0;
        console_note.clear();
    } else if (key == SDLK_z && ctrl && edit_mode && uv_xf != UvXf::none) {
        finish_island_transform(false);
    } else if (key == SDLK_y && ctrl && !shift && !alt && !sculpt_on) {
        // Ctrl+Y redoes, as Ctrl+Shift+Z does; with a paint session kept
        // and no scene edit to redo, that is the paint history's.
        undo_user_edit(true);
    } else if (key == SDLK_z && ctrl) {
        // Scene undo, or an object-mode remesh. A live paint or sculpt session
        // claims Ctrl+Z before this, because in either mode it means "take
        // that stroke back", not "move the object again".
        undo_user_edit(shift);
    } else if (key == SDLK_z && !ctrl) {
        if (console_open && console_kind == 1)
            console_sel = (console_sel + 1) % kShadeCount;
        else {
            console_open = true;
            console_kind = 1;
            console_page = 0;
            console_sel = static_cast<int>(shade);
        }
    } else if (key == SDLK_f && !ctrl) {
        flash_until = formwright_sdl::ticks() + kFlashDurationMs;
    } else if (key == SDLK_KP_PLUS || key == SDLK_KP_MINUS) {
        // Blender's numpad zoom: plus comes closer, minus steps back.
        zoom_view(key == SDLK_KP_PLUS ? 1.F / 1.2F : 1.2F);
    } else if (key == SDLK_KP_1 || key == SDLK_KP_3 || key == SDLK_KP_7 ||
               key == SDLK_KP_2 || key == SDLK_KP_4 || key == SDLK_KP_6 ||
               key == SDLK_KP_8 || key == SDLK_KP_5 || key == SDLK_KP_0 ||
               key == SDLK_KP_PERIOD) {
        if (key == SDLK_KP_0) {
            toggle_camera_view();
        } else {
            // A front view or a frame should not be overwritten next frame by
            // the camera the view was locked to.
            if (camera_view_object >= 0)
                leave_camera_view(false);
            if (key == SDLK_KP_1) {
                yaw = ctrl ? 3.14159265F : 0.F;
                pitch = 0.F;
            } else if (key == SDLK_KP_3) {
                yaw = ctrl ? -1.5707963F : 1.5707963F;
                pitch = 0.F;
            } else if (key == SDLK_KP_7) {
                yaw = 0.F;
                pitch = ctrl ? -1.45F : 1.45F;
            } else if (key == SDLK_KP_2) {
                pitch = std::clamp(pitch - 0.18F, -1.45F, 1.45F);
            } else if (key == SDLK_KP_8) {
                pitch = std::clamp(pitch + 0.18F, -1.45F, 1.45F);
            } else if (key == SDLK_KP_4) {
                yaw -= 0.18F;
            } else if (key == SDLK_KP_6) {
                yaw += 0.18F;
            } else if (key == SDLK_KP_5) {
                ortho = !ortho;
            } else if (key == SDLK_KP_PERIOD) {
                frame_cursor();
            }
        }
    } else if (key == SDLK_F9 && shift && !ctrl) {
        // Paint timing moved off bare F9, which is Blender's
        // adjust-last-operation and is the more frequently wanted of the two
        // by a wide margin.
        show_paint_timing = !show_paint_timing;
        say(show_paint_timing
                ? "Paint timing on (synced, costs a fence per frame)"
                : "Paint timing off");
    } else if (key == SDLK_F9 && !ctrl && !shift) {
        const bool on_fixture =
            cursor >= 0 && cursor < object_count() &&
            object_deleted[static_cast<std::size_t>(cursor)] == 0 &&
            (scene.objects[static_cast<std::size_t>(cursor)].type ==
                 dcc::PreviewObjectType::light ||
             scene.objects[static_cast<std::size_t>(cursor)].type ==
                 dcc::PreviewObjectType::camera) &&
            dcc::preview_component_index(
                scene.objects, cursor,
                scene.objects[static_cast<std::size_t>(cursor)].type) >= 0;
        if (on_fixture) {
            fixture_dismissed = -2;
            fixture_focused = cursor;
            fixture_field = 0;
            // Its settings live in the Properties Data tab.
            workspace_properties = true;
            workspace_tab = 5;
            properties_tab_object = cursor;
            say(scene.objects[static_cast<std::size_t>(cursor)].type ==
                        dcc::PreviewObjectType::light
                    ? "Light settings"
                    : "Camera settings");
        } else if (adjust_object < 0 ||
                   adjust_object >= static_cast<int>(scene.objects.size()) ||
                   object_deleted[static_cast<std::size_t>(adjust_object)] !=
                       0) {
            say("Nothing to adjust -- add a primitive first (Shift+A)");
        } else {
            adjust_open = !adjust_open;
            adjust_field = 0;
            // The console that added the object and this panel are two ways at
            // the same object, so opening one puts the other away. Leaving
            // both up was worse than untidy: the panel does not claim keys
            // while a console is open -- that is what keeps the delete confirm
            // confirmable -- so Escape went to the console twice, sending it
            // back to the Add menu on the way, before it ever reached the
            // panel. The panel looked like it would not close.
            if (adjust_open) {
                console_open = false;
                console_page = 0;
                // The parameters live in the Properties Data tab.
                if (cursor == adjust_object) {
                    workspace_properties = true;
                    workspace_tab = 5;
                    properties_tab_object = cursor;
                }
            }
            say(adjust_open ? std::string("Adjust ") +
                                  dcc::primitive_name(adjust_kind) +
                                  "   (F9 or Esc when done)"
                            : "Adjust closed");
        }
    } else if (key == SDLK_d && alt && !ctrl && !shift) {
        shadows_on = !shadows_on;
    } else if (key == SDLK_d && shift && !ctrl && !alt) {
        duplicate_selection();
    } else if (key == SDLK_c && ctrl && !shift && !alt) {
        copy_selection();
    } else if (key == SDLK_v && ctrl && !shift && !alt) {
        paste_clipboard();
    } else if (key == SDLK_t && shift && !ctrl) {
        show_texel_checker = !show_texel_checker;
        say(show_texel_checker
                ? "Texel checker on -- even squares are even density, "
                  "stretched squares are too few texels"
                : "Texel checker off");
    } else if (key == SDLK_u && !ctrl && !sculpt_on) {
        unwrap_selected(alt     ? dcc::UvUnwrapMethod::smart_project
                        : shift ? dcc::UvUnwrapMethod::automatic_xatlas
                                : dcc::UvUnwrapMethod::strict_seams);
    } else if (key == SDLK_i && !ctrl) {
        if (shift) {
            // The overlay on the model, which is readable outside the UV mode
            // too.
            show_uv_islands = !show_uv_islands;
            if (show_uv_islands) {
                ensure_uv_layout();
                say(uv_layout_summary());
            } else {
                say("UV islands off");
            }
        } else if (edit_mode) {
            cycle_atlas_view();
        } else {
            say("The UV atlas lives in UV Edit mode -- Tab enters it");
        }
    } else if (key == SDLK_HOME && edit_mode && atlas_view != AtlasView::off) {
        atlas_reset_view();
        say("Atlas view reset");
    } else if (key == SDLK_x && !ctrl && !alt && !sculpt_on) {
        // Blender's X: a confirm, not an immediate delete. Ctrl+Z takes it
        // back either way, because the delete is a DeleteObject transaction.
        ask_delete(false);
    } else if (key == SDLK_b && ctrl && alt && !shift) {
        open_bake_tab();
    } else if (key == SDLK_b && !ctrl) {
        show_bounds = !show_bounds;
    } else if (ctrl && shift && !alt && key == SDLK_r && !edit_mode) {
        show_remesh_guide = !show_remesh_guide;
        say(show_remesh_guide ? "Remesh guide on" : "Remesh guide off");
    } else if (ctrl && alt && !shift && key == SDLK_r && !edit_mode) {
        if (sculpt_on)
            say("Leave sculpt before remeshing the object");
        else
            remesh_selected_object();
    } else if (key == SDLK_LEFTBRACKET) {
        remesh_voxel = std::max(0.001F, remesh_voxel * 0.5F);
        remesh_armed_voxel = 0.F;
        remesh_armed_object = -2;
    } else if (key == SDLK_RIGHTBRACKET) {
        remesh_voxel = std::min(10.F, remesh_voxel * 2.F);
        remesh_armed_voxel = 0.F;
        remesh_armed_object = -2;
    } else if (ctrl && shift && !alt && key == SDLK_g) {
        show_xf_handles = !show_xf_handles;
        say(show_xf_handles ? "Transform handles on"
                            : "Transform handles off");
    } else if (ctrl && !shift && !alt && key == SDLK_a && !edit_mode) {
        apply_transform(ApplyPart::all);
    } else if (ctrl && key == SDLK_j && edit_mode) {
        say("Join works in Object mode: Tab leaves UV editing");
    } else if (ctrl && key == SDLK_j) {
        join_selected(shift && !alt   ? JoinMode::voxel_union
                      : alt && !shift ? JoinMode::voxel_carve
                                      : JoinMode::mesh);
    } else if (key == SDLK_g && shift) {
        show_grid = !show_grid;
    } else if (alt && (key == SDLK_g || key == SDLK_r || key == SDLK_s)) {
        // Blender's Alt+G/R/S clears one transform component.
        if (cursor >= 0 && cursor < object_count()) {
            const auto index = static_cast<std::size_t>(cursor);
            auto &transform = object_xform[index];
            const auto before = transform;
            if (key == SDLK_g)
                transform.translation = {};
            else if (key == SDLK_r)
                transform.rotation = {};
            else
                transform.scale = {1.F, 1.F, 1.F};
            models_dirty = true;
            // Clearing a component is an edit like any other, so it is
            // journalled too; leaving it display-only would let the next
            // journal sync silently put the old transform back.
            const auto id = bridge.id_at(index);
            if (id && transform != before) {
                if (!bridge.commit(
                        {{dcc::SetObjectTransform{id, transform}}})) {
                    transform = before;
                    journal_note = "Clear rejected: " + bridge.last_error();
                    journal_note_until = formwright_sdl::ticks() + 3200;
                } else {
                    note_scene_edit();
                    sync_from_scene();
                    const auto kind = scene.objects[index].type;
                    if (kind == dcc::PreviewObjectType::light ||
                        kind == dcc::PreviewObjectType::camera)
                        refresh_fixtures();
                }
            }
        }
    } else if (!ctrl && edit_mode &&
               selected_island != std::numeric_limits<std::uint32_t>::max() &&
               (key == SDLK_g || key == SDLK_r || key == SDLK_s)) {
        // In UV mode with an island picked, these move the island in the atlas
        // rather than the object in the scene.
        begin_island_transform(key == SDLK_g   ? UvXf::move
                               : key == SDLK_r ? UvXf::rotate
                                               : UvXf::scale);
    } else if (!ctrl && (key == SDLK_g || key == SDLK_r || key == SDLK_s)) {
        begin_transform(key == SDLK_g   ? Xf::grab
                        : key == SDLK_r ? Xf::rotate
                                        : Xf::scale);
    } else if (key == SDLK_MINUS) {
        exposure = std::max(0.002F, exposure * 0.7F);
        env_exposure = std::max(0.01F, env_exposure * 0.7F);
    } else if (key == SDLK_EQUALS || key == SDLK_PLUS) {
        exposure = std::min(8.F, exposure / 0.7F);
        env_exposure = std::min(32.F, env_exposure / 0.7F);
    }
}

dcc::CommandPaletteMode Viewport::command_palette_mode() const {
    if (sculpt_on)
        return surface_mode ? dcc::CommandPaletteMode::sculpt_surface
                            : dcc::CommandPaletteMode::sculpt_voxel;
    if (paint.painting())
        return dcc::CommandPaletteMode::paint;
    if (edit_mode)
        return dcc::CommandPaletteMode::uv;
    return dcc::CommandPaletteMode::object;
}

dcc::KeyboardOwner Viewport::key_owner(SDL_Keycode key, bool ctrl, bool shift,
                                       bool alt) const {
    // Who a key belongs to, decided once and explicitly. The chain
    // that used to answer this by position let any branch claiming
    // unrecognised keys -- the console, the outliner -- silently
    // shadow every binding declared after it. See
    // include/dcc/viewport_input.hpp.
    //
    // SDL printable keycodes are ASCII; the policy is written against
    // that so it can be tested with no window system, and the three
    // bindings that are not printable are normalized here, at the
    // boundary.
    const int policy_key = key == SDLK_UP           ? dcc::kInputUp
                           : key == SDLK_DOWN       ? dcc::kInputDown
                           : key == SDLK_LEFT       ? dcc::kInputLeft
                           : key == SDLK_RIGHT      ? dcc::kInputRight
                           : key == SDLK_ESCAPE     ? dcc::kInputEscape
                           : key == SDLK_F2         ? dcc::kInputF2
                           : key == SDLK_F3         ? dcc::kInputF3
                           : key == SDLK_F9         ? dcc::kInputF9
                           : key == SDLK_KP_ENTER   ? int{'\r'}
                           : (key > 0 && key < 128) ? static_cast<int>(key)
                                                    : 0;
    const dcc::KeyboardContext keys{
        xf != Xf::none || pose_xf != PoseXf::none || uv_xf != UvXf::none,
        picker_typing || searching || renaming || command_palette.open,
        console_open,
        outliner_open,
        paint.active(),
        paint.painting(),
        picker_open,
        sculpt_on,
        console_kind,
        edit_mode,
        sculpt_on && surface_mode,
        mesh_edit,
        sculpt_on && surface_mode &&
            surface_brush.mode == dcc::SurfaceBrushMode::pose,
        fixture_panel_focused(),
        fixture_typing,
        stamp_live.has_value() || stroke_path_open};
    return dcc::keyboard_owner(keys, policy_key, ctrl, shift, alt);
}

std::uint64_t Viewport::key_scopes() const {
    using S = dcc::KeyScope;
    constexpr auto bit = dcc::key_scope_bit;
    // What owns the keyboard outright, in the order handle_events asks.
    if (confirm_open)
        return bit(S::confirm);
    if (show_import_notes)
        return bit(S::import_notes);
    if (welcome_open)
        return bit(S::welcome);
    if (render_view_open)
        return bit(S::render_view);
    if (lookdev_open)
        return bit(S::lookdev);
    if (plane_cut)
        return bit(S::plane_cut);
    if (node_editor.open && (renaming || searching))
        return bit(S::text);
    if (node_editor.open)
        return bit(node_editor.typing ? S::world_typing
                   : node_editor.menu == NodeEditor::Menu::add
                       ? S::world_search
                       : S::world_editor);
    if (replay)
        return bit(S::replay);
    if (xf != Xf::none)
        return bit(S::transform);
    if (pose_xf != PoseXf::none)
        return bit(S::pose_transform);
    if (picker_typing || searching || renaming || command_palette.open ||
        adjust_typing || fixture_typing)
        return bit(S::text);
    // The viewport's own keys are the fallback under every panel and mode.
    std::uint64_t live = bit(S::anywhere) | bit(S::mode) | bit(S::object);
    if (stencil_xf != StencilXf::none)
        live |= bit(S::stencil_transform);
    if (gesture.armed || gesture.dragging)
        live |= bit(S::gesture);
    if (filter_tool.armed)
        live |= bit(S::filter);
    if (adjust_open && !console_open && adjust_object >= 0)
        live |= bit(S::adjust);
    if (fixture_panel_focused())
        live |= bit(S::fixture);
    if (console_open) {
        live |= bit(S::console);
        if (console_kind == 1)
            live |= bit(S::console_shading);
        else if (console_kind == 2)
            live |= bit(S::console_channel);
        else if (console_kind == 5)
            live |= bit(S::render_settings);
    }
    if (outliner_open)
        live |= bit(S::outliner);
    if (sculpt_on) {
        live |= bit(S::sculpt) |
                bit(surface_mode ? S::sculpt_surface : S::sculpt_voxel);
        if (surface_mode && surface_brush.mode == dcc::SurfaceBrushMode::pose)
            live |= bit(S::pose_brush);
    }
    if (stroke_path_open)
        live |= bit(S::stroke_path);
    if (stamp_live)
        live |= bit(S::live_stamp);
    if (paint.active())
        live |= bit(S::paint_session);
    if (paint.painting())
        live |= bit(S::paint);
    if (mesh_edit)
        live |= bit(S::mesh_edit);
    if (retopo.on)
        live |= bit(S::retopo);
    if (edit_mode)
        live |= bit(S::uv);
    if (uv_path_active)
        live |= bit(S::seam_path);
    if (proposal.open)
        live |= bit(S::proposal);
    return live;
}

void Viewport::run_palette_command(const dcc::ViewportCommand &command) {
    using Id = dcc::ViewportCommandId;
    // Another mode keeps the retopo drawn so far, as Done does.
    if (retopo.on &&
        (command.id == Id::object_mode || command.id == Id::uv_edit ||
         command.id == Id::sculpt || command.id == Id::paint ||
         command.id == Id::shading_workspace))
        leave_retopo(true);
    if (shading_workspace && command.id != Id::shading_workspace &&
        (command.id == Id::object_mode || command.id == Id::uv_edit ||
         command.id == Id::sculpt || command.id == Id::paint))
        leave_shading_workspace();
    switch (command.id) {
    case Id::uv_unwrap:
        unwrap_selected(dcc::UvUnwrapMethod::strict_seams);
        break;
    case Id::uv_smart_project:
        unwrap_selected(dcc::UvUnwrapMethod::smart_project);
        break;
    case Id::uv_auto_unwrap:
        unwrap_selected(dcc::UvUnwrapMethod::automatic_xatlas);
        break;
    case Id::uv_merged_unwrap:
        ask_unwrap_seeds();
        break;
    case Id::export_engine:
        ask_engine_export();
        break;
    case Id::game_copy:
        ask_engine_export(true);
        break;
    case Id::bake:
        open_bake_tab();
        break;
    case Id::retopo:
        enter_retopo();
        break;
    case Id::shade_flat:
    case Id::shade_smooth:
        set_flat_shading(command.id == Id::shade_flat);
        break;
    case Id::shading_workspace:
        enter_shading_workspace();
        break;
    case Id::object_mode:
        if (sculpt_on) {
            if (!commit_sculpt_to_scene()) {
                end_sculpt_stroke();
                sculpt_on = false;
            }
            sculpt_brush_menu = false;
        }
        if (paint.painting()) {
            publish_painted_material();
            paint.brush_on = false;
            stroke_active = false;
            stroke_end_pending = false;
            pending_dabs.clear();
            picker_open = false;
        }
        if (edit_mode)
            set_edit_mode(false);
        say("Mode: Object");
        break;
    case Id::uv_edit:
        if (sculpt_on) {
            if (!commit_sculpt_to_scene()) {
                end_sculpt_stroke();
                sculpt_on = false;
            }
            sculpt_brush_menu = false;
        }
        if (paint.painting()) {
            publish_painted_material();
            paint.brush_on = false;
            stroke_active = false;
            stroke_end_pending = false;
            pending_dabs.clear();
            picker_open = false;
        }
        set_edit_mode(true);
        break;
    case Id::sculpt:
        if (!sculpt_on)
            sculpt_key(SDLK_y, false, false);
        break;
    case Id::paint:
        if (sculpt_on) {
            if (!commit_sculpt_to_scene()) {
                end_sculpt_stroke();
                sculpt_on = false;
            }
        }
        if (edit_mode)
            set_edit_mode(false);
        if (paint.active() && paint.object == cursor) {
            paint.brush_on = true;
            say("Mode: Paint");
        } else {
            begin_paint(cursor);
        }
        break;
    case Id::add:
        console_open = true;
        console_kind = 0;
        console_page = 0;
        console_sel = 0;
        console_note.clear();
        break;
    case Id::save:
        if (sculpt_on)
            static_cast<void>(commit_sculpt_to_scene());
        save_painted();
        break;
    case Id::save_as:
        if (sculpt_on)
            static_cast<void>(commit_sculpt_to_scene());
        save_as();
        break;
    case Id::export_gltf:
        export_scene_gltf();
        break;
    case Id::export_obj:
        export_scene_obj();
        break;
    case Id::separate_loose:
        separate_loose_parts();
        break;
    case Id::load_alpha:
        load_sculpt_alpha_file();
        break;
    case Id::load_stencil:
        load_sculpt_stencil_file();
        break;
    case Id::toggle_stencil:
        if (sculpt_stencil.empty())
            say("No stencil loaded -- N picks an image");
        else {
            sculpt_stencil.visible = !sculpt_stencil.visible;
            stencil_xf = StencilXf::none;
            bind_sculpt_stencil();
            say(sculpt_stencil.visible ? "Stencil shown" : "Stencil hidden");
        }
        break;
    case Id::open:
        if (auto chosen = ask_for_scene_file(); !chosen.empty())
            request_exit(std::move(chosen));
        break;
    case Id::rename:
        begin_rename();
        break;
    case Id::handedness:
        swap_handedness();
        break;
    case Id::world_editor:
        toggle_node_editor();
        break;
    case Id::outliner:
        outliner_open = true;
        clamp_outliner();
        break;
    case Id::shading:
        console_open = true;
        console_kind = 1;
        console_page = 0;
        console_sel = static_cast<int>(shade);
        break;
    case Id::help:
        show_help = true;
        break;
    case Id::render:
        open_render_view();
        break;
    case Id::view_render:
        reopen_render_view();
        break;
    case Id::render_settings:
        open_render_settings();
        break;
    case Id::brush:
        if (command.brush_index < 0)
            break;
        if (sculpt_on && surface_mode) {
            if (command.brush_index <
                static_cast<int>(dcc::kSurfaceBrushCount)) {
                set_surface_brush_mode(
                    static_cast<dcc::SurfaceBrushMode>(command.brush_index));
                say(std::string("Sculpt brush: ") +
                    dcc::kSurfaceBrushNames[static_cast<std::size_t>(
                        command.brush_index)]);
            }
        } else if (sculpt_on) {
            if (command.brush_index <
                static_cast<int>(dcc::kSculptBrushModeCount)) {
                set_voxel_brush_mode(
                    static_cast<dcc::SculptBrushMode>(command.brush_index));
                // Choosing a brush means using it, not the stamp or the tube.
                sculpt_tool = SculptTool::brush;
                say(std::string("Sculpt brush: ") +
                    kSculptBrushNames[static_cast<std::size_t>(
                        command.brush_index)]);
            }
        } else if (paint.painting()) {
            if (command.brush_index < static_cast<int>(kChannelCount)) {
                paint_channel = static_cast<std::size_t>(command.brush_index);
                say(std::string("Channel: ") + kChannelNames[paint_channel]);
            }
        }
        break;
    }
}

// The shading/channel popup is above the World editor, so it must take
// both pointer and keyboard input before the editor's canvas does.
bool Viewport::console_choice_event(const SDL_Event &event) {
    if (!console_open || (console_kind != 1 && console_kind != 2))
        return false;
    const auto choose = [this] {
        if (console_kind == 1)
            shade = static_cast<Shade>(console_sel);
        else
            paint_channel = static_cast<std::size_t>(console_sel);
        console_open = false;
    };
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        const int count = console_nitem();
        if (key == SDLK_ESCAPE || key == SDLK_z)
            console_open = false;
        else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
            choose();
        else if (key == SDLK_DOWN || key == SDLK_j)
            console_sel = (console_sel + 1) % count;
        else if (key == SDLK_UP || key == SDLK_k)
            console_sel = (console_sel + count - 1) % count;
        else if (key >= SDLK_1 &&
                 key < SDLK_1 + static_cast<SDL_Keycode>(count)) {
            console_sel = static_cast<int>(key - SDLK_1);
            choose();
        }
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONDOWN) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::button_x(event),
                    formwright_sdl::button_y(event), mx, my);
        float x{}, y{}, w{}, h{};
        console_rect(x, y, w, h);
        const float row = (float(my) - y - 50.F) / 36.F;
        if (event.button.button == SDL_BUTTON_LEFT && float(mx) >= x &&
            float(mx) <= x + w && row >= 0.F && row < float(console_nitem())) {
            console_sel = static_cast<int>(row);
            choose();
        } else
            console_open = false;
        return true;
    }
    return event.type == SDL_MOUSEMOTION || event.type == SDL_MOUSEBUTTONUP ||
           event.type == SDL_MOUSEWHEEL || event.type == SDL_TEXTINPUT ||
           event.type == SDL_KEYUP;
}

void Viewport::handle_events() {
    if (const auto update = bridge.poll(); update.any()) {
        sync_from_scene();
        journal_note = update.summary.empty() ? std::string("external edit")
                                              : update.summary;
        if (update.transactions > 1)
            journal_note +=
                "  [" + std::to_string(update.transactions) + " records]";
        journal_note_until = formwright_sdl::ticks() + 3200;
        std::cout << "journal: adopted " << update.transactions
                  << " transaction(s), " << update.commands
                  << " command(s), rejected " << update.rejected << " -- "
                  << journal_note << '\n'
                  << std::flush;
    }
    // Once a frame as well as on input: a Shift released while the window
    // was not looking (focus lost, sculpt left) still hands the brush back.
    sync_shift_smooth((SDL_GetModState() & KMOD_SHIFT) != 0);
    SDL_Event event{};
    bool swallow_text = false;
    // Only the text sent with the key that opened the Add menu, in the same
    // batch of events, is not searched for.
    node_editor.search_swallow = false;
    while (SDL_PollEvent(&event)) {
        formwright_crash::input_seen();
        last_input_ticks = formwright_sdl::ticks();
        if (replay_pen_event != 0 && event.type == replay_pen_event) {
            apply_replay_pen();
            continue;
        }
        // While a replay drives the pointer, the real one must not join in.
        if (replay &&
            (event.type == SDL_MOUSEMOTION ||
             event.type == SDL_MOUSEBUTTONDOWN ||
             event.type == SDL_MOUSEBUTTONUP ||
             event.type == SDL_MOUSEWHEEL) &&
            !formwright_sdl::is_replay_mouse(event))
            continue;
        frame_event = true;
        // The pointer over the outliner changes nothing in the 3D view;
        // everything else may.
        if (event.type == SDL_MOUSEMOTION && outliner_open) {
            int px{}, py{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), px, py);
            int dw{}, dh{};
            drawable_size(dw, dh);
            if (!over_outliner(static_cast<float>(px), static_cast<float>(dw)))
                scene_input = true;
        } else {
            scene_input = true;
        }
        if (rec_log)
            record_input(event);
        contrib_input(event);
        // Before anything takes it: the log names the key in the scopes it
        // was pressed in.
        if (event.type == SDL_KEYDOWN)
            contrib_key(event);
        ctrl_tap(event);
        if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP ||
            event.type == SDL_MOUSEBUTTONDOWN)
            sync_shift_smooth((SDL_GetModState() & KMOD_SHIFT) != 0);
        const bool dismisses_splash =
            event.type == SDL_KEYDOWN || event.type == SDL_MOUSEBUTTONDOWN;
        // Only while the splash is actually up: splash_until outlives the
        // timer, and testing it alone swallowed the first key of every
        // session.
        if (splash_until != 0 && formwright_sdl::ticks() < splash_until &&
            dismisses_splash) {
            splash_until = 0;
            continue;
        }
        // The unsaved-work confirmation takes the window while it is up; only
        // a resize goes past it. See src/viewport_confirm.cpp.
        if (confirm_event(event))
            continue;
        if (welcome_event(event))
            continue;
        if (tutorial_event(event))
            continue;
        if (event.type != SDL_QUIT && import_notes_event(event))
            continue;
        // A render view, like the confirmation, owns the window while it is
        // up.
        if (render_view_event(event))
            continue;
        if (console_choice_event(event))
            continue;
        // The cut is modal: panel clicks must not change its source mesh or
        // start a number edit while it owns Enter and Escape.
        if (plane_cut && event.type == SDL_KEYDOWN) {
            const auto mod = formwright_sdl::key_mod(event);
            static_cast<void>(mesh_edit_key(
                formwright_sdl::key_sym(event), (mod & KMOD_CTRL) != 0,
                (mod & KMOD_SHIFT) != 0, (mod & KMOD_ALT) != 0));
            continue;
        }
        if (plane_cut && event.type == SDL_TEXTINPUT)
            continue;
        if (plane_cut && event.type == SDL_MOUSEBUTTONDOWN &&
            event.button.button == SDL_BUTTON_LEFT) {
            int x{}, y{};
            scale_mouse(formwright_sdl::button_x(event),
                        formwright_sdl::button_y(event), x, y);
            mesh_edit_press(x, y, false, false);
            drag = Drag::none;
            continue;
        }
        if (plane_cut && event.type == SDL_MOUSEBUTTONUP &&
            event.button.button == SDL_BUTTON_LEFT && !mesh_select_down)
            continue;
        if (render_settings_mouse(event))
            continue;
        if (event.type == SDL_MOUSEBUTTONUP && sculpt_press_pending) {
            sculpt_press_pending = false;
            say("No surface under the pointer");
        }
        if (plane_cut && mesh_select_down &&
            (event.type == SDL_MOUSEMOTION ||
             (event.type == SDL_MOUSEBUTTONUP &&
              event.button.button == SDL_BUTTON_LEFT))) {
            int x{}, y{};
            if (event.type == SDL_MOUSEMOTION) {
                scale_mouse(formwright_sdl::motion_x(event),
                            formwright_sdl::motion_y(event), x, y);
                mesh_edit_drag(x, y);
            } else {
                scale_mouse(formwright_sdl::button_x(event),
                            formwright_sdl::button_y(event), x, y);
                mesh_edit_release(x, y);
            }
            continue;
        }
        if (outliner_drag_event(event))
            continue;
        if (uv_handle_drag && event.type == SDL_MOUSEBUTTONUP &&
            event.button.button == SDL_BUTTON_LEFT) {
            finish_island_transform(true);
            continue;
        }
        // The material browser floats over the panels: its wheel scrolls it
        // before a panel underneath can take it.
        if (event.type == SDL_MOUSEWHEEL && browser_open) {
            int bx{}, by{}, sx{}, sy{};
            formwright_sdl::wheel_position(event, &sx, &sy);
            scale_mouse(sx, sy, bx, by);
            if (browser_wheel(static_cast<float>(bx), static_cast<float>(by),
                              formwright_sdl::wheel_y(event)))
                continue;
        }
        if (stamp_browser_event(event))
            continue;
        if (alpha_browser_event(event))
            continue;
        if (material_library_event(event))
            continue;
        if (workspace_event(event))
            continue;
        if (node_editor.open && (event.type == SDL_MOUSEMOTION ||
                                 event.type == SDL_MOUSEBUTTONDOWN ||
                                 event.type == SDL_MOUSEBUTTONUP ||
                                 event.type == SDL_MOUSEWHEEL)) {
            const auto screen = ui_screen();
            if (node_editor_mouse(event, static_cast<int>(screen[0]),
                                  static_cast<int>(screen[1])))
                continue;
        }
        if (lookdev_open && (event.type == SDL_MOUSEMOTION ||
                             event.type == SDL_MOUSEBUTTONDOWN ||
                             event.type == SDL_MOUSEBUTTONUP ||
                             event.type == SDL_MOUSEWHEEL)) {
            const auto screen = ui_screen();
            if (lookdev_mouse(event, static_cast<int>(screen[0]),
                              static_cast<int>(screen[1])))
                continue;
        }
        if (event.type == SDL_QUIT) {
            request_exit();
        } else if (event.type == SDL_DROPFILE &&
                   formwright_sdl::drop_path(event)) {
            const std::filesystem::path dropped =
                formwright_sdl::drop_path(event);
            formwright_sdl::drop_release(event);
            if (!dcc::is_loadable_scene_path(dropped))
                say("Cannot open " + dropped.filename().string() +
                    ": unsupported format");
            else if (sculpt_on && sculpt && !surface_mode &&
                     sculpt_tool == SculptTool::stamp)
                // With the Stamp tool a dropped file is a kitbash part, not
                // a scene to open in place of this one.
                import_stamp_file(dropped);
            else
                request_exit(dropped);
        } else if (event.type == SDL_TEXTINPUT && node_editor.open &&
                   node_editor.typing && node_editor.typing_text) {
            if (node_editor.fresh)
                node_editor.entry.clear();
            node_editor.fresh = false;
            const std::string added = event.text.text;
            if (node_editor.entry.size() + added.size() <= 4096)
                node_editor.entry += added;
        } else if (event.type == SDL_TEXTINPUT && node_editor.open &&
                   node_editor.menu == NodeEditor::Menu::add) {
            // The Add menu searches what is typed, as Blender's does; the
            // A of the Shift+A that opened it is not part of it.
            if (node_editor.search_swallow)
                node_editor.search_swallow = false;
            else if (node_editor.search.size() < 32) {
                node_editor.search += event.text.text;
                node_editor.search_pick = 0;
            }
        } else if (event.type == SDL_TEXTINPUT && renaming && !swallow_text) {
            if (rename_all_selected) {
                rename_entry.clear();
                rename_all_selected = false;
            }
            if (rename_entry.size() < 64)
                rename_entry += event.text.text;
        } else if (event.type == SDL_TEXTINPUT && searching && !swallow_text) {
            if (!(query.empty() && event.text.text[0] == '/' &&
                  event.text.text[1] == '\0')) {
                query += event.text.text;
                cursor = find_match(search_origin, 1, true);
                clamp_outliner();
            }
        } else if (event.type == SDL_TEXTINPUT && fixture_typing &&
                   !swallow_text) {
            for (const char *c = event.text.text; *c != '\0'; ++c)
                if ((*c >= '0' && *c <= '9') || *c == '.' || *c == '-')
                    if (fixture_entry.size() < 12)
                        fixture_entry.push_back(*c);
        } else if (event.type == SDL_TEXTINPUT && adjust_typing &&
                   !swallow_text) {
            // Digits, sign and point only: everything else in a parameter
            // field is a typo, and rejecting it here beats parsing it out
            // later.
            for (const char *c = event.text.text; *c != '\0'; ++c)
                if ((*c >= '0' && *c <= '9') || *c == '.' || *c == '-')
                    if (adjust_entry.size() < 12)
                        adjust_entry.push_back(*c);
        } else if (event.type == SDL_TEXTINPUT && picker_typing &&
                   !swallow_text) {
            // A hex colour is eight characters at the outside; the cap is what
            // keeps a stuck key from growing the field without bound.
            if (picker_entry.size() < 16)
                picker_entry += event.text.text;
        } else if (event.type == SDL_TEXTINPUT && command_palette.open &&
                   !swallow_text) {
            if (command_palette.query.size() < 64)
                command_palette.query += event.text.text;
            command_palette.selection = 0;
        } else if (event.type == SDL_TEXTINPUT && !command_palette.open &&
                   !swallow_text && event.text.text[0] == ':' &&
                   event.text.text[1] == '\0' && !renaming && !searching &&
                   !picker_typing && !adjust_typing && !fixture_typing) {
            command_palette.open = true;
            command_palette.query.clear();
            command_palette.selection = 0;
            formwright_sdl::start_text_input();
            swallow_text = true;
        } else if (event.type == SDL_KEYDOWN) {
            const auto key = formwright_sdl::key_sym(event);
            const auto mod = formwright_sdl::key_mod(event);
            const bool ctrl = (mod & KMOD_CTRL) != 0;
            const bool shift = (mod & KMOD_SHIFT) != 0;
            const bool alt = (mod & KMOD_ALT) != 0;
            // Recording, before any owner claims the key: F10 toggles it, and
            // an undo or redo is noted whichever mode takes it.
            if (key == SDLK_F10 && !ctrl && !alt && !shift) {
                toggle_recording();
                continue;
            }
            if (key == SDLK_F10 && shift && !alt) {
                start_replay(ctrl);
                continue;
            }
            // Z opens the viewport shading popup even with a World editor
            // canvas open. Text fields and the editor's own popups keep Z.
            // An outliner or Properties rename, or an outliner search, is
            // typing too: it keeps its keys (Enter, Esc, Backspace) while the
            // Shading workspace holds the node editor open beneath it.
            const bool outliner_typing = renaming || searching;
            if (node_editor.open && !outliner_typing && !node_editor.typing &&
                !node_editor.picking &&
                node_editor.menu == NodeEditor::Menu::none && key == SDLK_z &&
                !ctrl && !alt && !shift) {
                console_open = true;
                console_kind = 1;
                console_page = 0;
                console_sel = static_cast<int>(shade);
                continue;
            }
            // Lookdev owns the keyboard while it is open; F11 or
            // Ctrl+Shift+L opens it.
            if (lookdev_open) {
                static_cast<void>(
                    lookdev_key(static_cast<int>(key), shift, ctrl));
                continue;
            }
            if ((key == SDLK_F11 && !ctrl && !alt && !shift) ||
                (key == SDLK_l && ctrl && shift && !alt)) {
                toggle_lookdev();
                continue;
            }
            // F2 renames the selected object or collection whatever editor
            // is open, unless a node field is being typed into.
            if (node_editor.open && !outliner_typing && !node_editor.typing &&
                key == SDLK_F2 && !ctrl && !alt && !shift) {
                begin_rename();
                continue;
            }
            // The World editor owns the keyboard while it is open; F4 opens
            // it.
            if (node_editor.open && !outliner_typing) {
                static_cast<void>(
                    node_editor_key(static_cast<int>(key), shift, ctrl));
                continue;
            }
            if (key == SDLK_F4 && !ctrl && !alt && !shift) {
                toggle_node_editor();
                continue;
            }
            if (replay) {
                // Keys would change the view or brush under the strokes; only
                // Esc, which stops it, gets through.
                if (key == SDLK_ESCAPE)
                    stop_replay("Replay stopped");
                continue;
            }
            if (!ctrl && !alt && render_settings_key(key, shift))
                continue;
            // Esc stops an xatlas unwrap still running, before it means
            // anything else.
            if (uv_unwrap_job && key == SDLK_ESCAPE) {
                cancel_uv_unwrap();
                continue;
            }
            if (engine_export_job && key == SDLK_ESCAPE) {
                cancel_engine_export();
                continue;
            }
            // Esc closes the material browser before it means anything else.
            if (browser_open && key == SDLK_ESCAPE) {
                browser_open = false;
                continue;
            }
            if (rec_log && ctrl && key == SDLK_z)
                record_action(shift ? "redo" : "undo");
            // Retopo takes its keys (tools, undo, Enter, Tab) ahead of the
            // viewport's, unless a field is being typed into.
            if (retopo.on && !outliner_typing && !workspace_typing &&
                !console_open && !command_palette.open &&
                retopo_key(key, ctrl, shift, alt))
                continue;
            // UI zoom, as a browser's: before any owner, so it works
            // everywhere.
            if (ctrl && !alt) {
                const int step = key == SDLK_EQUALS || key == SDLK_PLUS ||
                                         key == SDLK_KP_PLUS
                                     ? 1
                                 : key == SDLK_MINUS || key == SDLK_KP_MINUS
                                     ? -1
                                 : key == SDLK_0 || key == SDLK_KP_0 ? 0
                                                                     : 2;
                if (step != 2) {
                    zoom_ui(step);
                    continue;
                }
            }
            // Who this key belongs to, decided once and explicitly. See
            // key_owner.
            const auto owner = key_owner(key, ctrl, shift, alt);
            using Owner = dcc::KeyboardOwner;
            // Alt+F: flat or smooth shading, in every mode, sculpt included,
            // where F alone is the brush falloff. A view setting; the mesh is
            // unchanged.
            if (key == SDLK_f && alt && !ctrl && !shift) {
                flat_shading = !flat_shading;
                say(flat_shading ? "Flat shading" : "Smooth shading");
                continue;
            }
            if (key == SDLK_f && alt && !ctrl && shift) {
                cull_back_faces = !cull_back_faces;
                say(cull_back_faces ? "Back faces hidden in Solid"
                                    : "Back faces shown");
                continue;
            }
            if (pose_xf != PoseXf::none) {
                sculpt_key(key, ctrl, shift);
                continue;
            }
            if ((gesture.armed || gesture.dragging) && gesture_key(key, shift))
                continue;
            if (filter_tool.armed && filter_key(key))
                continue;
            // Light/camera entry is modal; its fields and dismissal must
            // reach the panel before outliner navigation or window Escape.
            if (owner == Owner::fixture) {
                const int count = fixture_row_count();
                const bool down = key == SDLK_j || key == SDLK_DOWN;
                const bool up = key == SDLK_k || key == SDLK_UP;
                const bool less =
                    key == SDLK_COMMA || key == SDLK_LEFT || key == SDLK_MINUS;
                const bool more = key == SDLK_PERIOD || key == SDLK_RIGHT ||
                                  key == SDLK_EQUALS;
                if (fixture_typing) {
                    if (key == SDLK_ESCAPE) {
                        fixture_typing = false;
                        fixture_entry.clear();
                        if (!searching)
                            formwright_sdl::stop_text_input();
                    } else if (key == SDLK_BACKSPACE) {
                        if (!fixture_entry.empty())
                            fixture_entry.pop_back();
                    } else if (key == SDLK_u && ctrl) {
                        fixture_entry.clear();
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        commit_fixture_text();
                        fixture_typing = false;
                        fixture_entry.clear();
                        if (!searching)
                            formwright_sdl::stop_text_input();
                    }
                    continue;
                }
                if (count > 0 && (down || up)) {
                    fixture_field =
                        (fixture_field + (down ? 1 : count - 1)) % count;
                    continue;
                }
                if (count > 0 && (less || more)) {
                    nudge_fixture(more, shift);
                    continue;
                }
                if (count > 0 &&
                    (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                    const auto id = fixture_field_id(fixture_field);
                    if (id == FixtureField::light_type ||
                        id == FixtureField::area_shape ||
                        id == FixtureField::projection ||
                        id == FixtureField::depth_of_field) {
                        nudge_fixture(true, false);
                    } else {
                        fixture_typing = true;
                        fixture_entry.clear();
                        formwright_sdl::start_text_input();
                    }
                    continue;
                }
                if (key == SDLK_ESCAPE || key == SDLK_F9) {
                    fixture_dismissed = cursor;
                    fixture_focused = -1;
                    fixture_typing = false;
                    fixture_entry.clear();
                    if (!searching)
                        formwright_sdl::stop_text_input();
                    say("Settings closed");
                    continue;
                }
                continue;
            }
            // Window-level keys: they replace or close what is on screen
            // rather than acting inside it, so only the two genuinely modal
            // contexts outrank them.
            if (owner != Owner::transform && owner != Owner::text) {
                if (ctrl && key == SDLK_s && !shift) {
                    if (sculpt_on)
                        static_cast<void>(commit_sculpt_to_scene());
                    save_painted();
                    continue;
                }
                if (ctrl && key == SDLK_s && shift && owner != Owner::paint) {
                    if (sculpt_on)
                        static_cast<void>(commit_sculpt_to_scene());
                    save_as();
                    continue;
                }
                // Ctrl+E alone stays the sculpt's OBJ export; with Shift it is
                // the whole scene, as the file it came from.
                if (ctrl && shift && !alt && key == SDLK_e) {
                    export_scene_gltf();
                    continue;
                }
                if (ctrl && key == SDLK_q) {
                    // The deliberate way out, since Escape is no longer one.
                    request_exit();
                    continue;
                }
                if (ctrl && key == SDLK_o) {
                    if (auto chosen = ask_for_scene_file(); !chosen.empty())
                        request_exit(std::move(chosen));
                    continue;
                }
                if (ctrl && key == SDLK_p && !shift && !alt) {
                    command_palette.open = true;
                    command_palette.query.clear();
                    command_palette.selection = 0;
                    formwright_sdl::start_text_input();
                    continue;
                }
                // An open proposal (src/viewport_proposal.cpp): Enter keeps
                // it unless something else open is waiting for an Enter;
                // Ctrl+Backspace rejects it.
                if (proposal.open && !ctrl && !shift && !alt &&
                    (key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
                    !console_open && !stroke_path_open && !uv_path_active &&
                    !(adjust_open && adjust_object >= 0) &&
                    !fixture_panel_focused() && !grow_open() &&
                    !(picker_open && picker_available())) {
                    accept_proposal(last_key_by_agent ? "agent" : "hand");
                    continue;
                }
                if (proposal.open && ctrl && !shift && !alt &&
                    key == SDLK_BACKSPACE) {
                    reject_proposal(last_key_by_agent ? "agent" : "hand");
                    continue;
                }
                if (key == SDLK_ESCAPE) {
                    // Peel one layer of state per press, innermost first.
                    // Search and typed fields are gone by here: those own the
                    // keyboard outright.
                    if (command_palette.open) {
                        command_palette.open = false;
                        command_palette.query.clear();
                        command_palette.selection = 0;
                        if (!searching && !renaming && !picker_typing)
                            formwright_sdl::stop_text_input();
                    } else if (stroke_path_open) {
                        cancel_stroke_path();
                        say("Stroke cancelled");
                    } else if (uv_xf != UvXf::none)
                        finish_island_transform(false);
                    else if (height_dragging) {
                        end_height_stamp(false);
                        say("Height Stamp cancelled");
                    } else if (stamp_dragging && sculpt) {
                        sculpt->stamp_cancel();
                        stamp_dragging = false;
                        stamp_ghost.reset();
                        say("Stamp cancelled");
                    } else if (stamp_live)
                        finish_live_stamp(false);
                    else if (mesh_edit)
                        toggle_mesh_edit();
                    else if (uv_path_active)
                        set_seam_tool(false);
                    else if (console_open && console_page > 0)
                        console_page = 0;
                    else if (console_open)
                        console_open = false;
                    else if (picker_open && picker_available())
                        picker_open = false;
                    else if (outliner_open)
                        close_outliner();
                    // And when there is nothing left to peel, Escape does
                    // nothing. It used to quit, which put the end of a session
                    // one stray keypress away from a model someone had been
                    // sculpting for an hour -- and silently, whenever the work
                    // happened to be saved. Quitting is a thing you say
                    // deliberately: Ctrl+Q, or the window's own close.
                    else
                        say("Nothing to close  (Ctrl+Q quits)");
                    continue;
                }
                if (key == SDLK_F2 && !ctrl && !alt && !renaming) {
                    // Blender's rename key. Window level, because the outliner
                    // owns j/k and is exactly where a rename is started from.
                    begin_rename();
                    continue;
                }
                if (adjust_open && !console_open && adjust_object >= 0) {
                    // While it is open the adjust panel owns the keys it uses,
                    // the way the modal transform does. It has to be decided
                    // here rather than in viewport_key, because an open
                    // outliner claims j/k first and would otherwise scroll the
                    // tree instead of picking a field.
                    //
                    // Not while a console is open, though. A console is opened
                    // on top of this panel and is the more modal of the two,
                    // so claiming keys regardless meant the delete confirm
                    // could never be confirmed: Enter closed this panel
                    // instead of reaching the console.
                    const auto fields = dcc::primitive_fields(adjust_kind);
                    const auto count = static_cast<int>(fields.size());
                    const bool down = key == SDLK_j || key == SDLK_DOWN;
                    const bool up = key == SDLK_k || key == SDLK_UP;
                    const bool less = key == SDLK_COMMA || key == SDLK_LEFT ||
                                      key == SDLK_MINUS;
                    const bool more = key == SDLK_PERIOD ||
                                      key == SDLK_RIGHT || key == SDLK_EQUALS;
                    if (adjust_typing) {
                        // The typed field owns the keyboard until it is
                        // committed or abandoned, exactly as the picker's hex
                        // field does.
                        const auto &field =
                            fields[static_cast<std::size_t>(std::clamp(
                                adjust_field, 0, std::max(count - 1, 0)))];
                        if (key == SDLK_ESCAPE) {
                            adjust_typing = false;
                            adjust_entry.clear();
                            if (!searching)
                                formwright_sdl::stop_text_input();
                        } else if (key == SDLK_BACKSPACE) {
                            if (!adjust_entry.empty())
                                adjust_entry.pop_back();
                        } else if (key == SDLK_u && ctrl) {
                            adjust_entry.clear();
                        } else if (key == SDLK_RETURN ||
                                   key == SDLK_KP_ENTER) {
                            char *end = nullptr;
                            const double typed =
                                std::strtod(adjust_entry.c_str(), &end);
                            const bool parsed = !adjust_entry.empty() &&
                                                end != adjust_entry.c_str() &&
                                                std::isfinite(typed);
                            if (!parsed) {
                                say("Not a number: " + adjust_entry);
                            } else {
                                if (field.real != nullptr)
                                    adjust_params.*(field.real) =
                                        static_cast<float>(typed);
                                else if (field.integer != nullptr)
                                    adjust_params.*(field.integer) =
                                        static_cast<std::uint32_t>(
                                            std::clamp(typed, 0.0, 100000.0));
                                dcc::clamp_primitive_params(adjust_kind,
                                                            adjust_params);
                                if (!write_primitive_geometry(
                                        adjust_object, adjust_kind,
                                        adjust_params, true))
                                    say("Could not rebuild the mesh with that "
                                        "value");
                            }
                            adjust_typing = false;
                            adjust_entry.clear();
                            if (!searching)
                                formwright_sdl::stop_text_input();
                        }
                        continue;
                    }
                    if (count > 0 && (down || up)) {
                        adjust_field =
                            (adjust_field + (down ? 1 : count - 1)) % count;
                        continue;
                    }
                    if (count > 0 && (less || more)) {
                        const auto &field = fields[static_cast<std::size_t>(
                            std::clamp(adjust_field, 0, count - 1))];
                        if (field.real != nullptr) {
                            // Multiplicative, because these are sizes: a fixed
                            // step that suits a radius of 50 is useless at
                            // 0.1. Shift is the fine one.
                            auto &value = adjust_params.*(field.real);
                            const float factor = shift ? 1.02F : 1.1F;
                            value = more ? value * factor : value / factor;
                        } else if (field.integer != nullptr) {
                            auto &value = adjust_params.*(field.integer);
                            const std::uint32_t step = shift ? 8U : 1U;
                            if (more)
                                value += step;
                            else
                                value = value > step ? value - step : 0U;
                        }
                        dcc::clamp_primitive_params(adjust_kind,
                                                    adjust_params);
                        if (!write_primitive_geometry(adjust_object,
                                                      adjust_kind,
                                                      adjust_params, true))
                            say("Could not rebuild the mesh with those "
                                "parameters");
                        continue;
                    }
                    if (count > 0 &&
                        (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                        // Enter starts typing the selected field rather than
                        // closing the panel: nudging finds a value by eye,
                        // typing sets one you know.
                        adjust_typing = true;
                        adjust_entry.clear();
                        formwright_sdl::start_text_input();
                        continue;
                    }
                    if (key == SDLK_ESCAPE || key == SDLK_F9) {
                        adjust_open = false;
                        adjust_typing = false;
                        adjust_entry.clear();
                        if (!searching)
                            formwright_sdl::stop_text_input();
                        continue;
                    }
                }
                if (key == SDLK_TAB) {
                    // Shift+Tab is the outliner, which is a panel and not a
                    // mode.
                    if (shift) {
                        if (outliner_open)
                            close_outliner();
                        else {
                            outliner_open = true;
                            clamp_outliner();
                        }
                    } else if (sculpt_on) {
                        // Blender's rule: from any interaction mode, Tab goes
                        // back to Object. Sculpt commits on the way out,
                        // exactly as pressing Y again would -- Tab must never
                        // be the quiet way to lose work.
                        if (!commit_sculpt_to_scene()) {
                            end_sculpt_stroke();
                            sculpt_on = false;
                        }
                        sculpt_brush_menu = false;
                        say("Mode: Object");
                    } else if (paint.painting()) {
                        // painting(), not brush_on: the brush flag is set from
                        // startup and only means something once a session is
                        // actually open, so testing it directly made the very
                        // first Tab a no-op that reported leaving a paint mode
                        // nobody had entered. The session, its layers and its
                        // history survive; only the brush goes down, which is
                        // what leaving paint mode means here.
                        paint.brush_on = false;
                        stroke_active = false;
                        stroke_end_pending = false;
                        pending_dabs.clear();
                        picker_open = false;
                        say("Mode: Object -- paint kept, P resumes");
                    } else {
                        set_edit_mode(!edit_mode);
                    }
                    continue;
                }
            }
            if (owner == Owner::transform && uv_xf != UvXf::none) {
                if (key == SDLK_ESCAPE || (ctrl && key == SDLK_z))
                    finish_island_transform(false);
                else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
                    finish_island_transform(true);
                else {
                    if ((key == SDLK_x || key == SDLK_u || key == SDLK_y ||
                         key == SDLK_v) &&
                        uv_xf != UvXf::rotate) {
                        const int axis =
                            key == SDLK_x || key == SDLK_u ? 0 : 1;
                        uv_xf_axis = uv_xf_axis == axis ? -1 : axis;
                    } else if ((key >= SDLK_0 && key <= SDLK_9) ||
                               key == SDLK_PERIOD || key == SDLK_MINUS)
                        uv_xf_numeric += static_cast<char>(key);
                    else if (key == SDLK_BACKSPACE && !uv_xf_numeric.empty())
                        uv_xf_numeric.pop_back();
                    int mx{}, my{}, sx{}, sy{};
                    formwright_sdl::mouse_state(&mx, &my);
                    scale_mouse(mx, my, sx, sy);
                    update_island_transform(static_cast<float>(sx),
                                            static_cast<float>(sy));
                    const std::string operation = uv_xf == UvXf::move ? "Move"
                                                  : uv_xf == UvXf::rotate
                                                      ? "Rotate"
                                                      : "Scale";
                    const std::string axis = uv_xf_axis == 0   ? " U"
                                             : uv_xf_axis == 1 ? " V"
                                                               : "";
                    const std::string unit = uv_xf == UvXf::rotate  ? " deg"
                                             : uv_xf == UvXf::scale ? "x"
                                                                    : " UV";
                    say(operation + axis + ": " +
                        (uv_xf_numeric.empty() ? "pointer"
                                               : uv_xf_numeric + unit) +
                        "; Enter keeps, Esc cancels");
                }
                continue;
            }
            if (owner == Owner::transform) {
                // A modal transform owns the keyboard until it is confirmed or
                // cancelled.
                int mx{}, my{};
                formwright_sdl::mouse_state(&mx, &my);
                if (key == SDLK_ESCAPE)
                    cancel_transform();
                else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
                    confirm_transform();
                else if (key == SDLK_TAB) {
                    snap_increments = !snap_increments;
                    update_transform(mx, my);
                } else if (key == SDLK_f && xf == Xf::grab) {
                    snap_surface = !snap_surface;
                    update_transform(mx, my);
                } else if (key == SDLK_n && xf == Xf::grab) {
                    snap_align_normal = !snap_align_normal;
                    update_transform(mx, my);
                } else if (key == SDLK_LCTRL || key == SDLK_RCTRL)
                    update_transform(mx, my);
                else if (key == SDLK_x || key == SDLK_y || key == SDLK_z) {
                    const int axis =
                        key == SDLK_x ? 0 : (key == SDLK_y ? 1 : 2);
                    // World axis, then (Move and Rotate) the object's own,
                    // then free again. Scale only ever has its own axes.
                    xf_plane = -1;
                    if (xf_axis != axis) {
                        xf_axis = axis;
                        xf_local = false;
                    } else if (!xf_local && xf != Xf::scale) {
                        xf_local = true;
                    } else {
                        xf_axis = -1;
                        xf_local = false;
                    }
                    update_transform(mx, my);
                } else if ((key >= SDLK_0 && key <= SDLK_9) ||
                           key == SDLK_PERIOD || key == SDLK_MINUS) {
                    xf_numeric += static_cast<char>(
                        key == SDLK_PERIOD  ? '.'
                        : key == SDLK_MINUS ? '-'
                                            : '0' + (key - SDLK_0));
                    update_transform(mx, my);
                } else if (key == SDLK_BACKSPACE && !xf_numeric.empty()) {
                    xf_numeric.pop_back();
                    update_transform(mx, my);
                }
            } else if (owner == Owner::text) {
                if (command_palette.open) {
                    if (key == SDLK_ESCAPE) {
                        command_palette.open = false;
                        command_palette.query.clear();
                        command_palette.selection = 0;
                        if (!searching && !renaming && !picker_typing)
                            formwright_sdl::stop_text_input();
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        if (const auto hit = dcc::command_palette_hit(
                                command_palette, command_palette_mode())) {
                            command_palette.open = false;
                            command_palette.query.clear();
                            command_palette.selection = 0;
                            if (!searching && !renaming && !picker_typing)
                                formwright_sdl::stop_text_input();
                            run_palette_command(*hit);
                        }
                    } else if (key == SDLK_BACKSPACE &&
                               !command_palette.query.empty()) {
                        command_palette.query.pop_back();
                        command_palette.selection = 0;
                    } else if (key == SDLK_u && ctrl) {
                        command_palette.query.clear();
                        command_palette.selection = 0;
                    } else if (key == SDLK_UP) {
                        command_palette.selection =
                            std::max(0, command_palette.selection - 1);
                    } else if (key == SDLK_DOWN) {
                        ++command_palette.selection;
                    }
                } else if (renaming) {
                    if (key == SDLK_ESCAPE)
                        stop_rename();
                    else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
                        commit_rename();
                    else if ((key == SDLK_BACKSPACE || key == SDLK_DELETE) &&
                             rename_all_selected) {
                        rename_entry.clear();
                        rename_all_selected = false;
                    } else if (key == SDLK_BACKSPACE && !rename_entry.empty())
                        rename_entry.pop_back();
                    else if (key == SDLK_u && ctrl) {
                        rename_entry.clear();
                        rename_all_selected = false;
                    } else if (key == SDLK_a && ctrl)
                        rename_all_selected = true;
                } else if (picker_typing) {
                    // The typed field owns the keyboard until it is committed
                    // or abandoned, the way the modal transform above does.
                    if (key == SDLK_ESCAPE)
                        close_picker_entry();
                    else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
                        commit_picker_entry();
                    else if (key == SDLK_BACKSPACE && !picker_entry.empty())
                        picker_entry.pop_back();
                    else if (key == SDLK_u && ctrl)
                        picker_entry.clear();
                } else {
                    // The outliner's search field.
                    if (key == SDLK_ESCAPE)
                        stop_search();
                    else if (key == SDLK_BACKSPACE && !query.empty()) {
                        query.pop_back();
                        cursor = find_match(search_origin, 1, true);
                        clamp_outliner();
                    } else if (key == SDLK_u && ctrl) {
                        query.clear();
                        cursor = search_origin;
                        clamp_outliner();
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        stop_search();
                    }
                }
            } else if (owner == Owner::console) {
                const int nitem = console_nitem();
                if (console_kind == 1 && key >= SDLK_1 && key <= SDLK_5) {
                    shade = static_cast<Shade>(key - SDLK_1);
                    console_open = false;
                } else if (console_kind == 2 && key >= SDLK_1 &&
                           key <= SDLK_7) {
                    paint_channel = static_cast<std::size_t>(key - SDLK_1);
                    console_open = false;
                } else if (console_kind == 2 &&
                           (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                    paint_channel = static_cast<std::size_t>(console_sel);
                    console_open = false;
                } else if (console_kind == 3 &&
                           (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                    // Scene Root, the collections, then a new one.
                    const auto collections = collection_indices();
                    const bool fresh =
                        console_sel > static_cast<int>(collections.size());
                    const auto chosen = selected_objects;
                    const int chosen_cursor = cursor;
                    begin_undo_group();
                    const int destination =
                        fresh ? new_collection()
                        : console_sel <= 0
                            ? -1
                            : collections[static_cast<std::size_t>(
                                  console_sel - 1)];
                    selected_objects = chosen;
                    cursor = chosen_cursor;
                    rebuild_visible();
                    const auto carried = outliner_drag_objects();
                    if (console_link) {
                        auto before = outliner_places();
                        for (const int object : selected_objects)
                            static_cast<void>(dcc::outliner_link(scene, object,
                                                                 destination));
                        outliner_commit(std::move(before));
                        outliner_tree_changed();
                        end_undo_group();
                        console_link = false;
                        console_open = false;
                        continue;
                    }
                    const bool valid =
                        std::ranges::none_of(carried, [&](int object) {
                            return destination >= 0 &&
                                   dcc::outliner_hierarchy(scene, {object})
                                       .contains(destination);
                        });
                    if (valid)
                        static_cast<void>(
                            outliner_move(carried, destination, -1));
                    end_undo_group();
                    console_open = false;
                } else if (key == SDLK_j || key == SDLK_DOWN)
                    console_sel = (console_sel + 1) % nitem;
                else if (key == SDLK_k || key == SDLK_UP)
                    console_sel = (console_sel + nitem - 1) % nitem;
                else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
                         console_kind == 4) {
                    console_open = false;
                    console_kind = 0;
                    console_note.clear();
                    if (console_sel == 0)
                        delete_selected(delete_hierarchy_pending);
                    delete_hierarchy_pending = false;
                } else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
                           console_kind == 1) {
                    shade = static_cast<Shade>(console_sel);
                    console_open = false;
                } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (console_page == 0 && console_sel == 0) {
                        console_page = 1;
                        console_sel = 0;
                    } else if (console_page == 0 && console_sel == 1) {
                        scene.objects.push_back(
                            {"Empty", 0, 0, -1, dcc::PreviewNodeKind::object,
                             dcc::PreviewObjectType::empty, false, false});
                        static_cast<void>(register_new_object("Empty"));
                        console_note = "Empty added to the outliner";
                        console_page = 2;
                    } else if (console_page == 0 && console_sel == 2) {
                        static_cast<void>(new_collection());
                        console_note = "Collection added";
                        console_page = 2;
                    } else if (console_page == 0 && console_sel == 3) {
                        if (scene.lights.size() >= 8) {
                            console_note =
                                "The viewport supports up to 8 lights";
                            console_page = 2;
                            clamp_outliner();
                            return;
                        }
                        // In front of the look-at point. A light dropped on
                        // that point sits inside the mesh, and only the back
                        // faces would see it.
                        const auto view = orbit_offset();
                        const float view_len = std::sqrt(dot(view, view));
                        const auto place =
                            view_len > 1.0e-4F
                                ? add(target, scale(view, 1.4F / view_len))
                                : add(target, dcc::Vec3{0.F, 1.4F, 0.F});
                        scene.lights.push_back({dcc::PreviewLightType::point,
                                                {1.F, 1.F, 1.F},
                                                40.F,
                                                place,
                                                {0.F, -1.F, 0.F},
                                                1.F,
                                                0.F});
                        scene.objects.push_back(
                            {"Light", 0, 0, -1, dcc::PreviewNodeKind::object,
                             dcc::PreviewObjectType::light, false, false});
                        static_cast<void>(register_new_object("Light"));
                        light_count = static_cast<int>(
                            std::min<std::size_t>(scene.lights.size(), 8));
                        console_note = "Point light added";
                        console_page = 2;
                    } else if (console_page == 0 && console_sel == 4) {
                        dcc::Vec3 right, up;
                        camera_basis(right, up);
                        static_cast<void>(right);
                        dcc::PreviewCamera camera;
                        camera.orthographic = ortho;
                        camera.position = add(target, orbit_offset());
                        camera.direction =
                            normalize(scale(orbit_offset(), -1.F));
                        camera.up = up;
                        scene.cameras.push_back(camera);
                        scene.objects.push_back(
                            {"Camera", 0, 0, -1, dcc::PreviewNodeKind::object,
                             dcc::PreviewObjectType::camera, false, false});
                        static_cast<void>(register_new_object("Camera"));
                        console_note = "Camera added at the current view";
                        console_page = 2;
                    } else if (console_page == 1) {
                        const auto kind =
                            static_cast<dcc::PrimitiveKind>(console_sel);
                        if (add_primitive(kind) >= 0) {
                            if (properties_on_screen) {
                                // Its parameters are already in the
                                // Properties Data tab; a page saying so
                                // would only sit over the viewport.
                                console_open = false;
                                say(std::string(dcc::primitive_name(kind)) +
                                    " added -- its parameters are in "
                                    "Properties");
                            } else {
                                console_note =
                                    std::string(dcc::primitive_name(kind)) +
                                    " added.  F9 adjusts it.";
                                console_page = 2;
                                console_sel = 0;
                            }
                        }
                    } else {
                        console_page = 0;
                        console_sel = 0;
                    }
                    clamp_outliner();
                }
            } else if (owner == Owner::paint) {
                if (key == SDLK_p && !ctrl) {
                    // Paint mode and its channel picker stay reachable with
                    // the outliner open, because the outliner cursor is what
                    // chooses the target.
                    if (shift) {
                        console_open = true;
                        console_kind = 2;
                        console_page = 0;
                        console_sel = static_cast<int>(paint_channel);
                    } else if (paint.active() && paint.object == cursor) {
                        // Sculpt and the brush share the pointer and the
                        // number row. Sculpt commits on the way out, as every
                        // other exit does: otherwise the object shows its
                        // shape from before the sculpt.
                        if (sculpt_on && !commit_sculpt_to_scene()) {
                            end_sculpt_stroke();
                            sculpt_on = false;
                        }
                        // Keep the textures, the layer stack and the undo
                        // history: the object goes on showing what was
                        // painted, and turning the brush back on resumes
                        // exactly where it left off. The copy onto the draw is
                        // what Material mode uses once this session is gone.
                        if (paint.brush_on)
                            publish_painted_material();
                        paint.brush_on = !paint.brush_on;
                        stroke_active = false;
                        stroke_end_pending = false;
                        pending_dabs.clear();
                        paint_note = paint.brush_on
                                         ? "Brush on"
                                         : "Brush off -- paint kept";
                        paint_note_until = formwright_sdl::ticks() + 2600;
                    } else {
                        if (sculpt_on && !commit_sculpt_to_scene()) {
                            end_sculpt_stroke();
                            sculpt_on = false;
                        }
                        begin_paint(cursor);
                    }
                } else if (ctrl) {
                    // Paint-mode editing keys, reachable with the outliner
                    // open because taking a stroke back must never depend on
                    // which panel has focus.
                    if (key == SDLK_z) {
                        undo_paint(shift);
                    } else if (key == SDLK_y && !shift && !alt) {
                        undo_paint(true); // Ctrl+Y, as Windows apps redo
                    } else if (key == SDLK_n && alt) {
                        add_layer_folder();
                    } else if ((key == SDLK_j || key == SDLK_k) && alt) {
                        move_into_folder(key == SDLK_k);
                    } else if (key == SDLK_n && shift) {
                        add_filter_layer();
                    } else if (key == SDLK_n) {
                        add_blank_layer();
                    } else if ((key == SDLK_j || key == SDLK_k) && shift) {
                        move_paint_layer(key == SDLK_k);
                    } else if (key == SDLK_DELETE) {
                        delete_paint_layer();
                    } else if (key == SDLK_i && alt) {
                        arm_freeze_pick();
                    } else if (key == SDLK_i && shift) {
                        arm_id_pick();
                    } else if (key == SDLK_i) {
                        anchor_mask();
                    } else if (key == SDLK_SEMICOLON || key == SDLK_QUOTE) {
                        step_layer_param(key == SDLK_QUOTE);
                    } else if (key == SDLK_LEFTBRACKET ||
                               key == SDLK_RIGHTBRACKET) {
                        // Shift is the fine step.
                        nudge_layer_param(
                            (key == SDLK_RIGHTBRACKET ? 1.F : -1.F) *
                            (shift ? 0.1F : 1.F));
                    } else if (key == SDLK_j || key == SDLK_k) {
                        if (!paint.layers.empty()) {
                            const auto count = paint.layers.size();
                            paint.active_layer =
                                (paint.active_layer +
                                 (key == SDLK_j ? count - 1 : 1)) %
                                count;
                            say("Layer " +
                                paint.layers[paint.active_layer].name);
                        }
                    } else if (key == SDLK_c && alt) {
                        int cx = 0, cy = 0;
                        formwright_sdl::mouse_state(&cx, &cy);
                        int dw_now = 0, dh_now = 0;
                        drawable_size(dw_now, dh_now);
                        clone_source_set = true;
                        clone_source_x = static_cast<float>(cx);
                        clone_source_y = static_cast<float>(dh_now - cy);
                        say("Clone source set at the pointer");
                    } else if (key == SDLK_e && alt) {
                        const auto presets = dcc::export_presets();
                        paint_export_preset =
                            (paint_export_preset + 1) % presets.size();
                        say("Export preset: " +
                            presets[paint_export_preset].name +
                            "  (Ctrl+Shift+S exports)");
                    } else if (key == SDLK_e) {
                        browser_open = !browser_open;
                        say(browser_open ? "Material library"
                                         : "Material library closed");
                    } else if (key == SDLK_f && alt) {
                        const auto library = smart_material_library();
                        if (library.empty()) {
                            say("No smart materials");
                        } else {
                            smart_cursor %= library.size();
                            static_cast<void>(
                                apply_smart_material(library[smart_cursor++]));
                        }
                    } else if (key == SDLK_f) {
                        if (shift && paint.layer() != nullptr &&
                            paint.layer()->filter)
                            cycle_filter_preset(false);
                        else if (shift)
                            cycle_fill_material(false);
                        else
                            add_fill_layer();
                    } else if (key == SDLK_u && alt) {
                        toggle_fill_projection();
                    } else if (key == SDLK_u) {
                        scale_fill(!shift);
                    } else if (key == SDLK_m && alt) {
                        invert_freeze();
                    } else if (key == SDLK_m) {
                        if (shift)
                            toggle_mask_enabled();
                        else
                            cycle_mask_target();
                    } else if (key == SDLK_b && alt) {
                        open_bake_tab();
                    } else if (key == SDLK_b) {
                        cycle_layer_blend(shift);
                    } else if (key == SDLK_g) {
                        if (alt)
                            cycle_mask_generator_op();
                        else
                            apply_mask_generator(shift);
                    } else if (key == SDLK_9 || key == SDLK_0) {
                        step_layer_opacity(key == SDLK_0);
                    } else if (key == SDLK_h) {
                        toggle_layer_visible();
                    } else if (key == SDLK_s) {
                        // Ctrl+S keeps the session; Ctrl+Shift+S is how it
                        // leaves as PNGs.
                        if (shift)
                            export_painted();
                        else
                            save_painted();
                    } else {
                        load_painted();
                    }
                } else if ((key >= SDLK_1 && key <= SDLK_7) ||
                           (shift && (key == SDLK_8 || key == SDLK_9 ||
                                      key == SDLK_0))) {
                    // 1-7 the core channels; Shift+8 9 0 arm the
                    // subchannels (plain 9 and 0 set the opacity).
                    const auto channel =
                        key == SDLK_0 ? kChSubsurfaceScale
                                      : static_cast<std::size_t>(key - SDLK_1);
                    if (shift) {
                        // Arming is independent of editing: one stroke writes
                        // every armed channel in the single pass it already
                        // makes.
                        channel_armed[channel] = !channel_armed[channel];
                        say(std::string(kChannelNames[channel]) +
                            (channel_armed[channel] ? " armed"
                                                    : " not painted"));
                    } else {
                        paint_channel = channel;
                        say(std::string("Channel: ") + kChannelNames[channel] +
                            (channel_armed[channel]
                                 ? ""
                                 : "  (not armed; Shift+" +
                                       channel_key_name(channel) + " arms)"));
                    }
                } else if (key == SDLK_x || key == SDLK_y || key == SDLK_z) {
                    // As in sculpt: X, or Shift and the axis.
                    const int shown =
                        key == SDLK_x ? 0 : (key == SDLK_y ? 1 : 2);
                    const auto axis =
                        static_cast<std::size_t>(stored_axis(shown));
                    paint_mirror[axis] = !paint_mirror[axis];
                    say(std::string("Paint symmetry ") + "XYZ"[shown] +
                        (paint_mirror[axis] ? " on" : " off"));
                } else if (key == SDLK_k && !shift) {
                    picker_open = !picker_open;
                    if (!picker_open && picker_typing)
                        close_picker_entry();
                    say(picker_open
                            ? "Picker open  (drag, or Enter to type a value)"
                            : "Picker closed");
                } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    begin_picker_entry();
                    swallow_text = true;
                } else if (key == SDLK_COMMA || key == SDLK_PERIOD) {
                    if (shift)
                        brush_spacing = std::clamp(
                            brush_spacing * (key == SDLK_COMMA ? 0.8F : 1.25F),
                            0.02F, 2.F);
                    else
                        brush_radius = std::clamp(
                            brush_radius * (key == SDLK_COMMA ? 0.8F : 1.25F),
                            2.F, 512.F);
                } else if (key == SDLK_SEMICOLON || key == SDLK_QUOTE) {
                    brush_hardness =
                        std::clamp(brush_hardness +
                                       (key == SDLK_SEMICOLON ? -0.1F : 0.1F),
                                   0.F, 1.F);
                } else if (key == SDLK_9 || key == SDLK_0) {
                    brush_opacity = std::clamp(
                        brush_opacity + (key == SDLK_9 ? -0.1F : 0.1F), 0.05F,
                        1.F);
                } else if (alt &&
                           (key == SDLK_g || key == SDLK_r || key == SDLK_s)) {
                    if (sculpt_stencil.empty())
                        say("No stencil loaded -- N picks an image");
                    else
                        begin_stencil_transform(key);
                } else if (alt && key == SDLK_a) {
                    sculpt_brush.alpha = {};
                    surface_brush.alpha = {};
                    paint_alpha_image = {};
                    paint_alpha_path.clear();
                    paint_alpha_from = nullptr;
                    say("Brush alpha cleared");
                } else if (key == SDLK_a) {
                    load_sculpt_alpha_file();
                } else if (key == SDLK_n) {
                    if (!shift) {
                        load_sculpt_stencil_file();
                    } else if (sculpt_stencil.empty()) {
                        say("No stencil loaded -- N picks an image");
                    } else {
                        sculpt_stencil.visible = !sculpt_stencil.visible;
                        stencil_xf = StencilXf::none;
                        bind_sculpt_stencil();
                        say(sculpt_stencil.visible ? "Stencil shown"
                                                   : "Stencil hidden");
                    }
                } else if (key == SDLK_j) {
                    if (shift) {
                        paint_random_turn = !paint_random_turn;
                        say(paint_random_turn ? "Random alpha turn on"
                                              : "Random alpha turn off");
                    } else {
                        // Scatter, then size jitter with it: off, light,
                        // strong.
                        paint_scatter = paint_scatter == 0.F    ? 0.3F
                                        : paint_scatter == 0.3F ? 0.8F
                                                                : 0.F;
                        paint_size_jitter = paint_scatter * 0.5F;
                        char buffer[64];
                        std::snprintf(buffer, sizeof buffer,
                                      "Scatter %.0f%%, size jitter %.0f%%",
                                      static_cast<double>(paint_scatter) * 100,
                                      static_cast<double>(paint_size_jitter) *
                                          100);
                        say(buffer);
                    }
                } else if (key == SDLK_b) {
                    const auto count = static_cast<int>(PaintTool::count);
                    paint_tool =
                        static_cast<PaintTool>((static_cast<int>(paint_tool) +
                                                (shift ? count - 1 : 1)) %
                                               count);
                    say(std::string("Tool: ") +
                        kPaintToolNames[static_cast<std::size_t>(paint_tool)] +
                        (paint_tool == PaintTool::clone
                             ? "  (Alt+click sets the source)"
                         : paint_tool == PaintTool::fill
                             ? "  (click: UV island, Ctrl+click: object)"
                             : ""));
                } else if (key == SDLK_c) {
                    const std::size_t step =
                        shift ? kPaintSwatchCount - 1 : std::size_t{1};
                    paint_swatch = (paint_swatch + step) % kPaintSwatchCount;
                    apply_swatch(paint_channel, paint_swatch);
                    say(std::string(kChannelNames[paint_channel]) + " " +
                        channel_value_text(paint_channel) + "   swatch " +
                        std::to_string(paint_swatch + 1) + "/" +
                        std::to_string(kPaintSwatchCount));
                }
            } else if (owner == Owner::sculpt) {
                sculpt_key(key, ctrl, shift, alt);
            } else {
                bool claimed = owner == Owner::outliner;
                // Where the keyboard leaves the outliner's cursor is what is
                // selected. They used to be separate: the cursor moved, the
                // selection did not, and since a transform acts on the cursor,
                // G then moved an object that was not the one drawn as
                // selected. Only a click, an add or a delete ever brought the
                // two back together.
                const int cursor_before = cursor;
                if (owner == Owner::outliner) {
                    if (outliner_key(key, ctrl, shift, alt)) {
                        // Handled there, ahead of the plain letters below.
                    } else if ((key == SDLK_j && !ctrl) || key == SDLK_DOWN)
                        move_cursor(1); // Ctrl+J is Join, below
                    else if (key == SDLK_k || key == SDLK_UP)
                        move_cursor(-1);
                    else if ((key == SDLK_f && ctrl) || key == SDLK_PAGEDOWN)
                        move_cursor(list_rows());
                    else if ((key == SDLK_b && ctrl && !alt) ||
                             key == SDLK_PAGEUP)
                        move_cursor(-list_rows());
                    else if (key == SDLK_d && ctrl)
                        move_cursor(std::max(1, list_rows() / 2));
                    else if (key == SDLK_u && ctrl)
                        move_cursor(-std::max(1, list_rows() / 2));
                    else if (key == SDLK_h && shift)
                        jump_visible(scroll);
                    else if (key == SDLK_m && shift)
                        jump_visible(scroll + list_rows() / 2);
                    else if (key == SDLK_l && shift)
                        jump_visible(scroll + list_rows() - 1);
                    else if (key == SDLK_SPACE ||
                             ((key == SDLK_h || key == SDLK_l) && !shift &&
                              !ctrl)) {
                        const auto &kids =
                            outliner_children[static_cast<std::size_t>(
                                cursor)];
                        if (key == SDLK_h && !kids.empty() &&
                            expanded[static_cast<std::size_t>(cursor)])
                            expanded[static_cast<std::size_t>(cursor)] = 0;
                        else if (key == SDLK_h &&
                                 scene.objects[static_cast<std::size_t>(
                                                   cursor)]
                                         .parent >= 0)
                            cursor =
                                scene.objects[static_cast<std::size_t>(cursor)]
                                    .parent;
                        else if (key == SDLK_l && !kids.empty() &&
                                 !expanded[static_cast<std::size_t>(cursor)])
                            expanded[static_cast<std::size_t>(cursor)] = 1;
                        else if (key == SDLK_l && !kids.empty())
                            cursor = kids[0];
                        else if (key == SDLK_SPACE && !kids.empty())
                            expanded[static_cast<std::size_t>(cursor)] =
                                static_cast<char>(
                                    !expanded[static_cast<std::size_t>(
                                        cursor)]);
                        clamp_outliner();
                    } else if (key == SDLK_HOME) {
                        // Not g g: plain G is the viewport's grab, and the
                        // first g of the pair swallowed it whenever the
                        // outliner was open.
                        jump_visible(0);
                    } else if (key == SDLK_END || (key == SDLK_g && shift)) {
                        rebuild_visible();
                        jump_visible(static_cast<int>(visible.size()) - 1);
                    } else if (key == SDLK_n) {
                        if (!query.empty()) {
                            cursor = find_match(cursor, shift ? -1 : 1, false);
                            clamp_outliner();
                        }
                    } else if (key == SDLK_SLASH) {
                        searching = true;
                        query.clear();
                        search_origin = cursor;
                        swallow_text = true;
                        formwright_sdl::start_text_input();
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        frame_cursor();
                    } else if (key == SDLK_MINUS) {
                        exposure = std::max(0.002F, exposure * 0.7F);
                        env_exposure = std::max(0.01F, env_exposure * 0.7F);
                    } else if (key == SDLK_EQUALS || key == SDLK_PLUS) {
                        exposure = std::min(8.F, exposure / 0.7F);
                        env_exposure = std::min(32.F, env_exposure / 0.7F);
                    } else if (key == SDLK_c && !ctrl) {
                        if (shift)
                            set_expanded_all(0);
                        else if (!outliner_children[static_cast<std::size_t>(
                                                        cursor)]
                                      .empty())
                            expanded[static_cast<std::size_t>(cursor)] = 0;
                        clamp_outliner();
                    } else if (key == SDLK_o && !ctrl) {
                        if (shift)
                            set_expanded_all(1);
                        else if (!outliner_children[static_cast<std::size_t>(
                                                        cursor)]
                                      .empty())
                            expanded[static_cast<std::size_t>(cursor)] = 1;
                        clamp_outliner();
                    } else if (key == SDLK_v && !ctrl) {
                        auto before = outliner_places();
                        for (const int object_index : selected_objects) {
                            auto &object =
                                scene.objects[static_cast<std::size_t>(
                                    object_index)];
                            if (shift)
                                object.hide_render = !object.hide_render;
                            else
                                object.hide_viewport = !object.hide_viewport;
                        }
                        outliner_commit(std::move(before));
                    } else if (key == SDLK_m && ctrl && !shift) {
                        console_open = true;
                        console_kind = 3;
                        console_link = false;
                        console_page = 0;
                        console_sel = 0;
                        swallow_text = true;
                    } else if ((key == SDLK_LEFTBRACKET ||
                                key == SDLK_RIGHTBRACKET) &&
                               !ctrl && !alt) {
                        auto before = outliner_places();
                        if (dcc::preview_move_sibling(
                                scene, cursor,
                                key == SDLK_LEFTBRACKET ? -1 : 1)) {
                            outliner_commit(std::move(before));
                            rebuild_outliner_tree();
                            clamp_outliner();
                            say(key == SDLK_LEFTBRACKET
                                    ? "Moved up in the outliner"
                                    : "Moved down in the outliner");
                        } else {
                            say("Already at the end of this collection");
                        }
                    } else if (key == SDLK_m && !shift) {
                        show_memory = !show_memory;
                    } else if (key == SDLK_b && !ctrl) {
                        show_bounds = !show_bounds;
                    } else {
                        // Not an outliner binding. The panel is not modal, so
                        // the key goes on to the viewport underneath instead
                        // of dying here.
                        claimed = false;
                    }
                    // Every path above that moves the cursor lands here, so
                    // the two cannot drift apart again. A click still sets the
                    // selection directly, which is what keeps Ctrl-click multi
                    // and Shift range.
                    dcc::sync_outliner_navigation_selection(
                        cursor_before, cursor, object_count(),
                        selected_objects);
                }
                if (!claimed)
                    viewport_key(key, ctrl, shift, alt);
            }
        } else if (event.type == SDL_MOUSEBUTTONDOWN &&
                   pose_xf != PoseXf::none) {
            if (event.button.button == SDL_BUTTON_LEFT)
                finish_pose_transform(true);
            else if (event.button.button == SDL_BUTTON_RIGHT)
                finish_pose_transform(false);
        } else if (event.type == SDL_MOUSEMOTION && pose_xf != PoseXf::none) {
            update_pose_transform(formwright_sdl::motion_x(event),
                                  formwright_sdl::motion_y(event));
        } else if (event.type == SDL_MOUSEBUTTONUP && xf != Xf::none &&
                   xf_by_handle && event.button.button == SDL_BUTTON_LEFT) {
            // A handle's drag ends where it is let go.
            confirm_transform();
        } else if (event.type == SDL_MOUSEBUTTONDOWN && xf != Xf::none) {
            // Left confirms, right cancels: the Blender modal convention.
            if (event.button.button == SDL_BUTTON_LEFT)
                confirm_transform();
            else if (event.button.button == SDL_BUTTON_RIGHT)
                cancel_transform();
        } else if (event.type == SDL_MOUSEMOTION && xf != Xf::none) {
            update_transform(formwright_sdl::motion_x(event),
                             formwright_sdl::motion_y(event));
        } else if (event.type == SDL_MOUSEBUTTONDOWN) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::button_x(event),
                        formwright_sdl::button_y(event), mx, my);
            last_x = formwright_sdl::button_x(event);
            last_y = formwright_sdl::button_y(event);
            int dw{}, dh{};
            drawable_size(dw, dh);
            static_cast<void>(dw);
            const auto mouse_mod = SDL_GetModState();
            const float fx = static_cast<float>(mx),
                        fy = static_cast<float>(my);
            // Right-click abandons a gesture being drawn, as it cancels a
            // transform.
            if (gesture.dragging && event.button.button == SDL_BUTTON_RIGHT) {
                finish_gesture(false);
                continue;
            }
            if (filter_tool.dragging &&
                event.button.button == SDL_BUTTON_RIGHT) {
                finish_filter_drag(false);
                continue;
            }
            if (event.button.button == SDL_BUTTON_LEFT) {
                // The ADD / SUBTRACT pill on the sculpt panel: the same toggle
                // as V.
                if (sculpt_on && invert_pill[2] > 0.F &&
                    fx >= invert_pill[0] &&
                    fx <= invert_pill[0] + invert_pill[2] &&
                    fy >= invert_pill[1] &&
                    fy <= invert_pill[1] + invert_pill[3]) {
                    toggle_sculpt_invert();
                    drag = Drag::none;
                    continue;
                }
            }
            // Picking freeze regions takes clicks until a right click.
            if (paint.freeze_picking && paint.painting()) {
                if (event.button.button == SDL_BUTTON_LEFT) {
                    static_cast<void>(pick_freeze_region(mx, my));
                } else if (event.button.button == SDL_BUTTON_RIGHT) {
                    paint.freeze_picking = false;
                    // The right click that ends picking opens no menu.
                    workspace_right_pending = false;
                    say_freeze();
                }
                drag = Drag::none;
                continue;
            }
            // An armed ID pick takes the click instead of a stroke; right
            // click disarms it.
            if (paint.id_picking && paint.painting()) {
                if (event.button.button == SDL_BUTTON_LEFT)
                    static_cast<void>(
                        pick_id_region(mx, my, (mouse_mod & KMOD_SHIFT) != 0));
                else if (event.button.button == SDL_BUTTON_RIGHT) {
                    paint.id_picking = false;
                    workspace_right_pending = false;
                    say("ID pick cancelled");
                }
                drag = Drag::none;
                continue;
            }
            // A modal island transform ends on a click, the way the object
            // ones do: left keeps the island where it is, right puts it back.
            if (uv_xf != UvXf::none) {
                finish_island_transform(event.button.button !=
                                        SDL_BUTTON_RIGHT);
                drag = Drag::none;
                continue;
            }
            // The atlas panel's frame: the title bar moves it (a double
            // click puts it back in the dock at its default size), the
            // bottom-right grip resizes it, and the rest of the frame keeps
            // its clicks from the camera underneath.
            if (atlas_panel_hit(fx, fy) && !atlas_hit(fx, fy)) {
                if (event.button.button == SDL_BUTTON_LEFT &&
                    atlas_view == AtlasView::docked) {
                    if (atlas_title_hit(fx, fy) && event.button.clicks >= 2) {
                        atlas_floating = false;
                        atlas_user_side = 0.F;
                        save_atlas_layout();
                        say("UV panel docked at its default size");
                        drag = Drag::none;
                    } else if (atlas_grip_hit(fx, fy) ||
                               atlas_title_hit(fx, fy)) {
                        drag = atlas_grip_hit(fx, fy) ? Drag::atlas_resize
                                                      : Drag::atlas_move;
                        atlas_drag_x = fx;
                        atlas_drag_y = fy;
                        atlas_drag_from_x = atlas_panel_x;
                        atlas_drag_from_y = atlas_panel_y;
                        atlas_drag_from_side = atlas_side;
                    } else
                        drag = Drag::none;
                } else
                    drag = Drag::none;
                continue;
            }
            // The atlas panel takes its own clicks: picking an island,
            // grabbing a handle, or panning. None of them reaches the camera
            // underneath.
            if (atlas_hit(fx, fy)) {
                if (event.button.button == SDL_BUTTON_LEFT) {
                    if (const auto handle = atlas_handle_at(fx, fy);
                        (mouse_mod & KMOD_SHIFT) == 0 &&
                        handle != UvXf::none) {
                        begin_island_transform(handle);
                        // Anchor to the click that owns this drag, including
                        // tablet/replay events independent of OS mouse state.
                        atlas_uv_at(fx, fy, uv_xf_anchor_u, uv_xf_anchor_v);
                        uv_xf_pointer_angle =
                            std::atan2(uv_xf_anchor_v - uv_xf_centre.y,
                                       uv_xf_anchor_u - uv_xf_centre.x);
                        uv_handle_drag = true;
                        say("Drag UV handle; release applies, Esc cancels");
                    } else
                        select_island_at(fx, fy);
                    drag = Drag::none;
                } else {
                    drag = Drag::atlas_pan;
                }
                continue;
            }
            if (event.button.button == SDL_BUTTON_RIGHT && uv_path_active) {
                set_seam_tool(false);
                drag = Drag::none;
            } else if (event.button.button == SDL_BUTTON_LEFT &&
                       uv_path_active) {
                // Edit-mode seam clicks are modal: consume the click even when
                // the projected vertex is outside the pick radius, so it
                // cannot fall through into an accidental orbit. The helper
                // reports why the click was rejected through the status HUD.
                if (!commit_uv_path_click(mx, my,
                                          (mouse_mod & KMOD_CTRL) != 0))
                    say("Click closer to a mesh vertex");
                drag = Drag::none;
            } else if (event.button.button == SDL_BUTTON_LEFT &&
                       show_uv_islands && (mouse_mod & KMOD_CTRL) != 0 &&
                       (mouse_mod & KMOD_SHIFT) != 0) {
                if (!mark_uv_edge_at(mx, my))
                    say("Seam mark: click closer to a mesh edge");
                drag = Drag::none;
            } else if (console_open &&
                       event.button.button == SDL_BUTTON_LEFT) {
                float cx{}, cy{}, cw{}, ch{};
                console_rect(cx, cy, cw, ch);
                const float fmx = static_cast<float>(mx),
                            fmy = static_cast<float>(my);
                if (fmx >= cx && fmx <= cx + cw && fmy >= cy &&
                    fmy <= cy + ch) {
                    const int nitem = console_nitem();
                    const int row = static_cast<int>((fmy - cy - 50.F) / 36.F);
                    if (row >= 0 && row < nitem) {
                        console_sel = row;
                        if (console_kind == 1) {
                            shade = static_cast<Shade>(console_sel);
                            console_open = false;
                        } else if (console_kind == 2) {
                            paint_channel =
                                static_cast<std::size_t>(console_sel);
                            console_open = false;
                        }
                    }
                } else {
                    console_open = false;
                }
                drag = Drag::none;
            } else if (event.button.button == SDL_BUTTON_LEFT &&
                       browser_press(static_cast<float>(mx),
                                     static_cast<float>(my))) {
                drag = Drag::none;
            } else if (event.button.button == SDL_BUTTON_LEFT &&
                       picker_press(static_cast<float>(mx),
                                    static_cast<float>(my))) {
                drag = Drag::none;
            } else if (event.button.button == SDL_BUTTON_LEFT &&
                       over_outliner(static_cast<float>(mx),
                                     static_cast<float>(dw)) &&
                       static_cast<float>(my) >= kWorkspacePanelTop &&
                       static_cast<float>(my) <
                           static_cast<float>(dh) - kStatusH) {
                // A data mode's rows are controls; nothing here for them.
                if (!outliner_tree_mode()) {
                    drag = Drag::none;
                    continue;
                }
                if (static_cast<float>(my) < kWorkspacePanelTop + kHeaderH) {
                    // The Scene Collection's row: the root is the active one.
                    if (static_cast<float>(my) >=
                        kWorkspacePanelTop + kHeaderH - kRowH) {
                        active_collection = -1;
                        selected_objects.clear();
                    }
                    drag = Drag::none;
                    continue;
                }
                rebuild_visible();
                const int row =
                    static_cast<int>((static_cast<float>(my) -
                                      kWorkspacePanelTop - kHeaderH) /
                                     kRowH) +
                    scroll;
                if (outliner_open && row >= 0 &&
                    row < static_cast<int>(visible.size())) {
                    const int clicked = visible[static_cast<std::size_t>(row)];
                    const auto mods = SDL_GetModState();
                    const auto clicked_node =
                        static_cast<std::size_t>(clicked);
                    const float row_x = static_cast<float>(mx) -
                                        outliner_x(static_cast<float>(dw));
                    const float indent =
                        kTreePad +
                        static_cast<float>(
                            visible_depth[static_cast<std::size_t>(row)] + 1) *
                            kDepthStep;
                    // A contents row selects its object and shows it in
                    // Properties.
                    if (const auto kind =
                            visible_kind[static_cast<std::size_t>(row)];
                        kind != 0) {
                        selected_objects.clear();
                        selected_objects.insert(clicked);
                        cursor = clicked;
                        workspace_properties = true;
                        workspace_tab = kind == 2 ? 2 : 0;
                        if (kind == 2)
                            workspace_slot =
                                visible_slot[static_cast<std::size_t>(row)];
                        workspace_property_scroll = 0;
                        drag = Drag::none;
                        continue;
                    }
                    // The chevron folds the row.
                    const bool has_children =
                        !outliner_children[clicked_node].empty();
                    const bool has_contents =
                        outliner_show_contents &&
                        scene.objects[clicked_node].kind ==
                            dcc::PreviewNodeKind::object &&
                        scene.objects[clicked_node].type ==
                            dcc::PreviewObjectType::mesh &&
                        scene.objects[clicked_node].draw_count > 0;
                    const bool is_folder =
                        has_children || has_contents ||
                        scene.objects[clicked_node].kind ==
                            dcc::PreviewNodeKind::collection;
                    if (is_folder && row_x >= indent &&
                        row_x < indent + kChevSlot) {
                        const bool open =
                            has_children ? expanded[clicked_node] != 0
                                         : contents_open.contains(clicked);
                        expanded[clicked_node] = open ? 0 : 1;
                        if (has_contents) {
                            if (open)
                                contents_open.erase(clicked);
                            else
                                contents_open.insert(clicked);
                        }
                        rebuild_visible();
                        clamp_outliner();
                        drag = Drag::none;
                        continue;
                    }
                    outliner_cursor_row = row;
                    const float name_end = outliner_x(static_cast<float>(dw)) +
                                           outliner_columns_left();
                    const bool on_name = static_cast<float>(mx) < name_end;
                    const bool plain =
                        (mods & (KMOD_CTRL | KMOD_SHIFT)) == 0 && on_name;
                    // The eye and camera columns, counted from the outliner's
                    // own left edge, change no selection.
                    const float column = static_cast<float>(mx) -
                                         outliner_x(static_cast<float>(dw));
                    if (const float left = outliner_columns_left();
                        column >= left) {
                        const auto shown = outliner_columns();
                        const auto at = static_cast<std::size_t>(
                            (column - left) / kOutlinerColumn);
                        if (at < shown.size())
                            outliner_column_click(clicked, shown[at], mods);
                        drag = Drag::none;
                        continue;
                    }
                    const auto now = formwright_sdl::ticks();
                    if (plain && clicked == outliner_click_object &&
                        now - outliner_click_at < 500) {
                        // A double click renames in place.
                        selected_objects.clear();
                        selected_objects.insert(clicked);
                        cursor = clicked;
                        outliner_click_object = -1;
                        stop_search();
                        begin_rename();
                        drag = Drag::none;
                        continue;
                    }
                    outliner_click_object = plain ? clicked : -1;
                    outliner_click_at = now;
                    const bool narrow = plain &&
                                        selected_objects.contains(clicked) &&
                                        selected_objects.size() > 1;
                    if (plain && !(searching && !query.empty())) {
                        outliner_drag = {};
                        outliner_drag.pressed = true;
                        outliner_drag.narrow = narrow;
                        outliner_drag.object = clicked;
                        outliner_drag.press_x = static_cast<float>(mx);
                        outliner_drag.press_y = static_cast<float>(my);
                    }
                    if (narrow) {
                        // A drag takes them all; a release narrows to this.
                    } else if ((mods & KMOD_CTRL) != 0) {
                        if (!selected_objects.insert(clicked).second)
                            selected_objects.erase(clicked);
                        if (selected_objects.empty())
                            selected_objects.insert(clicked);
                    } else if ((mods & KMOD_SHIFT) != 0) {
                        const int a = visible_index(cursor),
                                  b = visible_index(clicked);
                        selected_objects.clear();
                        for (int n = std::min(a, b); n <= std::max(a, b); ++n)
                            selected_objects.insert(
                                visible[static_cast<std::size_t>(n)]);
                    } else {
                        selected_objects.clear();
                        selected_objects.insert(clicked);
                    }
                    cursor = clicked;
                    set_active_collection_from(clicked);
                    stop_search();
                    clamp_outliner();
                } else if (outliner_open && row >= 0) {
                    // Below the last row: a click clears the selection, and a
                    // drag is a box.
                    const auto mods = SDL_GetModState();
                    outliner_box = {};
                    outliner_box.pending = true;
                    outliner_box.extend =
                        (mods & (KMOD_CTRL | KMOD_SHIFT)) != 0;
                    outliner_box.x0 = outliner_box.x = static_cast<float>(mx);
                    outliner_box.y0 = outliner_box.y = static_cast<float>(my);
                    if (outliner_box.extend)
                        outliner_box.base = selected_objects;
                }
                drag = Drag::none;
            } else if (sculpt_on && surface_mode && surface &&
                       !sculpt_brush_menu &&
                       event.button.button == SDL_BUTTON_LEFT) {
                if (gesture.armed) {
                    gesture_press(fx, fy, (mouse_mod & KMOD_CTRL) != 0);
                    drag = Drag::none;
                    continue;
                }
                if (filter_tool.armed) {
                    filter_press(fx);
                    drag = Drag::none;
                    continue;
                }
                int pose_handle_axis = -1;
                const auto pose_handle =
                    pose_handle_at(fx, fy, pose_handle_axis);
                if (pose_handle != PoseXf::none) {
                    begin_pose_transform(pose_handle, pose_handle_axis);
                    drag = Drag::none;
                    continue;
                }
                // No pose handle claimed the click; let the normal brush
                // branch below receive it. Shift is Smooth here, as in voxel
                // sculpt (middle-drag pans).
                dcc::Vec3 origin{}, direction{};
                pointer_ray(mx, my, origin, direction);
                if (const auto hit =
                        surface->stroke_point(origin, direction)) {
                    float pressure = 1.F;
#if FORMWRIGHT_HAS_PEN
                    if (tablet.pen)
                        pressure = tablet.pressure;
#endif
                    surface_brush.invert = stroke_invert();
                    surface_anchor = hit->point;
                    surface_plane = direction;
                    surface->set_view_direction(direction);
                    surface->detail().world_per_pixel =
                        world_per_pixel_at(hit->point);
                    surface->begin();
                    sculpt_stroke = true;
                    ++stroke_serial;
                    if (surface->dab(hit->point, surface_brush, pressure) &&
                        surface_brush.mode != dcc::SurfaceBrushMode::pose)
                        sculpt_unsaved = true;
                } else {
                    sculpt_press_pending =
                        event.button.button == SDL_BUTTON_LEFT;
                }
                drag = Drag::none;
            } else if (paint.painting() &&
                       event.button.button == SDL_BUTTON_LEFT &&
                       (SDL_GetModState() & KMOD_SHIFT) == 0) {
                // Left-drag paints instead of orbiting while a session is
                // open. The camera therefore cannot move mid-stroke, which is
                // what lets one depth prepass serve the whole drag.
                if (stencil_xf != StencilXf::none) {
                    stencil_xf = StencilXf::none;
                    say("Stencil placed");
                    drag = Drag::none;
                    continue;
                }
                if ((SDL_GetModState() & KMOD_ALT) != 0 &&
                    paint_tool == PaintTool::clone) {
                    clone_source_set = true;
                    clone_source_x = static_cast<float>(mx);
                    clone_source_y = static_cast<float>(dh - my);
                    say("Clone source set");
                    drag = Drag::none;
                    continue;
                }
                if (const auto *layer = paint.layer();
                    layer != nullptr && layer->folder) {
                    say("Folder: paint a layer inside it (Ctrl+J/K)");
                    drag = Drag::none;
                    continue;
                }
                if (const auto *layer = paint.layer(); layer != nullptr &&
                                                       layer->procedural() &&
                                                       !paint.mask_target) {
                    // A fill's channels belong to its graph: the next render
                    // (a material, repeats, undo, a mesh change) would wipe
                    // the stroke. A filter has none to paint. Its mask is
                    // what takes paint.
                    say(std::string(layer->filter ? "Filter" : "Fill") +
                        " layer: paint its mask (Ctrl+M) or a layer above "
                        "(Ctrl+N)");
                    drag = Drag::none;
                    continue;
                }
                if (armed_count() == 0) {
                    // Six channels, none of them armed: the pass would write
                    // nothing, so say why rather than swallowing the drag.
                    say("No channel armed: switch one on in Properties > "
                        "Tool (or Shift+1-0)");
                    drag = Drag::none;
                    continue;
                }
                if (!paint.mask_target && (paint_tool == PaintTool::paint ||
                                           paint_tool == PaintTool::fill))
                    remember_colors();
                if (paint_tool == PaintTool::fill && !paint.mask_target) {
                    bucket_pending = true;
                    bucket_whole = (SDL_GetModState() & KMOD_CTRL) != 0;
                    bucket_x = static_cast<float>(mx);
                    bucket_y = static_cast<float>(dh - my);
                    drag = Drag::none;
                    continue;
                }
                smudge_have_last = false;
                clone_offset_set = false;
                stroke_active = true;
                ++stroke_serial;
                stroke_leftover = 0.F;
                // Each stroke re-probes whether a scissor is worth deriving.
                paint_scissor_fraction = 0.F;
                stroke_x = static_cast<float>(mx);
                stroke_y = static_cast<float>(
                    dh - my); // GL screen origin is bottom-left
                stroke_pressure =
#if FORMWRIGHT_HAS_PEN
                    tablet.pen ? tablet.pressure : 1.F;
#else
                    1.F;
#endif
                pending_dabs.push_back(
                    {stroke_x, stroke_y, 1.F, stroke_pressure});
                depth_ready = false;
                drag = Drag::none;
                // Mouse-down to mouse-up is exactly one undo step.
                if (!paint_history.stroke_open())
                    paint_history.begin_stroke("Paint stroke");
            } else if (height_dragging &&
                       event.button.button == SDL_BUTTON_RIGHT) {
                end_height_stamp(false);
                say("Height Stamp cancelled");
                drag = Drag::none;
            } else if (stamp_dragging &&
                       event.button.button == SDL_BUTTON_RIGHT) {
                if (sculpt)
                    sculpt->stamp_cancel();
                stamp_dragging = false;
                stamp_ghost.reset();
                say("Stamp cancelled");
                drag = Drag::none;
            } else if (stencil_xf != StencilXf::none &&
                       event.button.button == SDL_BUTTON_LEFT) {
                stencil_xf = StencilXf::none;
                say("Stencil placed");
                drag = Drag::none;
            } else if (sculpt_on && sculpt_brush_menu &&
                       event.button.button == SDL_BUTTON_LEFT) {
                const int palette_count =
                    surface_mode
                        ? static_cast<int>(dcc::kSurfaceBrushCount)
                        : static_cast<int>(dcc::kSculptBrushModeCount);
                const float menu_w =
                    dcc::kPaletteColumnWidth *
                    static_cast<float>(dcc::sculpt_palette_columns(
                        surface_mode, palette_count));
                const float menu_x =
                    std::max(16.F, static_cast<float>(dw) - menu_w - 20.F);
                const float menu_y = 120.F;
                const int choice = dcc::sculpt_palette_choice(
                    static_cast<float>(mx), static_cast<float>(my), menu_x,
                    menu_y, surface_mode, palette_count);
                if (choice >= 0) {
                    if (surface_mode) {
                        set_surface_brush_mode(
                            static_cast<dcc::SurfaceBrushMode>(choice));
                        say(std::string("Surface brush: ") +
                            dcc::kSurfaceBrushNames[choice]);
                    } else {
                        sculpt_tool = SculptTool::brush;
                        set_voxel_brush_mode(
                            static_cast<dcc::SculptBrushMode>(choice));
                        say(std::string("Sculpt brush: ") +
                            kSculptBrushNames[choice]);
                    }
                    sculpt_brush_menu = false;
                }
                drag = Drag::none;
            } else if (sculpt_on && sculpt && stamp_live &&
                       event.button.button == SDL_BUTTON_LEFT &&
                       press_stamp_handle(mx, my)) {
                drag = Drag::none;
            } else if (sculpt_on && sculpt && stamp_live &&
                       event.button.button == SDL_BUTTON_RIGHT) {
                press_stamp_resize(mx, my);
                drag = Drag::none;
            } else if (sculpt_on && sculpt &&
                       event.button.button == SDL_BUTTON_LEFT) {
                // A live stamp is applied by pressing anywhere off its
                // handles; the press then goes on as any other.
                finish_live_stamp(true);
                // Left-drag sculpts instead of orbiting, matching the paint
                // session; middle-drag still orbits, so the far side stays
                // reachable. Shift+left-drag sculpts with Smooth.
                dcc::Vec3 origin{}, direction{};
                pointer_ray(mx, my, origin, direction);
                if (surface_mode && surface) {
                    if (const auto hit =
                            surface->stroke_point(origin, direction)) {
                        float pressure = 1.F;
#if FORMWRIGHT_HAS_PEN
                        if (tablet.pen)
                            pressure = tablet.pressure;
#endif
                        // Subtract makes draw carve, clay dig and the mask
                        // brush erase.
                        surface_brush.invert = stroke_invert();
                        surface_anchor = hit->point;
                        surface_plane = direction;
                        surface->set_view_direction(direction);
                        surface->detail().world_per_pixel =
                            world_per_pixel_at(hit->point);
                        surface->begin();
                        sculpt_stroke = true;
                        ++stroke_serial;
                        bind_sculpt_stencil();
                        if (surface->dab(hit->point, surface_brush,
                                         pressure) &&
                            surface_brush.mode != dcc::SurfaceBrushMode::pose)
                            sculpt_unsaved = true;
                    } else {
                        sculpt_press_pending =
                            event.button.button == SDL_BUTTON_LEFT;
                    }
                } else if (const auto point = sculpt->stroke_point(
                               origin, direction, sculpt_brush.radius)) {
                    float pressure = 1.F;
#if FORMWRIGHT_HAS_PEN
                    if (tablet.pen)
                        pressure = tablet.pressure;
#endif
                    const bool subtract = stroke_invert();
                    sculpt_brush.invert = subtract;
                    if (sculpt_tool == SculptTool::stamp && stamp_trail &&
                        sculpt_stroke_mode != SculptStroke::freehand) {
                        begin_stroke_path(mx, my);
                    } else if (sculpt_tool == SculptTool::stamp &&
                               stamp_trail) {
                        begin_stamp_trail(*point, subtract);
                    } else if (sculpt_tool == SculptTool::stamp) {
                        stamp_dragging = true;
                        stamp_subtract = subtract;
                        stamp_point = *point;
                        stamp_normal = sculpt->surface_normal(*point);
                        stamp_press_x = mx;
                        stamp_press_y = my;
                        update_stamp(mx, my);
                    } else if (sculpt_tool == SculptTool::brush &&
                               sculpt_brush.mode ==
                                   dcc::SculptBrushMode::height_stamp) {
                        // Placed by dragging out from the press, whatever
                        // the stroke mode: one stamp, sized and turned.
                        height_dragging = true;
                        stamp_point = *point;
                        stamp_press_x = mx;
                        stamp_press_y = my;
                        update_height_stamp(mx, my, true);
                    } else if (sculpt_stroke_mode != SculptStroke::freehand &&
                               sculpt_tool != SculptTool::grab) {
                        // A line or a spline is placed before it is laid: the
                        // click adds a control, and nothing is written until
                        // the path is complete.
                        begin_stroke_path(mx, my);
                    } else {
                        // Mouse-down to mouse-up is exactly one undo record.
                        sync_clay_material();
                        sculpt->begin();
                        sculpt_stroke = true;
                        ++stroke_serial;
                        bind_sculpt_stencil();
                        if (sculpt_tool == SculptTool::tube) {
                            tube_subtract = subtract;
                            // Where the tube may keep building once the
                            // pointer leaves the mesh: the plane through this
                            // first hit, facing the camera. The stroke starts
                            // on the surface, so it starts off that plane.
                            tube_anchor = *point;
                            tube_plane = direction;
                            tube_airborne = false;
                            // The tube starts where it was pressed -- there is
                            // nothing to trail yet -- and from here the
                            // pointer only moves the target.
                            tube_target = *point;
                            tube_end = *point;
                            tube_aim = *point;
                            tube_trail.clear();
                            tube_pressure = pressure;
                            note_tube_pressure(pressure, true);
                            tube_following = true;
                            tube_advanced = PaintClock::now();
                            tube_step(*point, pressure);
                        } else if (sculpt_tool == SculptTool::grab) {
                            // The clay under the press is held; the pointer
                            // pulls it across the plane facing the camera.
                            tube_anchor = *point;
                            tube_plane = direction;
                            grab_pending = false;
                            grab_push = subtract;
                            static_cast<void>(sculpt->grab_begin(
                                *point, sculpt_brush.radius, &sculpt_brush));
                        } else if (sculpt_tool == SculptTool::paint) {
                            if (sculpt->paint_to(
                                    *point, sculpt_brush.radius,
                                    voxel_paint_depth * sculpt_brush.radius,
                                    voxel_paint_material(),
                                    sculpt_brush.strength * pressure,
                                    &sculpt_brush, scale(direction, -1.F),
                                    voxel_paint_mask(), voxel_paint_surface,
                                    voxel_paint_alpha(),
                                    voxel_paint_stencil()))
                                sculpt_unsaved = true;
                        } else {
                            bind_sculpt_stencil();
                            if (sculpt->dab(*point, sculpt_brush, pressure))
                                sculpt_unsaved = true;
                        }
                    }
                } else {
                    sculpt_press_pending =
                        event.button.button == SDL_BUTTON_LEFT;
                }
                drag = Drag::none;
            } else if (retopo.on && event.button.button == SDL_BUTTON_LEFT) {
                retopo_press(mx, my, (SDL_GetModState() & KMOD_SHIFT) != 0,
                             (SDL_GetModState() & KMOD_CTRL) != 0);
                drag = Drag::none;
            } else if (mesh_edit && event.button.button == SDL_BUTTON_LEFT) {
                mesh_edit_press(mx, my, (SDL_GetModState() & KMOD_SHIFT) != 0,
                                (SDL_GetModState() & KMOD_CTRL) != 0);
                drag = Drag::none;
            } else {
                // Middle-drag orbits and Shift+middle-drag pans, as in
                // Blender. Left-drag is the brush in paint mode, so binding
                // orbit to left alone made the far side of the model
                // unreachable without leaving the session; middle is free in
                // every mode.
                const bool shift_held = (SDL_GetModState() & KMOD_SHIFT) != 0;
                if (event.button.button == SDL_BUTTON_MIDDLE) {
                    leave_camera_view(false);
                    drag = shift_held ? Drag::pan : Drag::orbit;
                } else if (event.button.button == SDL_BUTTON_RIGHT &&
                           ((sculpt_on && sculpt) || paint.painting())) {
                    begin_brush_drag(formwright_sdl::button_x(event),
                                     formwright_sdl::button_y(event));
                    drag = Drag::brush;
                } else if (event.button.button == SDL_BUTTON_RIGHT) {
                    leave_camera_view(false);
                    drag = Drag::pan;
                } else if (event.button.button == SDL_BUTTON_LEFT &&
                           !shift_held &&
                           xf_handle_at(static_cast<float>(mx),
                                        static_cast<float>(my))
                                   .op != Xf::none) {
                    press_xf_handle(mx, my, formwright_sdl::button_x(event),
                                    formwright_sdl::button_y(event));
                    drag = Drag::none;
                } else if (event.button.button == SDL_BUTTON_LEFT &&
                           !shift_held &&
                           fixture_under_pointer(static_cast<float>(mx),
                                                 static_cast<float>(my)) >=
                               0) {
                    select_fixture(fixture_under_pointer(
                        static_cast<float>(mx), static_cast<float>(my)));
                    drag = Drag::none;
                } else if (event.button.button == SDL_BUTTON_LEFT) {
                    leave_camera_view(false);
                    drag = shift_held ? Drag::pan : Drag::orbit;
                    // Released where it began, it was a click on an object.
                    pick_pending = !shift_held && !sculpt_on &&
                                   !paint.painting() && !edit_mode &&
                                   !mesh_edit;
                    pick_x = fx;
                    pick_y = fy;
                } else
                    drag = Drag::none;
            }
        } else if (event.type == SDL_MOUSEMOTION && retopo.on &&
                   drag == Drag::none) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            retopo_motion(mx, my, (SDL_GetModState() & KMOD_SHIFT) != 0);
        } else if (event.type == SDL_MOUSEMOTION && mesh_select_down) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            mesh_edit_drag(mx, my);
        } else if (event.type == SDL_MOUSEBUTTONUP) {
            if (pick_pending && event.button.button == SDL_BUTTON_LEFT) {
                pick_pending = false;
                int up_x{}, up_y{};
                scale_mouse(formwright_sdl::button_x(event),
                            formwright_sdl::button_y(event), up_x, up_y);
                if (std::abs(static_cast<float>(up_x) - pick_x) +
                        std::abs(static_cast<float>(up_y) - pick_y) <
                    5.F)
                    pick_in_view(up_x, up_y, SDL_GetModState());
            }
            if (filter_tool.dragging)
                finish_filter_drag(event.button.button == SDL_BUTTON_LEFT);
            if (retopo.on && retopo.pressed &&
                event.button.button == SDL_BUTTON_LEFT) {
                int up_x{}, up_y{};
                scale_mouse(formwright_sdl::button_x(event),
                            formwright_sdl::button_y(event), up_x, up_y);
                retopo_release(up_x, up_y);
            }
            // A polyline is placed by clicks, so only the drawn shapes end on
            // release.
            if (gesture.dragging &&
                gesture.shape != dcc::GestureShape::polyline) {
                int mx{}, my{};
                scale_mouse(formwright_sdl::button_x(event),
                            formwright_sdl::button_y(event), mx, my);
                gesture_motion(static_cast<float>(mx), static_cast<float>(my));
                finish_gesture(event.button.button == SDL_BUTTON_LEFT);
            }
            if (mesh_select_down) {
                int mx{}, my{};
                scale_mouse(formwright_sdl::button_x(event),
                            formwright_sdl::button_y(event), mx, my);
                mesh_edit_release(mx, my);
            }
            if (drag == Drag::atlas_move || drag == Drag::atlas_resize)
                save_atlas_layout();
            drag = Drag::none;
            picker_drag = PickerDrag::none;
            // The dabs queued by this drag are drawn later in the frame, so
            // the stroke closes after them rather than here.
            if (stroke_active)
                stroke_end_pending = true;
            stroke_active = false;
            // Releasing ends a line -- it is the drag's far end that was being
            // chosen. A spline is still collecting clicks and waits for Enter.
            if (stroke_path_open && sculpt_stroke_mode == SculptStroke::line)
                apply_stroke_path();
            if (stamp_handle.active)
                release_stamp_handle();
            else if (stamp_dragging && stamp_live_edit && stamp_ghost &&
                     event.button.button == SDL_BUTTON_LEFT)
                make_stamp_live();
            else if (sculpt_stroke || stamp_dragging || height_dragging ||
                     trail.active)
                // Only a release that ends something: letting go of an
                // orbit or a pan (middle drag) must leave a live stamp
                // live, with its handles, rather than apply it.
                end_sculpt_stroke();
        } else if (event.type == SDL_SYSWMEVENT) {
#if defined(_WIN32)
            update_windows_tablet(event, tablet);
#endif
#if FORMWRIGHT_SDL3
        } else if (formwright_sdl::is_pen_event(event)) {
            formwright_sdl::update_pen(event, tablet);
#endif
        } else if (event.type == SDL_MOUSEMOTION && uv_path_active &&
                   drag == Drag::none) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            std::uint32_t picked_vertex = 0;
            dcc::Vec3 picked_point{};
            const bool have =
                uv_path_vertex_at(mx, my, picked_vertex, &picked_point);
            // A drag across the model is dozens of motion events a second and
            // the pointer crosses one vertex's territory over many of them.
            // The path is a function of that vertex, so it is found once per
            // vertex, not once per event -- which is most of what made the
            // preview lag the cursor.
            const bool same = have && uv_path_hover_valid &&
                              picked_vertex == uv_path_hover_vertex;
            uv_path_hover_valid = have;
            uv_path_hover_vertex = picked_vertex;
            uv_path_hover_point = picked_point;
            if (!same) {
                uv_path_preview.clear();
                if (have && uv_path_has_anchor &&
                    picked_vertex != uv_path_anchor) {
                    for (const auto &edge :
                         seam_path_between(uv_path_anchor, picked_vertex)) {
                        if (uv_path_preview.empty())
                            uv_path_preview.push_back(edge.p0);
                        uv_path_preview.push_back(edge.p1);
                    }
                }
            }
        } else if (event.type == SDL_MOUSEMOTION && uv_xf != UvXf::none) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            update_island_transform(static_cast<float>(mx),
                                    static_cast<float>(my));
        } else if (event.type == SDL_MOUSEMOTION &&
                   (drag == Drag::atlas_move || drag == Drag::atlas_resize)) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            const float dx = static_cast<float>(mx) - atlas_drag_x;
            const float dy = static_cast<float>(my) - atlas_drag_y;
            if (drag == Drag::atlas_move) {
                atlas_floating = true;
                atlas_float_x = atlas_drag_from_x + dx;
                atlas_float_y = atlas_drag_from_y + dy;
            } else {
                // The atlas is square: the larger of the two pulls wins, so
                // a diagonal drag tracks the pointer.
                atlas_user_side =
                    std::max(atlas_drag_from_side + std::max(dx, dy), 96.F);
            }
        } else if (event.type == SDL_MOUSEMOTION && drag == Drag::atlas_pan) {
            const float dx =
                static_cast<float>(formwright_sdl::motion_x(event) - last_x);
            const float dy =
                static_cast<float>(formwright_sdl::motion_y(event) - last_y);
            last_x = formwright_sdl::motion_x(event);
            last_y = formwright_sdl::motion_y(event);
            atlas_pan_by(dx, dy);
        } else if (event.type == SDL_MOUSEMOTION &&
                   picker_drag != PickerDrag::none) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            picker_motion(static_cast<float>(mx), static_cast<float>(my));
        } else if (event.type == SDL_MOUSEMOTION &&
                   stencil_xf != StencilXf::none) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            update_stencil_transform(mx, my);
        } else if (event.type == SDL_MOUSEMOTION && stamp_handle.active) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            drag_stamp_handle(mx, my);
        } else if (event.type == SDL_MOUSEMOTION && height_dragging) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            update_height_stamp(mx, my, false);
        } else if (event.type == SDL_MOUSEMOTION && stamp_dragging) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            update_stamp(mx, my);
        } else if (event.type == SDL_MOUSEMOTION && trail.active && sculpt) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            dcc::Vec3 origin{}, direction{};
            pointer_ray(mx, my, origin, direction);
            if (const auto on = sculpt->stroke_point(origin, direction,
                                                     sculpt_brush.radius))
                stamp_trail_to(*on);
        } else if (event.type == SDL_MOUSEMOTION && filter_tool.dragging) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            filter_motion(static_cast<float>(mx));
        } else if (event.type == SDL_MOUSEMOTION && gesture.dragging) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            gesture_motion(static_cast<float>(mx), static_cast<float>(my));
        } else if (event.type == SDL_MOUSEMOTION && sculpt_press_pending &&
                   sculpt_on) {
            // Dragged on from off the mesh: press again where it is reached.
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            dcc::Vec3 origin{}, direction{};
            pointer_ray(mx, my, origin, direction);
            const bool over =
                surface_mode && surface
                    ? surface->stroke_point(origin, direction).has_value()
                : sculpt ? sculpt
                               ->stroke_point(origin, direction,
                                              sculpt_brush.radius)
                               .has_value()
                         : false;
            if (over) {
                sculpt_press_pending = false;
                formwright_sdl::push_agent_mouse(
                    window, SDL_MOUSEBUTTONDOWN, SDL_BUTTON_LEFT,
                    1U << (SDL_BUTTON_LEFT - 1U),
                    static_cast<float>(formwright_sdl::motion_x(event)),
                    static_cast<float>(formwright_sdl::motion_y(event)));
            }
        } else if (event.type == SDL_MOUSEMOTION && sculpt_stroke) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            sculpt_dab_at(mx, my);
        } else if (event.type == SDL_MOUSEMOTION && stroke_path_open) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            update_stroke_path(mx, my);
        } else if (event.type == SDL_MOUSEMOTION && stroke_active) {
            int mx{}, my{}, dw{}, dh{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            drawable_size(dw, dh);
            static_cast<void>(dw);
            const float x = static_cast<float>(mx);
            const float y = static_cast<float>(dh - my);
            const float pressure =
#if FORMWRIGHT_HAS_PEN
                tablet.pen ? tablet.pressure : 1.F;
#else
                1.F;
#endif
            const auto run = dcc::interpolate_dabs(
                stroke_x, stroke_y, x, y,
                dcc::dab_spacing(brush_radius, brush_spacing), stroke_leftover,
                dcc::kMaxDabsPerEvent, stroke_pressure, pressure);
            pending_dabs.insert(pending_dabs.end(), run.dabs.begin(),
                                run.dabs.end());
            stroke_leftover = run.leftover;
            stroke_x = x;
            stroke_y = y;
            stroke_pressure = pressure;
        } else if (event.type == SDL_MOUSEMOTION && drag == Drag::brush) {
            brush_drag_motion(formwright_sdl::motion_x(event),
                              formwright_sdl::motion_y(event));
        } else if (event.type == SDL_MOUSEMOTION && drag != Drag::none) {
            const float dx =
                static_cast<float>(formwright_sdl::motion_x(event) - last_x);
            const float dy =
                static_cast<float>(formwright_sdl::motion_y(event) - last_y);
            last_x = formwright_sdl::motion_x(event);
            last_y = formwright_sdl::motion_y(event);
            if (drag == Drag::orbit) {
                yaw += dx * .008F;
                pitch = std::clamp(pitch + dy * .008F, -1.45F, 1.45F);
            } else {
                dcc::Vec3 right, up;
                camera_basis(right, up);
                int dw{}, dh{};
                drawable_size(dw, dh);
                const float k = distance * std::tan(0.45F) * 2.0F /
                                static_cast<float>(std::max(dh, 1));
                target =
                    add(target, add(scale(right, -dx * k), scale(up, dy * k)));
            }
        } else if (event.type == SDL_MOUSEWHEEL) {
            int mx{}, my{}, sx{}, sy{};
            formwright_sdl::wheel_position(event, &sx, &sy);
            scale_mouse(sx, sy, mx, my);
            int dw{}, dh{};
            drawable_size(dw, dh);
            static_cast<void>(dw);
            if (atlas_hit(static_cast<float>(mx), static_cast<float>(my))) {
                // Zoom about the pointer, and never past the panel into the
                // camera.
                atlas_wheel(static_cast<float>(mx), static_cast<float>(my),
                            formwright_sdl::wheel_y(event));
            } else if (over_outliner(static_cast<float>(mx),
                                     static_cast<float>(dw)) &&
                       outliner_tree_mode() &&
                       static_cast<float>(my) >= kWorkspacePanelTop &&
                       static_cast<float>(my) <
                           static_cast<float>(dh) - kStatusH) {
                const int cursor_before = cursor;
                move_cursor(formwright_sdl::wheel_y(event) > 0.F ? -1 : 1);
                dcc::sync_outliner_navigation_selection(
                    cursor_before, cursor, object_count(), selected_objects);
            } else if (camera_view_object >= 0) {
                zoom_view(std::exp(-formwright_sdl::wheel_y(event) * 0.12F));
            } else {
                zoom_toward(std::exp(-formwright_sdl::wheel_y(event) * .12F),
                            mx, my);
            }
        }
    }
}

bool Viewport::fixture_panel_open() const {
    if (console_open || adjust_open)
        return false;
    if (cursor < 0 || static_cast<std::size_t>(cursor) >= scene.objects.size())
        return false;
    if (cursor == fixture_dismissed)
        return false;
    const auto index = static_cast<std::size_t>(cursor);
    if (index >= object_deleted.size() || object_deleted[index] != 0)
        return false;
    const auto type = scene.objects[index].type;
    const int slot = dcc::preview_component_index(scene.objects, cursor, type);
    if (slot < 0)
        return false;
    if (type == dcc::PreviewObjectType::light)
        return static_cast<std::size_t>(slot) < scene.lights.size();
    if (type == dcc::PreviewObjectType::camera)
        return static_cast<std::size_t>(slot) < scene.cameras.size();
    return false;
}

bool Viewport::fixture_panel_focused() const {
    return fixture_focused == cursor && fixture_panel_open();
}

namespace {

// A light's rows, as Blender's light panel has them by type: a sun's angle,
// a point or spot's radius (and a spot's cone), an area's shape and size.
std::span<const FixtureField> light_fields(const dcc::PreviewLight &light) {
    using F = FixtureField;
    static constexpr F kSun[] = {F::light_type, F::intensity, F::hue,
                                 F::saturation, F::value,     F::sun_angle};
    static constexpr F kPoint[] = {F::light_type, F::intensity, F::hue,
                                   F::saturation, F::value,     F::radius};
    static constexpr F kSpot[] = {F::light_type, F::intensity, F::hue,
                                  F::saturation, F::value,     F::radius,
                                  F::cone,       F::inner_cone};
    static constexpr F kSquare[] = {F::light_type, F::intensity, F::hue,
                                    F::saturation, F::value,     F::area_shape,
                                    F::area_size};
    static constexpr F kRectangle[] = {
        F::light_type, F::intensity,  F::hue,       F::saturation,
        F::value,      F::area_shape, F::area_size, F::area_size_y};
    switch (light.type) {
    case dcc::PreviewLightType::directional:
        return kSun;
    case dcc::PreviewLightType::point:
        return kPoint;
    case dcc::PreviewLightType::spot:
        return kSpot;
    case dcc::PreviewLightType::area:
        break;
    }
    return light.shape == dcc::AreaShape::rectangle ||
                   light.shape == dcc::AreaShape::ellipse
               ? std::span<const F>(kRectangle)
               : std::span<const F>(kSquare);
}

const char *area_shape_name(dcc::AreaShape shape) {
    switch (shape) {
    case dcc::AreaShape::rectangle:
        return "Rectangle";
    case dcc::AreaShape::disk:
        return "Disk";
    case dcc::AreaShape::ellipse:
        return "Ellipse";
    case dcc::AreaShape::square:
        break;
    }
    return "Square";
}

} // namespace

int Viewport::fixture_row_count() const {
    if (!fixture_panel_open())
        return 0;
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    if (type == dcc::PreviewObjectType::camera) {
        // The lens's rows show once depth of field is on.
        const int slot = dcc::preview_component_index(
            scene.objects, cursor, dcc::PreviewObjectType::camera);
        return slot >= 0 && scene.cameras[static_cast<std::size_t>(slot)].dof
                   ? 11
                   : 5;
    }
    const int slot = dcc::preview_component_index(
        scene.objects, cursor, dcc::PreviewObjectType::light);
    if (slot < 0)
        return 0;
    return static_cast<int>(
        light_fields(scene.lights[static_cast<std::size_t>(slot)]).size());
}

FixtureField Viewport::fixture_field_id(int row) const {
    static constexpr FixtureField kCamera[] = {
        FixtureField::projection,      FixtureField::lens,
        FixtureField::near_clip,       FixtureField::far_clip,
        FixtureField::depth_of_field,  FixtureField::fstop,
        FixtureField::focus_distance,  FixtureField::focus_object,
        FixtureField::aperture_blades, FixtureField::aperture_rotation,
        FixtureField::aperture_ratio};
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    const int count = std::max(fixture_row_count(), 1);
    if (type == dcc::PreviewObjectType::camera)
        return kCamera[std::clamp(row, 0, count - 1)];
    const int slot = dcc::preview_component_index(scene.objects, cursor, type);
    if (slot < 0)
        return FixtureField::light_type;
    const auto fields =
        light_fields(scene.lights[static_cast<std::size_t>(slot)]);
    return fields[static_cast<std::size_t>(
        std::clamp(row, 0, static_cast<int>(fields.size()) - 1))];
}

void Viewport::fixture_row_text(int row, const char *&name, char *value,
                                std::size_t value_size) const {
    name = "";
    if (value_size == 0)
        return;
    value[0] = '\0';
    const auto id = fixture_field_id(row);
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    if (type == dcc::PreviewObjectType::light) {
        const int slot =
            dcc::preview_component_index(scene.objects, cursor, type);
        if (slot < 0)
            return;
        const auto &light = scene.lights[static_cast<std::size_t>(slot)];
        switch (id) {
        case FixtureField::light_type:
            name = "Type";
            std::snprintf(value, value_size, "%s",
                          light.type == dcc::PreviewLightType::point  ? "Point"
                          : light.type == dcc::PreviewLightType::spot ? "Spot"
                          : light.type == dcc::PreviewLightType::area ? "Area"
                                                                      : "Sun");
            break;
        case FixtureField::radius:
            // Sizes in metres, as Blender shows them.
            name = "Radius";
            std::snprintf(
                value, value_size, "%.3g m",
                static_cast<double>(light.radius * scene.unit_scale));
            break;
        case FixtureField::sun_angle:
            name = "Angle";
            std::snprintf(value, value_size, "%.3g deg",
                          static_cast<double>(light.angle * 57.2957795F));
            break;
        case FixtureField::area_shape:
            name = "Shape";
            std::snprintf(value, value_size, "%s",
                          area_shape_name(light.shape));
            break;
        case FixtureField::area_size:
        case FixtureField::area_size_y: {
            const bool two = light.shape == dcc::AreaShape::rectangle ||
                             light.shape == dcc::AreaShape::ellipse;
            name = id == FixtureField::area_size_y ? "Size Y"
                   : two                           ? "Size X"
                                                   : "Size";
            std::snprintf(value, value_size, "%.3g m",
                          static_cast<double>((id == FixtureField::area_size
                                                   ? light.size
                                                   : light.size_y) *
                                              scene.unit_scale));
            break;
        }
        case FixtureField::intensity:
            name = "Power";
            std::snprintf(value, value_size, "%.3g",
                          static_cast<double>(light.intensity));
            break;
        case FixtureField::hue:
        case FixtureField::saturation:
        case FixtureField::value: {
            auto &editor = color_editors["light:" + std::to_string(slot)];
            editor.sync({light.color.x, light.color.y, light.color.z});
            const auto hsv = editor.hsv();
            const float channel = id == FixtureField::hue          ? hsv.h
                                  : id == FixtureField::saturation ? hsv.s
                                                                   : hsv.v;
            name = id == FixtureField::hue          ? "Hue"
                   : id == FixtureField::saturation ? "Saturation"
                                                    : "Value";
            std::snprintf(value, value_size,
                          id == FixtureField::hue ? "%.1f deg" : "%.2f",
                          static_cast<double>(channel));
            break;
        }
        case FixtureField::cone:
            name = "Cone";
            std::snprintf(value, value_size, "%.1f deg",
                          static_cast<double>(
                              dcc::degrees_from_cosine(light.outer_cos)));
            break;
        case FixtureField::inner_cone:
            name = "Inner";
            std::snprintf(value, value_size, "%.1f deg",
                          static_cast<double>(
                              dcc::degrees_from_cosine(light.inner_cos)));
            break;
        default:
            break;
        }
        return;
    }
    const int slot = dcc::preview_component_index(scene.objects, cursor, type);
    if (slot < 0)
        return;
    const auto &camera = scene.cameras[static_cast<std::size_t>(slot)];
    switch (id) {
    case FixtureField::projection:
        name = "Lens";
        std::snprintf(value, value_size, "%s",
                      camera.orthographic ? "Ortho" : "Perspective");
        break;
    case FixtureField::lens:
        if (camera.orthographic) {
            name = "Scale";
            std::snprintf(value, value_size, "%.3g",
                          static_cast<double>(camera.orthographic_scale));
        } else {
            name = "FOV";
            std::snprintf(
                value, value_size, "%.1f deg",
                static_cast<double>(camera.vertical_fov * 57.2957795));
        }
        break;
    case FixtureField::near_clip:
        name = "Near";
        std::snprintf(value, value_size, "%.3g",
                      static_cast<double>(camera.near_clip));
        break;
    case FixtureField::far_clip:
        name = "Far";
        std::snprintf(value, value_size, "%.3g",
                      static_cast<double>(camera.far_clip));
        break;
    case FixtureField::depth_of_field:
        name = "Depth of field";
        std::snprintf(value, value_size, "%s", camera.dof ? "On" : "Off");
        break;
    case FixtureField::fstop:
        name = "F-stop";
        std::snprintf(value, value_size, "f/%.3g",
                      static_cast<double>(camera.fstop));
        break;
    case FixtureField::focus_distance:
        // In metres, as Blender shows it: scene units times the import's.
        name = "Focus";
        std::snprintf(
            value, value_size, "%.3g m",
            static_cast<double>(camera.focus_distance * scene.unit_scale));
        break;
    case FixtureField::focus_object:
        // Blender's Focus Object: the distance follows it at render time.
        name = "Focus on";
        std::snprintf(value, value_size, "%s",
                      camera.focus_object >= 0 &&
                              static_cast<std::size_t>(camera.focus_object) <
                                  scene.objects.size()
                          ? clip_text(scene
                                          .objects[static_cast<std::size_t>(
                                              camera.focus_object)]
                                          .name,
                                      110.F, 0.8F)
                                .c_str()
                          : "Distance");
        break;
    case FixtureField::aperture_blades:
        name = "Blades";
        if (camera.aperture_blades >= 3)
            std::snprintf(value, value_size, "%u", camera.aperture_blades);
        else
            std::snprintf(value, value_size, "Round");
        break;
    case FixtureField::aperture_rotation:
        name = "Rotation";
        std::snprintf(value, value_size, "%.1f deg",
                      static_cast<double>(camera.aperture_rotation) *
                          57.2957795);
        break;
    case FixtureField::aperture_ratio:
        name = "Ratio";
        std::snprintf(value, value_size, "%.3g",
                      static_cast<double>(camera.aperture_ratio));
        break;
    default:
        break;
    }
}

void Viewport::refresh_fixtures() { ++fixture_revision; }

void Viewport::nudge_fixture(bool more, bool fine) {
    if (!fixture_panel_open())
        return;
    const auto id = fixture_field_id(fixture_field);
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    const float factor = fine ? 1.02F : 1.1F;
    const float step = fine ? 0.01F : 0.05F;
    const float angle_step = fine ? 1.F : 5.F;
    const int slot = dcc::preview_component_index(scene.objects, cursor, type);
    if (slot < 0)
        return;
    if (type == dcc::PreviewObjectType::light) {
        auto &light = scene.lights[static_cast<std::size_t>(slot)];
        switch (id) {
        case FixtureField::light_type: {
            // Blender's order: Point, Sun, Spot, Area.
            static constexpr dcc::PreviewLightType kOrder[] = {
                dcc::PreviewLightType::point,
                dcc::PreviewLightType::directional,
                dcc::PreviewLightType::spot, dcc::PreviewLightType::area};
            int at = 0;
            while (kOrder[at] != light.type)
                ++at;
            light.type = kOrder[(at + (more ? 1 : 3)) % 4];
            break;
        }
        case FixtureField::area_shape: {
            const int next = static_cast<int>(light.shape) + (more ? 1 : 3);
            light.shape = static_cast<dcc::AreaShape>(next % 4);
            break;
        }
        case FixtureField::radius:
            if (light.radius < 1.0e-4F && more)
                light.radius = 0.1F / std::max(scene.unit_scale, 1e-6F);
            else
                light.radius =
                    more ? light.radius * factor : light.radius / factor;
            light.radius = std::clamp(light.radius, 0.F, 100000.F);
            break;
        case FixtureField::sun_angle:
            light.angle =
                std::clamp(light.angle + (more ? angle_step : -angle_step) *
                                             0.0174532925F,
                           0.F, 3.14159265F);
            break;
        case FixtureField::area_size:
        case FixtureField::area_size_y: {
            float &size =
                id == FixtureField::area_size ? light.size : light.size_y;
            size = std::clamp(more ? size * factor : size / factor, 1.0e-4F,
                              100000.F);
            break;
        }
        case FixtureField::intensity:
            if (light.intensity < 1.0e-4F && more)
                light.intensity = 1.F;
            else
                light.intensity =
                    more ? light.intensity * factor : light.intensity / factor;
            light.intensity = std::clamp(light.intensity, 0.F, 100000.F);
            break;
        case FixtureField::hue:
        case FixtureField::saturation:
        case FixtureField::value: {
            auto &editor = color_editors["light:" + std::to_string(slot)];
            editor.sync({light.color.x, light.color.y, light.color.z});
            auto hsv = editor.hsv();
            if (id == FixtureField::hue)
                hsv.h += more ? angle_step : -angle_step;
            else {
                float &channel =
                    id == FixtureField::saturation ? hsv.s : hsv.v;
                channel =
                    std::clamp(channel + (more ? step : -step), 0.F, 1.F);
            }
            const auto rgb = editor.set(hsv);
            light.color = {rgb.r, rgb.g, rgb.b};
            break;
        }
        case FixtureField::cone:
        case FixtureField::inner_cone: {
            float outer = dcc::degrees_from_cosine(light.outer_cos);
            float inner = dcc::degrees_from_cosine(light.inner_cos);
            float &edited = id == FixtureField::cone ? outer : inner;
            edited = std::clamp(edited + (more ? angle_step : -angle_step),
                                0.F, 89.F);
            if (inner > outer)
                inner = outer;
            light.outer_cos = dcc::cosine_from_degrees(outer);
            light.inner_cos = dcc::cosine_from_degrees(inner);
            break;
        }
        default:
            break;
        }
    } else {
        auto &camera = scene.cameras[static_cast<std::size_t>(slot)];
        switch (id) {
        case FixtureField::projection:
            camera.orthographic = !camera.orthographic;
            break;
        case FixtureField::lens:
            if (camera.orthographic) {
                camera.orthographic_scale =
                    std::clamp(more ? camera.orthographic_scale * factor
                                    : camera.orthographic_scale / factor,
                               0.01F, 1000.F);
            } else {
                float degrees = camera.vertical_fov * 57.2957795F;
                degrees = std::clamp(
                    degrees + (more ? angle_step : -angle_step), 1.F, 160.F);
                camera.vertical_fov = degrees * 0.0174532925F;
            }
            break;
        case FixtureField::near_clip:
        case FixtureField::far_clip: {
            float &clip = id == FixtureField::near_clip ? camera.near_clip
                                                        : camera.far_clip;
            if (clip < 1.0e-4F && more)
                clip = 0.01F;
            else
                clip = more ? clip * factor : clip / factor;
            clip = std::clamp(clip, 1.0e-4F, 100000.F);
            if (camera.near_clip >= camera.far_clip)
                camera.far_clip = camera.near_clip * 2.F;
            break;
        }
        case FixtureField::depth_of_field:
            camera.dof = !camera.dof;
            break;
        case FixtureField::fstop:
            camera.fstop = std::clamp(more ? camera.fstop * factor
                                           : camera.fstop / factor,
                                      0.1F, 128.F);
            break;
        case FixtureField::focus_distance:
            camera.focus_distance =
                std::clamp(more ? camera.focus_distance * factor
                                : camera.focus_distance / factor,
                           1.0e-4F, 100000.F);
            break;
        case FixtureField::focus_object: {
            // Steps through the objects that can be focused on, then back
            // to the typed distance.
            const auto n = static_cast<int>(scene.objects.size());
            int at = camera.focus_object;
            for (int tries = 0; tries <= n; ++tries) {
                at += more ? 1 : -1;
                if (at >= n)
                    at = -1;
                if (at < -1)
                    at = n - 1;
                const auto i = static_cast<std::size_t>(at);
                if (at < 0 ||
                    (at != cursor &&
                     scene.objects[i].kind !=
                         dcc::PreviewNodeKind::collection &&
                     (i >= object_deleted.size() || object_deleted[i] == 0)))
                    break;
            }
            camera.focus_object = at;
            break;
        }
        case FixtureField::aperture_blades:
            // Round, then 3 blades and up, as Blender counts them.
            if (more)
                camera.aperture_blades =
                    camera.aperture_blades < 3
                        ? 3U
                        : std::min(camera.aperture_blades + 1U, 16U);
            else
                camera.aperture_blades = camera.aperture_blades <= 3
                                             ? 0U
                                             : camera.aperture_blades - 1U;
            break;
        case FixtureField::aperture_rotation:
            camera.aperture_rotation = std::clamp(
                camera.aperture_rotation +
                    (more ? angle_step : -angle_step) * 0.0174532925F,
                -3.14159265F, 3.14159265F);
            break;
        case FixtureField::aperture_ratio:
            camera.aperture_ratio =
                std::clamp(more ? camera.aperture_ratio * factor
                                : camera.aperture_ratio / factor,
                           0.01F, 100.F);
            break;
        default:
            break;
        }
    }
    const int rows = fixture_row_count();
    if (rows > 0 && fixture_field >= rows)
        fixture_field = rows - 1;
    refresh_fixtures();
}

void Viewport::commit_fixture_text() {
    if (!fixture_panel_open())
        return;
    char *end = nullptr;
    const double typed = std::strtod(fixture_entry.c_str(), &end);
    const bool parsed = !fixture_entry.empty() &&
                        end != fixture_entry.c_str() && *end == '\0' &&
                        std::isfinite(typed);
    if (!parsed) {
        say("Not a number: " + fixture_entry);
        return;
    }
    const auto id = fixture_field_id(fixture_field);
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    const int slot = dcc::preview_component_index(scene.objects, cursor, type);
    if (slot < 0)
        return;
    const float value = static_cast<float>(typed);
    if (type == dcc::PreviewObjectType::light) {
        auto &light = scene.lights[static_cast<std::size_t>(slot)];
        switch (id) {
        case FixtureField::intensity:
            light.intensity = std::clamp(value, 0.F, 100000.F);
            break;
        case FixtureField::hue:
        case FixtureField::saturation:
        case FixtureField::value: {
            auto &editor = color_editors["light:" + std::to_string(slot)];
            editor.sync({light.color.x, light.color.y, light.color.z});
            auto hsv = editor.hsv();
            if (id == FixtureField::hue)
                hsv.h = value;
            else if (id == FixtureField::saturation)
                hsv.s = std::clamp(value, 0.F, 1.F);
            else
                hsv.v = std::clamp(value, 0.F, 1.F);
            const auto rgb = editor.set(hsv);
            light.color = {rgb.r, rgb.g, rgb.b};
            break;
        }
        case FixtureField::radius:
            light.radius = std::clamp(
                value / std::max(scene.unit_scale, 1e-6F), 0.F, 100000.F);
            break;
        case FixtureField::sun_angle:
            light.angle = std::clamp(value, 0.F, 180.F) * 0.0174532925F;
            break;
        case FixtureField::area_size:
        case FixtureField::area_size_y:
            (id == FixtureField::area_size ? light.size : light.size_y) =
                std::clamp(value / std::max(scene.unit_scale, 1e-6F), 1.0e-4F,
                           100000.F);
            break;
        case FixtureField::cone:
        case FixtureField::inner_cone: {
            float outer = dcc::degrees_from_cosine(light.outer_cos);
            float inner = dcc::degrees_from_cosine(light.inner_cos);
            (id == FixtureField::cone ? outer : inner) =
                std::clamp(value, 0.F, 89.F);
            if (inner > outer)
                inner = outer;
            light.outer_cos = dcc::cosine_from_degrees(outer);
            light.inner_cos = dcc::cosine_from_degrees(inner);
            break;
        }
        default:
            say("Use , and . to change that");
            return;
        }
    } else {
        auto &camera = scene.cameras[static_cast<std::size_t>(slot)];
        switch (id) {
        case FixtureField::lens:
            if (camera.orthographic)
                camera.orthographic_scale = std::clamp(value, 0.01F, 1000.F);
            else
                camera.vertical_fov =
                    std::clamp(value, 1.F, 160.F) * 0.0174532925F;
            break;
        case FixtureField::near_clip:
            camera.near_clip = std::clamp(value, 1.0e-4F, 100000.F);
            break;
        case FixtureField::far_clip:
            camera.far_clip = std::clamp(value, 1.0e-4F, 100000.F);
            break;
        case FixtureField::fstop:
            camera.fstop = std::clamp(value, 0.1F, 128.F);
            break;
        case FixtureField::focus_distance:
            camera.focus_distance =
                std::clamp(value / scene.unit_scale, 1.0e-4F, 100000.F);
            break;
        case FixtureField::aperture_blades: {
            const int blades = static_cast<int>(std::lround(value));
            camera.aperture_blades =
                blades < 3 ? 0U
                           : static_cast<std::uint32_t>(std::min(blades, 64));
            break;
        }
        case FixtureField::aperture_rotation:
            camera.aperture_rotation =
                std::clamp(value, -180.F, 180.F) * 0.0174532925F;
            break;
        case FixtureField::aperture_ratio:
            camera.aperture_ratio = std::clamp(value, 0.01F, 100.F);
            break;
        default:
            say("Use , and . to change that");
            return;
        }
        if (camera.near_clip >= camera.far_clip)
            camera.far_clip = camera.near_clip * 2.F;
    }
    refresh_fixtures();
}

void Viewport::leave_camera_view(bool restore) {
    if (camera_view_object < 0)
        return;
    camera_view_object = -1;
    camera_ortho_half = 0.F;
    view_half = 0.45F;
    if (restore && camera_view_saved) {
        yaw = saved_yaw;
        pitch = saved_pitch;
        distance = saved_distance;
        target = saved_target;
        ortho = saved_ortho;
    }
    camera_view_saved = false;
}

void Viewport::sync_camera_view() {
    if (camera_view_object < 0)
        return;
    const int object = camera_view_object;
    const int slot = dcc::preview_component_index(
        scene.objects, object, dcc::PreviewObjectType::camera);
    if (object < 0 ||
        static_cast<std::size_t>(object) >= scene.objects.size() || slot < 0 ||
        static_cast<std::size_t>(slot) >= scene.cameras.size() ||
        (object < static_cast<int>(object_deleted.size()) &&
         object_deleted[static_cast<std::size_t>(object)] != 0)) {
        leave_camera_view(true);
        return;
    }
    if (models_dirty)
        rebuild_models();
    if (static_cast<std::size_t>(object) >= object_model.size())
        return;
    const auto &shot = scene.cameras[static_cast<std::size_t>(slot)];
    const auto origin = mat4_point(
        object_model[static_cast<std::size_t>(object)], shot.position);
    auto forward = mat4_vector(object_model[static_cast<std::size_t>(object)],
                               shot.direction);
    if (dot(forward, forward) < 1.0e-8F)
        forward = {0.F, 0.F, -1.F};
    forward = normalize(forward);
    const float span = std::max(distance, 0.2F);
    target = add(origin, scale(forward, span));
    const auto back = scale(forward, -1.F);
    pitch = std::asin(std::clamp(back.y, -1.F, 1.F));
    yaw = std::atan2(back.x, back.z);
    if (shot.orthographic) {
        ortho = true;
        view_half = 0.45F;
        camera_ortho_half = std::max(shot.orthographic_scale, 0.01F);
    } else {
        ortho = false;
        camera_ortho_half = 0.F;
        view_half = std::clamp(shot.vertical_fov * 0.5F, 0.01F, 1.4F);
    }
}

void Viewport::toggle_camera_view() {
    if (camera_view_object >= 0) {
        const bool other =
            cursor >= 0 && cursor != camera_view_object &&
            cursor < static_cast<int>(scene.objects.size()) &&
            scene.objects[static_cast<std::size_t>(cursor)].type ==
                dcc::PreviewObjectType::camera;
        if (other) {
            camera_view_object = cursor;
            sync_camera_view();
            say("Viewing through " +
                scene.objects[static_cast<std::size_t>(cursor)].name);
            return;
        }
        leave_camera_view(true);
        say("Camera view off");
        return;
    }
    const int slot = dcc::preview_component_index(
        scene.objects, cursor, dcc::PreviewObjectType::camera);
    if (cursor < 0 ||
        static_cast<std::size_t>(cursor) >= scene.objects.size() || slot < 0 ||
        static_cast<std::size_t>(slot) >= scene.cameras.size()) {
        say("Select a camera in the outliner first");
        return;
    }
    saved_yaw = yaw;
    saved_pitch = pitch;
    saved_distance = distance;
    saved_target = target;
    saved_ortho = ortho;
    camera_view_saved = true;
    camera_view_object = cursor;
    sync_camera_view();
    say("Viewing through " +
        scene.objects[static_cast<std::size_t>(cursor)].name +
        "   Numpad 0 returns");
}

void Viewport::zoom_view(float factor) {
    if (!(factor > 0.F) || !std::isfinite(factor))
        return;
    if (camera_view_object >= 0) {
        const int slot = dcc::preview_component_index(
            scene.objects, camera_view_object, dcc::PreviewObjectType::camera);
        if (slot < 0 || static_cast<std::size_t>(slot) >= scene.cameras.size())
            return;
        auto &shot = scene.cameras[static_cast<std::size_t>(slot)];
        if (shot.orthographic)
            shot.orthographic_scale =
                std::clamp(shot.orthographic_scale * factor, 0.01F, 1000.F);
        else
            shot.vertical_fov =
                std::clamp(shot.vertical_fov * factor, 0.0175F, 2.8F);
        refresh_fixtures();
        sync_camera_view();
        return;
    }
    distance = std::clamp(distance * factor, kMinDistance, kMaxDistance);
}

void Viewport::select_fixture(int object) {
    if (object < 0 || object >= object_count())
        return;
    if (cursor != object)
        fixture_field = 0;
    cursor = object;
    fixture_dismissed = -2;
    selected_objects.clear();
    selected_objects.insert(object);
    reveal(object);
    if (query.empty() && outliner_open)
        clamp_outliner();
    fixture_typing = false;
    fixture_entry.clear();
    say(scene.objects[static_cast<std::size_t>(object)].name);
}

} // namespace formwright_viewport
