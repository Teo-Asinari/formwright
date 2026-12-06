// The Layers tab (Properties, tab 7, while painting): the paint stack as a
// list you can click -- top layer first, as painters expect -- with buttons
// to add and remove, an eye per layer, and the selected layer's opacity,
// blend, order, mask and fill below. Every action is the same undoable one
// its shortcut runs; the shortcut is in each hint.
#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace formwright_viewport {
namespace {

using Control = Viewport::WorkspaceControl;
using Box = std::array<float, 4>;

Control button(Box box, std::string label, std::function<void()> action) {
    Control c;
    c.box = box;
    c.label = std::move(label);
    c.press = std::move(action);
    return c;
}

} // namespace

void Viewport::set_layer_visible(std::size_t index, bool shown) {
    if (index >= paint.layers.size())
        return;
    auto &layer = paint.layers[index];
    if (layer.visible == shown)
        return;
    const auto before = layer_procedural_state(layer);
    layer.visible = shown;
    paint.composite_dirty = true;
    paint_unsaved = true;
    // record_layer_edit names the active layer; make it this one.
    const auto active = paint.active_layer;
    paint.active_layer = index;
    record_layer_edit(shown ? "Show layer" : "Hide layer", before);
    paint.active_layer = active;
}

void Viewport::set_layer_opacity(float opacity) {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    const auto before = layer_procedural_state(*layer);
    layer->opacity = std::clamp(opacity, 0.F, 1.F);
    paint.composite_dirty = true;
    paint_unsaved = true;
    // A drag is many values: one undo step.
    record_layer_edit("Layer opacity", before, true);
}

void Viewport::set_layer_channel_on(std::size_t channel, bool on) {
    auto *layer = paint.layer();
    if (layer == nullptr || channel >= kChannelCount ||
        layer->channel_on[channel] == on)
        return;
    const auto before = layer_procedural_state(*layer);
    layer->channel_on[channel] = on;
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit(std::string(on ? "Use " : "Leave out ") +
                          kChannelNames[channel],
                      before);
}

void Viewport::set_layer_influence(std::size_t channel, float influence) {
    auto *layer = paint.layer();
    if (layer == nullptr || channel >= kChannelCount)
        return;
    const auto before = layer_procedural_state(*layer);
    layer->influence[channel] = std::clamp(influence, 0.F, 1.F);
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit(std::string(kChannelNames[channel]) + " influence",
                      before, true);
}

