#include "viewport_agent.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <tuple>

namespace formwright_viewport {
namespace {
using Control = Viewport::WorkspaceControl;
using Id = dcc::ViewportCommandId;

bool inside(const Control &c, float x, float y) {
    const auto &b = c.box;
    return x >= b[0] && x < b[0] + b[2] && y >= b[1] && y < b[1] + b[3];
}

Control action(std::string name, std::function<void()> run) {
    Control c;
    c.label = std::move(name);
    c.press = std::move(run);
    return c;
}

void add_command(Viewport &v, std::vector<Control> &items, Id id) {
    for (const auto &c :
         dcc::viewport_command_catalog(v.command_palette_mode()))
        if (c.id == id) {
            auto row = action(c.name, [&v, c] { v.run_palette_command(c); });
            row.shortcut = c.key;
            items.push_back(std::move(row));
            return;
        }
}

void add_key(Viewport &v, std::vector<Control> &items, std::string_view name) {
    for (const auto &k : dcc::key_actions())
        if (k.name == name) {
            // The key catalog is also the source of availability and help.
            auto c = action(
                std::string(k.about), [&v, chord = std::string(k.chord)] {
                    std::istringstream parts(chord);
                    std::string token, key;
                    std::uint32_t mods = 0;
                    while (std::getline(parts, token, '+')) {
                        if (token == "ctrl")
                            mods |= KMOD_CTRL;
                        else if (token == "shift")
                            mods |= KMOD_SHIFT;
                        else if (token == "alt")
                            mods |= KMOD_ALT;
                        else
                            key = token;
                    }
                    const auto code =
                        SDL_GetKeyFromName(key == "kp_period" ? "Keypad ."
                                           : key == "kp_0"    ? "Keypad 0"
                                                              : key.c_str());
                    v.workspace_key(code, static_cast<SDL_Keymod>(mods));
                });
            for (const auto &[id, label] :
                 {std::pair{"object.grab", "Move"},
                  {"object.rotate", "Rotate"},
                  {"object.scale", "Scale"},
                  {"object.adjust", "Object Settings"},
                  {"remesh.object", "Voxel Remesh"},
                  {"object.delete", "Delete..."},
                  {"view.frame_selected", "Frame Selected"},
                  {"view.flat_shading", "Flat / Smooth Shading"},
                  {"view.camera", "Camera View"},
                  {"view.ortho", "Perspective / Orthographic"},
                  {"view.grid", "Grid"},
                  {"edit.undo", "Undo"},
                  {"edit.redo", "Redo"},
                  {"sculpt.undo", "Undo Stroke"},
                  {"sculpt.redo", "Redo Stroke"},
                  {"paint.undo", "Undo Stroke"},
                  {"paint.redo", "Redo Stroke"}})
                if (k.name == id)
                    c.label = label;
            c.shortcut = std::string(k.chord);
            c.hint = std::string(k.about);
            c.enabled = (v.key_scopes() & dcc::key_scope_bit(k.scope)) != 0;
            if (k.scope == dcc::KeyScope::object &&
                (v.sculpt_on || v.paint.painting()))
                c.enabled = false;
            if (!c.enabled)
                c.hint += ". Available in " +
                          std::string(dcc::key_scope_name(k.scope)) + ".";
            items.push_back(std::move(c));
            return;
        }
}
} // namespace

void Viewport::workspace_key(SDL_Keycode key, SDL_Keymod mods) {
    SDL_SetModState(mods);
    agent_mods = true;
    formwright_sdl::push_agent_key(window, true, key,
                                 static_cast<std::uint16_t>(mods));
    formwright_sdl::push_agent_key(window, false, key,
                                 static_cast<std::uint16_t>(mods));
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_main() {
    std::vector<Control> items;
    auto command = [&](Id id) { add_command(*this, items, id); };
    auto key = [&](std::string_view name) { add_key(*this, items, name); };
    if (workspace_menu == 0) {
        for (const auto id :
             {Id::open, Id::save, Id::save_as, Id::export_gltf, Id::export_obj,
              Id::export_engine, Id::game_copy})
            if (!simple_ui || id != Id::export_obj)
                command(id);
        items.push_back(action("Quit", [this] { request_exit(); }));
    } else if (workspace_menu == 1) {
        const auto prefix = sculpt_on          ? "sculpt."
                            : paint.painting() ? "paint."
                                               : "edit.";
        key(std::string(prefix) + "undo");
        key(std::string(prefix) + "redo");
        command(Id::rename);
    } else if (workspace_menu == 2) {
        for (int i = 0; i < static_cast<int>(dcc::PrimitiveKind::count); ++i) {
            const auto kind = static_cast<dcc::PrimitiveKind>(i);
            auto primitive = action(dcc::primitive_name(kind), [this, kind] {
                if (add_primitive(kind) >= 0) {
                    console_open = false;
                    say(std::string(dcc::primitive_name(kind)) +
                        " added; its parameters are in Properties");
                }
            });
            primitive.enabled = !sculpt_on && !paint.painting();
            primitive.hint =
                primitive.enabled
                    ? "Add a mesh primitive"
                    : "Return to Object or UV Edit mode to add objects.";
            items.push_back(std::move(primitive));
        }
        auto fresh = action("Collection", [this] { add_collection_action(); });
        fresh.enabled = !sculpt_on && !paint.painting();
        fresh.hint = "New collection, inside the selected one";
        items.push_back(std::move(fresh));
        if (!collection_indices().empty()) {
            const auto popup = workspace_popup;
            auto instance = action("Collection Instance", [this, popup] {
                workspace_menu = 15;
                workspace_menu_row = 0;
                workspace_popup = popup;
            });
            instance.enabled = !sculpt_on && !paint.painting();
            instance.hint = "An Empty showing a collection's contents";
            items.push_back(std::move(instance));
        }
        command(Id::add);
        items.back().label = "More: lights, cameras...";
    } else if (workspace_menu == 3 ||
               (workspace_menu == 9 && !sculpt_on && !paint.painting())) {
        if (workspace_menu == 9 && workspace_menu_on_outliner) {
            items.push_back(
                action("New Collection", [this] { add_collection_action(); }));
            for (const auto &[name, label] :
                 {std::pair{"object.duplicate", "Duplicate"},
                  {"object.copy", "Copy"},
                  {"object.paste", "Paste"},
                  {"outliner.select_hierarchy", "Select Hierarchy"},
                  {"outliner.hide_selected", "Hide"},
                  {"outliner.reveal", "Show All"},
                  {"outliner.link_to_collection", "Link to Collection"}}) {
                key(name);
                items.back().label = label;
            }
            if (const auto holders = dcc::outliner_holders(scene, cursor);
                std::ranges::find(holders, context_holder) != holders.end()) {
                items.push_back(action(
                    "Unlink from " +
                        scene.objects[static_cast<std::size_t>(context_holder)]
                            .name,
                    [this, object = cursor, holder = context_holder] {
                        unlink_from_collection(object, holder);
                    }));
            }
            items.push_back(
                action("Delete Hierarchy", [this] { ask_delete(true); }));
            if (std::ranges::any_of(selected_objects, [this](int object) {
                    return object >= 0 && object < object_count() &&
                           scene.objects[static_cast<std::size_t>(object)]
                                   .kind == dcc::PreviewNodeKind::collection;
                })) {
                const auto popup = workspace_popup;
                items.push_back(action("Color Tag", [this, popup] {
                    workspace_menu = 14;
                    workspace_menu_row = 0;
                    workspace_popup = popup;
                }));
            }
        }
        for (const auto name : {"object.grab", "object.rotate", "object.scale",
                                "object.adjust", "view.frame_selected"})
            key(name);
        if (!edit_mode && selected_objects.size() > 1)
            for (const auto &[name, label] :
                 {std::pair{"object.join", "Join"},
                  {"object.join_voxels", "Join as Voxels"},
                  {"object.carve_voxels", "Carve from Active"}}) {
                key(name);
                items.back().label = label;
            }
        if (!edit_mode && !selected_objects.empty()) {
            const auto popup = workspace_popup;
            auto mirror = action("Mirror", [this, popup] {
                workspace_menu = 19;
                workspace_menu_row = 0;
                workspace_popup = popup;
            });
            mirror.menu_chevron = true;
            mirror.hint = "Mirror the selection, or a copy of it, across X, Y "
                          "or Z";
            items.push_back(std::move(mirror));
        }
        if (!edit_mode) {
            // Blender's Apply: what of the transform goes into the mesh.
            const bool any_mesh =
                std::ranges::any_of(selected_objects, [this](int object) {
                    return object >= 0 && object < object_count() &&
                           scene.objects[static_cast<std::size_t>(object)]
                                   .type == dcc::PreviewObjectType::mesh;
                });
            for (const auto &[label, part, hint] :
                 {std::tuple{"Apply All Transforms", ApplyPart::all,
                             "Bake location, rotation and scale into the "
                             "mesh; the object stays put with a clean "
                             "transform"},
                  {"Apply Rotation & Scale", ApplyPart::rotation_scale,
                   "Bake rotation and scale into the mesh, keep the "
                   "location"},
                  {"Apply Scale", ApplyPart::scale,
                   "Bake the scale into the mesh, so it reads 1, 1, 1"},
                  {"Apply Location", ApplyPart::location,
                   "Bake the location into the mesh, so it reads 0, 0, 0"}}) {
                auto entry =
                    action(label, [this, part] { apply_transform(part); });
                entry.enabled = any_mesh;
                entry.hint = any_mesh
                                 ? std::string(hint) + ". Ctrl+A applies all."
                                 : std::string("Select a mesh first");
                if (part == ApplyPart::all)
                    entry.shortcut = "Ctrl+A";
                items.push_back(std::move(entry));
            }
        }
        if (edit_mode) {
            key("uv.unwrap");
            items.back().label = "Unwrap Along Marked Seams";
            key("uv.project");
            items.back().label = "Smart UV Project";
            key("uv.unwrap_xatlas");
            items.back().label = "Auto Chart Unwrap (xatlas)";
            items.push_back(action("Fewer-Islands Unwrap...",
                                   [this] { ask_unwrap_seeds(); }));
        }
        auto clear_uv = action("Clear UVs", [this] { clear_selected_uvs(); });
        clear_uv.hint = "Remove the selected mesh's UV layout and seam marks. "
                        "Texture mapping resets; geometry stays. "
                        "Ctrl+Z undoes.";
        items.push_back(std::move(clear_uv));
        items.push_back(action("Planar Cut", [this] { begin_plane_cut(); }));
        command(Id::rename);
        // Per object, as Blender's Object menu has them: every selected
        // mesh, saved with the project, one undo step.
        const bool mesh_selected =
            std::ranges::any_of(selected_objects, [this](int object) {
                return object >= 0 && object < object_count() &&
                       scene.objects[static_cast<std::size_t>(object)].type ==
                           dcc::PreviewObjectType::mesh;
            });
        for (const bool flat : {true, false}) {
            auto entry = action(flat ? "Shade Flat" : "Shade Smooth",
                                [this, flat] { set_flat_shading(flat); });
            entry.enabled = mesh_selected;
            entry.hint = mesh_selected
                             ? (flat ? "Light each face of the selected "
                                       "meshes by its own normal"
                                     : "Blend lighting across the faces of "
                                       "the selected meshes")
                             : "Select a mesh first";
            items.push_back(std::move(entry));
        }
        key("view.flat_shading");
        items.back().label = "Flat Shading: Whole View";
        key("object.delete");
    }
    return items;
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_view() {
    std::vector<Control> items;
    auto command = [&](Id id) { add_command(*this, items, id); };
    auto key = [&](std::string_view name) { add_key(*this, items, name); };
    if (workspace_menu == 4) {
        items.push_back(
            action(simple_ui ? "Full Interface" : "Simple Interface",
                   [this] { set_simple_ui(!simple_ui); }));
        items.back().hint =
            simple_ui ? "Show every menu, panel and mode"
                      : "Hide the outliner, advanced menus and modes";
        command(Id::shading);
        for (const auto name :
             {"view.frame_selected", "view.camera", "view.ortho", "view.grid"})
            key(name);
        if (sculpt_on && !surface_mode && sculpt) {
            key("sculpt.voxel_size_view");
            items.back().active = show_voxel_size;
            items.back().toggle = true;
            items.back().hint = "Display the actual active voxel cell size.";
        }
        if (command_palette_mode() != dcc::CommandPaletteMode::object)
            items.push_back(
                action(workspace_tools ? "Hide Tool Shelf" : "Show Tool Shelf",
                       [this] { workspace_tools = !workspace_tools; }));
        items.push_back(action(
            workspace_properties ? "Hide Properties" : "Show Properties",
            [this] { workspace_properties = !workspace_properties; }));
        items.push_back(
            action(outliner_open ? "Hide Outliner" : "Show Outliner",
                   [this] { outliner_open = !outliner_open; }));
        items.push_back(action("Reset Panel Widths", [this] {
            outliner_width = 360.F;
            workspace_shelf_width = 240.F;
            save_panel_widths();
        }));
        items.push_back(
            action(kFlatUi ? "Liquid Glass Interface" : "Flat Interface",
                   [this] { toggle_flat_ui(); }));
        items.push_back(action("Detailed Tool Readout", [this] {
            workspace_details = !workspace_details;
        }));
        if (!simple_ui)
            command(Id::world_editor);
    }
    return items;
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_mode() {
    std::vector<Control> items;
    auto command = [&](Id id) { add_command(*this, items, id); };
    if (workspace_menu == 5) {
        command(Id::render);
        command(Id::view_render);
        command(Id::render_settings);
        command(Id::bake);
    } else if (workspace_menu == 6) {
        items.push_back(
            action("Quick Start Tutorial", [this] { start_tutorial(); }));
        items.back().hint = "Eight short steps: sculpt, paint, make it "
                            "game-ready";
        command(Id::help);
        items.push_back(action("Search Commands", [this] {
            command_palette.open = true;
            command_palette.query.clear();
            command_palette.selection = 0;
            formwright_sdl::start_text_input();
        }));
    } else if (workspace_menu == 7) {
        const auto mode = command_palette_mode();
        for (const auto id : {Id::object_mode, Id::uv_edit, Id::sculpt,
                              Id::paint, Id::shading_workspace, Id::retopo}) {
            if (simple_ui && id != Id::object_mode && id != Id::sculpt &&
                id != Id::paint)
                continue;
            command(id);
            // The mode you are in is marked, as the Properties tabs are.
            if (!items.empty())
                items.back().current =
                    id == Id::retopo              ? retopo.on
                    : retopo.on                   ? false
                    : id == Id::shading_workspace ? shading_workspace
                    : shading_workspace           ? false
                    : id == Id::object_mode
                        ? mode == dcc::CommandPaletteMode::object
                    : id == Id::uv_edit ? mode == dcc::CommandPaletteMode::uv
                    : id == Id::paint ? mode == dcc::CommandPaletteMode::paint
                                      : sculpt_on;
        }
    } else if (workspace_menu == 9) {
        items.push_back(action("Active Tool Settings", [this] {
            workspace_properties = true;
            workspace_tab = 1;
        }));
        for (const auto &c :
             dcc::viewport_command_catalog(command_palette_mode()))
            if (c.id == Id::brush)
                items.push_back(
                    action(c.name, [this, c] { run_palette_command(c); }));
    }
    return items;
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_filter() {
    std::vector<Control> items;
    const auto heading = [&items](const char *name) {
        auto row = action(name, {});
        row.enabled = false;
        items.push_back(std::move(row));
    };
    const auto toggle = [this, &items](const char *name, bool &on) {
        auto row = action(name, [this, &on] {
            on = !on;
            outliner_tree_changed();
            save_outliner_pin();
        });
        row.toggle = true;
        row.current = on;
        row.stays_open = true;
        items.push_back(std::move(row));
    };
    heading("Columns");
    static constexpr const char *kColumnNames[]{"Exclude from View Layer",
                                                "Selectable",
                                                "Hide in Viewport",
                                                "Render",
                                                "Holdout",
                                                "Indirect Only"};
    for (std::size_t i = 0; i < std::size(kColumnNames); ++i) {
        auto row = action(kColumnNames[i], [this, i] {
            outliner_shown_columns[i] = !outliner_shown_columns[i];
            save_outliner_pin();
        });
        row.toggle = true;
        row.current = outliner_shown_columns[i];
        row.stays_open = true;
        items.push_back(std::move(row));
    }
    heading("Show");
    toggle("Meshes", outliner_filter.meshes);
    toggle("Lights", outliner_filter.lights);
    toggle("Cameras", outliner_filter.cameras);
    toggle("Others", outliner_filter.others);
    toggle("Object Children", outliner_filter.object_children);
    toggle("Object Contents", outliner_show_contents);
    toggle("Sort Alphabetically", outliner_filter.sort_alphabetically);
    auto pin = action("Pin These Filters", [this] {
        outliner_filters_pinned = !outliner_filters_pinned;
        save_outliner_pin();
    });
    pin.toggle = true;
    pin.current = outliner_filters_pinned;
    pin.stays_open = true;
    pin.hint = "Keep these columns and filters for every session";
    items.push_back(std::move(pin));
    return items;
}

std::vector<Viewport::WorkspaceControl>
Viewport::workspace_menu_outliner_mode(std::size_t pane) {
    std::vector<Control> items;
    static constexpr const char *kModes[]{
        "View Layer", "Scenes", "Blender File", "Data API", "Orphan Data"};
    for (int i = 0; i < 5; ++i) {
        auto row = action(kModes[i], [this, pane, i] {
            outliner_panes[pane].mode = static_cast<OutlinerMode>(i);
            ++outliner_revision;
            outliner_panes[pane].scroll = 0;
        });
        row.current = static_cast<int>(outliner_panes[pane].mode) == i;
        items.push_back(std::move(row));
    }
    if (pane == 0) {
        auto second = action("Second Outliner",
                             [this] { second_outliner = !second_outliner; });
        second.toggle = true;
        second.current = second_outliner;
        second.hint =
            "Another Outliner beside this one, with a mode of its own";
        items.push_back(std::move(second));
    }
    return items;
}

std::vector<Viewport::WorkspaceControl>
Viewport::workspace_menu_pane_filter() {
    std::vector<Control> items;
    auto &filter = outliner_panes[1].filter;
    for (const auto &[name, on] :
         {std::pair<const char *, bool *>{"Meshes", &filter.meshes},
          {"Lights", &filter.lights},
          {"Cameras", &filter.cameras},
          {"Others", &filter.others},
          {"Object Children", &filter.object_children},
          {"Sort Alphabetically", &filter.sort_alphabetically}}) {
        auto row = action(name, [this, on = on] {
            *on = !*on;
            ++outliner_revision;
        });
        row.toggle = true;
        row.current = *on;
        row.stays_open = true;
        items.push_back(std::move(row));
    }
    return items;
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_instance() {
    std::vector<Control> items;
    for (const int collection : collection_indices())
        items.push_back(action(
            scene.objects[static_cast<std::size_t>(collection)].name,
            [this, collection] { add_collection_instance(collection); }));
    return items;
}

// Object > Mirror: the selection across an axis, or a copy of it, about the
// pivot chosen on the last row (which keeps the menu open).
std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_mirror() {
    std::vector<Control> items;
    for (const bool copy : {false, true})
        for (int axis = 0; axis < 3; ++axis) {
            auto row = action(
                std::string(copy ? "Mirror Copy " : "Mirror ") + "XYZ"[axis],
                [this, axis, copy] { mirror_selection(axis, copy); });
            row.hint = copy ? "Duplicate the selection and mirror the copy, "
                              "for the other half of a symmetric model"
                            : "Mirror the selection itself";
            items.push_back(std::move(row));
        }
    const auto popup = workspace_popup;
    auto pivot = action(mirror_about_origin ? "About: World Origin"
                                            : "About: Selection Centre",
                        [this, popup] {
                            mirror_about_origin = !mirror_about_origin;
                            workspace_menu = 19;
                            workspace_menu_row = 6;
                            workspace_popup = popup;
                        });
    pivot.hint = "Mirror across the plane through the world origin, or "
                 "through the centre of what is selected. Click to switch";
    items.push_back(std::move(pivot));
    return items;
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_color_tag() {
    std::vector<Control> items;
    items.push_back(action("No Color", [this] { set_color_tag(0); }));
    static constexpr const char *kTagNames[]{
        "Red", "Orange", "Yellow", "Green", "Blue", "Purple", "Pink", "Brown"};
    for (std::uint8_t i = 0; i < 8; ++i) {
        auto row = action(kTagNames[i], [this, i] {
            set_color_tag(static_cast<std::uint8_t>(i + 1U));
        });
        row.has_swatch = true;
        row.swatch = kCollectionTags[i];
        items.push_back(std::move(row));
    }
    return items;
}

std::vector<Viewport::WorkspaceControl> Viewport::workspace_menu_choices() {
    std::vector<Control> items;
    if (workspace_menu == 11) {
        const char *sources[]{"Auto", "Sky and sun", "HDRI", "Scene colour",
                              "Off"};
        for (int i = 0; i < 5; ++i)
            items.push_back(action(sources[i], [this, i] {
                while (static_cast<int>(world_source) != i)
                    adjust_render_setting(7, 1);
            }));
    } else if (workspace_menu == 12) {
        // The material browser: every named material, for the slot shown.
        const int draw = material_slot_draw();
        for (std::size_t m = 0; draw >= 0 && m < scene.materials.size(); ++m) {
            // A purge leaves its slot blank, for every index stays good.
            if (scene.materials[m].name.empty())
                continue;
            const auto users =
                dcc::material_users(scene, static_cast<std::int32_t>(m));
            items.push_back(action(
                scene.materials[m].name + "   (" + std::to_string(users) +
                    (users == 1 ? " user)" : " users)"),
                [this, draw, m] {
                    dcc::assign_material(scene, static_cast<std::size_t>(draw),
                                         static_cast<std::int32_t>(m));
                    material_changed();
                }));
        }
        if (items.empty())
            items.push_back(action("No materials yet: New makes one", {}));
    } else if (workspace_menu == 10) {
        for (const auto &p : agent_props(*this))
            if (p.name == workspace_entry && p.about.starts_with("one of ")) {
                std::istringstream choices(p.about.substr(7));
                std::string choice;
                while (std::getline(choices, choice, ',')) {
                    if (!choice.empty() && choice.front() == ' ')
                        choice.erase(choice.begin());
                    items.push_back(action(choice, [p, choice] {
                        static_cast<void>(
                            p.set(dcc::rec::parse(dcc::rec::quote(choice))));
                    }));
                }
            }
    }
    return items;
}

void Viewport::workspace_dropdown(std::vector<UiVertex> &ui, int width,
                                  int height) {
    if (node_editor.open && !node_editor.maximized)
        height = static_cast<int>(float(height) * (1.F - node_editor.share));
    auto items = workspace_menu <= 3 || (workspace_menu == 9 && !sculpt_on &&
                                         !paint.painting())
                     ? workspace_menu_main()
                 : workspace_menu == 4  ? workspace_menu_view()
                 : workspace_menu == 13 ? workspace_menu_filter()
                 : workspace_menu == 14 ? workspace_menu_color_tag()
                 : workspace_menu == 15 ? workspace_menu_instance()
                 : workspace_menu == 19 ? workspace_menu_mirror()
                 : workspace_menu == 18 ? workspace_menu_pane_filter()
                 : workspace_menu == 16 ? workspace_menu_outliner_mode(0)
                 : workspace_menu == 17 ? workspace_menu_outliner_mode(1)
                 : workspace_menu >= 10 && workspace_menu <= 12
                     ? workspace_menu_choices()
                     : workspace_menu_mode();
    if (workspace_menu >= 0 && !items.empty()) {
        workspace_menu_row = std::clamp(workspace_menu_row, 0,
                                        static_cast<int>(items.size()) - 1);
        const float w = std::min(390.F, float(width) - 24.F);
        const float row_height = 32.F;
        const int capacity =
            std::max(1, static_cast<int>((float(height) - kStatusH - 58.F) /
                                         row_height));
        workspace_menu_scroll =
            std::clamp(workspace_menu_scroll, 0,
                       std::max(0, static_cast<int>(items.size()) - capacity));
        if (workspace_menu_row < workspace_menu_scroll)
            workspace_menu_scroll = workspace_menu_row;
        if (workspace_menu_row >= workspace_menu_scroll + capacity)
            workspace_menu_scroll = workspace_menu_row - capacity + 1;
        const float h =
            12.F + float(std::min(capacity, static_cast<int>(items.size()))) *
                       row_height;
        const float x = std::clamp(workspace_popup[0], 12.F,
                                   std::max(12.F, float(width) - w - 12.F));
        const float y =
            std::clamp(workspace_popup[1], 34.F,
                       std::max(34.F, float(height) - h - kStatusH));
        ui_glass_quad(ui, x, y, w, h, 5.F, kSurface.r, kSurface.g, kSurface.b,
                      0.5F);
        for (int row = 0; row < capacity && row + workspace_menu_scroll <
                                                static_cast<int>(items.size());
             ++row) {
            const auto i =
                static_cast<std::size_t>(row + workspace_menu_scroll);
            auto item = items[i];
            item.box = {x + 6.F, y + 6.F + float(row) * row_height, w - 12.F,
                        row_height - 2.F};
            item.popup = true;
            item.active = static_cast<int>(i) == workspace_menu_row;
            const auto run = item.press;
            item.press = [this, run, stay = item.stays_open] {
                if (!stay)
                    workspace_menu = -1;
                if (run)
                    run();
            };
            workspace_button(ui, std::move(item));
        }
    }
    workspace_tooltip(ui, width, height);
}

void Viewport::workspace_tooltip(std::vector<UiVertex> &ui, int width,
                                 int height) {
    // Tooltips stay within the window, and appear only after a short hover.
    std::string hint;
    for (auto it = workspace_controls.rbegin();
         it != workspace_controls.rend(); ++it)
        if (inside(*it, workspace_pointer[0], workspace_pointer[1])) {
            hint = it->hint;
            break;
        }
    const auto now = formwright_sdl::ticks();
    if (hint != workspace_hover) {
        workspace_hover = hint;
        workspace_hover_since = now;
    }
    if (!hint.empty() && now - workspace_hover_since > 650 &&
        !workspace_edit) {
        const float w = std::min(660.F, float(width) - 32.F);
        const float x = std::clamp(workspace_pointer[0] + 12.F, 8.F,
                                   float(width) - w - 8.F);
        const float y = std::min(workspace_pointer[1] + 30.F,
                                 float(height) - kStatusH - 42.F);
        ui_round_rect(ui, x, y, w, 34.F, 5.F, kElevated.r, kElevated.g,
                      kElevated.b, 0.5F, 2.F);
        ui_text(ui, x + 10.F, y + 8.F, clip_text(hint, w - 20.F, 0.75F), kFg.r,
                kFg.g, kFg.b, 1.F, 0.75F);
    }
}

void Viewport::workspace_end_edit(bool accept) {
    if (!workspace_edit)
        return;
    auto edit = std::move(*workspace_edit);
    workspace_edit.reset();
    workspace_drag.reset();
    if (accept && workspace_typing) {
        // Expressions as Blender takes them: "2*pi", "90/4", "sqrt(2)".
        if (const auto typed = dcc::evaluate_number(workspace_entry)) {
            edit.set(std::clamp(static_cast<float>(*typed), edit.minimum,
                                edit.maximum));
        } else {
            accept = false;
            say("Invalid number; previous value kept");
        }
    }
    if (!accept && edit.set)
        edit.set(workspace_start);
    if (edit.finish)
        edit.finish(accept);
    workspace_typing = false;
    workspace_entry_all = false;
    workspace_entry.clear();
}

void Viewport::workspace_begin_typing() {
    workspace_drag.reset();
    workspace_typing = true;
    workspace_entry = dcc::number_edit_text(workspace_start);
    workspace_entry_all = true;
    formwright_sdl::start_text_input();
}

void Viewport::workspace_apply(const WorkspaceControl &c, float value) {
    c.set(value);
    if (c.finish)
        c.finish(true);
}

const Viewport::WorkspaceControl *
Viewport::workspace_number_at(float x, float y) const {
    if (workspace_menu >= 0)
        return nullptr;
    for (auto it = workspace_controls.rbegin();
         it != workspace_controls.rend(); ++it)
        if (inside(*it, x, y))
            return it->enabled && it->set ? &*it : nullptr;
    return nullptr;
}

bool Viewport::workspace_number_key(const SDL_Event &event) {
    // Keys go to whatever is being typed into, never to a field it is over.
    if (event.type != SDL_KEYDOWN || workspace_edit || searching || renaming ||
        adjust_typing || fixture_typing || picker_typing || node_editor.typing)
        return false;
    const auto *c =
        workspace_number_at(workspace_pointer[0], workspace_pointer[1]);
    if (c == nullptr)
        return false;
    const auto key = formwright_sdl::key_sym(event);
    const auto mods = formwright_sdl::key_mod(event);
    if ((mods & (KMOD_ALT | KMOD_SHIFT)) != 0)
        return false;
    const bool ctrl = (mods & KMOD_CTRL) != 0;
    if (ctrl && key == SDLK_c) {
        const auto text = dcc::number_edit_text(c->value);
        formwright_sdl::set_clipboard(text);
        say("Copied " + text);
        return true;
    }
    if (ctrl && key == SDLK_v) {
        const auto pasted = dcc::evaluate_number(formwright_sdl::clipboard());
        if (!pasted) {
            say("The clipboard holds no number");
            return true;
        }
        workspace_apply(*c, std::clamp(static_cast<float>(*pasted), c->minimum,
                                       c->maximum));
        return true;
    }
    if (!ctrl && (key == SDLK_MINUS || key == SDLK_KP_MINUS)) {
        workspace_apply(*c, std::clamp(-c->value, c->minimum, c->maximum));
        return true;
    }
    return false;
}

bool Viewport::workspace_keyboard(const SDL_Event &event) {
    if (event.type == SDL_TEXTINPUT && workspace_edit && workspace_typing) {
        if (workspace_entry_all)
            workspace_entry.clear();
        workspace_entry_all = false;
        if (workspace_entry.size() < 64)
            workspace_entry += event.text.text;
        return true;
    }
    if (node_editor.open && node_editor.maximized)
        return false;
    if (event.type == SDL_KEYDOWN && workspace_edit) {
        const auto key = formwright_sdl::key_sym(event);
        const bool ctrl = (formwright_sdl::key_mod(event) & KMOD_CTRL) != 0;
        if (key == SDLK_ESCAPE) {
            workspace_end_edit(false);
        } else if (!workspace_typing) {
            // Keys during a drag are its modifiers.
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            workspace_end_edit(true);
        } else if (key == SDLK_BACKSPACE) {
            if (workspace_entry_all)
                workspace_entry.clear();
            else if (!workspace_entry.empty())
                workspace_entry.pop_back();
            workspace_entry_all = false;
        } else if (ctrl && key == SDLK_a) {
            workspace_entry_all = true;
        } else if (ctrl && key == SDLK_c) {
            formwright_sdl::set_clipboard(workspace_entry);
        } else if (ctrl && key == SDLK_v) {
            if (workspace_entry_all)
                workspace_entry.clear();
            workspace_entry_all = false;
            workspace_entry += formwright_sdl::clipboard();
            workspace_entry.resize(
                std::min<std::size_t>(workspace_entry.size(), 64));
        } else if (key == SDLK_LEFT || key == SDLK_RIGHT || key == SDLK_HOME ||
                   key == SDLK_END) {
            workspace_entry_all = false;
        }
        return true;
    }
    if (workspace_number_key(event))
        return true;
    if (event.type == SDL_KEYDOWN && workspace_menu >= 0) {
        const auto key = formwright_sdl::key_sym(event);
        if (key == SDLK_ESCAPE) {
            workspace_menu = -1;
            return true;
        }
        if (key == SDLK_DOWN || key == SDLK_UP) {
            workspace_menu_row =
                std::max(0, workspace_menu_row + (key == SDLK_DOWN ? 1 : -1));
            return true;
        }
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            for (const auto &c : workspace_controls)
                if (c.popup && c.active && c.enabled && c.press) {
                    const auto run = c.press;
                    run();
                    break;
                }
            return true;
        }
        workspace_menu = -1;
    }
    return false;
}

bool Viewport::workspace_adjust_event(const SDL_Event &event) {
    const float x = workspace_pointer[0];
    const bool motion = event.type == SDL_MOUSEMOTION;
    const bool up = event.type == SDL_MOUSEBUTTONUP;
    const bool down = event.type == SDL_MOUSEBUTTONDOWN;
    if (workspace_edit) {
        if (motion && workspace_drag) {
            // Blender's drag: a tenth with Shift, Ctrl snapping, and no jump
            // when the threshold is passed or Shift changes.
            const auto mods = SDL_GetModState();
            const auto before = workspace_drag->value();
            const auto now = workspace_drag->update(x, (mods & KMOD_CTRL) != 0,
                                                    (mods & KMOD_SHIFT) != 0);
            if (workspace_drag->dragging() && now != before)
                workspace_edit->set(static_cast<float>(now));
            return true;
        }
        if (up && workspace_drag) {
            if (workspace_drag->dragging())
                workspace_end_edit(true);
            else
                workspace_begin_typing();
            return true;
        }
        if (down) {
            workspace_end_edit(true);
            return true;
        }
        return true;
    }
    return false;
}

bool Viewport::workspace_context_event(const SDL_Event &event) {
    const float x = workspace_pointer[0], y = workspace_pointer[1];
    const bool motion = event.type == SDL_MOUSEMOTION;
    const bool up = event.type == SDL_MOUSEBUTTONUP;
    const bool down = event.type == SDL_MOUSEBUTTONDOWN;
    if (workspace_right_pending) {
        if (motion && (std::abs(x - workspace_right_origin[0]) > 4.F ||
                       std::abs(y - workspace_right_origin[1]) > 4.F))
            workspace_right_moved = true;
        if (up && event.button.button == SDL_BUTTON_RIGHT) {
            workspace_right_pending = false;
            // A right click on a live stamp drops it (a right-drag sized
            // it); it does not open the menu.
            if (!workspace_right_moved && stamp_handle.active &&
                stamp_handle.right) {
                drag = Drag::none;
                release_stamp_handle();
                return true;
            }
            if (!workspace_right_moved) {
                drag = Drag::none;
                const float width = ui_screen()[0];
                workspace_menu_on_outliner =
                    outliner_open && over_outliner(x, width);
                if (workspace_menu_on_outliner) {
                    rebuild_visible();
                    const int row =
                        static_cast<int>((y - kWorkspacePanelTop - kHeaderH) /
                                         kRowH) +
                        scroll;
                    if (y >= kWorkspacePanelTop + kHeaderH && row >= 0 &&
                        row < static_cast<int>(visible.size())) {
                        cursor = visible[static_cast<std::size_t>(row)];
                        context_holder =
                            visible_holder[static_cast<std::size_t>(row)];
                        if (!selected_objects.contains(cursor)) {
                            selected_objects.clear();
                            selected_objects.insert(cursor);
                        }
                    }
                }
                workspace_menu = 9;
                workspace_menu_row = 0;
                workspace_popup = {x, y};
                return true;
            }
        }
    }
    if (down && event.button.button == SDL_BUTTON_RIGHT && xf == Xf::none &&
        pose_xf == PoseXf::none && !console_open && !node_editor.open &&
        !lookdev_open && !uv_path_active && !gesture.dragging &&
        !filter_tool.dragging) {
        workspace_right_pending = true;
        workspace_right_moved = false;
        workspace_right_origin = {x, y};
    }
    return false;
}

bool Viewport::workspace_palette_mouse(const SDL_Event &event) {
    if (event.type == SDL_MOUSEBUTTONDOWN &&
        event.button.button == SDL_BUTTON_LEFT) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::button_x(event),
                    formwright_sdl::button_y(event), mx, my);
        const float left = (ui_screen()[0] - 520.F) * 0.5F;
        const auto hits = dcc::filter_viewport_commands(
            dcc::viewport_command_catalog(command_palette_mode()),
            command_palette.query);
        const int shown = std::min(12, static_cast<int>(hits.size()));
        const int first = std::max(0, command_palette.selection - shown + 1);
        const int row = static_cast<int>((float(my) - 144.F) / 28.F);
        if (float(mx) >= left && float(mx) < left + 520.F && my >= 144 &&
            row >= 0 && row < shown) {
            const auto c = hits[static_cast<std::size_t>(first + row)];
            command_palette.open = false;
            command_palette.query.clear();
            command_palette.selection = 0;
            run_palette_command(c);
        } else if (float(mx) < left || float(mx) >= left + 520.F || my < 72) {
            command_palette.open = false;
        }
    }
    return event.type == SDL_MOUSEBUTTONDOWN ||
           event.type == SDL_MOUSEBUTTONUP || event.type == SDL_MOUSEMOTION ||
           event.type == SDL_MOUSEWHEEL;
}

bool Viewport::workspace_event(const SDL_Event &event) {
    if (panel_resize_event(event))
        return true;
    if (lookdev_open || console_open ||
        (node_editor.open && node_editor.maximized))
        return false;
    if (command_palette.open)
        return workspace_palette_mouse(event);
    if (workspace_keyboard(event))
        return true;
    const bool motion = event.type == SDL_MOUSEMOTION;
    const bool down = event.type == SDL_MOUSEBUTTONDOWN;
    const bool up = event.type == SDL_MOUSEBUTTONUP;
    if (!motion && !down && !up && event.type != SDL_MOUSEWHEEL)
        return false;
    if (motion || down || up) {
        int mx{}, my{};
        scale_mouse(motion ? formwright_sdl::motion_x(event)
                           : formwright_sdl::button_x(event),
                    motion ? formwright_sdl::motion_y(event)
                           : formwright_sdl::button_y(event),
                    mx, my);
        workspace_pointer = {float(mx), float(my)};
    }
    const float x = workspace_pointer[0], y = workspace_pointer[1];
    // The atlas is drawn over ordinary panels; its pointer events must not
    // reach controls underneath it. Menus and active text edits stay modal.
    if (edit_mode && workspace_menu < 0 && !workspace_edit &&
        atlas_panel_hit(x, y))
        return false;
    if (node_editor.open && !workspace_edit && workspace_menu < 0 &&
        (node_editor.picking ||
         y >= std::round(ui_screen()[1] * (1.F - node_editor.share)) - 6.F))
        return false;
    if (event.type == SDL_MOUSEWHEEL && workspace_menu >= 0) {
        workspace_menu_row =
            std::max(0, workspace_menu_row +
                            (formwright_sdl::wheel_y(event) > 0 ? -3 : 3));
        return true;
    }
    if (pane_drag_event(event, x, y))
        return true;
    // Ctrl+wheel over a number field steps it, as in Blender.
    if (event.type == SDL_MOUSEWHEEL && !workspace_edit &&
        (SDL_GetModState() & KMOD_CTRL) != 0)
        if (const auto *c = workspace_number_at(x, y)) {
            const float wheel = formwright_sdl::wheel_y(event);
            if (wheel != 0.F)
                workspace_apply(
                    *c, static_cast<float>(dcc::step_number(
                            {c->minimum, c->maximum, c->step, c->degrees},
                            c->value, wheel > 0.F ? 1 : -1)));
            return true;
        }
    if (workspace_adjust_event(event))
        return true;
    if (workspace_context_event(event))
        return true;
    for (auto it = workspace_controls.rbegin();
         it != workspace_controls.rend(); ++it) {
        if (workspace_menu >= 0 && !it->popup && y >= kWorkspaceHeaderH)
            continue;
        if (!inside(*it, x, y))
            continue;
        if (down && event.button.button == SDL_BUTTON_LEFT) {
            const auto c = *it;
            if (c.enabled && c.set) {
                workspace_edit = c;
                workspace_start = c.value;
                // Ctrl+click types a value at once, as in Blender.
                if (c.typing_only || (SDL_GetModState() & KMOD_CTRL) != 0)
                    workspace_begin_typing();
                else
                    workspace_drag.emplace(dcc::NumberField{c.minimum,
                                                            c.maximum, c.step,
                                                            c.degrees},
                                           c.value, x);
            } else if (c.enabled && c.press) {
                c.press();
            } else if (!c.hint.empty()) {
                say(c.hint);
            }
            return true;
        }
        if (event.type == SDL_MOUSEWHEEL)
            break;
        if (drag == Drag::none && !sculpt_stroke && !stroke_active)
            return true;
    }
    const auto screen = ui_screen();
    const float width = screen[0];
    const float shelf = dock_x(workspace_shelf_width, 0.F, width);
    const float inspector = far_x(350.F, 0.F, width);
    const bool in_shelf = workspace_shelf_shown() && x >= shelf &&
                          x < shelf + workspace_shelf_width &&
                          y >= kWorkspacePanelTop && y < screen[1] - kStatusH;
    const bool in_inspector =
        workspace_properties &&
        width - (outliner_open ? outliner_width : 0.F) >= 600.F &&
        x >= inspector && x < inspector + 350.F && y >= kWorkspacePanelTop &&
        y < screen[1] - kStatusH;
    // Over a pane of rows the wheel scrolls that pane.
    const float second_left = second_outliner_x(screen[0]);
    const bool in_second = second_outliner && x >= second_left &&
                           x < second_left + outliner_width &&
                           y >= kWorkspacePanelTop && y < screen[1] - kStatusH;
    const bool in_first_rows = outliner_open && !outliner_tree_mode() &&
                               over_outliner(x, screen[0]) &&
                               y >= kWorkspacePanelTop &&
                               y < screen[1] - kStatusH;
    if (event.type == SDL_MOUSEWHEEL && (in_second || in_first_rows)) {
        auto &pane_scroll = outliner_panes[in_second ? 1 : 0].scroll;
        pane_scroll = std::max(
            0, pane_scroll + (formwright_sdl::wheel_y(event) > 0 ? -3 : 3));
        return true;
    }
    if (event.type == SDL_MOUSEWHEEL && (in_shelf || in_inspector)) {
        auto &workspace_scroll =
            in_shelf ? workspace_tool_scroll : workspace_property_scroll;
        workspace_scroll = std::max(
            0, workspace_scroll + (formwright_sdl::wheel_y(event) > 0 ? -3 : 3));
        return true;
    }
    if (down && workspace_menu >= 0) {
        workspace_menu = -1;
        return true;
    }
    return (in_shelf || in_inspector || in_second || in_first_rows ||
            y < kWorkspaceHeaderH) &&
           drag == Drag::none && !sculpt_stroke && !stroke_active;
}
} // namespace formwright_viewport
