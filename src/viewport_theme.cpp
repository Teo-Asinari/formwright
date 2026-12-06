// The live theme (viewport_theme.hpp).
#include "viewport_theme.hpp"

#include "json_value.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <vector>

namespace formwright_viewport {
namespace {

namespace json = dcc::json;

std::string hex(Rgb c) {
    const auto byte = [](float v) {
        return static_cast<int>(std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
    };
    char text[8];
    std::snprintf(text, sizeof text, "#%02X%02X%02X", byte(c.r), byte(c.g),
                  byte(c.b));
    return text;
}

// "#RRGGBB", or [r, g, b] in 0..1.
Rgb colour_of(const json::Value &v, const std::string &key) {
    if (v.kind == json::Kind::string && v.text.size() == 7 &&
        v.text[0] == '#') {
        const auto part = [&](std::size_t at) {
            return static_cast<float>(
                       std::stoi(v.text.substr(at, 2), nullptr, 16)) /
                   255.F;
        };
        try {
            return {part(1), part(3), part(5)};
        } catch (const std::exception &) {
        }
    }
    if (v.kind == json::Kind::array && v.items.size() == 3) {
        Rgb c{};
        float *out[3]{&c.r, &c.g, &c.b};
        for (std::size_t i = 0; i < 3; ++i) {
            if (v.items[i].kind != json::Kind::number)
                throw std::invalid_argument(key + ": not a colour");
            *out[i] = static_cast<float>(v.items[i].number);
        }
        return c;
    }
    throw std::invalid_argument(key +
                                ": a colour is \"#RRGGBB\" or [r, g, b]");
}

// One table of every key, so reading and writing cannot drift apart.
struct Field {
    const char *group;
    const char *key;
    float *number = nullptr;
    Rgb *colour = nullptr;
    bool *flag = nullptr;
};
std::vector<Field> fields(Theme &t) {
    auto &l = t.loading;
    auto &o = t.outline;
    auto &i = t.islands;
    return {
        {"loading", "card_width", &l.card_width},
        {"loading", "card_height", &l.card_height},
        {"loading", "radius", &l.radius},
        {"loading", "backdrop", nullptr, &l.backdrop},
        {"loading", "backdrop_image", &l.backdrop_image},
        {"loading", "backdrop_blur", &l.backdrop_blur},
        {"loading", "glow", &l.glow},
        {"loading", "card", nullptr, &l.card},
        {"loading", "glass", &l.glass},
        {"loading", "glass_blur", &l.glass_blur},
        {"loading", "glass_tint", &l.glass_tint},
        {"loading", "refraction", &l.refraction},
        {"loading", "bevel", &l.bevel},
        {"loading", "rim", &l.rim},
        {"loading", "shadow", &l.shadow},
        {"loading", "shadow_offset", &l.shadow_offset},
        {"loading", "sheen", &l.sheen},
        {"loading", "title_size", &l.title_size},
        {"loading", "text_size", &l.text_size},
        {"loading", "logo", nullptr, nullptr, &l.logo},
        {"loading", "bar", nullptr, &l.bar},
        {"interface", "canvas", nullptr, &t.panels.canvas},
        {"interface", "surface", nullptr, &t.panels.surface},
        {"interface", "elevated", nullptr, &t.panels.elevated},
        {"interface", "highlight", nullptr, &t.panels.highlight},
        {"interface", "zebra", nullptr, &t.panels.zebra},
        {"interface", "border", nullptr, &t.panels.border},
        {"interface", "text", nullptr, &t.panels.text},
        {"interface", "text_secondary", nullptr, &t.panels.text_secondary},
        {"interface", "muted", nullptr, &t.panels.muted},
        {"interface", "accent", nullptr, &t.panels.accent},
        {"interface", "danger", nullptr, &t.panels.danger},
        {"interface", "success", nullptr, &t.panels.success},
        {"interface", "selection", nullptr, &t.panels.selection},
        {"interface", "corner_scale", &t.panels.corner_scale},
        {"interface", "panel_dim", &t.panels.panel_dim},
        {"interface", "panel_opacity", &t.panels.panel_opacity},
        {"viewport", "grid_minor", nullptr, &t.viewport.grid_minor},
        {"viewport", "grid_major", nullptr, &t.viewport.grid_major},
        {"viewport", "grid_spacing", &t.viewport.grid_spacing},
        {"viewport", "grid_width", &t.viewport.grid_width},
        {"viewport", "axis_width", &t.viewport.axis_width},
        {"viewport", "axis_x", nullptr, &t.viewport.axis_x},
        {"viewport", "axis_y", nullptr, &t.viewport.axis_y},
        {"viewport", "axis_z", nullptr, &t.viewport.axis_z},
        {"viewport", "overlay_ink", nullptr, &t.viewport.overlay_ink},
        {"readout", "width", &t.readout.width},
        {"readout", "row_height", &t.readout.row_height},
        {"readout", "label_column", &t.readout.label_column},
        {"readout", "opacity", &t.readout.opacity},
        {"readout", "stripe", &t.readout.stripe},
        {"readout", "track_width", &t.readout.track_width},
        {"readout", "track_height", &t.readout.track_height},
        {"readout", "knob_width", &t.readout.knob_width},
        {"readout", "knob_height", &t.readout.knob_height},
        {"readout", "title_top", &t.readout.title_top},
        {"readout", "title_size", &t.readout.title_size},
        {"readout", "title_gap", &t.readout.title_gap},
        {"readout", "margin_left", &t.readout.margin_left},
        {"readout", "margin_right", &t.readout.margin_right},
        {"readout", "margin_bottom", &t.readout.margin_bottom},
        {"readout", "text_size", &t.readout.text_size},
        {"readout", "swatch_width", &t.readout.swatch_width},
        {"readout", "swatch_height", &t.readout.swatch_height},
        {"readout", "swatch_round", &t.readout.swatch_round},
        {"readout", "swatch_inset", &t.readout.swatch_inset},
        {"readout", "swatch_gap", &t.readout.swatch_gap},
        {"readout", "swatch_raise", &t.readout.swatch_raise},
        {"readout", "swatch_dim", &t.readout.swatch_dim},
        {"readout", "title_swatch_height", &t.readout.title_swatch_height},
        {"readout", "armed_mark", &t.readout.armed_mark},
        {"glass", "on", &t.glass.on},
        {"glass", "frost", &t.glass.frost},
        {"glass", "blur", &t.glass.blur},
        {"glass", "refraction", &t.glass.refraction},
        {"glass", "thickness", &t.glass.thickness},
        {"glass", "dispersion", &t.glass.dispersion},
        {"glass", "adapt", &t.glass.adapt},
        {"glass", "glint", &t.glass.glint},
        {"glass", "glint_size", &t.glass.glint_size},
        {"glass", "rim", &t.glass.rim},
        {"glass", "bevel", &t.glass.bevel},
        {"glass", "shadow", &t.glass.shadow},
        {"glass", "shadow_size", &t.glass.shadow_size},
        {"palette", "opacity", &t.palette.opacity},
        {"palette", "highlight", &t.palette.highlight},
        {"palette", "icon_size", &t.palette.icon_size},
        {"palette", "icon_nudge", &t.palette.icon_nudge},
        {"palette", "text_nudge", &t.palette.text_nudge},
        {"dialog", "radius", &t.dialog.radius},
        {"dialog", "opacity", &t.dialog.opacity},
        {"dialog", "backdrop", &t.dialog.backdrop},
        {"dialog", "padding", &t.dialog.padding},
        {"dialog", "title_size", &t.dialog.title_size},
        {"dialog", "body_size", &t.dialog.body_size},
        {"dialog", "hint_size", &t.dialog.hint_size},
        {"dialog", "button_height", &t.dialog.button_height},
        {"dialog", "button_radius", &t.dialog.button_radius},
        {"dialog", "button_gap", &t.dialog.button_gap},
        {"dialog", "label_nudge", &t.dialog.label_nudge},
        {"atlas", "opacity", &t.atlas.opacity},
        {"atlas", "ground", nullptr, &t.atlas.ground},
        {"atlas", "ground_opacity", &t.atlas.ground_opacity},
        {"atlas", "cut_opacity", &t.atlas.cut_opacity},
        {"atlas", "boundary_opacity", &t.atlas.boundary_opacity},
        {"atlas", "picked_brighten", &t.atlas.picked_brighten},
        {"atlas", "size", &t.atlas.size},
        {"atlas", "min_size", &t.atlas.min_size},
        {"atlas", "max_size", &t.atlas.max_size},
        {"atlas", "padding", &t.atlas.padding},
        {"atlas", "radius", &t.atlas.radius},
        {"atlas", "margin_right", &t.atlas.margin_right},
        {"atlas", "stack_gap", &t.atlas.stack_gap},
        {"atlas", "large_margin", &t.atlas.large_margin},
        {"atlas", "header", &t.atlas.header},
        {"atlas", "title_top", &t.atlas.title_top},
        {"atlas", "title_size", &t.atlas.title_size},
        {"atlas", "footer", &t.atlas.footer},
        {"atlas", "footer_top", &t.atlas.footer_top},
        {"atlas", "footer_spacing", &t.atlas.footer_spacing},
        {"atlas", "footer_size", &t.atlas.footer_size},
        {"atlas", "footer_hints", &t.atlas.footer_hints},
        {"atlas", "ground_round", &t.atlas.ground_round},
        {"atlas", "cut", nullptr, &t.atlas.cut},
        {"atlas", "boundary", nullptr, &t.atlas.boundary},
        {"atlas", "seam", nullptr, &t.atlas.seam},
        {"atlas", "seam_opacity", &t.atlas.seam_opacity},
        {"atlas", "line_width", &t.atlas.line_width},
        {"atlas", "line_soft", &t.atlas.line_soft},
        {"atlas", "frame", nullptr, &t.atlas.frame},
        {"atlas", "frame_opacity", &t.atlas.frame_opacity},
        {"atlas", "frame_width", &t.atlas.frame_width},
        {"atlas", "grid_divisions", &t.atlas.grid_divisions},
        {"atlas", "grid_opacity", &t.atlas.grid_opacity},
        {"atlas", "gizmo", nullptr, &t.atlas.gizmo},
        {"atlas", "gizmo_width", &t.atlas.gizmo_width},
        {"atlas", "gizmo_size", &t.atlas.gizmo_size},
        {"atlas", "gizmo_opacity", &t.atlas.gizmo_opacity},
        {"atlas", "picked_fill", &t.atlas.picked_fill},
        {"outline", "colour", nullptr, &o.colour},
        {"outline", "width", &o.width},
        {"outline", "opacity", &o.opacity},
        {"islands", "hue_start", &i.hue_start},
        {"islands", "hue_span", &i.hue_span},
        {"islands", "saturation", &i.saturation},
        {"islands", "value", &i.value},
        {"islands", "fill_opacity", &i.fill_opacity},
        {"islands", "shade_step", &i.shade_step},
        {"fixtures", "panel_width", &t.fixtures.panel_width},
        {"fixtures", "panel_top", &t.fixtures.panel_top},
        {"fixtures", "panel_right", &t.fixtures.panel_right},
        {"fixtures", "radius", &t.fixtures.radius},
        {"fixtures", "opacity", &t.fixtures.opacity},
        {"fixtures", "padding", &t.fixtures.padding},
        {"fixtures", "title_top", &t.fixtures.title_top},
        {"fixtures", "title_size", &t.fixtures.title_size},
        {"fixtures", "rows_top", &t.fixtures.rows_top},
        {"fixtures", "row_height", &t.fixtures.row_height},
        {"fixtures", "text_size", &t.fixtures.text_size},
        {"fixtures", "row_highlight", &t.fixtures.row_highlight},
        {"fixtures", "highlight_inset", &t.fixtures.highlight_inset},
        {"fixtures", "highlight_round", &t.fixtures.highlight_round},
        {"fixtures", "footer", &t.fixtures.footer},
        {"fixtures", "hint_size", &t.fixtures.hint_size},
        {"fixtures", "hints", &t.fixtures.hints},
        {"fixtures", "line", nullptr, &t.fixtures.line},
        {"fixtures", "line_opacity", &t.fixtures.line_opacity},
        {"fixtures", "selected_opacity", &t.fixtures.selected_opacity},
        {"fixtures", "line_width", &t.fixtures.line_width},
        {"fixtures", "line_soft", &t.fixtures.line_soft},
        {"fixtures", "dot", &t.fixtures.dot},
        {"fixtures", "inner_ring", &t.fixtures.inner_ring},
        {"fixtures", "outer_ring", &t.fixtures.outer_ring},
        {"fixtures", "dash", &t.fixtures.dash},
        {"fixtures", "drop_opacity", &t.fixtures.drop_opacity},
        {"fixtures", "sun_rays", &t.fixtures.sun_rays},
        {"fixtures", "direction_length", &t.fixtures.direction_length},
        {"fixtures", "spot_reach", &t.fixtures.spot_reach},
        {"gizmo", "x", nullptr, &t.gizmo.x},
        {"gizmo", "y", nullptr, &t.gizmo.y},
        {"gizmo", "z", nullptr, &t.gizmo.z},
        {"gizmo", "view", nullptr, &t.gizmo.view},
        {"gizmo", "handle_dim", &t.gizmo.handle_dim},
        {"gizmo", "handle_lift", &t.gizmo.handle_lift},
        {"gizmo", "axis_width", &t.gizmo.axis_width},
        {"gizmo", "axis_opacity", &t.gizmo.axis_opacity},
        {"gizmo", "unchosen_opacity", &t.gizmo.unchosen_opacity},
        {"gizmo", "ring_radius", &t.gizmo.ring_radius},
        {"gizmo", "ring_width", &t.gizmo.ring_width},
        {"gizmo", "chosen_width", &t.gizmo.chosen_width},
        {"gizmo", "ring_soft", &t.gizmo.ring_soft},
        {"gizmo", "ring_opacity", &t.gizmo.ring_opacity},
        {"gizmo", "sweep_opacity", &t.gizmo.sweep_opacity},
        {"gizmo", "spoke_width", &t.gizmo.spoke_width},
        {"gizmo", "spoke_opacity", &t.gizmo.spoke_opacity},
        {"gizmo", "label", nullptr, &t.gizmo.label},
        {"gizmo", "label_size", &t.gizmo.label_size},
        {"gizmo", "label_gap", &t.gizmo.label_gap},
        {"gizmo", "label_backing", &t.gizmo.label_backing},
        {"gizmo", "trail", nullptr, &t.gizmo.trail},
        {"gizmo", "trail_width", &t.gizmo.trail_width},
        {"gizmo", "trail_opacity", &t.gizmo.trail_opacity},
        {"gizmo", "tick_length", &t.gizmo.tick_length},
        {"gizmo", "tick_width", &t.gizmo.tick_width},
        {"gizmo", "start_ring", &t.gizmo.start_ring},
        {"gizmo", "start_opacity", &t.gizmo.start_opacity},
        {"gizmo", "grow", nullptr, &t.gizmo.grow},
        {"gizmo", "shrink", nullptr, &t.gizmo.shrink},
        {"gizmo", "box_width", &t.gizmo.box_width},
        {"gizmo", "box_opacity", &t.gizmo.box_opacity},
        {"gizmo", "rest_width", &t.gizmo.rest_width},
        {"gizmo", "rest_opacity", &t.gizmo.rest_opacity},
        {"gizmo", "factor_size", &t.gizmo.factor_size},
    };
}

} // namespace

std::string theme_to_json(const Theme &theme) {
    Theme copy = theme;
    json::Value root = json::Value::object();
    // The table lists each group's keys together, so a group is finished
    // when the next field names another.
    std::string current;
    json::Value group = json::Value::object();
    const auto flush = [&] {
        if (!current.empty())
            root.set(current, std::move(group));
        group = json::Value::object();
    };
    for (const auto &f : fields(copy)) {
        if (current != f.group) {
            flush();
            current = f.group;
        }
        if (f.number != nullptr)
            group.set(f.key, json::Value::of(static_cast<double>(*f.number)));
        else if (f.colour != nullptr)
            group.set(f.key, json::Value::of(hex(*f.colour)));
        else
            group.set(f.key, json::Value::of(*f.flag));
    }
    flush();
    return json::dump(root, 2) + "\n";
}

Theme theme_from_json(const std::string &text, Theme base,
                      std::string &notes) {
    json::Value root;
    try {
        root = json::parse(text, "theme.json");
    } catch (const std::exception &error) {
        throw std::invalid_argument(error.what());
    }
    if (root.kind != json::Kind::object)
        throw std::invalid_argument("theme.json is not an object");
    auto table = fields(base);
    std::vector<std::string> unknown;
    for (const auto &[group, members] : root.members) {
        if (members.kind != json::Kind::object) {
            unknown.push_back(group);
            continue;
        }
        for (const auto &[key, value] : members.members) {
            const auto name = group + "." + key;
            const auto it = std::ranges::find_if(table, [&](const Field &f) {
                return group == f.group && key == f.key;
            });
            if (it == table.end()) {
                unknown.push_back(name);
                continue;
            }
            if (it->number != nullptr) {
                if (value.kind != json::Kind::number)
                    throw std::invalid_argument(name + ": not a number");
                *it->number = static_cast<float>(value.number);
            } else if (it->colour != nullptr) {
                *it->colour = colour_of(value, name);
            } else {
                if (value.kind != json::Kind::boolean)
                    throw std::invalid_argument(name + ": true or false");
                *it->flag = value.boolean;
            }
        }
    }
    notes.clear();
    for (const auto &u : unknown)
        notes += (notes.empty() ? "unknown: " : ", ") + u;
    return base;
}

std::filesystem::path theme_folder() {
    if (const char *own = SDL_getenv("FORMWRIGHT_THEME_DIR"))
        return own;
#if defined(_WIN32)
    const char *base = SDL_getenv("LOCALAPPDATA");
    return base == nullptr ? std::filesystem::path{}
                           : std::filesystem::path(base) / "Formwright";
#else
    const char *home = SDL_getenv("HOME");
    return home == nullptr
               ? std::filesystem::path{}
               : std::filesystem::path(home) / ".config" / "formwright";
#endif
}

bool FileWatch::changed() {
    if (path_.empty())
        return false;
    std::error_code error;
    std::optional<std::filesystem::file_time_type> now;
    if (std::filesystem::exists(path_, error)) {
        const auto t = std::filesystem::last_write_time(path_, error);
        if (!error)
            now = t;
    }
    const bool moved = first_ ? now.has_value() : now != seen_;
    first_ = false;
    seen_ = now;
    return moved;
}

// --- Lookdev's parameters -------------------------------------------------
namespace {
struct Hsv {
    float h, s, v; // h in degrees
};
Hsv to_hsv(Rgb c) {
    const float hi = std::max({c.r, c.g, c.b});
    const float lo = std::min({c.r, c.g, c.b});
    const float d = hi - lo;
    float h = 0.F;
    if (d > 1e-6F) {
        if (hi == c.r)
            h = 60.F * std::fmod((c.g - c.b) / d, 6.F);
        else if (hi == c.g)
            h = 60.F * ((c.b - c.r) / d + 2.F);
        else
            h = 60.F * ((c.r - c.g) / d + 4.F);
    }
    if (h < 0.F)
        h += 360.F;
    return {h, hi > 0.F ? d / hi : 0.F, hi};
}
Rgb to_rgb(Hsv c) {
    const float h = std::fmod(std::max(c.h, 0.F), 360.F) / 60.F;
    const float chroma = c.v * c.s;
    const float x = chroma * (1.F - std::fabs(std::fmod(h, 2.F) - 1.F));
    const float m = c.v - chroma;
    const int sector = static_cast<int>(h) % 6;
    const float r[6]{chroma, x, 0.F, 0.F, x, chroma};
    const float g[6]{x, chroma, chroma, x, 0.F, 0.F};
    const float b[6]{0.F, 0.F, x, chroma, chroma, x};
    const auto at = static_cast<std::size_t>(sector);
    return {r[at] + m, g[at] + m, b[at] + m};
}
void number(std::vector<ThemeParam> &out, std::string label, float &v,
            float lo, float hi, std::string help) {
    out.push_back({std::move(label), lo, hi, [&v] { return v; },
                   [&v](float x) { v = x; }, false, std::move(help)});
}
void colour(std::vector<ThemeParam> &out, const std::string &label, Rgb &c,
            const std::string &what);
} // namespace

void theme_colour_params(std::vector<ThemeParam> &out,
                         const std::string &label, Rgb &c,
                         const std::string &what) {
    colour(out, label, c, what);
}

namespace {
void colour(std::vector<ThemeParam> &out, const std::string &label, Rgb &c,
            const std::string &what) {
    out.push_back({label + "  hue", 0.F, 360.F, [&c] { return to_hsv(c).h; },
                   [&c](float x) {
                       auto k = to_hsv(c);
                       k.h = x;
                       c = to_rgb(k);
                   },
                   false,
                   "Which colour " + what +
                       " is; only shows once "
                       "saturation is above 0"});
    out.push_back({label + "  sat", 0.F, 1.F, [&c] { return to_hsv(c).s; },
                   [&c](float x) {
                       auto k = to_hsv(c);
                       k.s = x;
                       c = to_rgb(k);
                   },
                   false, "How coloured " + what + " is; 0 is grey"});
    out.push_back({label + "  light", 0.F, 1.F, [&c] { return to_hsv(c).v; },
                   [&c](float x) {
                       auto k = to_hsv(c);
                       k.v = x;
                       c = to_rgb(k);
                   },
                   false, "How light " + what + " is; 0 is black"});
}
} // namespace

const char *lookdev_element_name(LookdevElement e) noexcept {
    switch (e) {
    case LookdevElement::loading:
        return "Loading card";
    case LookdevElement::panels:
        return "Interface: panels, text, colours";
    case LookdevElement::viewport:
        return "Viewport: grid and axes";
    case LookdevElement::readout:
        return "Readout panels (Paint, Sculpt, Object)";
    case LookdevElement::palette:
        return "Sculpt brush palette";
    case LookdevElement::atlas:
        return "UV atlas";
    case LookdevElement::glass:
        return "Liquid glass (every panel)";
    case LookdevElement::outline:
        return "Selection outline";
    case LookdevElement::islands:
        return "UV islands";
    case LookdevElement::fixtures:
        return "Lights and cameras";
    case LookdevElement::dialog:
        return "Save/exit dialog";
    case LookdevElement::gizmo:
        return "Move, rotate and scale gizmos";
    case LookdevElement::logo:
        return "Logo";
    case LookdevElement::count:
        break;
    }
    return "?";
}

std::vector<ThemeParam> theme_params(Theme &t, LookdevElement element) {
    std::vector<ThemeParam> out;
    if (element == LookdevElement::loading) {
        auto &l = t.loading;
        number(out, "card width", l.card_width, 280.F, 960.F,
               "Width of the card, in pixels");
        number(out, "card height", l.card_height, 140.F, 420.F,
               "Height of the card, in pixels");
        number(out, "corner radius", l.radius, 0.F, 80.F,
               "Roundness of the corners; 0 is square");
        colour(out, "card", l.card, "the card");
        number(out, "see-through", l.glass, 0.F, 1.F,
               "0: solid card colour. 1: frosted glass showing a blur of "
               "the background behind it");
        number(out, "see-through blur", l.glass_blur, 0.F, 8.F,
               "How blurred the background looks through the card "
               "(only with see-through above 0)");
        number(out, "see-through whiten", l.glass_tint, 0.F, 0.4F,
               "Milkiness of the see-through card");
        number(out, "edge bend", l.refraction, 0.F, 60.F,
               "Bends the background near the card's edge, like thick "
               "glass (only with see-through)");
        number(out, "bevel", l.bevel, 0.F, 1.F,
               "Lit top-left edge and shaded bottom-right edge, for a "
               "raised look");
        number(out, "edge line", l.rim, 0.F, 0.5F,
               "Brightness of the thin line all round the card's edge");
        number(out, "top sheen", l.sheen, 0.F, 0.25F,
               "A faint brightening across the top of the card");
        number(out, "shadow", l.shadow, 0.F, 1.F,
               "Darkness of the shadow the card casts");
        number(out, "shadow drop", l.shadow_offset, 0.F, 40.F,
               "How far below the card its shadow falls, in pixels");
        colour(out, "background", l.backdrop, "the background");
        number(out, "background picture", l.backdrop_image, 0.F, 1.F,
               "0: flat background colour. 1: the old splash picture, "
               "blurred, behind the card");
        number(out, "background picture blur", l.backdrop_blur, 0.F, 8.F,
               "How blurred that picture is");
        number(out, "coloured glow", l.glow, 0.F, 1.F,
               "Two slow red and blue light blobs in the background; 0 "
               "is none");
        number(out, "title size", l.title_size, 0.6F, 2.F,
               "Size of the \"Opening ...\" line");
        number(out, "text size", l.text_size, 0.6F, 1.6F,
               "Size of the line under it");
        out.push_back({"logo", 0.F, 1.F, [&l] { return l.logo ? 1.F : 0.F; },
                       [&l](float x) { l.logo = x >= 0.5F; }, true,
                       "The Formwright logo and name at the top"});
        colour(out, "bar", l.bar, "the progress bar");
    } else if (element == LookdevElement::panels) {
        auto &u = t.panels;
        number(out, "panel see-through", u.panel_opacity, 0.F, 1.5F,
               "How much panels show their own colour rather than the "
               "blurred view behind them; lower is glassier");
        number(out, "panel darkening", u.panel_dim, 0.F, 1.F,
               "How dark the blurred view behind panels is; 0 is black");
        number(out, "corner roundness", u.corner_scale, 0.F, 3.F,
               "Scales every rounded corner in the interface; 0 is square");
        colour(out, "panel", u.elevated, "panels and menus");
        colour(out, "highlight", u.highlight,
               "the highlight under a picked row or button");
        colour(out, "text", u.text, "main text");
        colour(out, "text 2", u.text_secondary, "secondary text");
        colour(out, "hints", u.muted, "hints and key labels");
        colour(out, "accent", u.accent,
               "the focus colour: sliders, active controls");
        colour(out, "selection", u.selection, "selected objects in lists");
        colour(out, "background", u.canvas,
               "the window and viewport background");
        colour(out, "surface", u.surface, "large flat areas");
        colour(out, "alt row", u.zebra, "every other list row");
        colour(out, "border", u.border, "panel borders");
        colour(out, "error", u.danger, "errors and destructive actions");
        colour(out, "success", u.success, "confirmations and fixed ends");
    } else if (element == LookdevElement::viewport) {
        auto &v = t.viewport;
        colour(out, "fine grid", v.grid_minor, "the finest grid lines");
        colour(out, "main grid", v.grid_major, "the main grid lines");
        number(out, "grid spacing", v.grid_spacing, 6.F, 48.F,
               "Pixels between the finest grid lines before they fade");
        number(out, "grid line width", v.grid_width, 0.5F, 5.F,
               "Thickness of the grid lines, in pixels");
        number(out, "axis line width", v.axis_width, 0.5F, 6.F,
               "Thickness of the red, green and blue axis lines");
        colour(out, "x axis", v.axis_x, "the red X axis line");
        colour(out, "y axis", v.axis_y, "the green axis line");
        colour(out, "z axis", v.axis_z, "the blue axis line");
        colour(out, "ink", v.overlay_ink,
               "lines drawn on a model, such as seams");
    } else if (element == LookdevElement::readout) {
        auto &r = t.readout;
        number(out, "width", r.width, 360.F, 760.F, "Width of the panel");
        number(out, "row height", r.row_height, 18.F, 44.F,
               "Height of each row; smaller is denser");
        number(out, "value column", r.label_column, 100.F, 260.F,
               "Where the values start, after the labels");
        number(out, "opacity", r.opacity, 0.F, 1.F,
               "How much the panel shows its own colour over the frosted "
               "view behind it");
        number(out, "row stripes", r.stripe, 0.F, 1.F,
               "Strength of the stripe on every other row; 0 is none");
        number(out, "slider width", r.track_width, 80.F, 300.F,
               "Length of the sliders (radius, opacity...)");
        number(out, "slider thickness", r.track_height, 1.F, 12.F,
               "Thickness of the slider track");
        number(out, "knob width", r.knob_width, 1.F, 16.F,
               "Width of the slider's knob; as wide as tall makes a dot");
        number(out, "knob height", r.knob_height, 4.F, 20.F,
               "Height of the slider's knob");
        number(out, "title top", r.title_top, 0.F, 30.F,
               "Space above the title (\"Paint Cube\")");
        number(out, "title size", r.title_size, 0.7F, 1.8F,
               "Size of the title");
        number(out, "title gap", r.title_gap, 16.F, 70.F,
               "Space from the panel's top to the first row");
        number(out, "left margin", r.margin_left, 0.F, 40.F,
               "Space left of all text");
        number(out, "right margin", r.margin_right, 0.F, 40.F,
               "Space right of the values and sliders");
        number(out, "bottom margin", r.margin_bottom, 0.F, 30.F,
               "Space under the last row");
        number(out, "text size", r.text_size, 0.7F, 1.4F,
               "Size of the rows' labels and values");
        number(out, "swatch width", r.swatch_width, 4.F, 60.F,
               "Width of the colour/value swatches on the right");
        number(out, "swatch height", r.swatch_height, 4.F, 30.F,
               "Height of those swatches");
        number(out, "swatch rounding", r.swatch_round, 0.F, 15.F,
               "Roundness of the swatches' corners");
        number(out, "swatch inset", r.swatch_inset, 0.F, 60.F,
               "How far in from the right margin the swatches sit");
        number(out, "swatch gap", r.swatch_gap, 0.F, 40.F,
               "Space between the channel values and their swatches");
        number(out, "swatch raise", r.swatch_raise, -10.F, 10.F,
               "Moves the swatches up (or down, below 0) within their rows");
        number(out, "unarmed swatch", r.swatch_dim, 0.F, 1.F,
               "Opacity of the swatch of a channel that is not armed");
        number(out, "title swatch height", r.title_swatch_height, 4.F, 30.F,
               "Height of the swatch beside the title (the colour being "
               "painted)");
        number(out, "armed mark", r.armed_mark, 0.F, 8.F,
               "Width of the accent bar beside an armed channel's swatch; 0 "
               "hides it");
    } else if (element == LookdevElement::palette) {
        auto &b = t.palette;
        number(out, "opacity", b.opacity, 0.F, 1.F,
               "How much the palette shows its own colour over the frosted "
               "view behind it");
        number(out, "picked row", b.highlight, 0.F, 1.F,
               "Strength of the highlight under the current brush");
        number(out, "icon size", b.icon_size, 12.F, 30.F,
               "Size of the brush icons");
        number(out, "icon nudge", b.icon_nudge, -8.F, 8.F,
               "Moves the icons down (or up) from centred on their row");
        number(out, "text nudge", b.text_nudge, -8.F, 8.F,
               "Moves the brush names down (or up) from centred on their row");
    } else if (element == LookdevElement::dialog) {
        auto &d = t.dialog;
        number(out, "opacity", d.opacity, 0.F, 1.F,
               "How solid the dialog's card is");
        number(out, "backdrop", d.backdrop, 0.F, 1.F,
               "How far the window behind it is darkened");
        number(out, "corner radius", d.radius, 0.F, 24.F,
               "Roundness of the card's corners");
        number(out, "padding", d.padding, 12.F, 40.F,
               "Space between the card's edge and its text");
        number(out, "title size", d.title_size, 0.8F, 1.6F,
               "Size of the title");
        number(out, "body size", d.body_size, 0.7F, 1.3F,
               "Size of the explanation");
        number(out, "hint size", d.hint_size, 0.6F, 1.1F,
               "Size of the key hints under the buttons");
        number(out, "button height", d.button_height, 24.F, 48.F,
               "Height of the three buttons");
        number(out, "button radius", d.button_radius, 0.F, 16.F,
               "Roundness of the buttons");
        number(out, "button gap", d.button_gap, 4.F, 24.F,
               "Space between the buttons");
        number(out, "label nudge", d.label_nudge, -8.F, 8.F,
               "Moves the button labels down (or up) from centred");
    } else if (element == LookdevElement::atlas) {
        auto &a = t.atlas;
        number(out, "opacity", a.opacity, 0.F, 1.F,
               "How much the panel shows its own colour over the frosted "
               "view behind it");
        colour(out, "ground", a.ground, "the square the islands sit on");
        number(out, "ground opacity", a.ground_opacity, 0.F, 1.F,
               "How solid that square is");
        number(out, "cut lines", a.cut_opacity, 0.F, 1.F,
               "Brightness of the lines where the unwrap cut the mesh");
        number(out, "edge lines", a.boundary_opacity, 0.F, 1.F,
               "Brightness of the mesh's own open edges");
        number(out, "picked island", a.picked_brighten, 0.F, 1.F,
               "How much brighter a clicked island draws");
        number(out, "picked fill", a.picked_fill, 1.F, 5.F,
               "How much more solid a clicked island's fill is");
        number(out, "size", a.size, 0.15F, 0.6F,
               "The docked square's share of the window's width");
        number(out, "smallest", a.min_size, 160.F, 600.F,
               "The docked square is never smaller than this, in pixels");
        number(out, "largest", a.max_size, 300.F, 1400.F,
               "...nor larger than this");
        number(out, "large view margin", a.large_margin, 0.F, 300.F,
               "Space round the large view (I twice)");
        number(out, "padding", a.padding, 0.F, 40.F,
               "Space between the panel's edge and the square");
        number(out, "corner radius", a.radius, 0.F, 40.F,
               "Roundness of the panel's corners");
        number(out, "right margin", a.margin_right, 0.F, 120.F,
               "Space between the panel and the window's right edge");
        number(out, "gap below", a.stack_gap, 0.F, 60.F,
               "Space between the panel and anything stacked under it");
        number(out, "title row", a.header, 16.F, 80.F,
               "Height of the row above the square holding the title");
        number(out, "title top", a.title_top, 0.F, 40.F,
               "Space above the title (\"UV  Cube\")");
        number(out, "title size", a.title_size, 0.6F, 1.8F,
               "Size of the title");
        number(out, "footer", a.footer, 0.F, 120.F,
               "Height of the area under the square for its read-outs");
        number(out, "footer top", a.footer_top, 0.F, 40.F,
               "Space between the square and the first read-out line");
        number(out, "footer spacing", a.footer_spacing, 8.F, 40.F,
               "Space between the read-out lines");
        number(out, "footer text size", a.footer_size, 0.5F, 1.4F,
               "Size of the read-out lines");
        out.push_back(
            {"footer hints", 0.F, 1.F, [&a] { return a.footer_hints; },
             [&a](float x) { a.footer_hints = x >= 0.5F ? 1.F : 0.F; }, true,
             "The key-hint lines under the read-out"});
        number(out, "ground rounding", a.ground_round, 0.F, 40.F,
               "Roundness of the square's corners");
        number(out, "line width", a.line_width, 0.25F, 5.F,
               "Thickness of the cut, edge and seam lines, in pixels");
        number(out, "line softness", a.line_soft, 0.F, 4.F,
               "How soft the lines' edges are; 0 is hard and jagged");
        colour(out, "cut lines", a.cut, "the lines where the unwrap cut");
        colour(out, "edge lines", a.boundary, "the mesh's own open edges");
        colour(out, "marked seams", a.seam, "seams you marked by hand");
        number(out, "marked seams opacity", a.seam_opacity, 0.F, 1.F,
               "Brightness of the seams you marked");
        colour(out, "frame", a.frame, "the 0..1 square's frame");
        number(out, "frame opacity", a.frame_opacity, 0.F, 1.F,
               "Brightness of that frame");
        number(out, "frame width", a.frame_width, 0.25F, 5.F,
               "Thickness of that frame");
        number(out, "grid", a.grid_divisions, 0.F, 32.F,
               "Grid lines dividing the square; 0 is none");
        number(out, "grid opacity", a.grid_opacity, 0.F, 1.F,
               "Brightness of those grid lines");
        colour(out, "handles", a.gizmo,
               "the picked island's move, turn and scale handles");
        number(out, "handles width", a.gizmo_width, 0.25F, 5.F,
               "Stroke scale: 1 is three pixels, with a contrast outline");
        number(out, "handles size", a.gizmo_size, 0.4F, 3.F,
               "Size of those handles");
        number(out, "handles opacity", a.gizmo_opacity, 0.F, 1.F,
               "Brightness of those handles");
    } else if (element == LookdevElement::glass) {
        auto &g = t.glass;
        out.push_back({"liquid glass", 0.F, 1.F, [&g] { return g.on; },
                       [&g](float x) { g.on = x >= 0.5F ? 1.F : 0.F; }, true,
                       "On: panels are liquid glass. Off: the flat frosted "
                       "panels"});
        number(out, "frost", g.frost, 0.F, 3.F,
               "How blurred the view through the glass is; 0 is clear, 3 "
               "fully frosted");
        number(out, "blur radius", g.blur, 1.F, 4.F,
               "How wide the blur behind frosted and liquid panels spreads; "
               "1 is the original, 4 is four times as wide");
        number(out, "edge bend", g.refraction, 0.F, 60.F,
               "How far the view bends at the panel's edge, in pixels");
        number(out, "edge depth", g.thickness, 2.F, 80.F,
               "How far in from the edge the bending reaches");
        number(out, "colour fringe", g.dispersion, 0.F, 0.6F,
               "Splits red and blue apart where the view bends, like real "
               "glass");
        number(out, "adapt to brightness", g.adapt, 0.F, 1.F,
               "Darkens the glass over bright things behind it, so text "
               "stays readable");
        number(out, "glint", g.glint, 0.F, 1.5F,
               "Brightness of the highlight on the edge facing the pointer");
        number(out, "glint width", g.glint_size, 2.F, 60.F,
               "How far in from the edge the glint spreads");
        number(out, "edge line", g.rim, 0.F, 0.5F,
               "Brightness of the hairline round each panel");
        number(out, "bevel", g.bevel, 0.F, 1.F,
               "Lit top-left edge and shaded bottom-right edge");
        number(out, "shadow", g.shadow, 0.F, 1.F,
               "Darkness of the shadow under each panel");
        number(out, "shadow size", g.shadow_size, 2.F, 60.F,
               "How far the shadow spreads");
    } else if (element == LookdevElement::outline) {
        auto &o = t.outline;
        colour(out, "outline", o.colour, "the outline");
        number(out, "width", o.width, 0.5F, 6.F,
               "Thickness of the outline round selected objects");
        number(out, "opacity", o.opacity, 0.F, 1.F,
               "0 invisible, 1 fully opaque");
    } else if (element == LookdevElement::fixtures) {
        auto &f = t.fixtures;
        number(out, "panel width", f.panel_width, 180.F, 520.F,
               "Width of the panel a selected light or camera opens");
        number(out, "panel top", f.panel_top, 0.F, 400.F,
               "Space between the window's top and the panel");
        number(out, "panel right", f.panel_right, 0.F, 200.F,
               "Space between the panel and the window's right edge");
        number(out, "corner radius", f.radius, 0.F, 40.F,
               "Roundness of the panel's corners");
        number(out, "opacity", f.opacity, 0.F, 1.F,
               "How much the panel shows its own colour over the frosted "
               "view behind it");
        number(out, "side margin", f.padding, 0.F, 40.F,
               "Space left and right of the text");
        number(out, "title top", f.title_top, 0.F, 40.F,
               "Space above the title (\"Light  Sun\")");
        number(out, "title size", f.title_size, 0.6F, 1.8F,
               "Size of the title");
        number(out, "rows top", f.rows_top, 16.F, 100.F,
               "Space from the panel's top to the first row");
        number(out, "row height", f.row_height, 16.F, 48.F,
               "Height of each row; smaller is denser");
        number(out, "text size", f.text_size, 0.6F, 1.6F,
               "Size of the rows' names and values");
        number(out, "picked row", f.row_highlight, 0.F, 1.F,
               "Strength of the highlight under the row being edited");
        number(out, "highlight inset", f.highlight_inset, 0.F, 30.F,
               "How far in from the panel's sides that highlight sits");
        number(out, "highlight rounding", f.highlight_round, 0.F, 20.F,
               "Roundness of that highlight's corners");
        number(out, "footer", f.footer, 0.F, 100.F,
               "Height of the area under the rows for the key hints");
        number(out, "hint size", f.hint_size, 0.5F, 1.4F,
               "Size of the key hints");
        out.push_back({"hints", 0.F, 1.F, [&f] { return f.hints; },
                       [&f](float x) { f.hints = x >= 0.5F ? 1.F : 0.F; },
                       true, "The key-hint lines at the panel's foot"});
        colour(out, "markers", f.line,
               "the lines drawn for lights and cameras in the viewport");
        number(out, "marker opacity", f.line_opacity, 0.F, 1.F,
               "Brightness of an unselected light's or camera's lines");
        number(out, "selected opacity", f.selected_opacity, 0.F, 1.F,
               "Brightness of a selected one's (in the selection colour)");
        number(out, "marker line width", f.line_width, 0.1F, 3.F,
               "Half the thickness of the markers' solid line, in pixels");
        number(out, "marker softness", f.line_soft, 0.F, 3.F,
               "How far the markers' edges fade, in pixels");
        number(out, "centre dot", f.dot, 0.F, 12.F,
               "Radius of the dot in the light's own colour");
        number(out, "inner ring", f.inner_ring, 2.F, 30.F,
               "Radius of a light's solid ring, in pixels");
        number(out, "outer ring", f.outer_ring, 2.F, 40.F,
               "Radius of a light's dashed ring");
        number(out, "dash length", f.dash, 1.F, 20.F,
               "Length of the dashes, in pixels");
        number(out, "ground drop", f.drop_opacity, 0.F, 1.F,
               "Brightness of the dashed line from a light to the ground");
        number(out, "sun rays", f.sun_rays, 0.F, 3.F,
               "Size of the rays round a sun light");
        number(out, "direction line", f.direction_length, 0.F, 300.F,
               "Length of a sun's direction line, in pixels");
        number(out, "spot cone", f.spot_reach, 20.F, 400.F,
               "Length of a spot light's cone, in pixels");
    } else if (element == LookdevElement::gizmo) {
        auto &g = t.gizmo;
        colour(out, "X axis", g.x, "the X axis's line, ring and sweep");
        colour(out, "Y axis", g.y, "the Y axis's line, ring and sweep");
        colour(out, "Z axis", g.z, "the Z axis's line, ring and sweep");
        colour(out, "view ring", g.view,
               "free rotation's ring, round the view axis");
        number(out, "axis line width", g.axis_width, 0.2F, 6.F,
               "Thickness of the axis lines through the pivot, in pixels");
        number(out, "axis line opacity", g.axis_opacity, 0.F, 1.F,
               "Brightness of the axis lines with no axis chosen");
        number(out, "unchosen opacity", g.unchosen_opacity, 0.F, 1.F,
               "Brightness of every axis and ring other than the chosen "
               "one, once X, Y or Z picks one");
        number(out, "handle darkness", g.handle_dim, 0.1F, 1.F,
               "How much of its axis colour a handle shows at rest; lower "
               "is darker");
        number(out, "handle hover lift", g.handle_lift, 0.F, 1.F,
               "How far the handle under the pointer lightens toward "
               "white");
        number(out, "ring radius", g.ring_radius, 30.F, 240.F,
               "Size of the rotate rings, in pixels");
        number(out, "ring width", g.ring_width, 0.2F, 8.F,
               "Thickness of the rotate rings, in pixels");
        number(out, "chosen ring width", g.chosen_width, 0.2F, 10.F,
               "Thickness of the ring being turned about");
        number(out, "ring softness", g.ring_soft, 0.F, 4.F,
               "How far the lines' edges fade, in pixels");
        number(out, "chosen ring opacity", g.ring_opacity, 0.F, 1.F,
               "Brightness of the ring being turned about (the view ring "
               "when no axis is chosen)");
        number(out, "sweep fill", g.sweep_opacity, 0.F, 1.F,
               "How solid the wedge of the angle turned so far is");
        number(out, "spoke width", g.spoke_width, 0.2F, 6.F,
               "Thickness of the lines from the pivot to where the turn "
               "started and to where it is now");
        number(out, "spoke opacity", g.spoke_opacity, 0.F, 1.F,
               "Brightness of those lines");
        colour(out, "readout", g.label, "the angle and distance readouts");
        number(out, "readout size", g.label_size, 0.5F, 2.F,
               "Size of the angle and distance readouts");
        number(out, "readout gap", g.label_gap, 0.F, 80.F,
               "How far outside the ring (or past the move's end) the "
               "readout sits, in pixels");
        number(out, "readout backing", g.label_backing, 0.F, 1.F,
               "Darkness of the plate behind the readout; 0 is none");
        colour(out, "move line", g.trail,
               "the line from where a moved object was to where it is");
        number(out, "move line width", g.trail_width, 0.2F, 8.F,
               "Thickness of that line, in pixels");
        number(out, "move line opacity", g.trail_opacity, 0.F, 1.F,
               "Brightness of that line");
        number(out, "unit ticks", g.tick_length, 0.F, 30.F,
               "Length of the marks at every scene unit along the move, in "
               "pixels; 0 hides them");
        number(out, "tick width", g.tick_width, 0.2F, 6.F,
               "Thickness of those marks");
        number(out, "start ring", g.start_ring, 0.F, 30.F,
               "Size of the ring left where the move started, in pixels");
        number(out, "start ring opacity", g.start_opacity, 0.F, 1.F,
               "Brightness of that ring");
        colour(out, "scale up", g.grow,
               "the bounding box while Scale makes the object bigger");
        colour(out, "scale down", g.shrink,
               "the bounding box while Scale makes the object smaller");
        number(out, "scale box width", g.box_width, 0.2F, 8.F,
               "Thickness of the scaled bounding box, in pixels");
        number(out, "scale box opacity", g.box_opacity, 0.F, 1.F,
               "Brightness of the scaled bounding box");
        number(out, "rest box width", g.rest_width, 0.2F, 6.F,
               "Thickness of the box the object started as");
        number(out, "rest box opacity", g.rest_opacity, 0.F, 1.F,
               "Brightness of the box the object started as");
        number(out, "factor size", g.factor_size, 0.5F, 3.F,
               "Size of the scale factor shown at the box's centre");
    } else if (element == LookdevElement::islands) {
        auto &i = t.islands;
        number(out, "first hue", i.hue_start, 0.F, 360.F,
               "Where the islands' range of colours starts on the colour "
               "wheel");
        number(out, "hue range", i.hue_span, 0.F, 360.F,
               "How far round the wheel the islands' colours spread; small "
               "is calmer");
        number(out, "saturation", i.saturation, 0.F, 1.F,
               "How coloured the islands are; 0 is grey");
        number(out, "brightness", i.value, 0.F, 1.F,
               "How light the islands are");
        number(out, "fill opacity", i.fill_opacity, 0.F, 1.F,
               "How solid the islands' fill is in the UV atlas");
        number(out, "shading", i.shade_step, 0.F, 0.4F,
               "How much darker every second and third island is, so "
               "neighbours of one hue stay apart; 0 is even");
    }
    return out;
}

void apply_theme(const Theme &t) {
    const auto &u = t.panels;
    kCanvas = u.canvas;
    kSurface = u.surface;
    kElevated = u.elevated;
    kHighlight = u.highlight;
    kZebra = u.zebra;
    kBorder = u.border;
    kFg = u.text;
    kFgSecondary = u.text_secondary;
    kMuted = u.muted;
    kAccent = u.accent;
    kDanger = u.danger;
    kSuccess = u.success;
    kSelection = u.selection;
    kCornerScale = u.corner_scale;
    kPanelDim = u.panel_dim;
    kPanelOpacity = u.panel_opacity;
    const auto &v = t.viewport;
    kGridMinor = v.grid_minor;
    kGridMajor = v.grid_major;
    kGridLinePixels = v.grid_spacing;
    kAxisX = v.axis_x;
    kAxisY = v.axis_y;
    kAxisZ = v.axis_z;
    kOverlayInk = v.overlay_ink;
    kGlass = t.glass;
}

} // namespace formwright_viewport
