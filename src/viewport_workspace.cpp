// Visible menus, tools and properties for the native viewport.
#include "viewport_agent.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <optional>
#include <sstream>

namespace formwright_viewport {

// Tool and brush icons in the Tool tab.
constexpr float kToolIcon = 30.F;
namespace {
using Control = Viewport::WorkspaceControl;
using Box = std::array<float, 4>;
using Id = dcc::ViewportCommandId;

// "base_color" -> "Base color"; defined with the Data tab below.
std::string sentence_case(const char *name);

bool contains(const Box &b, const std::array<float, 2> &p) {
    return p[0] >= b[0] && p[0] < b[0] + b[2] && p[1] >= b[1] &&
           p[1] < b[1] + b[3];
}

Control button(Box box, std::string label, std::function<void()> action) {
    Control c;
    c.box = box;
    c.label = std::move(label);
    c.press = std::move(action);
    return c;
}

Control command(Viewport &v, Box box, Id id) {
    for (const auto &c :
         dcc::viewport_command_catalog(v.command_palette_mode()))
        if (c.id == id) {
            auto item =
                button(box, c.name, [&v, c] { v.run_palette_command(c); });
            item.shortcut = c.key;
            if ((id == Id::add || id == Id::rename) &&
                (v.sculpt_on || v.paint.painting())) {
                item.enabled = false;
                item.hint = "Return to Object or UV Edit mode first.";
            }
            return item;
        }
    return button(box, "Unavailable", {});
}

std::string title(std::string name) {
    if (const auto dot = name.find('.'); dot != std::string::npos)
        name = name.substr(dot + 1);
    std::replace(name.begin(), name.end(), '_', ' ');
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z')
        name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return name;
}
// Under the pointer a control lights up in the shape of the Outliner's
// selected row.
void hover_shape(std::vector<UiVertex> &ui, const Box &b, Rgb ink,
                 float alpha = 0.5F) {
    ui_round_rect(ui, b[0], b[1] + 1.F, b[2], b[3] - 2.F, 4.F, ink.r, ink.g,
                  ink.b, alpha, kRaisedUiGlass);
}
// Rows grouped into sections: each heading starts a softly filled card that
// holds its rows, with a gap between cards, so a long list reads as chunks
// rather than one flat grid. `scroll` counts rows; it is clamped here so
// the last row can still reach the bottom.
constexpr float kSectionGap = 10.F;
constexpr float kHeadingH = 30.F;
void sectioned_rows(std::vector<UiVertex> &ui,
                    const std::vector<std::function<void(float)>> &rows,
                    const std::vector<bool> &heading, float x, float top,
                    float bottom, float row_h, int &scroll) {
    const auto n = static_cast<int>(rows.size());
    const auto height = [&](int i, bool first) {
        const bool h = heading[static_cast<std::size_t>(i)];
        return (h ? kHeadingH : row_h) + (h && !first ? kSectionGap : 0.F);
    };
    // The furthest scroll that still fills the panel.
    int last_start = n;
    for (float used = 0.F; last_start > 0;) {
        const float add =
            height(last_start - 1, true) +
            (last_start < n && heading[static_cast<std::size_t>(last_start)]
                 ? kSectionGap
                 : 0.F);
        if (used + add > bottom - top)
            break;
        used += add;
        --last_start;
    }
    scroll = std::clamp(scroll, 0, std::max(0, last_start));
    // Place the visible rows, then draw each section's card under them.
    std::vector<std::pair<int, float>> placed;
    float y = top;
    for (int i = scroll; i < n; ++i) {
        const bool first = placed.empty();
        const bool h = heading[static_cast<std::size_t>(i)];
        if (h && !first)
            y += kSectionGap;
        const float row_height = h ? kHeadingH : row_h;
        if (y + row_height > bottom)
            break;
        placed.emplace_back(i, y);
        y += row_height;
    }
    for (std::size_t k = 0; k < placed.size();) {
        std::size_t end = k + 1;
        while (end < placed.size() &&
               !heading[static_cast<std::size_t>(placed[end].first)])
            ++end;
        const float y0 = placed[k].second - 3.F;
        const auto last = placed[end - 1];
        const float y1 =
            last.second +
            (heading[static_cast<std::size_t>(last.first)] ? kHeadingH
                                                           : row_h) +
            1.F;
        ui_soft_round_rect(ui, x + 2.F, y0, 304.F, y1 - y0, 8.F, kFg, 0.045F);
        k = end;
    }
    for (const auto &[i, row_y] : placed)
        rows[static_cast<std::size_t>(i)](row_y);
}
} // namespace

void Viewport::workspace_button(std::vector<UiVertex> &ui, Control item) {
    if (item.brush_thumb != 0) {
        draw_brush_thumb(ui, std::move(item));
        return;
    }
    const auto &b = item.box;
    const bool hover = contains(b, workspace_pointer);
    const bool chosen = item.active && !item.popup && !item.flat &&
                        !item.icon_only && !item.toggle && item.arrow == 0;
    const auto fg = !item.enabled ? kMuted : chosen ? kFg : kFgSecondary;
    // An action button is a soft frosted lozenge, brighter under the
    // pointer; list rows and menu items stay flat until hovered.
    if (item.pill && !item.icon_only) {
        ui_soft_round_rect(ui, b[0] + 2.F, b[1] + 2.F, b[2] - 4.F, b[3] - 4.F,
                           7.F, kFg,
                           !item.enabled ? 0.03F
                           : hover       ? 0.14F
                                         : 0.07F);
    } else if ((hover || (item.popup && item.active)) && item.enabled) {
        // In a menu `active` is the row the keyboard is on.
        hover_shape(ui, b, kHighlight);
    }
    // A chosen option -- a display mode, a stamp shape, a slot -- reads as
    // chosen: a firmer fill than hover, a bright label and an accent icon.
    // (Menus mark theirs with `current`; switches show their own state.)
    if (chosen)
        hover_shape(ui, b, kHighlight, 1.F);
    if (item.fold != 0 && item.icon_only) {
        ui_chevron(ui, b[0] + b[2] * 0.5F, b[1] + b[3] * 0.5F, item.fold == 2,
                   kMuted);
        workspace_controls.push_back(std::move(item));
        return;
    }
    if (item.arrow != 0) {
        const float cx = b[0] + b[2] * 0.5F, cy = b[1] + b[3] * 0.5F;
        if (item.arrow < 0)
            ui_chevron_left(ui, cx, cy, fg);
        else
            ui_chevron(ui, cx, cy, false, fg);
        workspace_controls.push_back(std::move(item));
        return;
    }
    if (item.switch_only) {
        constexpr float kW = 34.F, kH = 19.F;
        ui_switch(ui, b[0] + (b[2] - kW) * 0.5F, b[1] + (b[3] - kH) * 0.5F, kW,
                  kH, item.active, item.enabled);
        workspace_controls.push_back(std::move(item));
        return;
    }
    if (item.icon_only) {
        const bool tinted =
            item.icon_tint.r + item.icon_tint.g + item.icon_tint.b > 0.F;
        if (item.active && tinted)
            ui_round_rect(ui, b[0] + 2.F, b[1] + 2.F, b[2] - 4.F, b[3] - 4.F,
                          4.F, 1.F, 1.F, 1.F, 0.08F);
        ui_icon(ui, b[0] + (b[2] - item.icon_size) * 0.5F,
                b[1] + (b[3] - item.icon_size) * 0.5F, item.icon_size,
                item.icon,
                tinted        ? item.icon_tint
                : item.active ? kAccent
                              : fg);
        workspace_controls.push_back(std::move(item));
        return;
    }
    if (item.fold != 0)
        ui_chevron(ui, b[0] + 13.F, b[1] + b[3] * 0.5F, item.fold == 2,
                   kMuted);
    if (item.material_preview >= 0 && brush_preview_atlas != 0 &&
        static_cast<std::size_t>(item.material_preview) <
            brush_preview_count) {
        // One textured quad from the sphere atlas (UI mode 10).
        const float size = std::min(48.F, b[3] - 6.F);
        const float x0 = b[0] + 8.F, y0 = b[1] + (b[3] - size) * 0.5F;
        const float du = 1.F / static_cast<float>(kBrushPreviewColumns);
        const auto rows = (brush_preview_count + kBrushPreviewColumns - 1) /
                          kBrushPreviewColumns;
        const float dv =
            1.F / static_cast<float>(std::max<std::size_t>(rows, 1));
        const auto cell = static_cast<std::size_t>(item.material_preview);
        const float u0 = static_cast<float>(cell % kBrushPreviewColumns) * du;
        const float v0 = static_cast<float>(cell / kBrushPreviewColumns) * dv;
        const UiVertex q[6] = {
            {x0, y0, u0, v0, 1, 1, 1, 1, 10},
            {x0 + size, y0, u0 + du, v0, 1, 1, 1, 1, 10},
            {x0 + size, y0 + size, u0 + du, v0 + dv, 1, 1, 1, 1, 10},
            {x0, y0, u0, v0, 1, 1, 1, 1, 10},
            {x0 + size, y0 + size, u0 + du, v0 + dv, 1, 1, 1, 1, 10},
            {x0, y0 + size, u0, v0 + dv, 1, 1, 1, 1, 10},
        };
        ui.insert(ui.end(), q, q + 6);
    } else if (item.has_swatch)
        ui_round_rect(ui, b[0] + 10.F, b[1] + b[3] * 0.5F - 6.F, 12.F, 12.F,
                      3.F, item.swatch.r, item.swatch.g, item.swatch.b, 1.F);
    const float label_x = b[0] + (item.material_preview >= 0 ? 64.F
                                  : item.has_swatch          ? 30.F
                                  : item.fold != 0           ? 26.F
                                  : item.icon.w > 0 ? item.icon_size + 16.F
                                                    : 10.F);
    if (item.icon.w > 0)
        ui_icon(ui, b[0] + 8.F, b[1] + (b[3] - item.icon_size) * 0.5F,
                item.icon_size, item.icon,
                item.icon_tint.r + item.icon_tint.g + item.icon_tint.b > 0.F
                    ? item.icon_tint
                : chosen ? kAccent
                         : fg);
    constexpr float kSwitchW = 34.F, kSwitchH = 19.F;
    const float switch_w = item.toggle ? kSwitchW + 8.F
                           : item.dropdown || item.menu_chevron ? 24.F
                                                                : 0.F;
    if (item.dropdown || item.menu_chevron)
        ui_chevron(ui, b[0] + b[2] - 14.F, b[1] + b[3] * 0.5F, true, kMuted);
    if (item.toggle)
        ui_switch(ui, b[0] + b[2] - kSwitchW - 8.F,
                  b[1] + (b[3] - kSwitchH) * 0.5F, kSwitchW, kSwitchH,
                  item.popup ? item.current : item.active, item.enabled);
    const float key_w =
        item.shortcut.empty() ? 0.F : text_width(item.shortcut, 0.72F) + 14.F;
    // A pill's label is centred in it and has its whole width.
    const auto shown =
        clip_text(item.display.empty() ? item.label : item.display,
                  item.pill ? b[2] - 12.F
                            : b[0] + b[2] - label_x - 10.F - key_w - switch_w,
                  0.8F);
    const float text_x =
        item.pill && item.icon.w == 0 && key_w == 0.F && switch_w == 0.F
            ? b[0] + (b[2] - text_width(shown, 0.8F)) * 0.5F
            : label_x;
    const float mid = b[1] + b[3] * 0.5F;
    ui_text(ui, text_x, text_top_centred(mid, 0.8F), shown, fg.r, fg.g, fg.b,
            1.F, 0.8F);
    if (!item.shortcut.empty())
        ui_text(ui, b[0] + b[2] - key_w - switch_w,
                text_top_centred(mid, 0.72F), item.shortcut, kMuted.r,
                kMuted.g, kMuted.b, 1.F, 0.72F);
    workspace_controls.push_back(std::move(item));
}

void Viewport::workspace_number(std::vector<UiVertex> &ui, Control item) {
    char value[48];
    std::snprintf(value, sizeof value,
                  item.label == "H"        ? "%.0f"
                  : item.label.size() <= 1 ? "%.2f"
                                           : "%.4g",
                  static_cast<double>(item.value));
    const auto &b = item.box;
    const bool editing = workspace_edit && workspace_edit->hint == item.hint;
    if (editing || (item.enabled && contains(b, workspace_pointer)))
        hover_shape(ui, b, editing ? kAccent : kHighlight);
    // A one-letter label (a colour's H, S or V) leaves the value the rest.
    const float value_x =
        item.label.size() <= 1 ? b[0] + 22.F : b[0] + b[2] * 0.58F;
    const float mid = b[1] + b[3] * 0.5F;
    ui_text(ui, b[0] + 10.F, text_top_centred(mid, 0.76F),
            item.label.size() <= 1
                ? item.label
                : clip_text(item.label, value_x - b[0] - 12.F, 0.76F),
            kMuted.r, kMuted.g, kMuted.b, 1.F, 0.76F);
    const bool typing = editing && workspace_typing;
    const std::string shown =
        typing ? workspace_entry + (workspace_entry_all ? "" : "_")
               : std::string(value);
    // Typing starts with the value selected, as in Blender.
    if (typing && workspace_entry_all && !workspace_entry.empty())
        ui_round_rect(ui, value_x - 2.F, b[1] + 5.F,
                      std::min(text_width(workspace_entry, 0.76F) + 4.F,
                               b[0] + b[2] - value_x - 2.F),
                      b[3] - 10.F, 3.F, kAccent.r, kAccent.g, kAccent.b,
                      0.35F);
    ui_text(ui, value_x, text_top_centred(mid, 0.76F),
            clip_text(shown, b[0] + b[2] - value_x - 6.F, 0.76F),
            item.enabled ? kFg.r : kMuted.r, item.enabled ? kFg.g : kMuted.g,
            item.enabled ? kFg.b : kMuted.b, 1.F, 0.76F);
    workspace_controls.push_back(std::move(item));
}

void Viewport::workspace_property(std::vector<UiVertex> &ui,
                                  const std::string &name, Box box,
                                  const std::string &label) {
    const auto &props = frame_props(*this);
    const auto found = std::ranges::find(props, name, &AgentProp::name);
    if (found == props.end())
        return;
    const auto prop = *found;
    const auto value = dcc::rec::parse(prop.get());
    auto c = button(box, label.empty() ? title(name) : label, {});
    c.hint = name + ": " + prop.about;
    // The brush colour as a colour, not three numbers: a swatch and its hex,
    // and a click opens the picker.
    if (name == "paint.color") {
        const auto rgb = dcc::hsv_to_rgb(channel_hsv[paint_channel]);
        char hex[16];
        std::snprintf(hex, sizeof hex, "#%02X%02X%02X",
                      static_cast<int>(std::lround(rgb.r * 255.F)),
                      static_cast<int>(std::lround(rgb.g * 255.F)),
                      static_cast<int>(std::lround(rgb.b * 255.F)));
        // Narrow (the header bar): the swatch and its hex say enough.
        c.label =
            box[2] < 200.F
                ? std::string(hex)
                : (label.empty() ? std::string("Color") : label) + "  " + hex;
        c.has_swatch = true;
        c.swatch = {rgb.r, rgb.g, rgb.b};
        c.menu_chevron = true;
        c.hint = "Click to pick a colour (K toggles the picker; its H, S and "
                 "V rows drag or take a typed number, Enter types a hex).";
        c.press = [this] { picker_open = !picker_open; };
        workspace_button(ui, std::move(c));
        return;
    }
    if (prop.about.starts_with("number ")) {
        std::istringstream range(prop.about.substr(7));
        std::string separator;
        range >> c.minimum >> separator >> c.maximum;
        c.value = static_cast<float>(value.num());
        c.step = std::max(0.00001F, (c.maximum - c.minimum) / 500.F);
        if (name.ends_with("strength") || name.ends_with("opacity"))
            c.step = 0.005F;
        c.set = [this, name](float number) {
            for (const auto &p : agent_props(*this))
                if (p.name == name) {
                    const auto error =
                        p.set(dcc::rec::parse(dcc::rec::number(number)));
                    if (!error.empty())
                        say(error);
                    break;
                }
        };
        c.hint += ". Drag to adjust (Shift finer, Ctrl snaps); click to "
                  "type.";
        workspace_number(ui, std::move(c));
    } else if (value.kind == dcc::rec::Value::Kind::boolean) {
        c.toggle = true;
        c.active = value.flag;
        c.press = [prop, on = !value.flag] {
            static_cast<void>(
                prop.set(dcc::rec::parse(on ? "true" : "false")));
        };
        workspace_button(ui, std::move(c));
    } else {
        c.label +=
            ": " + (value.kind == dcc::rec::Value::Kind::string ? value.str()
                                                                : prop.get());
        // The full choice menus for these properties have their own editors.
        c.press = [this, name, about = prop.about, box] {
            if (about.starts_with("one of ")) {
                workspace_menu = 10;
                workspace_entry = name;
                workspace_popup = {box[0], box[1] + box[3]};
            } else if (name == "world.hdri") {
                adjust_render_setting(8, 1);
            } else if (name == "world.source") {
                workspace_menu = 11;
                workspace_popup = {box[0], box[1] + box[3]};
            } else if (name.starts_with("render.")) {
                open_render_settings();
            } else if (name == "paint.color") {
                picker_open = true;
            } else {
                say("Use the camera controls to set " + name);
            }
        };
        workspace_button(ui, std::move(c));
    }
}

void Viewport::workspace_header(std::vector<UiVertex> &ui, float width) {
    constexpr float x = 12.F, left = 0.F;
    const float right = width;
    const auto header_begin = ui.size();
    ui_rect(ui, left, 0.F, right - left, kWorkspaceHeaderH, kSurface.r,
            kSurface.g, kSurface.b, 0.5F, 2.F);
    // The connected header keeps the glass but has no rim lighting or shadow.
    for (auto i = header_begin; i < ui.size(); ++i)
        if (ui[i].m > 3.5F)
            ui[i].m = 5.F;
    const char *menus[]{"File", "Edit",   "Add", "Object",
                        "View", "Render", "Help"};
    float at = left + 10.F;
    for (int i = 0; i < 7; ++i) {
        // Simple keeps File, Edit, Add, View and Help.
        if (simple_ui && (i == 3 || i == 5))
            continue;
        const float w = text_width(menus[i], 0.8F) + 24.F;
        auto c = button({at, 2.F, w, 30.F}, menus[i], [this, i, at] {
            workspace_menu = workspace_menu == i ? -1 : i;
            workspace_menu_row = 0;
            workspace_popup = {at, 34.F};
        });
        c.active = workspace_menu == i;
        c.flat = true;
        workspace_button(ui, std::move(c));
        at += w + 2.F;
    }
    auto search = button({at + 12.F, 2.F, 112.F, 30.F}, "Search...", [this] {
        command_palette.open = true;
        command_palette.query.clear();
        command_palette.selection = 0;
        formwright_sdl::start_text_input();
    });
    search.hint = "Search all commands by name (Ctrl+P).";
    search.flat = true;
    workspace_button(ui, std::move(search));
    if (outliner_open && !show_memory) {
        auto find = button({outliner_x(width) + outliner_width - 160.F,
                            kWorkspacePanelTop + 4.F, 72.F, 28.F},
                           "Find...", [this] {
                               searching = true;
                               query.clear();
                               search_origin = cursor;
                               formwright_sdl::start_text_input();
                           });
        find.hint = "Find an object by name. Escape clears the filter.";
        workspace_button(ui, std::move(find));
        const Box add{outliner_x(width) + outliner_width - 46.F,
                      kWorkspacePanelTop + 4.F, 36.F, 28.F};
        auto fresh =
            button(add, "New Collection", [this] { add_collection_action(); });
        fresh.icon = kIcon_OUTLINER_COLLECTION;
        fresh.icon_only = true;
        fresh.icon_size = 18.F;
        fresh.flat = true;
        fresh.enabled = !sculpt_on && !paint.painting();
        fresh.hint = fresh.enabled
                         ? "New collection, inside the selected one"
                         : "Return to Object mode to add a collection.";
        workspace_button(ui, std::move(fresh));
        // Blender's filter popover: the columns, and what the list shows.
        const float filter_x = outliner_x(width) + outliner_width - 84.F;
        auto filter =
            button({filter_x, kWorkspacePanelTop + 4.F, 36.F, 28.F}, "Filter",
                   [this, filter_x] {
                       workspace_menu = workspace_menu == 13 ? -1 : 13;
                       workspace_menu_row = 0;
                       workspace_popup = {filter_x, kWorkspacePanelTop + 34.F};
                   });
        filter.icon_only = true;
        filter.flat = true;
        filter.hint = "Choose the toggle columns and what the list shows.";
        const auto filter_box = filter.box;
        workspace_button(ui, std::move(filter));
        // A funnel, drawn.
        const float fx = filter_box[0] + 18.F, fy = filter_box[1] + 8.F;
        ui_line(ui, fx - 7.F, fy, fx + 7.F, fy, 1.5F, kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b);
        ui_line(ui, fx - 7.F, fy, fx - 1.5F, fy + 6.F, 1.5F, kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b);
        ui_line(ui, fx + 7.F, fy, fx + 1.5F, fy + 6.F, 1.5F, kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b);
        ui_line(ui, fx - 1.5F, fy + 6.F, fx - 1.5F, fy + 12.F, 1.5F,
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b);
        ui_line(ui, fx + 1.5F, fy + 6.F, fx + 1.5F, fy + 10.F, 1.5F,
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b);
        // A plus at its corner, as Blender's New Collection has.
        ui_rect(ui, add[0] + 24.F, add[1] + 5.F, 7.F, 1.5F, kFg.r, kFg.g,
                kFg.b, 1.F);
        ui_rect(ui, add[0] + 26.75F, add[1] + 2.25F, 1.5F, 7.F, kFg.r, kFg.g,
                kFg.b, 1.F);
    }
    const char *modes[]{"Object", "UV Edit", "Sculpt: Voxel",
                        "Sculpt: Surface", "Paint"};
    const auto mode = command_palette_mode();
    auto selector = button({x, 48.F, 188.F, 32.F},
                           shading_workspace ? "Shading"
                           : retopo.on       ? "Retopo"
                                             : modes[static_cast<int>(mode)],
                           [this, x] {
                               workspace_menu = workspace_menu == 7 ? -1 : 7;
                               // The keyboard starts on the mode in force.
                               // Simple lists Object, Sculpt and Paint.
                               workspace_menu_row =
                                   simple_ui ? (sculpt_on          ? 1
                                                : paint.painting() ? 2
                                                                   : 0)
                                   : shading_workspace ? 4
                                   : sculpt_on         ? 2
                                   : paint.painting()  ? 3
                                   : edit_mode         ? 1
                                                       : 0;
                               workspace_popup = {x, kWorkspaceHeaderH};
                           });
    selector.dropdown = true;
    selector.hint =
        "Choose a mode: Object, UV Edit, Sculpt, Paint or Shading.";
    workspace_button(ui, std::move(selector));
    float sx = x + 212.F;
    if (sculpt_on || paint.painting()) {
        const std::string prefix =
            sculpt_on ? surface_mode ? "surface_brush." : "voxel_brush."
                      : "paint.";
        workspace_property(ui, prefix + "radius", {sx, 48.F, 170.F, 32.F});
        sx += 194.F;
        if (sx + 194.F < right)
            workspace_property(ui,
                               prefix + (sculpt_on ? "strength" : "opacity"),
                               {sx, 48.F, 170.F, 32.F});
        if (paint.painting() && sx + 388.F < right) {
            if (channel_is_color(paint_channel))
                workspace_property(ui, "paint.color",
                                   {sx + 194.F, 48.F, 170.F, 32.F}, "Color");
            else
                workspace_property(
                    ui, "paint.value", {sx + 194.F, 48.F, 170.F, 32.F},
                    sentence_case(kChannelNames[paint_channel]));
        }
        // What a stroke writes, always in view: a letter per armed channel.
        // A click opens the channel list to change it.
        if (paint.painting() && sx + 388.F + 150.F < right) {
            static constexpr char kLetters[] = "BRMNHES";
            std::string letters;
            for (std::size_t c = 0; c < kChannelCount; ++c)
                if (channel_armed[c]) {
                    letters += letters.empty() ? "" : " ";
                    letters += kLetters[c];
                }
            auto armed =
                button({sx + 388.F, 48.F, 150.F, 32.F},
                       "Paints " + (letters.empty() ? std::string("nothing")
                                                    : letters),
                       [this] {
                           workspace_properties = true;
                           workspace_tab = 1;
                           workspace_property_scroll = 0;
                       });
            armed.menu_chevron = true;
            armed.hint = std::string("The channels a stroke writes; click to "
                                     "arm or disarm them in Properties > ") +
                         (paint.painting() ? "Paint" : "Tool") +
                         " (Shift+1-7)";
            workspace_button(ui, std::move(armed));
        }
        if (sculpt_on && sx + 304.F < right) {
            auto invert = button({sx + 194.F, 48.F, 100.F, 32.F},
                                 sculpt_invert ? "Subtract" : "Add",
                                 [this] { toggle_sculpt_invert(); });
            invert.active = sculpt_invert;
            invert.hint = "Toggle additive or subtractive strokes (V).";
            workspace_button(ui, std::move(invert));
        }
    } else {
        auto c = command(*this, {sx, 48.F, 150.F, 32.F}, Id::shading);
        c.label = kShadeNames[static_cast<int>(shade)];
        c.hint = "Choose viewport shading: solid, material, rendered or path "
                 "traced.";
        workspace_button(ui, std::move(c));
        if (!simple_ui)
            workspace_button(ui,
                             command(*this, {sx + 174.F, 48.F, 170.F, 32.F},
                                     Id::world_editor));
    }
}

// The surface area a remesh would cover, in the units of its voxel size. Not
// redone during a stroke, or on any frame the geometry has not changed.
double Viewport::remesh_area() {
    const bool on_surface = sculpt_on && surface_mode && surface;
    const bool on_voxel = sculpt_on && !surface_mode && sculpt;
    const auto revision = on_surface ? surface->revision()
                          : on_voxel ? sculpt->revision()
                                     : geometry_revision;
    const int object = on_surface ? -1 : on_voxel ? -3 : cursor;
    if ((revision == remesh_area_revision && object == remesh_area_object) ||
        (sculpt_stroke && remesh_area_object == object))
        return remesh_area_value;
    const auto triangle_area = [](dcc::Vec3 a, dcc::Vec3 b, dcc::Vec3 c) {
        const auto u = sub(b, a), v = sub(c, a);
        const float x = u.y * v.z - u.z * v.y, y = u.z * v.x - u.x * v.z,
                    z = u.x * v.y - u.y * v.x;
        return 0.5 * std::sqrt(static_cast<double>(x * x + y * y + z * z));
    };
    double area = 0.0;
    if (on_surface) {
        const auto &mesh = surface->surface();
        const auto count =
            static_cast<std::uint32_t>(mesh.triangle_capacity());
        for (std::uint32_t t = 0; t < count; ++t)
            if (mesh.triangle_alive(t)) {
                const auto v = mesh.triangle(t);
                area += triangle_area(mesh.position(v[0]), mesh.position(v[1]),
                                      mesh.position(v[2]));
            }
    } else if (on_voxel) {
        for (const auto key : sculpt->volume().chunk_keys()) {
            const auto *chunk = sculpt->volume().chunk(key);
            if (!chunk)
                continue;
            for (std::size_t i = 0; i + 2 < chunk->indices.size(); i += 3)
                area += triangle_area(
                    chunk->vertices[chunk->indices[i]].position,
                    chunk->vertices[chunk->indices[i + 1]].position,
                    chunk->vertices[chunk->indices[i + 2]].position);
        }
    } else {
        const auto &node = scene.objects[static_cast<std::size_t>(cursor)];
        const auto last = std::min<std::size_t>(std::size_t{node.first_draw} +
                                                    node.draw_count,
                                                scene.draws.size());
        for (std::size_t d = node.first_draw; d < last; ++d) {
            const auto &draw = scene.draws[d];
            const auto end = std::min<std::size_t>(
                std::size_t{draw.first_index} + draw.index_count,
                scene.indices.size());
            for (std::size_t i = draw.first_index; i + 2 < end; i += 3)
                area += triangle_area(
                    scene.vertices[scene.indices[i]].position,
                    scene.vertices[scene.indices[i + 1]].position,
                    scene.vertices[scene.indices[i + 2]].position);
        }
    }
    remesh_area_value = area;
    remesh_area_revision = revision;
    remesh_area_object = object;
    return area;
}

std::size_t Viewport::remesh_triangles() {
    if (sculpt_on && surface_mode && surface)
        return surface->surface().triangle_count();
    if (sculpt_on && !surface_mode && sculpt) {
        std::size_t triangles = 0;
        for (const auto key : sculpt->volume().chunk_keys())
            if (const auto *chunk = sculpt->volume().chunk(key))
                triangles += chunk->indices.size() / 3;
        return triangles;
    }
    if (cursor < 0 || cursor >= object_count())
        return 0;
    const auto &node = scene.objects[static_cast<std::size_t>(cursor)];
    const auto last = std::min<std::size_t>(
        std::size_t{node.first_draw} + node.draw_count, scene.draws.size());
    std::size_t triangles = 0;
    for (std::size_t d = node.first_draw; d < last; ++d)
        triangles += scene.draws[d].index_count / 3;
    return triangles;
}

dcc::RemeshEstimate Viewport::remesh_estimate(dcc::Vec3 extent) {
    const float dimensions[3]{extent.x, extent.y, extent.z};
    return dcc::estimate_remesh(dimensions, active_remesh_voxel(),
                                static_cast<float>(remesh_area()),
                                sculpt_on ? 10U : 1U);
}

dcc::RemeshAdvice Viewport::remesh_advice_for(dcc::Vec3 extent) {
    const float dimensions[3]{extent.x, extent.y, extent.z};
    return dcc::remesh_advice(remesh_estimate(extent), dimensions,
                              active_remesh_voxel(), remesh_triangles());
}

void Viewport::workspace_remesh_rows(std::vector<Control> &rows) {
    const bool on_surface = sculpt_on && surface_mode && surface;
    const bool on_voxel = sculpt_on && !surface_mode && sculpt;
    const bool in_sculpt = on_surface || on_voxel;
    dcc::Vec3 extent{};
    if (on_surface) {
        const auto bounds = surface->surface().bounds();
        if (!bounds)
            return;
        extent = sub(bounds->second, bounds->first);
    } else if (on_voxel) {
        const auto bounds = sculpt->volume().cell_bounds();
        if (!bounds)
            return;
        const float step = sculpt->volume().voxel_size();
        extent = {
            static_cast<float>(static_cast<std::int64_t>(bounds->second.x) -
                               bounds->first.x + 1) *
                step,
            static_cast<float>(static_cast<std::int64_t>(bounds->second.y) -
                               bounds->first.y + 1) *
                step,
            static_cast<float>(static_cast<std::int64_t>(bounds->second.z) -
                               bounds->first.z + 1) *
                step};
    } else {
        if (sculpt_on || paint.painting() || edit_mode || cursor < 0 ||
            cursor >= object_count())
            return;
        const auto index = static_cast<std::size_t>(cursor);
        const auto &node = scene.objects[index];
        if (object_deleted[index] != 0 ||
            node.kind != dcc::PreviewNodeKind::object ||
            node.type != dcc::PreviewObjectType::mesh ||
            node.draw_count == 0 || index >= object_frames.size() ||
            !object_frames[index].has_bounds)
            return;
        extent = sub(object_frames[index].hi, object_frames[index].lo);
    }
    const auto cost = remesh_estimate(extent);
    if (!cost.valid)
        return;
    const auto advice = remesh_advice_for(extent);
    const auto triangles = remesh_triangles();

    const float voxel = active_remesh_voxel();
    Control size;
    size.label = on_voxel ? "Preview voxel size" : "Remesh voxel size";
    size.hint = in_sculpt
                    ? "Prospective world cell size only. Apply Voxel Remesh "
                      "changes the grid. Ctrl+[ and Ctrl+] halve or double "
                      "the preview."
                    : "Cell size of a remesh, in local units. [ and ] "
                      "halve or double it.";
    size.value = voxel;
    const float longest = std::max({extent.x, extent.y, extent.z});
    size.minimum = in_sculpt ? longest / 1'000'000.F : 0.001F;
    size.maximum = in_sculpt ? std::numeric_limits<float>::max() : 10.F;
    size.step = in_sculpt ? voxel * 0.005F : std::max(voxel * 0.005F, 0.0002F);
    size.set = [this, in_sculpt](float value) {
        if (in_sculpt)
            set_sculpt_remesh_voxel(value);
        else
            remesh_voxel = std::clamp(value, 0.001F, 10.F);
        remesh_armed_voxel = 0.F;
        remesh_armed_object = -2;
        show_remesh_guide = true;
    };
    rows.push_back(std::move(size));

    const auto note = [&rows](std::string text, Rgb tint) {
        Control line;
        line.note = true;
        line.label = std::move(text);
        line.icon_tint = tint;
        rows.push_back(std::move(line));
    };
    note(format_count(cost.axis_cells[0]) + " x " +
             format_count(cost.axis_cells[1]) + " x " +
             format_count(cost.axis_cells[2]) + " cells, about " +
             format_count(
                 static_cast<std::uint64_t>(cost.surface_cells * 2.0)) +
             " tris, now " + format_count(triangles),
         kMuted);
    note(dcc::remesh_advice_text(advice), remesh_advice_ink(advice));

    if (on_voxel) {
        note("Active cell " + std::to_string(sculpt->volume().voxel_size()) +
                 "; preview " + std::to_string(voxel),
             kMuted);
        note(format_count(cost.bounding_cells) +
                 " padded working cells; limit 64M",
             kMuted);
        const double paint_scale =
            static_cast<double>(sculpt->volume().voxel_size()) / voxel;
        const double paint_target =
            std::min(static_cast<double>(dcc::kSaturationCap),
                     static_cast<double>(sculpt->material().sample_count()) *
                         paint_scale * paint_scale * paint_scale);
        note("Paint: " + format_count(sculpt->material().sample_count()) +
                 " -> about " +
                 format_count(static_cast<std::uint64_t>(paint_target)) +
                 " samples",
             kMuted);
        note("Paint cap: 1M samples / 8M overlaps", kMuted);
    }
    const bool armed =
        remesh_armed_voxel == voxel &&
        remesh_armed_object == (on_surface ? -1
                                : on_voxel ? -3
                                           : cursor) &&
        remesh_armed_revision == (on_surface ? surface->revision()
                                  : on_voxel ? sculpt->revision()
                                             : geometry_revision);
    auto run = button(
        {},
        armed      ? "Confirm Voxel Remesh"
        : on_voxel ? "Apply Voxel Remesh"
                   : "Voxel Remesh",
        [this, on_surface, on_voxel] {
            workspace_key(SDLK_r,
                          (on_surface || on_voxel)
                              ? KMOD_CTRL
                              : static_cast<SDL_Keymod>(KMOD_CTRL | KMOD_ALT));
        });
    run.shortcut = in_sculpt ? "Ctrl+R" : "Ctrl+Alt+R";
    run.active = armed;
    run.enabled = !on_voxel || cost.bounding_cells <= 64'000'000ULL;
    run.hint =
        on_voxel ? "Explicitly rebuild this grid and transfer all voxel "
                   "paint. Ctrl+Z restores the exact previous grid and paint."
                 : "Rebuild the surface evenly at this size. Loses UVs; "
                   "Ctrl+Z undoes.";
    rows.push_back(std::move(run));

    auto guide =
        button({}, on_voxel ? "Show Remesh Preview" : "Show Voxel Size",
               [this] { show_remesh_guide = !show_remesh_guide; });
    guide.shortcut = on_voxel ? "" : "Ctrl+Shift+R";
    guide.active = show_remesh_guide;
    guide.toggle = true;
    guide.hint =
        "Draw the bounds and sample cells. Grid lines stop past 129 cells.";
    rows.push_back(std::move(guide));
}

void Viewport::workspace_outliners(std::vector<UiVertex> &ui, int width,
                                   int height) {
    const float bottom = float(height) - kStatusH;
    if (outliner_open && !show_memory) {
        const float left = outliner_x(float(width));
        static constexpr const char *kModes[]{
            "View Layer", "Scenes", "Blender File", "Data API", "Orphan Data"};
        auto mode = button(
            {left + 6.F, kWorkspacePanelTop + 4.F, 146.F, 28.F},
            kModes[static_cast<int>(outliner_panes[0].mode)], [this, left] {
                workspace_menu = workspace_menu == 16 ? -1 : 16;
                workspace_menu_row = 0;
                workspace_popup = {left + 6.F, kWorkspacePanelTop + 34.F};
            });
        mode.menu_chevron = true;
        mode.flat = true;
        mode.hint = "What the Outliner lists";
        workspace_button(ui, std::move(mode));
        if (!outliner_tree_mode())
            workspace_outliner_pane(ui, 0, left, bottom);
    }
    if (!second_outliner)
        return;
    const float x = second_outliner_x(float(width));
    ui_glass_quad(ui, x, kWorkspacePanelTop, outliner_width,
                  bottom - kWorkspacePanelTop, 0.F, kSurface.r, kSurface.g,
                  kSurface.b, 0.5F,
                  right_handed ? kGlassLeftEdge : kGlassRightEdge);
    static constexpr const char *kModes[]{
        "View Layer", "Scenes", "Blender File", "Data API", "Orphan Data"};
    auto mode = button(
        {x + 6.F, kWorkspacePanelTop + 4.F, 200.F, 28.F},
        std::string("2: ") + kModes[static_cast<int>(outliner_panes[1].mode)],
        [this, x] {
            workspace_menu = workspace_menu == 17 ? -1 : 17;
            workspace_menu_row = 0;
            workspace_popup = {x + 6.F, kWorkspacePanelTop + 34.F};
        });
    mode.menu_chevron = true;
    mode.flat = true;
    mode.hint = "What this second Outliner lists";
    workspace_button(ui, std::move(mode));
    auto close = button(
        {x + outliner_width - 86.F, kWorkspacePanelTop + 4.F, 78.F, 28.F},
        "Close", [this] { second_outliner = false; });
    close.flat = true;
    close.hint = "Close the second Outliner";
    workspace_button(ui, std::move(close));
    const float funnel = x + outliner_width - 124.F;
    auto filter =
        button({funnel, kWorkspacePanelTop + 4.F, 36.F, 28.F}, "Filter 2",
               [this, funnel] {
                   workspace_menu = workspace_menu == 18 ? -1 : 18;
                   workspace_menu_row = 0;
                   workspace_popup = {funnel, kWorkspacePanelTop + 34.F};
               });
    filter.icon_only = true;
    filter.flat = true;
    filter.hint = "What this second Outliner lists";
    workspace_button(ui, std::move(filter));
    const float fx = funnel + 18.F, fy = kWorkspacePanelTop + 12.F;
    ui_line(ui, fx - 7.F, fy, fx + 7.F, fy, 1.5F, kFgSecondary.r,
            kFgSecondary.g, kFgSecondary.b);
    ui_line(ui, fx - 7.F, fy, fx - 1.5F, fy + 6.F, 1.5F, kFgSecondary.r,
            kFgSecondary.g, kFgSecondary.b);
    ui_line(ui, fx + 7.F, fy, fx + 1.5F, fy + 6.F, 1.5F, kFgSecondary.r,
            kFgSecondary.g, kFgSecondary.b);
    ui_line(ui, fx - 1.5F, fy + 6.F, fx - 1.5F, fy + 12.F, 1.5F,
            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b);
    ui_line(ui, fx + 1.5F, fy + 6.F, fx + 1.5F, fy + 10.F, 1.5F,
            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b);
    workspace_outliner_pane(ui, 1, x, bottom);
}

// A pane's rows, kept until something they show changes: walking the tree on
// every frame would cost the whole scene for a list that stands still.
void Viewport::rebuild_pane_rows(OutlinerPane &pane) {
    pane.rows.clear();
    pane.orphan_count = 0;
    ++pane_rebuilds;
    if (pane.mode == OutlinerMode::view_layer) {
        const auto view = dcc::outliner_view(scene, pane.filter);
        const auto add = [&](const auto &self, int object, int depth) -> void {
            const auto i = static_cast<std::size_t>(object);
            if (object_deleted[i] != 0)
                return;
            const auto &children = view.children[i];
            PaneRow row;
            row.label = scene.objects[i].name;
            row.depth = depth;
            row.folder = !children.empty();
            row.is_open = !pane.folded.contains(object);
            row.object = object;
            row.tree = true;
            pane.rows.push_back(std::move(row));
            if (!children.empty() && !pane.folded.contains(object))
                for (const int child : children)
                    self(self, child, depth + 1);
        };
        for (const int root : view.roots)
            add(add, root, 0);
    } else if (pane.mode == OutlinerMode::data_api) {
        std::string group;
        bool shown = false;
        for (const auto &p : agent_props(*this)) {
            const auto dot = p.name.find('.');
            const auto head = dot == std::string::npos ? std::string("scene")
                                                       : p.name.substr(0, dot);
            if (head != group) {
                group = head;
                shown = pane.open.contains("api/" + group);
                PaneRow row;
                row.label = group;
                row.folder = true;
                row.is_open = shown;
                row.key = "api/" + group;
                pane.rows.push_back(std::move(row));
            }
            if (!shown)
                continue;
            PaneRow row;
            row.depth = 1;
            row.property = p.name;
            row.label =
                dot == std::string::npos ? p.name : p.name.substr(dot + 1);
            pane.rows.push_back(std::move(row));
        }
    } else {
        const auto mode = pane.mode == OutlinerMode::scenes
                              ? dcc::OutlinerDataMode::scenes
                          : pane.mode == OutlinerMode::blender_file
                              ? dcc::OutlinerDataMode::blender_file
                              : dcc::OutlinerDataMode::orphans;
        const auto in_use = textures_in_graphs();
        if (pane.mode == OutlinerMode::orphans) {
            const auto orphans = dcc::outliner_orphans(scene, in_use);
            pane.orphan_count =
                orphans.materials.size() + orphans.textures.size();
            PaneRow row;
            row.purge = true;
            pane.rows.push_back(std::move(row));
        }
        for (auto &data : dcc::outliner_data_rows(scene, object_deleted, mode,
                                                  pane.open, in_use)) {
            PaneRow row;
            row.label = std::move(data.label);
            row.detail = std::move(data.detail);
            row.key = std::move(data.key);
            row.depth = data.depth;
            row.folder = data.folder;
            row.is_open = pane.open.contains(row.key);
            row.object = data.object;
            row.material = data.material;
            pane.rows.push_back(std::move(row));
        }
    }
}

// A pane's rows as controls, the ones in view, so each takes its own clicks:
// every mode of the second outliner, and the data modes of the first.
void Viewport::workspace_outliner_pane(std::vector<UiVertex> &ui,
                                       std::size_t index, float x,
                                       float bottom) {
    auto &pane = outliner_panes[index];
    const float top = kWorkspacePanelTop + 36.F;
    constexpr float kRow = 30.F, kStep = 18.F;
    if (pane.built_at != outliner_revision) {
        rebuild_pane_rows(pane);
        pane.built_at = outliner_revision;
    }
    if (index == 1)
        pane_row_boxes.clear();
    if (pane.rows.empty()) {
        ui_text(ui, x + 14.F, top + 8.F, "Nothing here", kMuted.r, kMuted.g,
                kMuted.b, 1.F, 0.78F);
        return;
    }
    const auto toggle_key = [this, &pane](const std::string &key) {
        return [this, &pane, key] {
            if (!pane.open.erase(key))
                pane.open.insert(key);
            ++outliner_revision;
        };
    };
    const int capacity =
        std::max(1, static_cast<int>((bottom - top - 4.F) / kRow));
    pane.scroll =
        std::clamp(pane.scroll, 0,
                   std::max(0, static_cast<int>(pane.rows.size()) - capacity));
    for (int i = 0;
         i < capacity && i + pane.scroll < static_cast<int>(pane.rows.size());
         ++i) {
        const auto &row = pane.rows[static_cast<std::size_t>(i + pane.scroll)];
        const float y = top + float(i) * kRow;
        const float indent = 6.F + float(row.depth) * kStep;
        if (!row.property.empty()) {
            workspace_property(
                ui, row.property,
                {x + indent + 24.F, y, outliner_width - indent - 32.F, 28.F},
                row.label);
            continue;
        }
        const int object = row.object;
        const std::string shown =
            row.tree && renaming && rename_object == object
                ? rename_entry + "_"
                : row.label;
        if (row.folder) {
            auto fold =
                button({x + indent, y, 24.F, 28.F}, "Fold " + row.label, {});
            fold.icon_only = true;
            fold.fold = row.is_open ? 2 : 1;
            fold.flat = true;
            if (row.tree)
                fold.press = [this, &pane, object] {
                    if (!pane.folded.erase(object))
                        pane.folded.insert(object);
                    ++outliner_revision;
                };
            else
                fold.press = toggle_key(row.key);
            workspace_button(ui, std::move(fold));
        }
        std::function<void()> press;
        if (row.purge) {
            press = [this] { purge_orphans(); };
        } else if (row.tree) {
            press = [this, object] { press_pane_row(object); };
        } else if (row.folder) {
            press = toggle_key(row.key);
        } else if (object >= 0) {
            press = [this, object] { select_from_pane(object); };
        } else if (row.material >= 0) {
            press = [this, material = row.material] {
                // Its first user, in the Material tab.
                for (int o = 0; o < object_count(); ++o) {
                    const auto &node =
                        scene.objects[static_cast<std::size_t>(o)];
                    for (std::uint32_t d = 0; d < node.draw_count; ++d)
                        if (node.first_draw + d < scene.draws.size() &&
                            scene.draws[node.first_draw + d].material ==
                                material) {
                            select_from_pane(o);
                            workspace_slot = static_cast<int>(d);
                            workspace_tab = 2;
                            workspace_properties = true;
                            return;
                        }
                }
                say("Nothing uses this material");
            };
        } else if (row.key == "scene/world") {
            press = [this] {
                workspace_tab = 3;
                workspace_properties = true;
            };
        } else if (row.key == "scene/view_layer") {
            press = [this, &pane] {
                pane.mode = OutlinerMode::view_layer;
                ++outliner_revision;
            };
        }
        auto control =
            button({},
                   row.purge ? "Purge " + std::to_string(pane.orphan_count) +
                                   " unused"
                             : shown,
                   std::move(press));
        control.shortcut = row.detail;
        if (row.purge) {
            control.enabled = pane.orphan_count != 0;
            control.hint = "Remove all of it from the file. Ctrl+Z undoes.";
        } else if (row.tree) {
            control.hint = "Select it; double click renames, drag parents";
        } else if (pane.mode == OutlinerMode::data_api) {
            control.hint = "Every property the program has, by group";
        }
        if (object >= 0)
            control.current = selected_objects.contains(object);
        if (index == 1 && row.tree)
            pane_row_boxes.emplace_back(
                object, std::array<float, 4>{x, y, outliner_width, 28.F});
        control.box = {
            x + indent + 24.F, y,
            outliner_width - indent - 32.F - (row.tree ? 64.F : 0.F), 28.F};
        // A View Layer row keeps its eye and camera here too.
        if (row.tree) {
            const auto &node = scene.objects[static_cast<std::size_t>(object)];
            for (const bool camera : {false, true}) {
                auto toggle = button(
                    {x + outliner_width - (camera ? 40.F : 72.F), y, 30.F,
                     28.F},
                    std::string(camera ? "Render " : "Eye ") + node.name,
                    [this, object, camera] {
                        outliner_column_click(object,
                                              camera ? OutlinerColumn::camera
                                                     : OutlinerColumn::eye,
                                              SDL_GetModState());
                    });
                toggle.icon_only = true;
                toggle.flat = true;
                toggle.icon_size = kVisIcon;
                toggle.icon =
                    camera ? (node.hide_render ? kIcon_RESTRICT_RENDER_ON
                                               : kIcon_RESTRICT_RENDER_OFF)
                           : (node.hide_viewport ? kIcon_HIDE_ON
                                                 : kIcon_HIDE_OFF);
                toggle.hint = camera ? "Show or hide in renders"
                                     : "Show or hide in the viewport";
                workspace_button(ui, std::move(toggle));
            }
        }
        workspace_button(ui, std::move(control));
    }
}

// Sculpt's and Paint's tools, for the Tool tab: every choice in one place.
// Voxel sculpting's tools and brushes in the order a sculpt is made:
// block the big forms out, build volume on them in thin layers, cut the
// planes, then the detail. Each stage is numbered so the order is the
// thing remembered, not twelve brush names.
void Viewport::voxel_sculpt_stages(std::vector<WorkspaceControl> &tools) {
    using Mode = dcc::SculptBrushMode;
    const auto heading = [&](const char *label, int step) {
        Control h;
        h.label = label;
        h.note = true;
        h.heading = true;
        h.section_step = step;
        h.enabled = false;
        tools.push_back(std::move(h));
    };
    const auto tool = [&](const char *label, SculptTool which, int icon_slot,
                          const char *hint) {
        auto row = button({}, label, [this, which] {
            end_sculpt_stroke();
            cancel_stroke_path();
            sculpt_tool = which;
            if (which == SculptTool::paint)
                paint_channel = kChBase; // the picker edits its colour
        });
        row.active = sculpt_tool == which;
        row.icon = icon_slot == 0   ? kIcon_TOOL_STAMP
                   : icon_slot == 1 ? kIcon_TOOL_TUBE
                   : icon_slot == 2 ? kIcon_BRUSH_GRAB
                                    : kIcon_PAINT_BASE_COLOR;
        row.icon_tint = {1.F, 1.F, 1.F};
        row.icon_size = kToolIcon;
        row.shortcut = "T";
        row.hint = hint;
        tools.push_back(std::move(row));
    };
    const auto brush = [&](Mode mode, const char *hint) {
        const auto index = static_cast<int>(mode);
        std::string key;
        for (const auto &c :
             dcc::viewport_command_catalog(command_palette_mode()))
            if (c.id == dcc::ViewportCommandId::brush &&
                c.brush_index == index) {
                key = c.key;
                break;
            }
        auto row = button({}, kSculptBrushNames[index], [this, mode] {
            set_voxel_brush_mode(mode);
            end_sculpt_stroke();
            cancel_stroke_path();
            sculpt_tool = SculptTool::brush;
            say(std::string("Sculpt brush: ") +
                kSculptBrushNames[static_cast<std::size_t>(mode)]);
        });
        row.active =
            sculpt_tool == SculptTool::brush && sculpt_brush.mode == mode;
        row.icon = kIconVoxelBrush[index];
        row.icon_tint = {1.F, 1.F, 1.F};
        row.icon_size = kToolIcon;
        row.shortcut = key;
        row.hint = hint;
        tools.push_back(std::move(row));
    };
    heading("Block Out", 1);
    tool("Stamp", SculptTool::stamp, 0,
         "Start here: spheres, boxes and capsules for the big masses. Drag "
         "sizes and turns; Ctrl subtracts.");
    tool("Tube", SculptTool::tube, 1,
         "Limbs, ribs, horns, tendons: draw the curve and get an even tube.");
    brush(Mode::add, "Raise a soft round bump: rough volume fast. Ctrl "
                     "carves.");
    brush(Mode::subtract, "Carve volume away.");
    heading("Build", 2);
    brush(Mode::clay_strips,
          "Main building brush: flat-topped strokes in thin layers. Keep "
          "strength low and smooth between passes.");
    brush(Mode::clay_add, "Soft round clay for muscle and fat masses.");
    brush(Mode::inflate, "Swell a form from inside, along its normals.");
    brush(Mode::smooth,
          "Even out lumps between building passes. Hold Shift with any "
          "brush.");
    heading("Planes", 3);
    brush(Mode::flatten, "Level the surface to a plane.");
    brush(Mode::scrape, "Cut high spots down to a plane; Ctrl fills.");
    brush(Mode::fill, "Fill hollows up to a plane; Ctrl scrapes.");
    heading("Detail", 4);
    brush(Mode::crease, "Grooves and folds: wrinkles, lids, muscle splits.");
    brush(Mode::pinch, "Sharpen an edge or ridge by pulling clay into it.");
    brush(Mode::height_stamp,
          "Press the brush alpha in as real height: scales, pores, panels.");
    // Grab is not a stage: proportions get fixed whenever they look off.
    heading("Adjust", 0);
    tool("Grab", SculptTool::grab, 2,
         "Move whole masses to fix proportions, at any stage. Use a big "
         "radius; small grabs make lumps and smear detail.");
    heading("Colour", 0);
    tool("Paint", SculptTool::paint, 3,
         "Paint colour and material into the "
         "voxels.");
    if (sculpt_tool == SculptTool::stamp)
        heading("Stamp Options", 0);
}

// Surface sculpting's brushes in the same stages as voxel sculpting, with
// the moving brushes under Adjust and the ones that change the triangles
// rather than the form under Topology.
void Viewport::surface_sculpt_stages(std::vector<WorkspaceControl> &tools) {
    using Mode = dcc::SurfaceBrushMode;
    const auto heading = [&](const char *label, int step) {
        Control h;
        h.label = label;
        h.note = true;
        h.heading = true;
        h.section_step = step;
        h.enabled = false;
        tools.push_back(std::move(h));
    };
    const auto catalog = dcc::viewport_command_catalog(command_palette_mode());
    const auto brush = [&](Mode mode, const char *hint) {
        const auto index = static_cast<int>(mode);
        std::string key;
        for (const auto &c : catalog)
            if (c.id == dcc::ViewportCommandId::brush &&
                c.brush_index == index) {
                key = c.key;
                break;
            }
        auto row =
            button({}, dcc::kSurfaceBrushNames[index], [this, mode, index] {
                set_surface_brush_mode(mode);
                say(std::string("Sculpt brush: ") +
                    dcc::kSurfaceBrushNames[index]);
            });
        row.active = surface_brush.mode == mode;
        row.icon = kIconSurfaceBrush[index];
        row.icon_tint = {1.F, 1.F, 1.F};
        row.icon_size = kToolIcon;
        row.shortcut = key;
        row.hint = hint;
        tools.push_back(std::move(row));
    };
    heading("Block Out", 1);
    brush(Mode::draw, "Raise a soft round bump: rough volume fast. Ctrl "
                      "carves.");
    brush(Mode::clay, "Build clay up in soft rounded layers.");
    brush(Mode::snake_hook,
          "Pull out horns, tentacles and spikes along the stroke.");
    heading("Build", 2);
    brush(Mode::clay_strips,
          "Main building brush: flat-topped strokes in thin layers. Keep "
          "strength low and smooth between passes.");
    brush(Mode::clay_thumb, "Smear and blend clay, like a thumb in real "
                            "clay.");
    brush(Mode::layer_height,
          "Raise an even layer of one height, however often you pass over.");
    brush(Mode::layer, "Raise a flat-topped plateau to one height.");
    brush(Mode::inflate, "Swell a form from inside, along its normals.");
    brush(Mode::smooth,
          "Even out lumps between building passes. Hold Shift with any "
          "brush.");
    heading("Planes", 3);
    brush(Mode::flatten, "Level the surface to a plane.");
    brush(Mode::scrape, "Cut high spots down to a plane; Ctrl fills.");
    brush(Mode::multiplane_scrape,
          "Cut two planes meeting at an edge: bevels and hard ridges.");
    brush(Mode::fill, "Fill hollows up to a plane; Ctrl scrapes.");
    heading("Detail", 4);
    brush(Mode::crease, "Grooves and folds: wrinkles, lids, muscle splits.");
    brush(Mode::draw_sharp, "Thin sharp lines: cuts, seams, scratches.");
    brush(Mode::pinch, "Sharpen an edge or ridge by pulling the surface into "
                       "it.");
    // Moving brushes are not a stage: proportions get fixed whenever they
    // look off.
    heading("Adjust", 0);
    brush(Mode::grab, "Move whole masses to fix proportions. Use a big "
                      "radius.");
    brush(Mode::elastic,
          "Grab with a soft, natural falloff: the far surface follows less.");
    brush(Mode::pose, "Bend a limb or part about a joint.");
    brush(Mode::rotate, "Twist the area under the brush.");
    brush(Mode::nudge, "Push the surface along the stroke.");
    brush(Mode::thumb, "Push the surface along the stroke and flatten it.");
    heading("Topology & Masks", 0);
    brush(Mode::mask, "Protect areas from other brushes. Ctrl clears.");
    brush(Mode::face_set, "Paint face sets to isolate and mask parts.");
    brush(Mode::relax, "Even out the triangles without changing the form.");
    brush(Mode::subdivide, "Add triangles where detail is needed.");
    brush(Mode::collapse, "Remove triangles where there are too many.");
}

void Viewport::workspace_tool_rows(std::vector<WorkspaceControl> &tools) {
    if (sculpt_on) {
        for (const bool to_surface : {false, true}) {
            auto row = button({}, to_surface ? "Surface" : "Voxel",
                              [this, to_surface] {
                                  if (surface_mode != to_surface)
                                      workspace_key(SDLK_d);
                              });
            row.shortcut = "D";
            row.active = surface_mode == to_surface;
            row.hint = to_surface
                           ? "Dynamic topology on the surface; D switches"
                           : "Volume sculpting in voxels; D switches";
            tools.push_back(std::move(row));
        }
    }
    if (sculpt_on) {
        auto coarser = button({}, "Preview coarser voxels",
                              [this] { workspace_key(SDLK_MINUS); });
        coarser.shortcut = "-";
        coarser.hint = "Increase only the preview cell size. Apply Voxel "
                       "Remesh explicitly to change the grid.";
        tools.push_back(std::move(coarser));
        auto finer = button({}, "Preview finer voxels",
                            [this] { workspace_key(SDLK_EQUALS); });
        finer.shortcut = "=";
        finer.hint = "Decrease only the preview cell size; inspect the "
                     "estimated cost before applying the remesh.";
        tools.push_back(std::move(finer));
        auto only =
            button({}, "Isolate Mesh", [this] { toggle_sculpt_isolate(); });
        only.shortcut = "/";
        only.active = sculpt_isolate;
        only.toggle = true;
        only.hint = "Show only the mesh being sculpted, centred. Nothing is "
                    "hidden in the file.";
        tools.push_back(std::move(only));
    }
    if (sculpt_on && surface_mode && surface) {
        const auto &detail = surface->detail();
        static constexpr const char *kDetailNames[]{
            "Detail: Relative", "Detail: Constant", "Detail: Screen",
            "Detail: Off"};
        auto mode = button({}, kDetailNames[static_cast<int>(detail.mode)],
                           [this] { workspace_key(SDLK_q); });
        mode.shortcut = "Q";
        mode.hint = "Dynamic topology: how fine it refines, or off";
        tools.push_back(std::move(mode));
        if (detail.mode != dcc::DetailMode::off) {
            Control size;
            size.label = detail.mode == dcc::DetailMode::screen ? "Pixels"
                         : detail.mode == dcc::DetailMode::constant
                             ? "Edge length"
                             : "x Radius";
            size.hint = "Dyntopo edge length, smaller is finer (Shift+, and "
                        "Shift+.). Click to type; Enter applies.";
            size.typing_only = true;
            const auto [low, high] = surface_radius_limits();
            size.value = detail.mode == dcc::DetailMode::screen ? detail.pixels
                         : detail.mode == dcc::DetailMode::constant
                             ? detail.constant
                             : detail.relative;
            size.minimum = detail.mode == dcc::DetailMode::screen ? 2.F
                           : detail.mode == dcc::DetailMode::constant
                               ? low * 0.25F
                               : 0.01F;
            size.maximum = detail.mode == dcc::DetailMode::screen ? 100.F
                           : detail.mode == dcc::DetailMode::constant
                               ? high * 0.25F
                               : 1.F;
            size.step = (size.maximum - size.minimum) / 400.F;
            size.set = [this](float v) {
                if (!surface)
                    return;
                auto &d = surface->detail();
                (d.mode == dcc::DetailMode::screen     ? d.pixels
                 : d.mode == dcc::DetailMode::constant ? d.constant
                                                       : d.relative) = v;
            };
            tools.push_back(std::move(size));
        }
        static constexpr const char *kRefineNames[]{
            "Refine: Both", "Refine: Subdivide", "Refine: Collapse"};
        auto refine = button({}, kRefineNames[static_cast<int>(detail.refine)],
                             [this] { workspace_key(SDLK_q, KMOD_SHIFT); });
        refine.shortcut = "Shift+Q";
        refine.hint = "What dynamic topology may do to the triangles";
        tools.push_back(std::move(refine));
        workspace_remesh_rows(tools);
    }
    if (sculpt_on) {
        // Both kinds of sculpting list their tools and brushes by stage.
        if (surface_mode)
            surface_sculpt_stages(tools);
        else
            voxel_sculpt_stages(tools);
        if (!surface_mode && sculpt_tool == SculptTool::stamp)
            for (std::size_t s = 0; s < std::size(kStampShapeNames); ++s) {
                auto row = button(
                    {}, std::string("  ") + kStampShapeNames[s], [this, s] {
                        stamp_shape = static_cast<dcc::StampShape>(s);
                        saved_stamp_index = -1;
                    });
                row.shortcut = std::to_string(s + 1);
                row.active = saved_stamp_index < 0 &&
                             static_cast<std::size_t>(stamp_shape) == s;
                row.hint = "Drag sizes and turns it; Ctrl subtracts";
                tools.push_back(std::move(row));
            }
        if (!surface_mode && sculpt_tool == SculptTool::stamp) {
            ensure_saved_stamps();
            auto capture = button({}, "Save sculpt as stamp",
                                  [this] { save_sculpt_stamp(); });
            capture.hint = "Capture this voxel sculpt as reusable geometry; "
                           "stamp it with any material";
            tools.push_back(std::move(capture));
            auto part = button({}, "Import part as stamp...",
                               [this] { import_stamp_dialog(); });
            part.hint = "A mesh from a glTF, OBJ or .blend file (a horn, an "
                        "ear, a kit part) into the stamp library. Dropping "
                        "the file on the view does the same.";
            tools.push_back(std::move(part));
            {
                const bool selected =
                    saved_stamp_index >= 0 &&
                    static_cast<std::size_t>(saved_stamp_index) <
                        saved_stamps.size();
                auto library = button(
                    {},
                    selected ? saved_stamps[static_cast<std::size_t>(
                                                saved_stamp_index)]
                                   .name
                             : "Stamp library",
                    [this] { open_stamp_browser(!stamp_browser_open); });
                library.menu_chevron = true;
                library.active = stamp_browser_open;
                library.hint = "Every saved and imported stamp, by folder and "
                               "search: click one to stamp it. Subfolders of "
                               "the stamps folder are its folders.";
                tools.push_back(std::move(library));
            }
            auto align = button({},
                                stamp_grid ? "  Align: world grid"
                                           : "  Align: surface normal",
                                [this] { stamp_grid = !stamp_grid; });
            align.active = stamp_grid;
            auto live = button({},
                               stamp_live_edit ? "  Adjust, then Enter"
                                               : "  Apply on release",
                               [this] {
                                   if (stamp_live_edit)
                                       finish_live_stamp(true);
                                   stamp_live_edit = !stamp_live_edit;
                               });
            live.active = stamp_live_edit;
            live.hint = stamp_live_edit
                            ? "A stamp stays live with handles until Enter "
                              "applies it or Esc drops it. Click to apply "
                              "each stamp as its drag ends."
                            : "Each stamp is applied as its drag ends. Click "
                              "to keep it live and adjust it first.";
            tools.push_back(std::move(live));
            auto along = button(
                {}, stamp_trail ? "  Along stroke: on" : "  Along stroke: off",
                [this] {
                    finish_live_stamp(true);
                    stamp_trail = !stamp_trail;
                });
            along.active = stamp_trail;
            along.hint =
                "Drag to lay a row of stamps, each on the surface and turned "
                "to follow the drag -- scales, rivets, spines. M switches to "
                "a line or spline path. Size is Scale times the brush.";
            tools.push_back(std::move(along));
            if (stamp_trail) {
                Control spacing;
                spacing.label = "Spacing";
                spacing.hint = "Distance between stamps, as a share of their "
                               "size: 1 touches, less overlaps them. Drag or "
                               "click to type.";
                spacing.value = stamp_trail_spacing;
                spacing.minimum = 0.1F;
                spacing.maximum = 3.F;
                spacing.set = [this](float v) {
                    stamp_trail_spacing =
                        std::clamp(std::isfinite(v) ? v : 1.F, 0.1F, 3.F);
                };
                tools.push_back(std::move(spacing));
            }
            align.hint = stamp_grid
                             ? "World axes; centre and size snap to the grid "
                               "step, turns to 15 degrees. Click for the "
                               "surface normal."
                             : "Stands on the surface normal. Click to keep "
                               "the world's axes and snap to a grid.";
            tools.push_back(std::move(align));
            if (stamp_grid) {
                Control step;
                step.label = "Grid step (m)";
                step.hint = "The snapping increment, in metres; 0 follows "
                            "the zoom. Click to type.";
                step.typing_only = true;
                step.value = snap_step_m;
                step.minimum = 0.F;
                step.maximum = 1000.F;
                step.set = [this](float v) { snap_step_m = v; };
                tools.push_back(std::move(step));
            }
            {
                Control blend;
                blend.label = "Blend";
                blend.hint = "How far the stamp blends into the clay, as a "
                             "share of its size: 0 is a hard crease. Drag "
                             "or click to type.";
                blend.value = stamp_blend;
                blend.minimum = 0.F;
                blend.maximum = 1.F;
                blend.set = [this](float v) { set_stamp_blend(v); };
                tools.push_back(std::move(blend));
            }
            for (const bool rotation : {false, true}) {
                Control c;
                c.label = rotation ? "Rotation" : "Scale";
                c.hint = rotation ? "Stamp rotation in degrees about the "
                                    "surface normal, or the world's up "
                                    "axis on the grid. Click to type."
                                  : "Stamp size multiplier. Click to type; "
                                    "drag in the view to size and rotate.";
                c.typing_only = true;
                c.value = rotation ? stamp_rotation : stamp_scale;
                c.minimum = rotation ? -360.F : 0.01F;
                c.maximum = rotation ? 360.F : 100.F;
                c.set = [this, rotation](float v) {
                    (rotation ? stamp_rotation : stamp_scale) = v;
                };
                tools.push_back(std::move(c));
            }
        }
    }
    // Voxel size and remesh follow the brushes: brushes are what a sculpt
    // reaches for most.
    if (sculpt_on && !surface_mode && sculpt) {
        auto guide = button({}, "Show Voxel Size", [this] {
            workspace_key(SDLK_r,
                          static_cast<SDL_Keymod>(KMOD_CTRL | KMOD_SHIFT));
        });
        guide.shortcut = "Ctrl+Shift+R";
        guide.active = show_voxel_size;
        guide.toggle = true;
        guide.hint =
            "Show the active volume's cell spacing with sample voxels "
            "and a bounded grid. Follows resolution changes.";
        tools.push_back(std::move(guide));
        workspace_remesh_rows(tools);
    }
    if (!sculpt_on) {
        for (const auto &c :
             dcc::viewport_command_catalog(command_palette_mode()))
            if (c.id == Id::brush) {
                auto row =
                    button({}, c.name, [this, c] { run_palette_command(c); });
                row.shortcut = c.key;
                row.active =
                    c.brush_index ==
                    (sculpt_on ? surface_mode
                                     ? static_cast<int>(surface_brush.mode)
                                     : static_cast<int>(sculpt_brush.mode)
                               : static_cast<int>(paint_channel));
                row.icon =
                    sculpt_on ? surface_mode ? kIconSurfaceBrush[c.brush_index]
                                             : kIconVoxelBrush[c.brush_index]
                              : kIconPaintChannel[channel_icon_index(
                                    static_cast<std::size_t>(c.brush_index))];
                row.icon_tint = {1.F, 1.F, 1.F};
                row.icon_size = kToolIcon;
                row.hint = std::string(sculpt_on ? "Use the " : "Paint the ") +
                           c.name;
                tools.push_back(std::move(row));
            }
    }
}

void Viewport::workspace_shelf(std::vector<UiVertex> &ui, int width,
                               int height) {
    if (!workspace_shelf_shown())
        return;
    const float x =
        dock_x(workspace_shelf_width, 0.F, static_cast<float>(width));
    const float h = static_cast<float>(height) - kStatusH - kWorkspacePanelTop;
    ui_round_rect(ui, x, kWorkspacePanelTop, workspace_shelf_width, h, 0.F,
                  kSurface.r, kSurface.g, kSurface.b, 0.5F, 2.F);
    ui_text(ui, x + 12.F, kWorkspacePanelTop + 12.F,
            retopo.on          ? "Retopology"
            : paint.painting() ? "Paint"
                               : "Tools",
            kFg.r, kFg.g, kFg.b, 1.F, 0.9F);
    std::vector<Control> tools;
    if (retopo.on) {
        retopo_shelf(tools);
    } else if (paint.painting()) {
        paint_shelf(tools);
    } else {
        if (edit_mode || mesh_edit) {
            // The seam workflow first, in the order it is used: mark the
            // seams, then unwrap along them. The other unwraps follow.
            auto mark = button({}, "Mark Seams",
                               [this] { set_seam_tool(!uv_path_active); });
            mark.shortcut = "E";
            mark.active = uv_path_active;
            mark.toggle = true;
            mark.hint = "Click vertices on the mesh to mark a seam path "
                        "between them; Ctrl+click erases. Then Unwrap Along "
                        "Seams cuts exactly there.";
            tools.push_back(std::move(mark));
            auto strict = button({}, "Unwrap Along Seams", [this] {
                unwrap_selected(dcc::UvUnwrapMethod::strict_seams);
            });
            strict.shortcut = "U";
            strict.hint =
                "Unwrap cutting only along the seams you marked (and the "
                "mesh's open edges); no automatic cuts. If it refuses, "
                "add seams until every piece can lie flat. Esc cancels; "
                "Ctrl+Z restores the previous UVs.";
            tools.push_back(std::move(strict));
            Control others;
            others.label = "Other unwraps";
            others.note = true;
            others.heading = true;
            others.enabled = false;
            tools.push_back(std::move(others));
            auto project = button({}, "Smart UV Project", [this] {
                unwrap_selected(dcc::UvUnwrapMethod::smart_project);
            });
            project.shortcut = "Alt+U";
            project.hint = "Fast axis projection with automatic cuts. Marked "
                           "seams constrain chart growth; curved charts can "
                           "stretch. Ctrl+Z restores the previous UVs.";
            tools.push_back(std::move(project));
            auto automatic = button({}, "Auto Chart Unwrap", [this] {
                unwrap_selected(dcc::UvUnwrapMethod::automatic_xatlas);
            });
            automatic.shortcut = "Shift+U";
            automatic.hint = "xatlas unfolds automatically generated charts "
                             "and may add cuts. Seam-separated regions are "
                             "respected; isolated slits may be ignored. "
                             "Esc cancels; Ctrl+Z restores the previous UVs.";
            tools.push_back(std::move(automatic));
            auto merged = button({}, "Fewer-Islands Unwrap",
                                 [this] { ask_unwrap_seeds(); });
            merged.hint = "Merges automatic charts into far fewer islands "
                          "at a little stretch -- the export's unwrap. Asks "
                          "whether the shape is smooth or bumpy. Esc "
                          "cancels; Ctrl+Z restores the previous UVs.";
            tools.push_back(std::move(merged));
            auto clear =
                button({}, "Clear UVs", [this] { clear_selected_uvs(); });
            clear.hint =
                "Remove this mesh's UV layout and seam marks. Texture mapping "
                "resets; geometry stays. Ctrl+Z undoes.";
            tools.push_back(std::move(clear));
            Control header;
            header.label = "UV display";
            header.note = true;
            header.heading = true;
            header.enabled = false;
            tools.push_back(std::move(header));
            for (const auto &[mode, label] :
                 {std::pair{dcc::UvVisualization::islands, "Islands"},
                  std::pair{dcc::UvVisualization::density, "Texel Density"},
                  std::pair{dcc::UvVisualization::islands_density,
                            "Islands + Density"},
                  std::pair{dcc::UvVisualization::stretch, "Stretch"}}) {
                auto view = button(
                    {}, label, [this, mode] { set_uv_visualization(mode); });
                view.active = uv_visualization == mode;
                view.hint =
                    mode == dcc::UvVisualization::islands
                        ? "Distinct island hues in the atlas and model. Black "
                          "edges/dots; selected elements are cyan."
                    : mode == dcc::UvVisualization::density
                        ? "A checker through the UVs: even squares are even "
                          "texel density. Blue is below the target, red "
                          "above (4x saturates). Target 0 uses the mesh "
                          "average."
                    : mode == dcc::UvVisualization::islands_density
                        ? "The texel checker over each island's hue: colour "
                          "says which island, square size says density."
                        : "Island hue identifies the chart; darker means more "
                          "directional UV stretch. Magenta marks invalid UVs.";
                tools.push_back(std::move(view));
            }
            if (uv_visualization == dcc::UvVisualization::density) {
                Control density_target_control;
                density_target_control.label = "Target tex/u";
                density_target_control.value = uv_density_target;
                density_target_control.minimum = 0.F;
                density_target_control.maximum = 1e9F;
                density_target_control.step = 1.F;
                density_target_control.typing_only = true;
                density_target_control.hint =
                    "Texels per source unit, accounting for object "
                    "scale. 0 = automatic mesh average; enter a "
                    "fixed target for absolute density.";
                density_target_control.set = [this](float value) {
                    uv_density_target = value;
                };
                tools.push_back(std::move(density_target_control));
            }
            if (uv_checker_view()) {
                Control squares;
                squares.label = "Checker /UV";
                squares.value = uv_checker_squares;
                squares.minimum = 1.F;
                squares.maximum = 512.F;
                squares.step = 1.F;
                squares.hint = "Checker squares per UV unit: at 32 each "
                               "square spans 32 texels of a 1024 texture.";
                squares.set = [this](float value) {
                    uv_checker_squares =
                        std::clamp(std::round(value), 1.F, 512.F);
                };
                tools.push_back(std::move(squares));
            }
        }
    }
    const int capacity = std::max(1, static_cast<int>((h - 70.F) / 32.F));
    workspace_tool_scroll =
        std::clamp(workspace_tool_scroll, 0,
                   std::max(0, static_cast<int>(tools.size()) - capacity));
    for (int i = 0; i < capacity &&
                    i + workspace_tool_scroll < static_cast<int>(tools.size());
         ++i) {
        auto row = tools[static_cast<std::size_t>(i + workspace_tool_scroll)];
        row.box = {x + 6.F,
                   kWorkspacePanelTop + 44.F + static_cast<float>(i) * 32.F,
                   workspace_shelf_width - 12.F, 30.F};
        // A shelf row is its name alone; the shortcut is in its hint, so a
        // narrow shelf never clips the name to make room for keys.
        if (!row.shortcut.empty()) {
            if (row.hint.find(row.shortcut) == std::string::npos)
                row.hint += (row.hint.empty() ? "" : " ") + std::string("(") +
                            row.shortcut + ")";
            row.shortcut.clear();
        }
        if (row.note && row.heading)
            ui_section_title(ui, row.box[0] + 4.F, row.box[1] + 8.F,
                             row.box[2] - 8.F, row.label, row.section_step);
        else if (row.note)
            ui_text(ui, row.box[0] + 6.F, row.box[1] + 8.F,
                    clip_text(row.label, row.box[2] - 12.F, 0.72F),
                    row.icon_tint.r, row.icon_tint.g, row.icon_tint.b, 1.F,
                    0.72F);
        else if (row.set)
            workspace_number(ui, std::move(row));
        else
            workspace_button(ui, std::move(row));
    }
    ui_text(ui, x + 12.F, kWorkspacePanelTop + h - 24.F,
            static_cast<int>(tools.size()) > capacity ? "Scroll for more tools"
                                                      : "Hover for help",
            kMuted.r, kMuted.g, kMuted.b, 1.F, 0.7F);
}

bool Viewport::data_tab_available() {
    if (cursor < 0 || cursor >= object_count() ||
        object_deleted[static_cast<std::size_t>(cursor)] != 0)
        return false;
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    if (type == dcc::PreviewObjectType::light ||
        type == dcc::PreviewObjectType::camera)
        return dcc::preview_component_index(scene.objects, cursor, type) >= 0;
    // A primitive keeps its parameters until something else is added.
    return cursor == adjust_object;
}

namespace {
// The number a fixture row shows, "45.0 deg", "f/2.8" or "1.2 m" alike: the
// rows are typed in the units they are shown in.
std::optional<float> shown_number(const char *text) {
    for (const char *p = text; *p != '\0'; ++p)
        if ((*p >= '0' && *p <= '9') || *p == '-' || *p == '.') {
            char *end = nullptr;
            const float value = std::strtof(p, &end);
            if (end != p && std::isfinite(value))
                return value;
        }
    return std::nullopt;
}
std::string sentence_case(const char *name) {
    return sentence_case_name(name);
}
} // namespace

void Viewport::workspace_data(std::vector<UiVertex> &ui, float x, float y,
                              float bottom) {
    if (!data_tab_available())
        return;
    const auto index = static_cast<std::size_t>(cursor);
    ui_text(ui, x + 12.F, y, clip_text(scene.objects[index].name, 282.F, 0.9F),
            kFg.r, kFg.g, kFg.b, 1.F, 0.9F);
    float row_y = y + 34.F;
    constexpr float kRow = 31.F;
    const auto type = scene.objects[index].type;
    if (type == dcc::PreviewObjectType::light ||
        type == dcc::PreviewObjectType::camera) {
        // The rows the floating panel had, through its own setters: what is
        // typed there and what is dragged here go through one path.
        // Esc dismissed the floating panel; this tab is where the settings
        // live now, so it shows them regardless.
        fixture_dismissed = -2;
        const int rows = fixture_row_count();
        for (int row = 0; row < rows && row_y + 29.F <= bottom - 44.F;
             ++row, row_y += kRow) {
            const char *name = "";
            char value[64]{};
            fixture_row_text(row, name, value, sizeof value);
            const auto id = fixture_field_id(row);
            const bool choice = id == FixtureField::light_type ||
                                id == FixtureField::area_shape ||
                                id == FixtureField::projection ||
                                id == FixtureField::depth_of_field ||
                                id == FixtureField::focus_object;
            const auto number = shown_number(value);
            if (choice || !number) {
                auto c = button({x + 8.F, row_y, 294.F, 29.F},
                                std::string(name) + ": " + value, [this, row] {
                                    fixture_dismissed = -2;
                                    fixture_field = row;
                                    nudge_fixture(true, false);
                                });
                c.menu_chevron = true;
                c.hint = std::string(name) + ": click for the next choice";
                workspace_button(ui, std::move(c));
                continue;
            }
            Control c;
            c.box = {x + 8.F, row_y, 294.F, 29.F};
            c.label = name;
            c.hint = std::string(name) + " (" + value +
                     "): drag to adjust; click to type";
            c.value = *number;
            c.minimum = -100000.F;
            c.maximum = 100000.F;
            const bool angle = std::strstr(value, "deg") != nullptr;
            c.degrees = angle;
            c.step = angle                           ? 0.5F
                     : id == FixtureField::intensity ? 1.F
                     : id == FixtureField::hue       ? 1.F
                                                     : 0.01F;
            const auto commit = [this, row](float to) {
                fixture_dismissed = -2;
                fixture_field = row;
                char text[32];
                std::snprintf(text, sizeof text, "%.6g",
                              static_cast<double>(to));
                fixture_entry = text;
                commit_fixture_text();
                fixture_entry.clear();
            };
            c.set = commit;
            c.finish = [commit, before = *number](bool accept) {
                if (!accept)
                    commit(before);
            };
            workspace_number(ui, std::move(c));
        }
    } else {
        // The primitive just added: its own parameters, rebuilt live.
        if (row_y + 18.F <= bottom)
            ui_text(ui, x + 12.F, row_y,
                    std::string(dcc::primitive_name(adjust_kind)) +
                        " parameters",
                    kMuted.r, kMuted.g, kMuted.b, 1.F, 0.8F);
        row_y += 26.F;
        for (const auto &field : dcc::primitive_fields(adjust_kind)) {
            if (row_y + 29.F > bottom - 44.F)
                break;
            Control c;
            c.box = {x + 8.F, row_y, 294.F, 29.F};
            c.label = sentence_case(field.name);
            c.hint = c.label + ": drag to adjust; click to type";
            const float now =
                field.real != nullptr
                    ? adjust_params.*(field.real)
                    : static_cast<float>(adjust_params.*(field.integer));
            c.value = now;
            c.minimum = field.low;
            c.maximum = field.high;
            c.step =
                field.integer != nullptr ? 1.F : std::max(0.001F, now * 0.01F);
            const auto apply = [this, &field](float to) {
                if (field.real != nullptr)
                    adjust_params.*(field.real) = to;
                else
                    adjust_params.*(field.integer) =
                        static_cast<std::uint32_t>(
                            std::lround(std::clamp(to, 0.F, 100000.F)));
                dcc::clamp_primitive_params(adjust_kind, adjust_params);
                if (!write_primitive_geometry(adjust_object, adjust_kind,
                                              adjust_params, true))
                    say("Could not rebuild the mesh with that value");
            };
            c.set = apply;
            c.finish = [apply, now](bool accept) {
                if (!accept)
                    apply(now);
            };
            c.enabled = !sculpt_on && !paint.painting();
            workspace_number(ui, std::move(c));
            row_y += kRow;
        }
    }
    if (row_y + 18.F <= bottom - 44.F)
        ui_text(ui, x + 12.F, row_y + 6.F, "Drag a value, or click to type",
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.72F);
}

void Viewport::workspace_object(std::vector<UiVertex> &ui, float x, float y,
                                float bottom) {
    if (cursor < 0 || cursor >= object_count())
        return;
    const auto index = static_cast<std::size_t>(cursor);
    std::vector<Control> remesh;
    workspace_remesh_rows(remesh);
    // Scrolls when the window is too short for it all: what crosses an edge
    // is left out, as the other tabs' lists do.
    constexpr float kScrollStep = 12.F, kRemeshRow = 33.F, kTransformH = 722.F;
    const float limit_top = y;
    const float height =
        kTransformH + 8.F + static_cast<float>(remesh.size()) * kRemeshRow;
    const int most = static_cast<int>(
        std::ceil(std::max(0.F, height - (bottom - y - 8.F)) / kScrollStep));
    workspace_property_scroll = std::clamp(workspace_property_scroll, 0, most);
    y -= static_cast<float>(workspace_property_scroll) * kScrollStep;
    const auto shown = [&](float top, float h) {
        return top >= limit_top && top + h <= bottom;
    };
    if (shown(y, 20.F))
        ui_text(ui, x + 12.F, y,
                clip_text(scene.objects[index].name, 282.F, 0.9F), kFg.r,
                kFg.g, kFg.b, 1.F, 0.9F);
    if (shown(y + 30.F, 30.F)) {
        workspace_button(
            ui, command(*this, {x + 8.F, y + 30.F, 140.F, 30.F}, Id::rename));
        auto adjust =
            button({x + 156.F, y + 30.F, 146.F, 30.F}, "Object settings",
                   [this] { workspace_key(SDLK_F9); });
        adjust.hint = "Edit the selected light or camera, or adjust the last "
                      "primitive (F9).";
        adjust.enabled = !sculpt_on && !paint.painting();
        workspace_button(ui, std::move(adjust));
    }
    if (index < object_xform.size()) {
        const auto before = object_xform[index];
        const char *groups[]{"Location", "Rotation", "Scale"};
        // Shown in Blender's Z-up frame: location and scale map straight
        // across, rotation is converted.
        const auto shown_scale = shown_from_stored(before.scale);
        const dcc::Vec3 shown_values[]{
            shown_from_stored(before.translation),
            shown_rotation(index),
            {shown_scale.x, -shown_scale.y, shown_scale.z}};
        for (int g = 0; g < 3; ++g) {
            const auto transform_value = shown_values[g];
            const float values[]{transform_value.x, transform_value.y,
                                 transform_value.z};
            if (shown(y + 80.F + float(g) * 126.F, 18.F))
                ui_text(ui, x + 12.F, y + 80.F + float(g) * 126.F, groups[g],
                        kMuted.r, kMuted.g, kMuted.b, 1.F, 0.8F);
            for (int axis = 0; axis < 3; ++axis) {
                const float row_y =
                    y + 104.F + float(g) * 126.F + float(axis) * 31.F;
                if (!shown(row_y, 29.F))
                    continue;
                Control c;
                c.box = {x + 8.F, row_y, 294.F, 29.F};
                c.label = std::string(groups[g]) + " " + "XYZ"[axis];
                c.hint = c.label +
                         ": drag to adjust; click to type. Rotation is in "
                         "degrees.";
                c.value = values[axis] * (g == 1 ? 57.2957795F : 1.F);
                c.enabled = !sculpt_on && !paint.painting();
                if (!c.enabled)
                    c.hint =
                        "Return to Object mode to edit the object transform.";
                c.minimum = -100000.F;
                c.maximum = 100000.F;
                c.step = g == 1 ? 0.5F : 0.01F;
                c.degrees = g == 1;
                c.set = [this, index, g, axis](float value) {
                    auto &t = object_xform[index];
                    const auto put = [axis](dcc::Vec3 v, float to) {
                        float *components[]{&v.x, &v.y, &v.z};
                        *components[axis] = to;
                        return v;
                    };
                    if (g == 0) {
                        t.translation = stored_from_shown(
                            put(shown_from_stored(t.translation), value));
                    } else if (g == 1) {
                        set_shown_rotation(index, put(shown_rotation(index),
                                                      value * 0.0174532925F));
                    } else {
                        // Scale has no sign to carry: shown Y is stored Z.
                        float *components[]{&t.scale.x, &t.scale.y,
                                            &t.scale.z};
                        *components[stored_axis(axis)] = value;
                    }
                    models_dirty = true;
                };
                c.finish = [this, index, before](bool accept) {
                    const auto id = bridge.id_at(index);
                    if (!accept || !id ||
                        (object_xform[index] != before &&
                         !bridge.commit({{dcc::SetObjectTransform{
                             id, object_xform[index]}}}))) {
                        object_xform[index] = before;
                        models_dirty = true;
                    } else if (object_xform[index] != before) {
                        note_scene_edit();
                        sync_from_scene();
                    }
                };
                workspace_number(ui, std::move(c));
            }
        }
    }
    if (shown(y + 455.F, 20.F))
        ui_text(ui, x + 12.F, y + 455.F, "Ray Visibility", kMuted.r, kMuted.g,
                kMuted.b, 1.F, 0.8F);
    const char *ray_names[]{"Camera", "Diffuse", "Glossy", "Transmission",
                            "Shadow"};
    for (int ray = 0; ray < 5; ++ray) {
        const auto bit = 1U << static_cast<unsigned>(ray);
        const float ry = y + 480.F + static_cast<float>(ray) * 32.F;
        if (!shown(ry, 30.F))
            continue;
        const bool on = (scene.objects[index].ray_visibility & bit) != 0;
        auto row =
            button({x + 8.F, ry, 294.F, 29.F},
                   std::string(ray_names[ray]) + ": " + (on ? "On" : "Off"),
                   [this, index, bit] {
                       auto before = outliner_places();
                       scene.objects[index].ray_visibility ^= bit;
                       outliner_commit(std::move(before));
                       outliner_tree_changed();
                   });
        row.hint =
            "Path-traced ray visibility; restrictions also affect children.";
        workspace_button(ui, std::move(row));
    }
    if (const float cy = y + 480.F + 5.F * 32.F; shown(cy, 30.F)) {
        const bool on = scene.objects[index].shadow_catcher;
        auto row =
            button({x + 8.F, cy, 294.F, 29.F},
                   std::string("Shadow Catcher: ") + (on ? "On" : "Off"),
                   [this, index] {
                       auto before = outliner_places();
                       scene.objects[index].shadow_catcher =
                           !scene.objects[index].shadow_catcher;
                       outliner_commit(std::move(before));
                       outliner_tree_changed();
                   });
        row.hint = "Path traced: the camera sees through it, keeping only the "
                   "shadows other objects cast on it";
        workspace_button(ui, std::move(row));
    }
    if (const float cy = y + 480.F + 6.F * 32.F;
        shown(cy, 30.F) &&
        scene.objects[index].type == dcc::PreviewObjectType::mesh) {
        const bool flat = scene.objects[index].flat_shading;
        auto row =
            button({x + 8.F, cy, 294.F, 29.F},
                   std::string("Shading: ") + (flat ? "Flat" : "Smooth"),
                   [this, flat] { set_flat_shading(!flat); });
        row.hint = "Flat lights each face by its own normal, showing the "
                   "facets; Smooth blends across them. Applies to every "
                   "selected mesh";
        workspace_button(ui, std::move(row));
    }
    float row_y = y + kTransformH + 8.F;
    for (auto &row : remesh) {
        if (shown(row_y, 30.F)) {
            row.box = {x + 8.F, row_y, 294.F, 30.F};
            if (row.note)
                ui_text(ui, x + 16.F, row_y + 7.F,
                        clip_text(row.label, 278.F, 0.72F), row.icon_tint.r,
                        row.icon_tint.g, row.icon_tint.b, 1.F, 0.72F);
            else if (row.set)
                workspace_number(ui, std::move(row));
            else
                workspace_button(ui, std::move(row));
        }
        row_y += kRemeshRow;
    }
}

// The Tool tab while sculpting or painting: the tools, then the brushes
// two to a row, then every setting, scrolling as one list.
// The rows Paint shares between the Tool tab and the Layers tab: the
// channel list's title with All / None, one channel (what it paints, and
// the switch that arms it), the warning with none armed, the recent
// colours, and the painted object's emission strength. 29 px tall at y.
// NOLINTNEXTLINE(readability-function-size)
void Viewport::draw_paint_row(std::vector<UiVertex> &ui, PaintRow kind,
                              std::size_t channel, float x, float y) {
    if (kind == PaintRow::channels_title) {
        ui_section_title(ui, x + 12.F, y + 7.F, 180.F, "Paint channels");
        const struct {
            const char *label, *hint;
            bool on;
        } sets[]{{"All", "Arm every channel: one stroke paints all", true},
                 {"None", "Disarm every channel", false}};
        for (int k = 0; k < 2; ++k) {
            auto b =
                button({x + 8.F + 294.F - float(2 - k) * 62.F, y, 58.F, 29.F},
                       sets[k].label, [this, on = sets[k].on] {
                           channel_armed.fill(on);
                           say(on ? "Every channel armed"
                                  : "No channel armed: strokes "
                                    "paint nothing");
                       });
            b.hint = sets[k].hint;
            b.pill = true;
            workspace_button(ui, std::move(b));
        }
        return;
    }
    if (kind == PaintRow::recent) {
        // The last colours painted with, newest first: one click puts
        // one back on the brush.
        const auto &list = recent_colors[paint_channel == kChEmissive ? 1 : 0];
        constexpr float kCell = 34.F;
        for (std::size_t r = 0; r < list.size() && r < kRecentColors; ++r) {
            const auto rgb = dcc::hsv_to_rgb(list[r]);
            const float cx = x + 8.F + float(r) * kCell;
            char hex[16];
            std::snprintf(hex, sizeof hex, "#%02X%02X%02X",
                          static_cast<int>(std::lround(rgb.r * 255.F)),
                          static_cast<int>(std::lround(rgb.g * 255.F)),
                          static_cast<int>(std::lround(rgb.b * 255.F)));
            Control c;
            c.box = {cx + 6.F, y + 1.F, kCell - 4.F, 27.F};
            c.label = "Recent " + std::to_string(r + 1);
            c.hint = std::string(hex) + ": click to paint with it";
            c.press = [this, hsv = list[r], hex = std::string(hex)] {
                channel_hsv[paint_channel] = hsv;
                say(std::string(kChannelNames[paint_channel]) + " " + hex);
            };
            if (contains(c.box, workspace_pointer))
                hover_shape(ui, c.box, kHighlight);
            // The first swatch starts on the labels' left edge.
            ui_soft_round_rect(ui, cx + 10.F, y + 5.5F, 22.F, 18.F, 5.F,
                               {rgb.r, rgb.g, rgb.b}, 1.F);
            workspace_controls.push_back(std::move(c));
        }
        return;
    }
    if (kind == PaintRow::emission_strength) {
        const int draw = material_slot_draw();
        if (draw < 0)
            return;
        const auto d = static_cast<std::size_t>(draw);
        const auto &pd = scene.draws[d];
        const float strength =
            pd.material >= 0 && static_cast<std::size_t>(pd.material) <
                                    scene.materials.size()
                ? scene.materials[static_cast<std::size_t>(pd.material)]
                      .bsdf.emission_strength
                : dcc::material_from_draw(pd, {}).bsdf.emission_strength;
        Control c;
        c.box = {x + 8.F, y, 294.F, 29.F};
        c.label = "Material strength";
        c.value = strength;
        c.minimum = 0.F;
        c.maximum = 1000.F;
        c.step = 0.05F;
        c.hint = "The material's Emission Strength: painted emissive "
                 "colour is multiplied by it wherever no layer paints "
                 "Emission strength (also in the Material tab)";
        c.set = [this, d](float v) {
            edit_material(d, [v](dcc::PreviewMaterial &m) {
                m.bsdf.emission_strength = v;
            });
        };
        workspace_number(ui, std::move(c));
        return;
    }
    if (kind == PaintRow::unarmed) {
        Control warn;
        warn.box = {x + 8.F, y, 294.F, 29.F};
        warn.label = "Nothing armed: strokes paint nothing";
        warn.note = true;
        warn.enabled = false;
        warn.hint = "Arm a channel with its switch, or All";
        ui_text(ui, x + 18.F, y + 7.F, warn.label, kCaution.r, kCaution.g,
                kCaution.b, 1.F, 0.8F);
        workspace_controls.push_back(std::move(warn));
        return;
    }
    if (kind == PaintRow::channel) {
        const auto c = channel;
        const bool armed = channel_armed[c];
        constexpr float kSwitchCell = 50.F;
        // A subchannel sits indented under its group's first channel.
        const float indent = c >= kCoreChannelCount ? 16.F : 0.F;
        auto pick =
            button({x + 8.F + indent, y, 294.F - kSwitchCell - indent, 29.F},
                   kChannelNames[c], [this, c] {
                       paint_channel = c;
                       say(std::string("Editing ") + kChannelNames[c]);
                   });
        pick.active = paint_channel == c;
        pick.icon = kIconPaintChannel[channel_icon_index(c)];
        pick.icon_tint = armed ? Rgb{1.F, 1.F, 1.F} : Rgb{0.45F, 0.45F, 0.45F};
        pick.icon_size = 20.F;
        pick.hint = std::string("Edit ") + kChannelNames[c] +
                    "'s colour or value below" +
                    (c < kCoreChannelCount ? " (" + channel_key_name(c) + ")"
                                           : std::string());
        const float right = x + 8.F + 294.F - kSwitchCell;
        // What the channel paints, at the row's right end.
        if (!channel_is_color(c)) {
            char value[24];
            // Normal paints a tilt along U: 0.5 is flat.
            const float tilt = channel_scalar[c] * 2.F - 1.F;
            if (c == kChNormal && std::abs(tilt) < 0.01F)
                std::snprintf(value, sizeof value, "flat");
            else if (c == kChNormal)
                std::snprintf(value, sizeof value, "tilt %+.2f",
                              static_cast<double>(tilt));
            else if (c == kChEmissionStrength)
                std::snprintf(value, sizeof value, "%.1f",
                              static_cast<double>(channel_scalar[c] *
                                                  kEmissionStrengthRange));
            else if (c == kChSubsurfaceScale)
                std::snprintf(value, sizeof value, "%.3f",
                              static_cast<double>(channel_scalar[c] *
                                                  kSubsurfaceScaleRange));
            else
                std::snprintf(value, sizeof value, "%.2f",
                              static_cast<double>(channel_scalar[c]));
            pick.shortcut = value;
        }
        workspace_button(ui, std::move(pick));
        // After the row, so its highlight never covers the colour.
        if (channel_is_color(c)) {
            const auto rgb = dcc::hsv_to_rgb(channel_hsv[c]);
            ui_soft_round_rect(ui, right - 26.F, y + 7.5F, 16.F, 14.F, 4.F,
                               {rgb.r, rgb.g, rgb.b}, armed ? 1.F : 0.4F);
        }
        auto arm =
            button({right, y, kSwitchCell, 29.F},
                   std::string("Arm ") + kChannelNames[c], [this, c] {
                       channel_armed[c] = !channel_armed[c];
                       say(std::string(kChannelNames[c]) +
                           (channel_armed[c] ? " armed" : " not painted"));
                   });
        arm.toggle = true;
        arm.switch_only = true;
        arm.active = armed;
        arm.hint = std::string(armed ? "Stop painting " : "Paint ") +
                   kChannelNames[c] + " with each stroke (Shift+" +
                   channel_key_name(c) + ")";
        workspace_button(ui, std::move(arm));
        return;
    }
}

// The alpha's or the stencil's picture, as the brush reads it (the image
// channel already applied), over the rows left for it. The one in use is
// framed in the accent; an empty slot says what a click does.
void Viewport::draw_brush_thumb(std::vector<UiVertex> &ui, Control item) {
    const int rows = std::max(item.thumb_rows, 1);
    item.box[3] = item.box[3] * float(rows) + float(rows - 1) * 2.F;
    const auto &b = item.box;
    const bool hover = contains(b, workspace_pointer);
    const auto slot = static_cast<std::size_t>(item.brush_thumb == 2 ? 1 : 0);
    const auto &from = brush_thumb_from[slot];
    ui_round_rect(ui, b[0] + 2.F, b[1] + 2.F, b[2] - 4.F, b[3] - 4.F, 6.F,
                  kCanvas.r, kCanvas.g, kCanvas.b, 0.9F);
    constexpr float kLabelH = 18.F;
    const float ix = b[0] + 6.F, iy = b[1] + 6.F;
    const float iw = b[2] - 12.F, ih = b[3] - 12.F - kLabelH;
    if (from.data != nullptr && brush_thumb_tex[slot] != 0 && iw > 0.F &&
        ih > 0.F) {
        const float aspect =
            float(from.width) / float(std::max(from.height, 1U));
        float w = iw, h = iw / aspect;
        if (h > ih) {
            h = ih;
            w = ih * aspect;
        }
        const float x0 = ix + (iw - w) * 0.5F, y0 = iy + (ih - h) * 0.5F;
        const float mode = item.brush_thumb == 2 ? 12.F : 11.F;
        const float g = brush_thumb_gain(slot);
        // Image rows run bottom up on screen, as the brush lays them.
        const UiVertex q[6] = {
            {x0, y0, 0, 1, g, g, g, 1, mode},
            {x0 + w, y0, 1, 1, g, g, g, 1, mode},
            {x0 + w, y0 + h, 1, 0, g, g, g, 1, mode},
            {x0, y0, 0, 1, g, g, g, 1, mode},
            {x0 + w, y0 + h, 1, 0, g, g, g, 1, mode},
            {x0, y0 + h, 0, 0, g, g, g, 1, mode},
        };
        ui.insert(ui.end(), q, q + 6);
    } else {
        ui_text(ui, ix + 4.F, iy + ih * 0.5F - 8.F,
                clip_text("Click to load", iw - 8.F, 0.72F), kMuted.r,
                kMuted.g, kMuted.b, 1.F, 0.72F);
    }
    ui_text(ui, ix + 2.F, b[1] + b[3] - kLabelH - 2.F,
            clip_text(item.display.empty() ? item.label : item.display,
                      iw - 4.F, 0.72F),
            item.active ? kFg.r : kFgSecondary.r,
            item.active ? kFg.g : kFgSecondary.g,
            item.active ? kFg.b : kFgSecondary.b, 1.F, 0.72F);
    if (item.active || hover) {
        const float a = item.active ? 0.9F : 0.4F;
        const auto c = item.active ? kAccent : kFg;
        const float x1 = b[0] + 2.F, y1 = b[1] + 2.F, x2 = b[0] + b[2] - 2.F,
                    y2 = b[1] + b[3] - 2.F;
        ui_line(ui, x1, y1, x2, y1, 1.5F, c.r, c.g, c.b, a);
        ui_line(ui, x2, y1, x2, y2, 1.5F, c.r, c.g, c.b, a);
        ui_line(ui, x2, y2, x1, y2, 1.5F, c.r, c.g, c.b, a);
        ui_line(ui, x1, y2, x1, y1, 1.5F, c.r, c.g, c.b, a);
    }
    workspace_controls.push_back(std::move(item));
}

std::vector<Viewport::PanelRow> Viewport::brush_image_rows() {
    std::vector<PanelRow> rows;
    const auto prop = [&rows](std::string name, std::string label) {
        rows.push_back({{}, std::move(name), std::move(label)});
    };
    const bool voxel_painting =
        sculpt_on && !surface_mode && sculpt_tool == SculptTool::paint;
    const bool painting = paint.painting();
    const auto &path =
        paint_profile_stencil ? paint_stencil_path : paint_alpha_path;
    // Folded, the header still says what a stroke is shaped by, so a loaded
    // image is never hidden.
    static constexpr const char *kUsages[]{"Coverage", "Normal relief",
                                           "Height", "Normal and height",
                                           "Normal map"};
    std::string what = "none";
    if (!path.empty()) {
        what = std::filesystem::path(path).filename().string();
        if (painting || voxel_painting)
            what += std::string(", ") +
                    kUsages[static_cast<std::size_t>(paint_image_usage)];
    }
    // Sculpting, the section is named for what it does there: an alpha
    // stamps detail into the surface. Its library and loader stay in sight
    // while it is folded, so finding it needs no shortcut.
    const bool sculpting = sculpt_on && sculpt_tool == SculptTool::brush;
    auto head =
        button({}, (sculpting ? "Alpha: " : "Brush image: ") + what, [this] {
            workspace_brush_image_open = !workspace_brush_image_open;
        });
    head.fold = workspace_brush_image_open ? 2 : 1;
    head.hint = sculpting
                    ? "Stamp detail with a grayscale image: the brush adds "
                      "(Ctrl carves) the image's shape. Open for rotation, "
                      "scale and the stencil."
                    : "Image alpha, normal relief and height profiles; fixed "
                      "view stencil or moving brush footprint";
    rows.push_back({{std::move(head)}, {}, {}});
    if (!workspace_brush_image_open) {
        if (sculpting) {
            auto library = button({}, "Alpha library...", [this] {
                open_alpha_browser(!alpha_browser_open, false);
            });
            library.active = alpha_browser_open;
            library.hint = "Pick an alpha to stamp detail with: every image "
                           "in your alpha folders as a thumbnail";
            auto load = button({}, "Load Alpha...",
                               [this] { load_sculpt_alpha_file(); });
            load.hint = "Load a grayscale image to stamp detail with";
            rows.push_back({{std::move(library), std::move(load)}, {}, {}});
        }
        return rows;
    }
    // What each image looks like to the brush, side by side: a click picks
    // it (an empty one loads), so the projection is chosen by its picture.
    {
        constexpr int kThumbRows = 4;
        const auto thumb = [&](bool stencil_slot) {
            const auto &file =
                stencil_slot ? paint_stencil_path : paint_alpha_path;
            const bool loaded = stencil_slot ? !sculpt_stencil.empty()
                                             : !sculpt_brush.alpha.empty();
            auto c = button(
                {}, stencil_slot ? "Stencil image" : "Alpha image",
                [this, stencil_slot, loaded] {
                    if (!loaded) {
                        if (stencil_slot)
                            load_sculpt_stencil_file();
                        else
                            load_sculpt_alpha_file();
                        return;
                    }
                    paint_profile_stencil = stencil_slot;
                    bind_sculpt_stencil();
                    say(stencil_slot ? "Brush image: the view stencil"
                                     : "Brush image: the alpha, on each dab");
                });
            c.brush_thumb = stencil_slot ? 2 : 1;
            c.thumb_rows = kThumbRows;
            c.active = loaded && paint_profile_stencil == stencil_slot;
            c.display =
                (stencil_slot ? "Stencil: " : "Alpha: ") +
                (file.empty()
                     ? std::string(loaded ? "loaded" : "none")
                     : std::filesystem::path(file).filename().string());
            c.hint = stencil_slot
                         ? "Fixed in the view, drawn on the surface it "
                           "paints. Click to use it; empty, to load one."
                         : "Laid on every dab. Click to use it; empty, to "
                           "load one.";
            return c;
        };
        rows.push_back({{thumb(false), thumb(true)}, {}, {}});
        for (int i = 1; i < kThumbRows; ++i)
            rows.push_back({{}, {}, {}});
    }
    auto library = button({}, "Alpha library...", [this] {
        open_alpha_browser(!alpha_browser_open, paint_profile_stencil);
    });
    library.menu_chevron = true;
    library.active = alpha_browser_open;
    library.hint = "Every alpha and stencil in your folders as a thumbnail, "
                   "PSDs too: click one to load it";
    rows.push_back({{std::move(library)}, {}, {}});
    auto alpha =
        button({}, "Load Alpha...", [this] { load_sculpt_alpha_file(); });
    auto stencil =
        button({}, "Load Stencil...", [this] { load_sculpt_stencil_file(); });
    rows.push_back({{std::move(alpha), std::move(stencil)}, {}, {}});
    prop("paint.image_projection", "Projection");
    prop("paint.image_channel", "Read image as");
    // Dark alphas (ZBrush packs often peak near a third grey) stretched so
    // their brightest value is white, for the brush itself.
    prop("paint.image_normalize", "Normalize levels");
    if (voxel_painting) {
        // Coverage masks the armed channels; the height usages also stamp
        // the image as custom surface relief.
        prop("paint.image_enabled", "Use image");
        prop("paint.image_usage", "Image usage");
        if (paint_image_usage == dcc::BrushImageUsage::normal_map) {
            auto note = button(
                {}, "Normal maps need UVs: used as coverage here", [] {});
            note.note = true;
            note.icon_tint = kFgSecondary;
            rows.push_back({{std::move(note)}, {}, {}});
        } else if (paint_image_usage != dcc::BrushImageUsage::coverage) {
            prop("paint.profile_strength", "Relief strength");
            prop("paint.profile_invert", "Invert relief");
            prop("paint.image_coverage", "Mask material channels");
        }
        prop("voxel_paint.relief_erase", "Erase relief");
    }
    if (painting) {
        prop("paint.image_enabled", "Use image");
        prop("paint.image_usage", "Image usage");
        if (paint_image_usage != dcc::BrushImageUsage::coverage) {
            prop("paint.profile_strength", "Relief strength");
            prop("paint.profile_invert", "Invert relief");
        }
        prop("paint.image_opacity", "Image opacity");
        prop("paint.image_coverage", "Mask material channels");
    }
    prop("paint.image_scale_x",
         paint_profile_stencil ? "View width" : "Brush scale X");
    if (painting)
        prop("paint.image_scale_y",
             paint_profile_stencil ? "View height" : "Brush scale Y");
    prop("paint.image_rotation", "Image rotation");
    // How strongly the stencil shows on the surface; the view only.
    if (paint_profile_stencil)
        prop("paint.image_preview_opacity", "Stencil on surface");
    if (paint_profile_stencil) {
        prop("paint.image_position_x", "View position X");
        prop("paint.image_position_y", "View position Y");
    }
    auto clear = button({}, "Clear brush image", [this] {
        if (paint_profile_stencil) {
            paint_stencil_image = {};
            paint_stencil_path.clear();
            sculpt_stencil = {};
            paint_stencil_from = nullptr;
        } else {
            paint_alpha_image = {};
            paint_alpha_path.clear();
            sculpt_brush.alpha = {};
            surface_brush.alpha = {};
            paint_alpha_from = nullptr;
        }
        bind_sculpt_stencil();
    });
    rows.push_back({{std::move(clear)}, {}, {}});
    return rows;
}

std::vector<Viewport::PanelRow> Viewport::paint_brush_rows() {
    std::vector<PanelRow> rows;
    const auto prop = [&rows](std::string name, std::string label) {
        rows.push_back({{}, std::move(name), std::move(label)});
    };
    // The preset beside its Save: what pressure drives and how much each
    // dab varies follow under Brush dynamics.
    prop("paint.brush_preset", "Brush preset");
    auto save_brush =
        button({}, "Save brush preset", [this] { save_brush_preset(); });
    save_brush.hint = "Keep this brush's hardness, opacity, spacing, "
                      "scatter and dynamics under a new name";
    rows.push_back({{std::move(save_brush)}, {}, {}});
    std::string on;
    if (paint_dynamics.pressure_size)
        on = "pressure: size";
    if (paint_dynamics.pressure_opacity)
        on += on.empty() ? "pressure: opacity" : ", opacity";
    auto dynamics = button({}, "Brush dynamics", [this] {
        workspace_dynamics_open = !workspace_dynamics_open;
    });
    dynamics.fold = workspace_dynamics_open ? 2 : 1;
    dynamics.shortcut = on.empty() ? "off" : on;
    dynamics.hint = "Pen pressure, scatter and per-dab variation of "
                    "size, opacity, angle and colour";
    rows.push_back({{std::move(dynamics)}, {}, {}});
    if (!workspace_dynamics_open)
        return rows;
    prop("paint.pressure_opacity", "Pressure: opacity");
    prop("paint.pressure_size", "Pressure: size");
    if (paint_dynamics.pressure_size)
        prop("paint.min_size", "Smallest size");
    prop("paint.pressure_gamma", "Pressure curve");
    prop("paint.scatter", "Scatter");
    prop("paint.cluster", "Dabs per step");
    prop("paint.size_jitter", "Size jitter");
    prop("paint.opacity_jitter", "Opacity jitter");
    prop("paint.angle_jitter", "Angle jitter");
    prop("paint.random_turn", "Random rotation");
    prop("paint.hue_jitter", "Hue jitter");
    prop("paint.saturation_jitter", "Saturation jitter");
    prop("paint.value_jitter", "Value jitter");
    return rows;
}

void Viewport::workspace_tool_tab(std::vector<UiVertex> &ui, float x,
                                  float bottom) {
    struct Row {
        std::vector<Control> cells;
        std::string property, label;
        // Paint: a channel's row (its index), the channels' title with All
        // and None, or the warning that nothing is armed.
        int channel = -1;
        enum class Kind : std::uint8_t {
            plain,
            channels_title,
            unarmed,
            recent,
            emission_strength,
            title // a section title: `label`
        };
        Kind kind = Kind::plain;
    };
    std::vector<Row> rows;
    const bool tube =
        sculpt_on && !surface_mode && sculpt_tool == SculptTool::tube;
    std::vector<Control> tools;
    // Painting lists its channels below, each with its arm switch, in place
    // of the channel buttons.
    if (!paint.painting())
        workspace_tool_rows(tools);
    // Voxel Paint takes the image as coverage of its armed channels; Paint
    // shows the same section in its own tab.
    const bool voxel_painting =
        sculpt_on && !surface_mode && sculpt_tool == SculptTool::paint;
    if ((sculpt_on && sculpt_tool == SculptTool::brush) || voxel_painting)
        for (auto &r : brush_image_rows())
            rows.push_back({std::move(r.cells), std::move(r.property),
                            std::move(r.label)});
    for (std::size_t i = 0; i < tools.size();) {
        const bool brush = tools[i].icon.w > 0;
        Row row;
        row.cells.push_back(std::move(tools[i++]));
        // Short choices side by side: brushes, and Voxel beside Surface.
        const auto kind = [](const Control &c) {
            return c.label.ends_with(" tool") ? 1 : c.icon.w > 0 ? 2 : 0;
        };
        const bool pair = brush || row.cells[0].label == "Voxel" ||
                          row.cells[0].label == "Coarser voxels";
        if (pair && i < tools.size() && kind(tools[i]) == kind(row.cells[0]))
            row.cells.push_back(std::move(tools[i++]));
        rows.push_back(std::move(row));
    }
    if (tube) {
        auto tube_note =
            button({}, "Tube: stabilized path + shape preview", [] {});
        tube_note.note = true;
        tube_note.icon_tint = kFgSecondary;
        rows.push_back({{std::move(tube_note)}, {}, {}});
        auto sizing =
            button({},
                   tube_pressure_taper ? "Thickness: pen pressure, to a point"
                                       : "Thickness: constant radius",
                   [this] { tube_pressure_taper = !tube_pressure_taper; });
        sizing.hint = "Lighter pressure thins the tube; lifting the pen "
                      "draws it out to a spike. Off keeps one radius.";
        rows.push_back({{std::move(sizing)}, {}, {}});
        rows.push_back({{}, "sculpt.tube_smoothing", "Smoothing (seconds)"});
    }
    if (sculpt_on && !surface_mode) {
        // Paint defaults to the surface; disabling Surface only soaks it into
        // the clay. Other tools lay material with added clay while
        // "Sculpt with this material" is on.
        const bool painting = sculpt_tool == SculptTool::paint;
        if (painting) {
            rows.push_back({{}, "voxel_paint.surface_only", "Surface only"});
            if (!voxel_paint_surface)
                rows.push_back(
                    {{}, "voxel_paint.depth", "Depth (brush radii)"});
        }
        rows.push_back({{}, {}, "Material", -1, Row::Kind::title});
        if (!painting)
            rows.push_back(
                {{}, "voxel_paint.clay", "Sculpt with this material"});
        if (painting || voxel_paint_clay || sculpt_tool == SculptTool::stamp) {
            // The texture brush's channels, each with its arm switch: a
            // voxel stroke writes the armed ones. Normal and height are the
            // shape's own, so they are not listed.
            if (paint_channel == kChNormal || paint_channel == kChHeight)
                paint_channel = kChBase;
            for (auto &control : brush_material_controls())
                rows.push_back({{std::move(control)}, {}, {}});
            rows.push_back({{}, {}, {}, -1, Row::Kind::channels_title});
            for (const auto c : kChannelOrder)
                if (c != kChNormal && c != kChHeight &&
                    paint_channel_listed(c))
                    rows.push_back(
                        {{}, {}, {}, static_cast<int>(c), Row::Kind::plain});
            if (voxel_paint_mask() == 0)
                rows.push_back({{}, {}, {}, -1, Row::Kind::unarmed});
            // The channel being edited: its colour or its value.
            rows.push_back({{},
                            channel_is_color(paint_channel) ? "paint.color"
                                                            : "paint.value",
                            sentence_case(kChannelNames[paint_channel])});
        }
        if (painting) {
            // A procedural material, painted triplanar: its colours in the
            // voxels and its height as relief.
            rows.push_back({{}, "voxel_paint.pattern", "Pattern"});
            if (voxel_pattern > 0) {
                rows.push_back(
                    {{}, "voxel_paint.pattern_size", "Pattern size"});
                // Height is the pattern's relief: on, its bumps as well as
                // its colours; off, its colours, roughness and metallic only.
                rows.push_back(
                    {{}, "voxel_paint.pattern_height", "Pattern height"});
                if (voxel_pattern_height)
                    rows.push_back(
                        {{}, "voxel_paint.pattern_relief", "Pattern relief"});
            }
        }
        if (painting || voxel_paint_clay) {
            // Surface detail finer than a voxel, laid like the channels.
            rows.push_back({{}, "voxel_paint.detail", "Surface detail"});
            if (voxel_detail >= 2) {
                rows.push_back(
                    {{}, "voxel_paint.detail_depth", "Detail depth"});
                rows.push_back({{}, "voxel_paint.detail_size", "Detail size"});
            }
        }
        if (painting) {
            rows.push_back(
                {{}, "voxel_paint.clay", "Sculpt with this material"});
        }
    }
    const auto prefix = sculpt_on
                            ? surface_mode ? "surface_brush." : "voxel_brush."
                            : "paint.";
    // Symmetry and Auto-Mask each fold under a title that says what is on;
    // every other setting follows them.
    const std::string brush = prefix;
    const auto &props = frame_props(*this);
    const auto section = [&](const char *name, std::string summary, bool &open,
                             const auto &member) {
        std::vector<Row> members;
        for (const auto &p : props)
            if (p.name.starts_with(brush)) {
                auto label = member(p.name.substr(brush.size()));
                if (!label.empty())
                    members.push_back({{}, p.name, std::move(label)});
            }
        if (members.empty())
            return;
        // Opening brings the section up, not its options below the fold.
        auto head = button({}, name, [this, &open, at = int(rows.size())] {
            open = !open;
            if (open)
                workspace_property_scroll = at;
        });
        head.fold = open ? 2 : 1;
        head.shortcut = std::move(summary);
        head.hint = std::string(open ? "Fold " : "Unfold ") + name;
        rows.push_back({{std::move(head)}, {}, {}});
        if (open)
            std::ranges::move(members, std::back_inserter(rows));
    };
    const auto symmetry_label = [](const std::string &key) -> std::string {
        if (key == "symmetry_x")
            return "Mirror X";
        // Stored Y is the shown, Z-up, Z.
        if (key == "symmetry_y")
            return "Mirror Z";
        if (key == "symmetry_z")
            return "Mirror Y";
        if (key == "radial_count")
            return "Radial Copies";
        if (key == "radial_axis")
            return "Radial Axis";
        return {};
    };
    const auto auto_mask_row = [](const std::string &key) -> std::string {
        if (key == "auto_mask_topology")
            return "Topology";
        if (key == "auto_mask_cavity")
            return "Cavity";
        if (key == "auto_mask_cavity_invert")
            return "Invert Cavity";
        if (key == "auto_mask_boundary")
            return "Mesh Boundary";
        if (key == "auto_mask_front_faces")
            return "Front Faces Only";
        if (key == "auto_mask_occlusion")
            return "Visible Only";
        if (key == "auto_mask_face_set")
            return "Face Set";
        return {};
    };
    if (sculpt_on && !tube) {
        const bool on_surface = surface_mode && surface;
        auto mirrored = shown_mirrors(
            on_surface ? surface_brush.symmetry_x : sculpt_brush.symmetry_x,
            on_surface ? surface_brush.symmetry_y : sculpt_brush.symmetry_y,
            on_surface ? surface_brush.symmetry_z : sculpt_brush.symmetry_z);
        if (on_surface && surface_brush.radial_count > 1)
            mirrored += (mirrored.empty() ? "" : " ") + radial_label();
        section("Symmetry", mirrored.empty() ? "off" : mirrored,
                workspace_symmetry_open, symmetry_label);
        if (workspace_symmetry_open) {
            auto plane = button({}, "Show Mirror Plane", [this] {
                show_symmetry_plane = !show_symmetry_plane;
            });
            plane.active = show_symmetry_plane;
            plane.toggle = true;
            plane.hint = "Draw each mirror plane through the object's origin, "
                         "where mirrored strokes are reflected";
            rows.push_back({{std::move(plane)}, {}, {}});
        }
        section("Auto-Mask", auto_mask_label(), workspace_auto_mask_open,
                auto_mask_row);
    }
    for (const auto &p : props)
        if (p.name.starts_with(brush)) {
            const auto key = p.name.substr(brush.size());
            if (key.starts_with("image_") || key.starts_with("profile_") ||
                key == "alpha_file" || key == "stencil_file")
                continue; // the shared Brush image section owns these controls

            if (tube && key != "radius" && key != "pressure_gamma" &&
                key != "pressure_size")
                continue;
            if (!symmetry_label(key).empty() || !auto_mask_row(key).empty())
                continue;
            rows.push_back({{}, p.name, {}});
        }
    const float top = kWorkspacePanelTop + 40.F;
    // The pitch Layers and Bake use: one rhythm across the tabs.
    constexpr float kRowStep = 31.F;
    const int capacity =
        std::max(1, static_cast<int>((bottom - top - 40.F) / kRowStep));
    workspace_property_scroll =
        std::clamp(workspace_property_scroll, 0,
                   std::max(0, static_cast<int>(rows.size()) - capacity));
    for (int i = 0; i < capacity && i + workspace_property_scroll <
                                        static_cast<int>(rows.size());
         ++i) {
        auto &row =
            rows[static_cast<std::size_t>(i + workspace_property_scroll)];
        const float y = top + float(i) * kRowStep;
        if (row.kind == Row::Kind::title) {
            ui_section_title(ui, x + 12.F, y + 7.F, 280.F, row.label);
            continue;
        }
        if (row.kind == Row::Kind::channels_title ||
            row.kind == Row::Kind::recent ||
            row.kind == Row::Kind::emission_strength ||
            row.kind == Row::Kind::unarmed || row.channel >= 0) {
            draw_paint_row(
                ui,
                row.channel >= 0 ? PaintRow::channel
                : row.kind == Row::Kind::channels_title
                    ? PaintRow::channels_title
                : row.kind == Row::Kind::recent ? PaintRow::recent
                : row.kind == Row::Kind::emission_strength
                    ? PaintRow::emission_strength
                    : PaintRow::unarmed,
                row.channel >= 0 ? static_cast<std::size_t>(row.channel) : 0,
                x, y);
            continue;
        }
        if (!row.property.empty()) {
            workspace_property(ui, row.property, {x + 8.F, y, 294.F, 29.F},
                               row.label);
            continue;
        }
        const float w = row.cells.size() > 1 ? 146.F : 294.F;
        for (std::size_t c = 0; c < row.cells.size(); ++c) {
            auto cell = std::move(row.cells[c]);
            cell.box = {x + 8.F + float(c) * 148.F, y, w, 29.F};
            if (row.cells.size() > 1)
                cell.shortcut.clear();
            if (cell.note && cell.heading)
                ui_section_title(ui, x + 12.F, y + 8.F, 286.F, cell.label,
                                 cell.section_step);
            else if (cell.note)
                ui_text(ui, x + 16.F, y + 9.F,
                        clip_text(cell.label, 278.F, 0.72F), cell.icon_tint.r,
                        cell.icon_tint.g, cell.icon_tint.b, 1.F, 0.72F);
            else if (cell.set)
                workspace_number(ui, std::move(cell));
            else
                workspace_button(ui, std::move(cell));
        }
    }
    auto c = command(*this, {x + 8.F, bottom - 38.F, 294.F, 30.F}, Id::help);
    c.label = "All tools and shortcuts";
    workspace_button(ui, std::move(c));
}

void Viewport::workspace_inspector(std::vector<UiVertex> &ui, int width,
                                   int height) {
    const float available =
        float(width) - (outliner_open ? outliner_width : 0.F);
    properties_on_screen = workspace_properties && available >= 600.F;
    if (!properties_on_screen)
        return;
    // A newly selected light, camera or just-added primitive opens on its
    // settings, as the floating panels used to appear for it; leaving one
    // for anything else leaves the Data tab.
    const bool has_data = data_tab_available();
    const bool has_bake = bake_tab_available();
    const bool has_layers = paint.painting();
    // Paint's brush lives in its Paint tab, with the layers; it lists no
    // Tool tab, and anything opening Tool opens Paint.
    if (has_layers && workspace_tab == 1)
        workspace_tab = 7;
    if (cursor != properties_tab_object) {
        properties_tab_object = cursor;
        if (has_data)
            workspace_tab = 5;
        else if (workspace_tab == 5 || (workspace_tab == 6 && !has_bake) ||
                 (workspace_tab == 7 && !has_layers))
            workspace_tab = 0;
    } else if ((workspace_tab == 5 && !has_data) ||
               (workspace_tab == 6 && !has_bake) ||
               (workspace_tab == 7 && !has_layers)) {
        workspace_tab = 0;
    }
    // Simple lists Tool and Material (and Data, Bake, Paint when they
    // apply); a tab it hides falls back to the brush.
    if (simple_ui &&
        (workspace_tab == 0 || workspace_tab == 3 || workspace_tab == 4))
        workspace_tab = has_layers ? 7 : 1;
    const float pane_x = far_x(350.F, 0.F, float(width));
    const float x = pane_x + 40.F;
    const float bottom = float(height) - kStatusH;
    ui_glass_quad(ui, pane_x, 0.F, 350.F, bottom, 0.F, kSurface.r, kSurface.g,
                  kSurface.b, 0.5F,
                  right_handed ? kGlassRightEdge : kGlassLeftEdge);
    const char *tabs[]{"Object", "Tool", "Material", "World", "Render"};
    const IconRect icons[]{kIcon_PROPERTIES_OBJECT, kIcon_PROPERTIES_TOOL,
                           kIcon_PROPERTIES_MATERIAL, kIcon_PROPERTIES_WORLD,
                           kIcon_PROPERTIES_RENDER};
    ui_rect(ui, pane_x + 39.F, kWorkspacePanelTop, 1.F,
            bottom - kWorkspacePanelTop, kBorder.r, kBorder.g, kBorder.b,
            0.35F);
    // Each tab its own colour, as Blender's Properties editor has them.
    static constexpr Rgb kTabInks[]{{0.79F, 0.64F, 0.50F},
                                    {0.56F, 0.66F, 0.77F},
                                    {0.77F, 0.58F, 0.62F},
                                    {0.56F, 0.71F, 0.61F},
                                    {0.77F, 0.71F, 0.54F},
                                    // Data, Bake, Layers: the same family.
                                    {0.52F, 0.74F, 0.72F},
                                    {0.62F, 0.62F, 0.80F},
                                    {0.74F, 0.62F, 0.78F}};
    // The Data tab, below the others, for what the selection holds.
    const auto data_type =
        cursor >= 0 && cursor < object_count()
            ? scene.objects[static_cast<std::size_t>(cursor)].type
            : dcc::PreviewObjectType::mesh;
    const char *data_name =
        data_type == dcc::PreviewObjectType::light    ? "Light"
        : data_type == dcc::PreviewObjectType::camera ? "Camera"
                                                      : "Mesh";
    const IconRect data_icon = data_type == dcc::PreviewObjectType::light
                                   ? kIcon_PROPERTIES_DATA_LIGHT
                               : data_type == dcc::PreviewObjectType::camera
                                   ? kIcon_PROPERTIES_DATA_CAMERA
                                   : kIcon_PROPERTIES_DATA_MESH;
    // Tab 5 is Data, tab 6 Bake; each is listed only when it applies, so
    // Bake takes the row under Data or, without one, under Render.
    std::vector<int> listed{0, 2, 3, 4};
    if (simple_ui)
        listed = {2};
    if (!has_layers)
        listed.insert(listed.begin() + (simple_ui ? 0 : 1), 1);
    if (has_data)
        listed.push_back(5);
    if (has_bake)
        listed.push_back(6);
    if (has_layers)
        listed.push_back(7);
    for (std::size_t row = 0; row < listed.size(); ++row) {
        const int i = listed[row];
        const char *name = i < 5    ? tabs[i]
                           : i == 5 ? data_name
                           : i == 6 ? "Bake"
                                    : "Paint";
        auto c =
            button({pane_x + 2.F, kWorkspacePanelTop + 6.F + float(row) * 38.F,
                    36.F, 36.F},
                   name, [this, i] {
                       workspace_tab = i;
                       workspace_property_scroll = 0;
                   });
        c.active = i == workspace_tab;
        c.icon = i < 5    ? icons[i]
                 : i == 5 ? data_icon
                 : i == 6 ? kIcon_PROPERTIES_BAKE
                          : kIcon_PROPERTIES_LAYERS;
        c.icon_tint = kTabInks[i];
        c.icon_size = 22.F;
        c.icon_only = true;
        c.flat = true;
        c.hint = std::string(name) + " properties";
        workspace_button(ui, std::move(c));
    }
    ui_text(ui, x + 12.F, kWorkspacePanelTop + 12.F,
            workspace_tab == 5   ? data_name
            : workspace_tab == 6 ? "Bake"
            : workspace_tab == 7 ? "Paint"
                                 : tabs[workspace_tab],
            kFg.r, kFg.g, kFg.b, 1.F, 0.9F);
    if (workspace_tab == 6) {
        workspace_bake(ui, x, kWorkspacePanelTop + 44.F, bottom);
        return;
    }
    if (workspace_tab == 7) {
        workspace_layers(ui, x, kWorkspacePanelTop + 44.F, bottom);
        return;
    }
    if (workspace_tab == 5) {
        workspace_data(ui, x, kWorkspacePanelTop + 44.F, bottom);
        return;
    }
    if (workspace_tab == 0) {
        workspace_object(ui, x, kWorkspacePanelTop + 44.F, bottom);
        return;
    }
    if (workspace_tab == 2) {
        workspace_material(ui, x, kWorkspacePanelTop + 44.F);
        return;
    }
    if (workspace_tab == 4) {
        std::vector<std::function<void(float)>> rows;
        std::vector<bool> headings;
        for (const auto &group : dcc::render_menu_groups()) {
            headings.push_back(true);
            rows.push_back([&ui, x, name = std::string(group.name)](float y) {
                ui_section_title(ui, x + 12.F, y + 6.F, 280.F, name);
            });
            for (const int setting : group.settings) {
                headings.push_back(false);
                rows.push_back([this, &ui, x, setting](float y) {
                    auto c =
                        button({x + 8.F, y, 230.F, 29.F},
                               render_setting_label(setting), [this, setting] {
                                   adjust_render_setting(setting, 1);
                               });
                    // The row may have to clip its value; the hint has it
                    // whole.
                    c.hint = c.label;
                    workspace_button(ui, std::move(c));
                    for (const int step : {-1, 1}) {
                        auto arrow = button(
                            {x + (step < 0 ? 240.F : 272.F), y, 30.F, 29.F},
                            step < 0 ? "Previous" : "Next",
                            [this, setting, step] {
                                adjust_render_setting(setting, step);
                            });
                        arrow.arrow = step;
                        arrow.hint =
                            step < 0 ? "Previous value" : "Next value";
                        workspace_button(ui, std::move(arrow));
                    }
                });
            }
        }
        sectioned_rows(ui, rows, headings, x, kWorkspacePanelTop + 48.F,
                       bottom - 4.F, 32.F, workspace_property_scroll);
        return;
    }
    if (workspace_tab == 1 && (sculpt_on || paint.painting())) {
        workspace_tool_tab(ui, x, bottom);
        return;
    }
    std::vector<std::string> names;
    const auto prefix = workspace_tab == 3 ? "world."
                        : sculpt_on
                            ? surface_mode ? "surface_brush." : "voxel_brush."
                        : paint.painting() ? "paint."
                                           : "camera.";
    for (const auto &p : frame_props(*this))
        if (p.name.starts_with(prefix))
            names.push_back(p.name);
    const int capacity = std::max(
        1, static_cast<int>((bottom - (kWorkspacePanelTop + 88.F)) / 33.F));
    workspace_property_scroll =
        std::clamp(workspace_property_scroll, 0,
                   std::max(0, static_cast<int>(names.size()) - capacity));
    for (int row = 0; row < capacity && row + workspace_property_scroll <
                                            static_cast<int>(names.size());
         ++row)
        workspace_property(
            ui,
            names[static_cast<std::size_t>(row + workspace_property_scroll)],
            {x + 8.F, kWorkspacePanelTop + 44.F + float(row) * 33.F, 294.F,
             30.F});
    auto c = command(*this, {x + 8.F, bottom - 38.F, 294.F, 30.F},
                     workspace_tab == 3 ? Id::world_editor : Id::help);
    c.label =
        workspace_tab == 3 ? "Edit World Nodes" : "All tools and shortcuts";
    workspace_button(ui, std::move(c));
}

void Viewport::update_view_shift(int width, int height) {
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    if (w <= 0.F || h <= 0.F)
        return;
    // The panels docked on each side: outliners and the tool shelf on the
    // dock side, Properties on the far one (mirrored when right-handed).
    const float dock = (outliner_open ? outliner_width : 0.F) +
                       (second_outliner ? outliner_width : 0.F) +
                       (workspace_shelf_shown() ? workspace_shelf_width : 0.F);
    const float far_side = properties_on_screen ? 350.F : 0.F;
    const float left = right_handed ? far_side : dock;
    const float right = right_handed ? dock : far_side;
    // Centre of the clear area, as an NDC offset from the window's; none
    // when the panels leave too little to centre in.
    std::array<float, 2> goal{(left - right) / w,
                              (kStatusH - kWorkspaceHeaderH) / h};
    if (w - left - right < 160.F)
        goal[0] = 0.F;
    view_shift_goal = goal;
    const auto now = formwright_sdl::ticks();
    if (!view_shift_placed) {
        // The first frame lands there; only later changes ease.
        view_shift = goal;
        view_shift_placed = true;
    } else {
        const float dt =
            std::min(static_cast<float>(now - view_shift_tick) / 1000.F, 0.1F);
        const float k = 1.F - std::exp(-dt * 14.F);
        for (std::size_t i = 0; i < 2; ++i) {
            view_shift[i] += (goal[i] - view_shift[i]) * k;
            if (std::abs(goal[i] - view_shift[i]) < 1e-4F)
                view_shift[i] = goal[i];
        }
    }
    view_shift_tick = now;
}

void Viewport::draw_workspace(std::vector<UiVertex> &ui, int width,
                              int height) {
    workspace_controls.clear();
    // A bake finishes whether or not its tab is on screen; so does an Auto
    // Retopo.
    poll_bake();
    retopo_poll();
    poll_export();
    poll_voxel_smart_material();
    // Sculpt and Paint work from the Tool tab: open it as they begin.
    const auto mode = command_palette_mode();
    if (mode != workspace_last_mode) {
        // Painting opens on its layers, the thing a painter keeps looking
        // at; brush size and opacity stay in the header bar.
        if (sculpt_on || paint.painting()) {
            workspace_tab = paint.painting() ? 7 : 1;
            workspace_property_scroll = 0;
        }
        workspace_last_mode = mode;
    }
    workspace_shelf(ui, width, height);
    workspace_outliners(ui, width, height);
    workspace_inspector(ui, width, height);
    update_view_shift(width, height);
    workspace_header(ui, float(width));
    draw_retopo_hint(ui, width, height);
    draw_job_progress(ui, width, height);
    draw_panel_resize_handles(ui);
    // With the readout off, what the app says still has to be seen.
    if (!workspace_details && formwright_sdl::ticks() < paint_note_until &&
        !paint_note.empty()) {
        const auto shown = clip_text(paint_note, float(width) * 0.6F, 0.85F);
        const float w = text_width(shown, 0.85F) + 28.F;
        const float left = (float(width) - w) * 0.5F;
        const float y = float(height) - kStatusH - 46.F;
        ui_round_rect(ui, left, y, w, 34.F, 6.F, 0.16F, 0.16F, 0.16F, 1.F);
        ui_text(ui, left + 14.F, y + 8.F, shown, kFg.r, kFg.g, kFg.b, 1.F,
                0.85F);
    }
}

int Viewport::material_slot_draw() const {
    if (cursor < 0 || static_cast<std::size_t>(cursor) >= scene.objects.size())
        return -1;
    const auto &object = scene.objects[static_cast<std::size_t>(cursor)];
    if (object.draw_count == 0)
        return -1;
    const auto slot = static_cast<std::uint32_t>(std::clamp(
        workspace_slot, 0, static_cast<int>(object.draw_count) - 1));
    const auto draw = object.first_draw + slot;
    return draw < scene.draws.size() ? static_cast<int>(draw) : -1;
}

void Viewport::material_changed() {
    ++outliner_revision;
    // The renderers read the draws' copies; this republishes them, and the
    // live trace and F12 take the new values from there.
    refresh_fixtures();
}

void Viewport::edit_material(
    std::size_t draw,
    const std::function<void(dcc::PreviewMaterial &)> &change) {
    if (draw >= scene.draws.size())
        return;
    auto &d = scene.draws[draw];
    if (d.material >= 0 &&
        static_cast<std::size_t>(d.material) < scene.materials.size()) {
        change(scene.materials[static_cast<std::size_t>(d.material)]);
        dcc::apply_material(scene, static_cast<std::size_t>(d.material));
    } else {
        auto own = dcc::material_from_draw(d, {});
        change(own);
        scene.materials.push_back(std::move(own));
        const auto index = scene.materials.size() - 1;
        d.material = static_cast<std::int32_t>(index);
        dcc::apply_material(scene, index);
        d.material = -1;
        scene.materials.pop_back();
    }
    material_changed();
    // In the Shading mode the graph is the material: it takes what was
    // typed.
    if (d.material == node_editor.material)
        surface_take_material();
}

namespace {
// As the renderers decode PreviewDraw::base_color, so a value here is the
// same number as on a Principled BSDF's Base Color.
float linear(float coded) {
    coded = std::max(coded, 0.F);
    return coded <= 0.04045F ? coded / 12.92F
                             : std::pow((coded + 0.055F) / 1.055F, 2.4F);
}
float coded(float linear) {
    linear = std::max(linear, 0.F);
    return linear <= 0.0031308F
               ? linear * 12.92F
               : 1.055F * std::pow(linear, 1.F / 2.4F) - 0.055F;
}
} // namespace

// One row per property, each 33 pixels; `rows` gets a drawing function per
// row so the tab can scroll them.
// NOLINTNEXTLINE(readability-function-size)
void Viewport::material_rows(std::vector<std::function<void(float)>> &rows,
                             std::vector<bool> &headings, float x,
                             std::vector<UiVertex> &ui) {
    const int draw = material_slot_draw();
    if (draw < 0)
        return;
    const auto d = static_cast<std::size_t>(draw);
    const auto number =
        [this, &ui,
         d](std::string label, float value, float lo, float hi,
            std::function<void(dcc::PreviewMaterial &, float)> apply,
            std::string hint, Box box, bool driven = false) {
            Control c;
            c.box = box;
            c.label = std::move(label);
            c.hint = std::move(hint) +
                     (driven ? ". Set by a link in the Shader "
                               "Editor; take the link off to "
                               "edit it here."
                             : ". Drag to adjust; click to type.");
            c.enabled = !driven;
            c.value = value;
            c.minimum = lo;
            c.maximum = hi;
            c.step = std::max((hi - lo) / 400.F, 0.001F);
            c.set = [this, d, apply = std::move(apply)](float v) {
                edit_material(d,
                              [&](dcc::PreviewMaterial &m) { apply(m, v); });
            };
            workspace_number(ui, std::move(c));
        };
    const auto scalar =
        [&, x](std::string label, float value, float lo, float hi,
               std::function<void(dcc::PreviewMaterial &, float)> apply,
               std::string hint) {
            rows.push_back([=](float y) {
                number(label, value, lo, hi, apply, hint,
                       {x + 8.F, y, 294.F, 30.F}, surface_driven(label));
            });
        };
    using Channel = float dcc::ColorHsv::*;
    const auto colour =
        [&, x](std::string label, dcc::Vec3 value, bool srgb,
               std::function<dcc::Vec3 &(dcc::PreviewMaterial &)> field,
               std::string hint) {
            rows.push_back([=, &ui, this](float y) {
                // In line with the number rows' labels (box + 10).
                ui_text(ui, x + 18.F, text_top_centred(y + 15.F, 0.76F),
                        clip_text(label, 88.F, 0.76F), kMuted.r, kMuted.g,
                        kMuted.b, 1.F, 0.76F);
                const auto key = "material:" + std::to_string(d) + ":" + label;
                auto &editor = color_editors[key];
                editor.sync({srgb ? linear(value.x) : value.x,
                             srgb ? linear(value.y) : value.y,
                             srgb ? linear(value.z) : value.z});
                const auto hsv = editor.hsv();
                const Channel channels[]{&dcc::ColorHsv::h, &dcc::ColorHsv::s,
                                         &dcc::ColorHsv::v};
                for (int i = 0; i < 3; ++i) {
                    const Channel ch = channels[i];
                    number(
                        std::string(1, "HSV"[i]), hsv.*ch, 0.F,
                        i == 0           ? 360.F
                        : i == 1 || srgb ? 1.F
                                         : 100.F,
                        [this, key, field, ch, srgb](dcc::PreviewMaterial &m,
                                                     float v) {
                            auto &state = color_editors[key];
                            const auto current = field(m);
                            state.sync({srgb ? linear(current.x) : current.x,
                                        srgb ? linear(current.y) : current.y,
                                        srgb ? linear(current.z) : current.z});
                            auto next = state.hsv();
                            next.*ch = v;
                            const auto rgb = state.set(next);
                            field(m) = {srgb ? coded(rgb.r) : rgb.r,
                                        srgb ? coded(rgb.g) : rgb.g,
                                        srgb ? coded(rgb.b) : rgb.b};
                        },
                        hint + " (" + std::string(1, "HSV"[i]) + ")",
                        {x + 108.F + float(i) * 65.F, y, 63.F, 30.F},
                        surface_driven(label));
                }
            });
        };
    const auto heading = [&, x](std::string text) {
        headings.resize(rows.size(), false);
        headings.push_back(true);
        rows.push_back([=, &ui](float y) {
            ui_section_title(ui, x + 12.F, y + 6.F, 280.F, text);
        });
    };
    const auto &v = scene.draws[d];
    const auto &b = v.bsdf;
    heading("Surface");
    colour(
        "Base Color", v.base_color, true,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & { return m.base_color; },
        "Base colour, linear, as Blender shows it");
    scalar(
        "Roughness", v.roughness, 0.F, 1.F,
        [](auto &m, float t) { m.roughness = t; }, "Microfacet roughness");
    scalar(
        "Metallic", v.metallic, 0.F, 1.F,
        [](auto &m, float t) { m.metallic = t; }, "Metal (1) or dielectric");
    scalar(
        "IOR", b.ior, 1.F, 4.F, [](auto &m, float t) { m.bsdf.ior = t; },
        "Index of refraction: the specular reflectance, and glass's bend");
    scalar(
        "Specular Level", b.specular_level, 0.F, 1.F,
        [](auto &m, float t) { m.bsdf.specular_level = t; },
        "Blender's Specular IOR Level: 0.5 is the IOR's reflectance");
    colour(
        "Specular Tint", b.specular_tint, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & {
            return m.bsdf.specular_tint;
        },
        "Colours the dielectric reflection");
    scalar(
        "Transmission", b.transmission, 0.F, 1.F,
        [](auto &m, float t) { m.bsdf.transmission = t; },
        "Glass: light through the surface, bent by the IOR");
    heading("Coat and Sheen");
    scalar(
        "Coat", b.coat, 0.F, 1.F, [](auto &m, float t) { m.bsdf.coat = t; },
        "A clear varnish over everything");
    scalar(
        "Coat Roughness", b.coat_roughness, 0.F, 1.F,
        [](auto &m, float t) { m.bsdf.coat_roughness = t; },
        "The varnish's roughness");
    scalar(
        "Sheen", b.sheen, 0.F, 1.F, [](auto &m, float t) { m.bsdf.sheen = t; },
        "Cloth-like light at grazing angles");
    scalar(
        "Sheen Roughness", b.sheen_roughness, 0.F, 1.F,
        [](auto &m, float t) { m.bsdf.sheen_roughness = t; },
        "How far the sheen spreads");
    colour(
        "Sheen Tint", b.sheen_tint, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & {
            return m.bsdf.sheen_tint;
        },
        "The sheen's colour");
    heading("Subsurface and Emission");
    scalar(
        "Subsurface", v.subsurface, 0.F, 1.F,
        [](auto &m, float t) { m.subsurface = t; },
        "How much diffuse light scatters inside");
    colour(
        "SSS Radius", v.subsurface_radius, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & {
            return m.subsurface_radius;
        },
        "How far light scatters inside, per channel, in scene units");
    colour(
        "Emission", b.emission_color, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & {
            return m.bsdf.emission_color;
        },
        "Emission colour, linear (an emissive map stands for it)");
    scalar(
        "Emission Strength", b.emission_strength, 0.F, 1000.F,
        [](auto &m, float t) { m.bsdf.emission_strength = t; },
        "Emission brightness");
    rows.push_back([this, x, &ui, d](float y) {
        // Blender's order; the button steps through it.
        static constexpr const char *kSampling[]{"None", "Auto", "Front",
                                                 "Back", "Both"};
        const auto mode =
            static_cast<int>(scene.draws[d].bsdf.emission_sampling);
        auto c = button({x + 8.F, y, 294.F, 30.F},
                        std::string("Emission Sampling: ") +
                            kSampling[std::clamp(mode, 0, 4)],
                        [this, d, mode] {
                            edit_material(d, [mode](dcc::PreviewMaterial &m) {
                                m.bsdf.emission_sampling =
                                    static_cast<dcc::EmissionSampling>(
                                        (mode + 1) % 5);
                            });
                        });
        c.hint = "Which faces the path tracers aim light samples at. Auto "
                 "aims at both when the emission is brighter than 0.5; the "
                 "image is the same either way, only its noise changes";
        workspace_button(ui, std::move(c));
    });
    heading("Alpha");
    scalar(
        "Alpha", b.alpha, 0.F, 1.F, [](auto &m, float t) { m.bsdf.alpha = t; },
        "Coverage, times the base colour map's alpha");
    rows.push_back([this, x, &ui, d](float y) {
        static constexpr const char *kModes[]{"Opaque", "Clip", "Blend"};
        const auto mode = static_cast<int>(scene.draws[d].bsdf.alpha_mode);
        auto c = button(
            {x + 8.F, y, 294.F, 30.F},
            std::string("Alpha Mode: ") + kModes[std::clamp(mode, 0, 2)],
            [this, d, mode] {
                edit_material(d, [mode](dcc::PreviewMaterial &m) {
                    m.bsdf.alpha_mode =
                        static_cast<dcc::AlphaMode>((mode + 1) % 3);
                });
            });
        c.hint = "Click for the next: Opaque ignores alpha, Clip cuts at the "
                 "cutoff, Blend lets alpha's share through";
        workspace_button(ui, std::move(c));
    });
    scalar(
        "Alpha Cutoff", b.alpha_cutoff, 0.F, 1.F,
        [](auto &m, float t) { m.bsdf.alpha_cutoff = t; },
        "Clip mode: below this the surface is not there");
    // Blender's Principled Volume on the Volume output (docs/RENDER_OUTPUT.md
    // #volumes); the path tracers render it.
    heading("Volume");
    const auto &vol = v.volume;
    rows.push_back([this, x, &ui, d](float y) {
        const bool surface = scene.draws[d].volume.surface;
        auto c =
            button({x + 8.F, y, 294.F, 30.F},
                   std::string("Surface: ") + (surface ? "On" : "Off"),
                   [this, d, surface] {
                       edit_material(d, [surface](dcc::PreviewMaterial &m) {
                           m.volume.surface = !surface;
                       });
                   });
        c.hint = "Off leaves only the volume: rays pass through the boundary, "
                 "as a material with nothing in Surface";
        workspace_button(ui, std::move(c));
    });
    scalar(
        "Density", vol.density, 0.F, 100.F,
        [](auto &m, float t) { m.volume.density = t; },
        "How much the inside scatters and absorbs per scene unit; 0 is none");
    colour(
        "Volume Color", vol.color, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & { return m.volume.color; },
        "What scatters, linear; the rest is absorbed");
    colour(
        "Absorption Color", vol.absorption_color, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & {
            return m.volume.absorption_color;
        },
        "Tints the light the volume absorbs");
    scalar(
        "Anisotropy", vol.anisotropy, -1.F, 1.F,
        [](auto &m, float t) { m.volume.anisotropy = t; },
        "Forward (positive) or back (negative) scattering");
    colour(
        "Volume Emission", vol.emission_color, false,
        [](dcc::PreviewMaterial &m) -> dcc::Vec3 & {
            return m.volume.emission_color;
        },
        "The volume's own light, linear");
    scalar(
        "Volume Emission Strength", vol.emission_strength, 0.F, 100.F,
        [](auto &m, float t) { m.volume.emission_strength = t; },
        "Light per scene unit of depth");
    heading("Paint");
    for (std::size_t i = 0; i < kCoreChannelCount; ++i)
        rows.push_back([this, x, &ui, i](float y) {
            auto c =
                button({x + 8.F, y, 294.F, 30.F}, kChannelNames[i], [this, i] {
                    run_palette_command({Id::paint, -1, "Paint", "P"});
                    if (paint.painting()) {
                        paint_channel = i;
                        workspace_tab = 1;
                    }
                });
            c.icon = kIconPaintChannel[i];
            c.icon_tint = {1.F, 1.F, 1.F};
            c.icon_size = kToolIcon;
            c.hint = "Enter Paint mode on this channel; existing layers "
                     "are kept.";
            workspace_button(ui, std::move(c));
        });
}

// NOLINTNEXTLINE(readability-function-size)
void Viewport::workspace_material(std::vector<UiVertex> &ui, float x,
                                  float y) {
    if (cursor < 0 || cursor >= object_count())
        return;
    const auto &object = scene.objects[static_cast<std::size_t>(cursor)];
    ui_text(ui, x + 12.F, y, clip_text(object.name, 282.F, 0.9F), kFg.r, kFg.g,
            kFg.b, 1.F, 0.9F);
    if (object.draw_count == 0) {
        ui_text(ui, x + 12.F, y + 36.F, "Select a mesh to edit its material",
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.8F);
        return;
    }
    workspace_slot =
        std::clamp(workspace_slot, 0, static_cast<int>(object.draw_count) - 1);
    const auto d = static_cast<std::size_t>(material_slot_draw());
    const auto material = scene.draws[d].material;
    const bool named = material >= 0 && static_cast<std::size_t>(material) <
                                            scene.materials.size();
    // Slots, as Blender lists them: one per draw of the object.
    float row = y + 30.F;
    const auto slots = std::min<std::uint32_t>(object.draw_count, 4);
    const auto first_slot = static_cast<std::uint32_t>(std::clamp(
        workspace_slot - 3, 0, static_cast<int>(object.draw_count - slots)));
    for (std::uint32_t s = first_slot; s < first_slot + slots; ++s) {
        const auto &slot_draw = scene.draws[object.first_draw + s];
        const auto name =
            slot_draw.material >= 0 &&
                    static_cast<std::size_t>(slot_draw.material) <
                        scene.materials.size()
                ? scene.materials[static_cast<std::size_t>(slot_draw.material)]
                      .name
                : std::string("(own values)");
        auto c = button({x + 8.F, row, 294.F, 28.F},
                        std::to_string(s + 1) + "  " + name,
                        [this, s] { workspace_slot = static_cast<int>(s); });
        c.icon = kIcon_PROPERTIES_MATERIAL;
        c.active = static_cast<int>(s) == workspace_slot;
        c.hint = "Material slot " + std::to_string(s + 1) +
                 (object.draw_count > slots ? "; more slots scroll into view "
                                              "as you pick the last one"
                                            : "");
        workspace_button(ui, std::move(c));
        row += 30.F;
    }
    // Browse, New or Copy, Unlink.
    const auto shown_name =
        renaming && rename_material == material && named ? rename_entry + "_"
        : named ? scene.materials[static_cast<std::size_t>(material)].name
                : std::string("(own values)");
    auto browse =
        button({x + 8.F, row + 4.F, 150.F, 30.F}, shown_name,
               [this, at = std::array<float, 2>{x + 8.F, row + 34.F}] {
                   workspace_menu = 12;
                   workspace_menu_row = 0;
                   workspace_popup = at;
               });
    browse.hint = "Choose a material for this slot";
    browse.popup = true;
    workspace_button(ui, std::move(browse));
    auto fresh = button(
        {x + 162.F, row + 4.F, 66.F, 30.F}, named ? "Copy" : "New", [this, d] {
            const auto m = scene.draws[d].material;
            const auto base =
                m >= 0 ? scene.materials[static_cast<std::size_t>(m)].name
                       : std::string("Material");
            static_cast<void>(dcc::make_draw_material(scene, d, base));
            material_changed();
            say("Material " + scene.materials.back().name);
        });
    fresh.hint = named ? "A copy of this material for this slot alone"
                       : "Make these values a named material";
    workspace_button(ui, std::move(fresh));
    auto unlink =
        button({x + 232.F, row + 4.F, 70.F, 30.F}, "Unlink", [this, d] {
            dcc::assign_material(scene, d, -1);
            material_changed();
        });
    unlink.enabled = named;
    unlink.hint = "Keep the values but stop sharing the material";
    workspace_button(ui, std::move(unlink));
    row += 38.F;
    if (named) {
        const auto users = dcc::material_users(scene, material);
        auto rename =
            button({x + 8.F, row, 100.F, 28.F}, "Rename", [this, material] {
                renaming = true;
                rename_object = -1;
                rename_material = material;
                rename_entry =
                    scene.materials[static_cast<std::size_t>(material)].name;
                formwright_sdl::start_text_input();
            });
        rename.hint = "Type a new name; Enter keeps it, Esc cancels";
        workspace_button(ui, std::move(rename));
        auto single = button(
            {x + 112.F, row, 190.F, 28.F},
            users > 1 ? "Single User (" + std::to_string(users) + " users)"
                      : "1 user",
            [this, d] {
                const auto m = scene.draws[d].material;
                static_cast<void>(dcc::make_draw_material(
                    scene, d,
                    scene.materials[static_cast<std::size_t>(m)].name));
                material_changed();
            });
        single.enabled = users > 1;
        single.hint = "Give this slot its own copy, as Blender's Make Single "
                      "User does";
        workspace_button(ui, std::move(single));
        row += 32.F;
    }
    std::vector<std::function<void(float)>> rows;
    std::vector<bool> headings;
    material_rows(rows, headings, x, ui);
    headings.resize(rows.size(), false);
    sectioned_rows(ui, rows, headings, x, row + 4.F,
                   ui_screen()[1] - kStatusH - 8.F, 33.F,
                   workspace_property_scroll);
}

std::string Viewport::workspace_json() {
    using dcc::rec::Json;
    std::string controls = "[";
    for (const auto &c : workspace_controls) {
        Json row;
        row.str("label", c.label)
            .str("hint", c.hint)
            .str("shortcut", c.shortcut)
            .boolean("enabled", c.enabled)
            .boolean("active", c.active)
            .boolean("popup", c.popup)
            .boolean("current", c.current)
            .boolean("icon_only", c.icon_only)
            .boolean("dropdown", c.dropdown)
            .nums("rect", {c.box[0], c.box[1], c.box[2], c.box[3]})
            .str("kind", c.set ? "number" : "button");
        if (c.set)
            row.num("value", c.value);
        controls += (controls.size() > 1 ? "," : "") + row.text();
    }
    std::string rows = "[";
    const float width = ui_screen()[0], height = ui_screen()[1];
    const int capacity = std::max(
        1, static_cast<int>((height - kWorkspacePanelTop - kStatusH -
                             kHeaderH - kFooterH - memory_card_height()) /
                            kRowH));
    if (outliner_open)
        for (int row = scroll;
             row < static_cast<int>(visible.size()) && row < scroll + capacity;
             ++row) {
            const int index = visible[static_cast<std::size_t>(row)];
            rows += (rows.size() > 1 ? "," : "") +
                    Json()
                        .integer("index", index)
                        .str("name", outliner_row_label(row))
                        .integer("kind",
                                 visible_kind[static_cast<std::size_t>(row)])
                        .integer("holder",
                                 visible_holder[static_cast<std::size_t>(row)])
                        .boolean("selected", selected_objects.contains(index))
                        .boolean("active_collection",
                                 index == active_collection_index())
                        .integer("depth",
                                 visible_depth[static_cast<std::size_t>(row)])
                        .nums("rect", {outliner_x(width),
                                       kWorkspacePanelTop + kHeaderH +
                                           float(row - scroll) * kRowH,
                                       outliner_width, kRowH})
                        .text();
        }
    return Json()
        .boolean("tools", workspace_shelf_shown())
        .num("outliner_width", outliner_width)
        .num("shelf_width", workspace_shelf_width)
        .integer("pane_rebuilds", pane_rebuilds)
        .nums("scene_row",
              {outliner_x(width), kWorkspacePanelTop + kHeaderH - kRowH,
               outliner_width, kRowH})
        .boolean("scene_active", active_collection_index() < 0)
        .boolean("properties", workspace_properties)
        .integer("tab", workspace_tab)
        .integer("menu", workspace_menu)
        .boolean("typing", workspace_typing)
        .raw("outliner_rows", rows + "]")
        .raw("controls", controls + "]")
        .text();
}

} // namespace formwright_viewport