void Viewport::add_layer_channel(std::size_t channel) {
    auto *layer = paint.layer();
    if (layer == nullptr || channel >= kChannelCount || layer->folder ||
        !layer->fill.empty()) {
        say("Channels are added to paint and filter layers");
        return;
    }
    channel_armed[channel] = true;
    if (layer->authored[channel]) {
        say(std::string(kChannelNames[channel]) + " armed");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    layer->authored[channel] = true;
    layer->channel_on[channel] = true;
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit(std::string("Add ") + kChannelNames[channel], before);
    say("Added " + std::string(kChannelNames[channel]) + " to " + layer->name +
        ", armed -- paint it in");
}

// The Layers tab while painting: everything a painter keeps looking at, in
// one place, as Impasto's sidebar has it -- the stack (what each layer
// holds, by letter), the selected layer (opacity, blend, order and its
// channels, with Add for the ones it lacks), what the brush paints (a switch
// per channel), the value being painted, and the brush. It scrolls.
// NOLINTNEXTLINE(readability-function-size)
void Viewport::workspace_layers(std::vector<UiVertex> &ui, float x, float y,
                                float bottom) {
    if (!paint.active())
        return;
    constexpr float kW = 294.F, kRow = 31.F, kH = kRow - 2.F;
    const float half = (kW - 4.F) / 2.F, third = (kW - 8.F) / 3.F;
    const float scrolled =
        static_cast<float>(workspace_property_scroll) * kRow;
    float row = y - scrolled;
    // Only what fits wholly between the tab's top and bottom is drawn.
    const auto fits = [&](float h) {
        return row >= y - 0.5F && row + h <= bottom + 0.5F;
    };
    const auto title = [&](const std::string &text) {
        row += 8.F;
        if (fits(24.F))
            ui_section_title(ui, x + 12.F, row, kW, text);
        row += 26.F;
    };
    const auto pill = [&](Box box, const char *label, const char *hint,
                          std::function<void()> act) {
        if (!fits(kH))
            return;
        auto c = button(box, label, std::move(act));
        c.hint = hint;
        c.pill = true;
        workspace_button(ui, std::move(c));
    };

    // --- the stack ---------------------------------------------------------
    pill({x + 8.F, row, third, kH}, "New Layer",
         "A new paint layer above the selected one (Ctrl+N)",
         [this] { add_blank_layer(); });
    pill({x + 12.F + third, row, third, kH}, "New Fill",
         "A fill layer: a whole material over the mesh, masked to where you "
         "want it (Ctrl+F)",
         [this] { add_fill_layer(); });
    pill({x + 16.F + 2.F * third, row, third, kH}, "Brush Fill",
         "A fill of just the armed channels at the brush's values; the other "
         "channels show the layers below",
         [this] { add_brush_fill_layer(); });
    row += kRow;
    pill({x + 8.F, row, half, kH}, "New Folder",
         "A folder holding the selected layer; its opacity and visibility "
         "pass to what it holds (Ctrl+Alt+N)",
         [this] { add_layer_folder(); });
    pill({x + 12.F + half, row, half, kH}, "Delete",
         "Delete the selected layer (Ctrl+Del; Ctrl+Z restores)",
         [this] { delete_paint_layer(); });
    row += kRow + 4.F;

    const std::size_t count = paint.layers.size();
    const std::size_t shown = std::min<std::size_t>(count, 6);
    // Row r shows layer count - 1 - (scroll + r): the top layer first.
    const std::size_t active_row = count - 1 - paint.active_layer;
    if (active_row < layer_list_scroll)
        layer_list_scroll = active_row;
    if (active_row >= layer_list_scroll + shown)
        layer_list_scroll = active_row + 1 - shown;
    layer_list_scroll = std::min(layer_list_scroll, count - shown);
    for (std::size_t r = 0; r < shown; ++r, row += kRow) {
        if (!fits(kH))
            continue;
        const std::size_t index = count - 1 - (layer_list_scroll + r);
        const auto &layer = paint.layers[index];
        int depth = 0;
        for (std::uint32_t p = layer.parent; p != 0 && depth < 8; ++depth) {
            std::uint32_t next = 0;
            for (const auto &l : paint.layers)
                if (l.id == p)
                    next = l.parent;
            p = next;
        }
        const float indent = 14.F * static_cast<float>(depth);
        auto eye = button({x + 8.F + indent, row, 28.F, kH},
                          layer.visible ? "Hide" : "Show",
                          [this, index, was = layer.visible] {
                              set_layer_visible(index, !was);
                          });
        eye.icon = layer.visible ? kIcon_HIDE_OFF : kIcon_HIDE_ON;
        eye.icon_only = true;
        eye.icon_size = 16.F;
        eye.hint = layer.visible ? "Hide this layer (Ctrl+H on the selected)"
                                 : "Show this layer";
        workspace_button(ui, std::move(eye));
        // What the layer holds, then opacity and blend only when changed.
        std::string right = layer_channel_letters(layer, " ");
        const auto add = [&right](const std::string &part) {
            right += (right.empty() ? "" : "  ") + part;
        };
        if (layer.opacity < 0.995F)
            add(std::to_string(
                    static_cast<int>(std::lround(layer.opacity * 100.F))) +
                "%");
        if (!layer.folder && layer.blend != dcc::LayerBlend::normal)
            add(dcc::layer_blend_name(layer.blend));
        auto name =
            button({x + 38.F + indent, row, kW - 30.F - indent, kH},
                   layer.name + (layer.has_mask()
                                     ? (layer.mask_enabled ? "  (mask)"
                                                           : "  (mask off)")
                                     : ""),
                   [this, index] {
                       paint.active_layer = index;
                       say("Layer " + paint.layers[index].name);
                   });
        name.active = index == paint.active_layer;
        if (layer.folder) {
            name.icon = kIcon_PROPERTIES_FOLDER;
            name.icon_size = 16.F;
        }
        name.shortcut = right;
        name.hint = !layer.fill_name.empty()
                        ? "Fill: " + layer.fill_name + ". Click to select."
                    : layer.filter
                        ? std::string("Filter layer. Click to select.")
                        : std::string("Click to select; strokes "
                                      "paint on the selected layer.");
        std::string holds;
        for (const auto c : kChannelOrder)
            if (layer.authored[c] && !layer.folder)
                holds += (holds.empty() ? " Holds " : ", ") +
                         std::string(kChannelNames[c]);
        name.hint += holds.empty() ? "" : holds + ".";
        workspace_button(ui, std::move(name));
    }
    if (count > shown) {
        if (fits(18.F)) {
            char more[64];
            std::snprintf(more, sizeof more,
                          "%zu of %zu layers -- Ctrl+J/K walks", shown, count);
            ui_text(ui, x + 12.F, row + 2.F, more, kMuted.r, kMuted.g,
                    kMuted.b, 1.F, 0.72F);
        }
        row += 20.F;
    }

    // --- the selected layer ---------------------------------------------
    auto *layer = paint.layer();
    if (layer != nullptr) {
        title(layer->name);
        if (fits(kH)) {
            Control c;
            c.box = {x + 8.F, row, kW, kH};
            c.label = "Opacity %";
            c.value = std::round(layer->opacity * 100.F);
            c.minimum = 0.F;
            c.maximum = 100.F;
            c.step = 1.F;
            c.hint = "Drag or click to type (Ctrl+9 / Ctrl+0 step it).";
            c.set = [this](float value) { set_layer_opacity(value / 100.F); };
            workspace_number(ui, std::move(c));
        }
        row += kRow;
        if (!layer->folder) {
            if (fits(kH)) {
                auto b = button({x + 8.F, row, kW, kH},
                                std::string("Blend: ") +
                                    dcc::layer_blend_name(layer->blend),
                                [this] { cycle_layer_blend(false); });
                b.menu_chevron = true;
                b.hint = "Click for the next blend mode (Ctrl+B; Ctrl+Shift+B "
                         "back).";
                workspace_button(ui, std::move(b));
            }
            row += kRow;
        }
        pill({x + 8.F, row, half, kH}, "Move Up",
             "Raise the layer (Ctrl+Shift+K).",
             [this] { move_paint_layer(true); });
        pill({x + 12.F + half, row, half, kH}, "Move Down",
             "Lower the layer (Ctrl+Shift+J).",
             [this] { move_paint_layer(false); });
        row += kRow;
        if (layer->has_mask()) {
            if (fits(kH)) {
                auto c = button({x + 8.F, row, kW, kH}, "Mask",
                                [this] { toggle_mask_enabled(); });
                c.toggle = true;
                c.active = layer->mask_enabled;
                c.hint = "Turn the layer's mask on or off (Shift+M). M paints "
                         "into the mask; Ctrl+G adds a generator.";
                workspace_button(ui, std::move(c));
            }
            row += kRow;
        }
        if (layer->fill_name == "Brush fill") {
            pill({x + 8.F, row, kW, kH}, "Set from Brush",
                 "Give this fill the armed channels at the brush's values "
                 "now (Ctrl+Z undoes).",
                 [this] { set_brush_fill_from_brush(); });
            row += kRow;
        } else if (!layer->fill_name.empty()) {
            if (fits(kH)) {
                auto c =
                    button({x + 8.F, row, kW, kH}, "Fill: " + layer->fill_name,
                           [this] { cycle_fill_material(false); });
                c.menu_chevron = true;
                c.hint = "Click for the next fill material (Ctrl+Shift+F).";
                workspace_button(ui, std::move(c));
            }
            row += kRow;
            if (fits(kH)) {
                auto p = button({x + 8.F, row, kW, kH},
                                layer->fill_projection ==
                                        dcc::FillProjection::triplanar
                                    ? "Projection: tri-planar"
                                    : "Projection: UV",
                                [this] { toggle_fill_projection(); });
                p.menu_chevron = true;
                p.hint = "UV follows the unwrap; tri-planar ignores seams "
                         "(Ctrl+Alt+U).";
                workspace_button(ui, std::move(p));
            }
            row += kRow;
        }
        // Its channels: on/off and influence each, and Add for the rest.
        if (!layer->folder) {
            title("Channels");
            constexpr float kSwitchCell = 50.F;
            for (const auto c : kChannelOrder) {
                if (!layer->authored[c])
                    continue;
                if (fits(kH)) {
                    Control w;
                    w.box = {x + 8.F, row, kW, kH};
                    w.label = std::string(kChannelNames[c]) + " %";
                    w.value = std::round(layer->influence[c] * 100.F);
                    w.minimum = 0.F;
                    w.maximum = 100.F;
                    w.step = 1.F;
                    w.enabled = layer->channel_on[c];
                    w.hint = std::string("How much of this layer's ") +
                             kChannelNames[c] + " shows, times its opacity.";
                    w.set = [this, c](float value) {
                        set_layer_influence(c, value / 100.F);
                    };
                    workspace_number(ui, std::move(w));
                    auto use = button(
                        {x + 8.F + kW - kSwitchCell, row, kSwitchCell, kH},
                        std::string("Use ") + kChannelNames[c],
                        [this, c, on = layer->channel_on[c]] {
                            set_layer_channel_on(c, !on);
                        });
                    use.toggle = true;
                    use.switch_only = true;
                    use.active = layer->channel_on[c];
                    use.hint = std::string(layer->channel_on[c] ? "Leave out "
                                                                : "Use ") +
                               "this layer's " + kChannelNames[c] +
                               "; its paint is kept either way.";
                    workspace_button(ui, std::move(use));
                }
                row += kRow;
            }
            // Add: the core channels as letters (E emission colour, SS
            // subsurface weight) on one row, the subchannels by name on
            // the next; only what the layer lacks.
            static constexpr const char *kAddLabels[kChannelCount]{
                "B", "R",  "M",          "N",         "H",
                "E", "SS", "E strength", "SS radius", "SS scale"};
            for (const std::size_t first :
                 {std::size_t{0}, kCoreChannelCount}) {
                const std::size_t last =
                    first == 0 ? kCoreChannelCount : kChannelCount;
                // A subchannel is offered once the layer holds its group's
                // head channel.
                const auto offered = [&](std::size_t c) {
                    return !layer->authored[c] &&
                           (c < kCoreChannelCount ||
                            layer->authored[channel_group_head(c)]);
                };
                bool missing = false;
                for (std::size_t c = first; c < last; ++c)
                    missing = missing || offered(c);
                if (!layer->fill.empty() || !missing)
                    continue;
                if (fits(kH)) {
                    if (first == 0 ||
                        std::ranges::all_of(layer->authored.begin(),
                                            layer->authored.begin() +
                                                kCoreChannelCount,
                                            [](bool a) { return a; }))
                        ui_text(ui, x + 18.F, row + 7.F, "Add", kMuted.r,
                                kMuted.g, kMuted.b, 1.F, 0.8F);
                    float at = x + 60.F;
                    const float cell = first == 0 ? 32.F : 76.F;
                    for (std::size_t c = first; c < last; ++c) {
                        if (!offered(c))
                            continue;
                        auto b = button({at, row, cell, kH},
                                        std::string("Add ") + kChannelNames[c],
                                        [this, c] { add_layer_channel(c); });
                        b.display = kAddLabels[c];
                        b.pill = true;
                        b.hint = std::string("Add ") + kChannelNames[c] +
                                 " to this layer, empty, and arm it on the "
                                 "brush";
                        workspace_button(ui, std::move(b));
                        at += cell + 2.F;
                    }
                }
                row += kRow;
            }
        }
    }

    // --- the brush ---------------------------------------------------------
    // Rows the Tool tab also draws for sculpting: one property each, or
    // buttons side by side.
    const auto panel_rows = [&](std::vector<PanelRow> rows) {
        for (auto &r : rows) {
            if (fits(kH)) {
                if (!r.property.empty()) {
                    workspace_property(ui, r.property, {x + 8.F, row, kW, kH},
                                       r.label);
                } else {
                    const float w = r.cells.size() > 1 ? half : kW;
                    for (std::size_t c = 0; c < r.cells.size(); ++c) {
                        auto cell = std::move(r.cells[c]);
                        cell.box = {x + 8.F + float(c) * (half + 4.F), row, w,
                                    kH};
                        if (cell.note)
                            ui_text(ui, x + 16.F, row + 9.F,
                                    clip_text(cell.label, kW - 16.F, 0.72F),
                                    cell.icon_tint.r, cell.icon_tint.g,
                                    cell.icon_tint.b, 1.F, 0.72F);
                        else
                            workspace_button(ui, std::move(cell));
                    }
                }
            }
            row += kRow;
        }
    };
    title("Brush");
    const std::pair<const char *, const char *> brush_rows[][2]{
        {{"paint.radius", "Radius"}, {"paint.hardness", "Hardness"}},
        {{"paint.opacity", "Opacity"}, {"paint.spacing", "Spacing"}}};
    for (const auto &pair : brush_rows) {
        if (fits(kH)) {
            workspace_property(ui, pair[0].first, {x + 8.F, row, half, kH},
                               pair[0].second);
            workspace_property(ui, pair[1].first,
                               {x + 12.F + half, row, half, kH},
                               pair[1].second);
        }
        row += kRow;
    }
    panel_rows(paint_brush_rows());
    panel_rows(brush_image_rows());

    // --- what the brush paints -------------------------------------------
    title("Material");
    // A material sets and arms the channels below in one go.
    for (auto &control : brush_material_controls()) {
        if (fits(kH)) {
            control.box = {x + 8.F, row, kW, kH};
            workspace_button(ui, std::move(control));
        }
        row += kRow;
    }
    if (fits(kH))
        draw_paint_row(ui, PaintRow::channels_title, 0, x, row);
    row += kRow;
    for (const auto c : kChannelOrder) {
        if (!paint_channel_listed(c))
            continue;
        if (fits(kH))
            draw_paint_row(ui, PaintRow::channel, c, x, row);
        row += kRow;
    }
    if (std::ranges::none_of(channel_armed, [](bool a) { return a; })) {
        if (fits(kH))
            draw_paint_row(ui, PaintRow::unarmed, 0, x, row);
        row += kRow;
    }
    // The channel being edited: its colour or value, recent colours.
    {
        const std::string channel =
            sentence_case_name(kChannelNames[paint_channel]);
        title(channel);
        if (fits(kH)) {
            if (channel_is_color(paint_channel))
                workspace_property(ui, "paint.color", {x + 8.F, row, kW, kH});
            else
                workspace_property(ui, "paint.value", {x + 8.F, row, kW, kH},
                                   paint_channel == kChNormal
                                       ? std::string("Normal tilt")
                                       : channel + " value");
        }
        row += kRow;
        if (channel_is_color(paint_channel) &&
            !recent_colors[paint_channel == kChEmissive ? 1 : 0].empty()) {
            if (fits(kH))
                draw_paint_row(ui, PaintRow::recent, 0, x, row);
            row += kRow;
        }
        if (paint_channel == kChEmissive) {
            if (fits(kH))
                draw_paint_row(ui, PaintRow::emission_strength, 0, x, row);
            row += kRow;
        }
    }
    // The texture size a mesh with no paint yet starts at. It never resizes
    // layers that exist: this mesh keeps the size it was painted at.
    title("Texture size");
    if (fits(kH))
        workspace_property(ui, "paint.resolution", {x + 8.F, row, kW, kH},
                           "New paint");
    row += kRow;
    if (fits(kH)) {
        const std::string held =
            "This mesh: " + std::to_string(paint.resolution) + " px, kept";
        ui_text(ui, x + 16.F, row + 9.F, clip_text(held, kW - 16.F, 0.72F),
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.72F);
    }
    row += kRow;
    // Scroll no further than the content's end.
    const float content = row + scrolled - y;
    const int most = std::max(
        0, static_cast<int>(std::ceil((content - (bottom - y)) / kRow)));
    workspace_property_scroll = std::min(workspace_property_scroll, most);
}

namespace {
Control shelf_note(std::string text) {
    Control c;
    c.label = std::move(text);
    c.note = true;
    c.heading = true;
    c.enabled = false;
    return c;
}
} // namespace

// NOLINTNEXTLINE(readability-function-size)
void Viewport::paint_shelf(std::vector<WorkspaceControl> &tools) {
    const auto add = [&tools](std::string label, std::string key,
                              std::string hint, std::function<void()> act,
                              bool active = false, bool toggle = false) {
        auto c = button({}, std::move(label), std::move(act));
        c.shortcut = std::move(key);
        c.hint = std::move(hint);
        c.active = active;
        c.toggle = toggle;
        tools.push_back(std::move(c));
    };
    tools.push_back(shelf_note("Tool"));
    static constexpr const char *kLabels[]{
        "Paint", "Blur", "Sharpen", "Smudge", "Clone", "Fill Bucket", "Erase"};
    static_assert(std::size(kLabels) ==
                  static_cast<std::size_t>(PaintTool::count));
    static constexpr const char *kHints[]{
        "Lay the brush's colour and values down.",
        "Soften what the layer already holds.",
        "Crisp up what the layer already holds.",
        "Drag what the layer holds along the stroke.",
        "Paint a copy from elsewhere: Alt+click sets the source.",
        "Fill a whole UV island (Ctrl+click: the whole object).",
        "Take the layer's paint away in the armed channels; the layers "
        "below show through."};
    for (int t = 0; t < static_cast<int>(PaintTool::count); ++t) {
        const auto tool = static_cast<PaintTool>(t);
        add(
            kLabels[t], t == 0 ? "B cycles" : "", kHints[t],
            [this, tool] {
                paint_tool = tool;
                say(std::string("Tool: ") +
                    kPaintToolNames[static_cast<std::size_t>(tool)]);
            },
            paint_tool == tool);
    }

    tools.push_back(shelf_note("Materials"));
    add("Smart Material", "Ctrl+Alt+F",
        "Apply the next smart material from the library as layers.", [this] {
            workspace_key(SDLK_f,
                          static_cast<SDL_Keymod>(KMOD_CTRL | KMOD_ALT));
        });
    add(
        "Material Library", "Ctrl+E",
        "Show or hide the material library: click a material to add it as a "
        "layer. Esc or its x closes it.",
        [this] { browser_open = !browser_open; }, browser_open, true);

    tools.push_back(shelf_note("Mask"));
    const auto *layer = paint.layer();
    add(
        "Paint into Mask", "Ctrl+M",
        "Strokes paint the selected layer's mask instead of its colour.",
        [this] { cycle_mask_target(); }, paint.mask_target, true);
    add("Mask Generator", "Ctrl+G",
        "Give the layer a procedural mask: edge wear, cavity dirt, dust...",
        [this] { apply_mask_generator(false); });
    add(
        "Pick ID Region", "Ctrl+Shift+I",
        "Click a region on the model to mask the layer to it.",
        [this] { arm_id_pick(); }, paint.id_picking, true);
    if (layer != nullptr && layer->has_mask())
        add(
            "Mask On", "Ctrl+Shift+M", "Bypass or use the layer's mask.",
            [this] { toggle_mask_enabled(); }, layer->mask_enabled, true);

    // The freeze is the object's, not the layer's: it holds every stroke,
    // fill and mask touch-up back from what it covers.
    tools.push_back(shelf_note("Freeze"));
    add(
        std::string("Pick Regions: ") + paint_freeze_by_name(paint.freeze_by),
        "Ctrl+Alt+I",
        "Click a UV island, material or face set to freeze it so no stroke "
        "reaches it; click again to thaw. Ctrl+Alt+I again picks by the next "
        "kind; right click ends.",
        [this] { arm_freeze_pick(); }, paint.freeze_picking, true);
    add(
        "Invert Freeze", "Ctrl+Alt+M",
        "Swap frozen and free: paint only the regions you picked.",
        [this] { invert_freeze(); }, paint.freeze_invert, true);
    if (paint.freeze_invert || !paint.freeze_regions.empty()) {
        add(
            "Freeze On", "", "Use or bypass the freeze without losing it.",
            [this] { toggle_freeze(); }, paint.freeze_on, true);
        add("Clear Freeze", "", "Thaw everything.",
            [this] { clear_freeze(); });
    }

    tools.push_back(shelf_note("Brush tip"));
    add("Load Alpha...", "A", "Shape the brush with a grayscale image.",
        [this] { load_sculpt_alpha_file(); });
    add("Load Stencil...", "N", "Lay an image over the view to paint through.",
        [this] { load_sculpt_stencil_file(); });
    if (!sculpt_stencil.empty())
        add(
            "Show Stencil", "Shift+N", "Show or hide the stencil.",
            [this] { workspace_key(SDLK_n, KMOD_SHIFT); },
            sculpt_stencil.visible, true);

    tools.push_back(shelf_note("Symmetry"));
    for (int shown = 0; shown < 3; ++shown) {
        const auto axis = static_cast<std::size_t>(stored_axis(shown));
        add(
            std::string("Mirror ") + "XYZ"[shown],
            shown == 0 ? "X" : std::string("Shift+") + "YZ"[shown - 1],
            "Mirror strokes across the object's own axis.",
            [this, axis] { paint_mirror[axis] = !paint_mirror[axis]; },
            paint_mirror[axis], true);
    }

    tools.push_back(shelf_note("Output"));
    add("Bake Maps...", "Ctrl+Alt+B",
        "Bake normal, AO and more from a high-poly (the Bake tab).",
        [this] { open_bake_tab(); });
    add("Export Textures", "Ctrl+Shift+S",
        "Write the painted maps as image files.",
        [this] { export_painted(); });
}

} // namespace formwright_viewport
