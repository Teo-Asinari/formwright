// Lookdev (F11 or Ctrl+Shift+L): one element of the look at a time, beside
// a panel of sliders for everything it reads from the theme. A change is
// live at once and saved to theme.json a moment later; slots 1-4 hold
// variants to flip between; C captures a screenshot and the exact theme to
// the theme folder, which is how a look is shared to be worked on.
#include "dcc/project.hpp"
#include "json_value.hpp"
#include "viewport_app.hpp"

#include <fstream>
#include <sstream>

namespace formwright_viewport {
namespace {

constexpr float kPanelWidth = 480.F;
constexpr float kRowHeight = 26.F;
constexpr float kHeader = 150.F;

struct LookdevLayout {
    float panel_x, rows_y, bar_x, bar_w, value_x;
    int visible_rows;
};
LookdevLayout lookdev_layout(int width, int height, bool left) {
    const float panel_x = left ? 0.F : static_cast<float>(width) - kPanelWidth;
    const float rows_y = kHeader;
    const float footer = 230.F;
    const int rows = std::max(
        1, static_cast<int>((static_cast<float>(height) - rows_y - footer) /
                            kRowHeight));
    return {panel_x, rows_y, panel_x + 222.F, 180.F, panel_x + 418.F, rows};
}

std::filesystem::path slot_path(int slot, bool logo = false) {
    return theme_folder() / ((logo ? "logo_slot" : "lookdev_slot") +
                             std::to_string(slot) + ".json");
}

} // namespace

void Viewport::toggle_lookdev() {
    lookdev_open = !lookdev_open;
    lookdev_dragging = false;
    if (lookdev_open) {
        lookdev_started = formwright_sdl::ticks();
        lookdev_islands_before = show_uv_islands;
        lookdev_atlas_before = static_cast<std::uint8_t>(atlas_view);
        enter_lookdev_element();
        say("Lookdev -- Tab switches element, F11 closes");
    } else {
        show_uv_islands = lookdev_islands_before;
        atlas_view = static_cast<AtlasView>(lookdev_atlas_before);
        restore_lookdev_cursor();
        flush_lookdev();
        say("Lookdev closed");
    }
}

// What an element needs on screen besides its sliders.
void Viewport::enter_lookdev_element() {
    lookdev_row = 0;
    lookdev_scroll = 0;
    const auto element = static_cast<LookdevElement>(lookdev_element);
    show_uv_islands =
        element == LookdevElement::islands ? true : lookdev_islands_before;
    // The sliders take the side the outliner and panels leave free.
    lookdev_panel_left = right_handed;
    // The save/exit dialog has nothing to ask about here; it shows a sample.
    if (element == LookdevElement::dialog && !confirm_open) {
        confirm_is_sculpt = false;
        confirm_reason = "Painting on this object has not been saved. Save it "
                         "before closing, or close without saving?";
        confirm_note.clear();
    }
    // A light's panel shows only while one is picked: pick the first light
    // (or camera) for as long as this element is up.
    restore_lookdev_cursor();
    if (element == LookdevElement::fixtures && !fixture_panel_open()) {
        const auto pickable = [&](dcc::PreviewObjectType type) {
            for (std::size_t i = 0; i < scene.objects.size(); ++i)
                if (scene.objects[i].type == type &&
                    (i >= object_deleted.size() || object_deleted[i] == 0))
                    return static_cast<int>(i);
            return -1;
        };
        int pick = pickable(dcc::PreviewObjectType::light);
        if (pick < 0)
            pick = pickable(dcc::PreviewObjectType::camera);
        if (pick >= 0) {
            lookdev_cursor_before = cursor;
            cursor = pick;
            if (fixture_dismissed == pick)
                fixture_dismissed = -1;
        } else {
            say("Lookdev: this scene has no light or camera to show the "
                "panel with -- Shift+A adds one");
        }
    }
    atlas_view = element == LookdevElement::atlas
                     ? AtlasView::docked
                     : static_cast<AtlasView>(lookdev_atlas_before);
    if (show_uv_islands || atlas_view != AtlasView::off)
        ensure_uv_layout();
}

void Viewport::restore_lookdev_cursor() {
    if (lookdev_cursor_before == -2)
        return;
    cursor = lookdev_cursor_before;
    lookdev_cursor_before = -2;
}

void Viewport::lookdev_changed() { lookdev_dirty_at = formwright_sdl::ticks(); }

// theme.json written once the sliders have been still for a moment, and
// the watcher told so it does not report the app's own write as an edit.
void Viewport::flush_lookdev() {
    if (lookdev_dirty_at == 0)
        return;
    lookdev_dirty_at = 0;
    const auto folder = theme_folder();
    if (folder.empty())
        return;
    std::ofstream(folder / "theme.json") << theme_to_json(theme);
    static_cast<void>(theme_watch.changed());
    if (logo_loaded)
        std::ofstream(folder / "logo.json") << logo_state_json();
    theme_error.clear();
}

bool Viewport::lookdev_key(int key, bool shift, bool ctrl) {
    const auto element = static_cast<LookdevElement>(lookdev_element);
    auto params = lookdev_params();
    const int count = static_cast<int>(params.size());
    const auto clamp_row = [&] {
        lookdev_row = std::clamp(lookdev_row, 0, std::max(count - 1, 0));
    };
    if (key == SDLK_ESCAPE || key == SDLK_F11) {
        toggle_lookdev();
    } else if (key == SDLK_TAB) {
        const int n = static_cast<int>(LookdevElement::count);
        lookdev_element = (lookdev_element + (shift ? n - 1 : 1)) % n;
        enter_lookdev_element();
    } else if (key == SDLK_UP || key == SDLK_k) {
        --lookdev_row;
        clamp_row();
    } else if (key == SDLK_DOWN || key == SDLK_j) {
        ++lookdev_row;
        clamp_row();
    } else if ((key == SDLK_LEFT || key == SDLK_RIGHT) && count > 0) {
        auto &p = params[static_cast<std::size_t>(lookdev_row)];
        const float sign = key == SDLK_LEFT ? -1.F : 1.F;
        // A fortieth of the range; Shift a fifth as much, Ctrl five times.
        const float step =
            (p.hi - p.lo) / 40.F * (shift ? 0.2F : 1.F) * (ctrl ? 5.F : 1.F);
        const float next =
            p.toggle ? (p.get() >= 0.5F ? 0.F : 1.F) : p.get() + sign * step;
        p.set(std::clamp(next, p.lo, p.hi));
        lookdev_changed();
    } else if (key == SDLK_r && count > 0) {
        // R resets the row, Shift+R the element, to the built-in defaults.
        if (element == LookdevElement::logo) {
            auto &values = current_logo_values();
            values = {};
            static_cast<void>(current_logo_values());
            lookdev_changed();
            return true;
        }
        Theme defaults;
        auto originals = theme_params(defaults, element);
        if (shift)
            for (std::size_t i = 0; i < params.size(); ++i)
                params[i].set(originals[i].get());
        else
            params[static_cast<std::size_t>(lookdev_row)].set(
                originals[static_cast<std::size_t>(lookdev_row)].get());
        lookdev_changed();
    } else if (element == LookdevElement::logo &&
               (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) &&
               !logo_designs.empty()) {
        const auto n = logo_designs.size();
        logo_design =
            (logo_design + (key == SDLK_LEFTBRACKET ? n - 1 : 1)) % n;
        lookdev_row = 0;
        lookdev_changed();
    } else if (element == LookdevElement::logo && key == SDLK_e) {
        export_logo();
    } else if (key >= static_cast<int>(SDLK_1) &&
               key <= static_cast<int>(SDLK_4)) {
        const int slot = key - '1' + 1;
        if (shift)
            save_lookdev_slot(slot);
        else
            load_lookdev_slot(slot);
    } else if (key == SDLK_c) {
        lookdev_capture = true;
    } else if (key == SDLK_p) {
        // The panel to the other side, so what it covered can be seen.
        lookdev_panel_left = !lookdev_panel_left;
    } else if (key == SDLK_h) {
        lookdev_panel_hidden = !lookdev_panel_hidden;
    }
    return true; // Lookdev owns the keyboard while it is open
}

void Viewport::save_lookdev_slot(int slot) {
    if (lookdev_element == static_cast<int>(LookdevElement::logo)) {
        std::ofstream(slot_path(slot, true)) << logo_state_json();
        say("Saved the logo to slot " + std::to_string(slot));
        return;
    }
    std::ofstream(slot_path(slot)) << theme_to_json(theme);
    lookdev_slot = slot;
    say("Saved the look to slot " + std::to_string(slot));
}

void Viewport::load_lookdev_slot(int slot) {
    const bool logo =
        lookdev_element == static_cast<int>(LookdevElement::logo);
    std::ifstream in(slot_path(slot, logo), std::ios::binary);
    if (!in) {
        say("Slot " + std::to_string(slot) + " is empty -- Shift+" +
            std::to_string(slot) + " saves to it");
        return;
    }
    std::ostringstream text;
    text << in.rdbuf();
    if (logo) {
        read_logo_state(text.str());
        lookdev_changed();
        say("Logo slot " + std::to_string(slot));
        return;
    }
    try {
        std::string notes;
        theme = theme_from_json(text.str(), Theme{}, notes);
        lookdev_slot = slot;
        lookdev_changed();
        say("Slot " + std::to_string(slot));
    } catch (const std::exception &error) {
        say_error("Slot " + std::to_string(slot) + ": " + error.what());
    }
}

// Mouse events while Lookdev is open: the panel's sliders take them; over
// the element itself they pass on, so a scene element can still be orbited.
bool Viewport::lookdev_mouse(const SDL_Event &event, int width, int height) {
    const auto layout = lookdev_layout(width, height, lookdev_panel_left);
    const auto point = [&](int x, int y) {
        int mx{}, my{};
        scale_mouse(x, y, mx, my);
        // scale_mouse already gives UI units (drawable_size is divided
        // by the UI scale).
        return std::array<float, 2>{static_cast<float>(mx),
                                    static_cast<float>(my)};
    };
    const auto element = static_cast<LookdevElement>(lookdev_element);
    auto params = lookdev_params();
    const auto set_from = [&](float x) {
        if (lookdev_row < 0 || lookdev_row >= static_cast<int>(params.size()))
            return;
        auto &p = params[static_cast<std::size_t>(lookdev_row)];
        const float t =
            std::clamp((x - layout.bar_x) / layout.bar_w, 0.F, 1.F);
        p.set(p.toggle ? (t >= 0.5F ? 1.F : 0.F) : p.lo + t * (p.hi - p.lo));
        lookdev_changed();
    };
    if (event.type == SDL_MOUSEBUTTONUP) {
        const bool was = lookdev_dragging;
        lookdev_dragging = false;
        return was;
    }
    if (event.type == SDL_MOUSEMOTION) {
        if (!lookdev_dragging)
            return false;
        set_from(point(formwright_sdl::motion_x(event),
                       formwright_sdl::motion_y(event))[0]);
        return true;
    }
    if (event.type == SDL_MOUSEWHEEL) {
        int mx{}, my{};
        formwright_sdl::mouse_state(&mx, &my);
        const float x = point(mx, my)[0];
        if (lookdev_panel_hidden || x < layout.panel_x ||
            x > layout.panel_x + kPanelWidth)
            return false;
        lookdev_scroll =
            std::max(0, lookdev_scroll -
                            static_cast<int>(formwright_sdl::wheel_y(event)));
        return true;
    }
    if (event.type != SDL_MOUSEBUTTONDOWN)
        return false;
    const auto p =
        point(formwright_sdl::button_x(event), formwright_sdl::button_y(event));
    if (lookdev_panel_hidden || p[0] < layout.panel_x ||
        p[0] > layout.panel_x + kPanelWidth)
        return element == LookdevElement::loading;
    const int row =
        static_cast<int>((p[1] - layout.rows_y) / kRowHeight) + lookdev_scroll;
    if (p[1] >= layout.rows_y && row >= 0 &&
        row < static_cast<int>(params.size())) {
        lookdev_row = row;
        if (p[0] >= layout.bar_x - 6.F &&
            p[0] <= layout.bar_x + layout.bar_w + 6.F) {
            lookdev_dragging = true;
            set_from(p[0]);
        }
    }
    return true;
}

void Viewport::draw_lookdev(int width, int height) {
    if (lookdev_dirty_at != 0 && !lookdev_dragging &&
        formwright_sdl::ticks() - lookdev_dirty_at > 300)
        flush_lookdev();
    const auto element = static_cast<LookdevElement>(lookdev_element);
    const auto layout = lookdev_layout(width, height, lookdev_panel_left);
    // The element gets the whole window when the panel is hidden or on the
    // left, and the part left of the panel otherwise.
    const float region =
        lookdev_panel_left || lookdev_panel_hidden ? 0.F : layout.panel_x;
    if (element == LookdevElement::loading) {
        const auto since = formwright_sdl::ticks() - lookdev_started;
        LoadingBar bar;
        bar.to = static_cast<float>(since % 4000) / 4000.F;
        draw_loading_card("Opening Example.andcc", "Reading the scene", bar,
                          std::to_string(since / 1000 % 4) +
                              " s   Esc cancels",
                          width, height, region);
    }
    if (element == LookdevElement::logo) {
        scan_logo_designs();
        draw_logo_element(region, width, height);
    }
    if (lookdev_panel_hidden) {
        std::vector<UiVertex> hint;
        ui_text(hint, 16.F, static_cast<float>(height) - 30.F,
                "Lookdev panel hidden -- H shows it", kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b, 0.8F, 0.8F);
        draw_ui_batch(hint, width, height);
        return;
    }
    std::vector<UiVertex> ui;
    const float px = layout.panel_x;
    const auto h = static_cast<float>(height);
    ui_rect(ui, px, 0.F, kPanelWidth, h, kElevated.r, kElevated.g, kElevated.b,
            0.94F, 2.F);
    ui_rect(ui, px, 0.F, 1.F, h, 1.F, 1.F, 1.F, 0.06F);
    ui_text(ui, px + 20.F, 16.F, "Lookdev", kFg.r, kFg.g, kFg.b, 1.F, 1.1F);
    std::string subtitle = lookdev_element_name(element);
    if (element == LookdevElement::logo && !logo_designs.empty())
        subtitle += ":  " + logo_designs[logo_design].name + "   ([ ])";
    draw_lookdev_metrics(ui, px + 20.F, 70.F, kPanelWidth - 40.F);
    ui_text(ui, px + 20.F, 44.F, subtitle + "   (Tab)", kFgSecondary.r,
            kFgSecondary.g, kFgSecondary.b, 0.8F, 0.85F);
    auto params = lookdev_params();
    const int count = static_cast<int>(params.size());
    // Keep the selected row in view.
    if (lookdev_row < lookdev_scroll)
        lookdev_scroll = lookdev_row;
    if (lookdev_row >= lookdev_scroll + layout.visible_rows)
        lookdev_scroll = lookdev_row - layout.visible_rows + 1;
    lookdev_scroll = std::clamp(lookdev_scroll, 0,
                                std::max(0, count - layout.visible_rows));
    for (int r = 0; r < layout.visible_rows; ++r) {
        const int i = r + lookdev_scroll;
        if (i >= count)
            break;
        const auto &p = params[static_cast<std::size_t>(i)];
        const float y = layout.rows_y + static_cast<float>(r) * kRowHeight;
        const bool picked = i == lookdev_row;
        if (picked)
            ui_round_rect(ui, px + 10.F, y - 3.F, kPanelWidth - 20.F,
                          kRowHeight - 2.F, 6.F, 1.F, 1.F, 1.F, 0.07F);
        const Rgb tint = picked ? kFg : kFgSecondary;
        ui_text(ui, px + 20.F, y + 1.F, p.label, tint.r, tint.g, tint.b,
                picked ? 1.F : 0.75F, 0.8F);
        const float t =
            p.hi > p.lo
                ? std::clamp((p.get() - p.lo) / (p.hi - p.lo), 0.F, 1.F)
                : 0.F;
        const float bar_y = y + 8.F;
        ui_round_rect(ui, layout.bar_x, bar_y, layout.bar_w, 4.F, 2.F, 1.F,
                      1.F, 1.F, 0.10F);
        ui_round_rect(ui, layout.bar_x, bar_y, layout.bar_w * t, 4.F, 2.F,
                      kAccent.r, kAccent.g, kAccent.b, picked ? 0.95F : 0.6F);
        ui_round_rect(ui, layout.bar_x + layout.bar_w * t - 5.F, bar_y - 3.F,
                      10.F, 10.F, 5.F, 1.F, 1.F, 1.F, picked ? 1.F : 0.6F);
        char value[32];
        if (p.toggle)
            std::snprintf(value, sizeof value, "%s",
                          p.get() >= 0.5F ? "on" : "off");
        else if (p.hi - p.lo >= 20.F)
            std::snprintf(value, sizeof value, "%.0f",
                          static_cast<double>(p.get()));
        else
            std::snprintf(value, sizeof value, "%.2f",
                          static_cast<double>(p.get()));
        ui_text(ui, layout.value_x, y + 1.F, value, tint.r, tint.g, tint.b,
                0.9F, 0.8F);
    }
    // What the picked row does, then slots, keys, and whatever the theme
    // last said.
    float fy = h - 160.F;
    if (lookdev_row >= 0 && lookdev_row < count) {
        const auto &help = params[static_cast<std::size_t>(lookdev_row)].help;
        // Two lines at most, wrapped at a word.
        const float wrap = kPanelWidth - 40.F;
        std::string first = help, second;
        while (text_width(first, 0.76F) > wrap) {
            const auto space = first.rfind(' ');
            if (space == std::string::npos)
                break;
            second =
                first.substr(space + 1) + (second.empty() ? "" : " ") + second;
            first.resize(space);
        }
        ui_text(ui, px + 20.F, fy - 52.F, first, kFg.r, kFg.g, kFg.b, 0.85F,
                0.76F);
        ui_text(ui, px + 20.F, fy - 32.F, clip_text(second, wrap, 0.76F),
                kFg.r, kFg.g, kFg.b, 0.85F, 0.76F);
    }
    std::string slots = "slots  ";
    for (int s = 1; s <= 4; ++s) {
        std::error_code error;
        const bool used = std::filesystem::exists(
            slot_path(s, element == LookdevElement::logo), error);
        slots += std::to_string(s) + (s == lookdev_slot ? "[*] "
                                      : used            ? "[.] "
                                                        : "[ ] ");
    }
    ui_text(ui, px + 20.F, fy, slots, kFg.r, kFg.g, kFg.b, 0.9F, 0.8F);
    fy += 26.F;
    for (const char *help :
         {"up/down pick   left/right change (Shift fine, Ctrl coarse)",
          "drag a slider   R reset  Shift+R reset all",
          "1-4 load slot   Shift+1-4 save   C capture",
          element == LookdevElement::logo
              ? "[ ] design   E export PNG + ICO   P / H panel"
              : "P panel to the other side   H hide it"}) {
        ui_text(ui, px + 20.F, fy, help, kMuted.r, kMuted.g, kMuted.b, 1.F,
                0.72F);
        fy += 20.F;
    }
    const std::string logo_error =
        element == LookdevElement::logo && !logo_designs.empty()
            ? logo_designs[logo_design].error
            : std::string();
    const std::string note = !logo_error.empty()     ? logo_error
                             : !shader_error.empty() ? shader_error
                             : !theme_error.empty()  ? theme_error
                             : formwright_sdl::ticks() < paint_note_until
                                 ? paint_note
                                 : "F11 or Esc closes";
    ui_text(ui, px + 20.F, fy + 4.F,
            clip_text(note, kPanelWidth - 40.F, 0.72F), kFgSecondary.r,
            kFgSecondary.g, kFgSecondary.b, 0.9F, 0.72F);
    draw_ui_batch(ui, width, height);
}

// The back buffer as it is about to be shown, and the theme that drew it,
// for whoever is helping with the look.
void Viewport::capture_lookdev() {
    lookdev_capture = false;
    const auto folder = theme_folder();
    if (folder.empty())
        return;
    write_frame_png(folder / "lookdev_capture.png");
    std::ofstream(folder / "lookdev_capture.json") << theme_to_json(theme);
    say("Captured to " + (folder / "lookdev_capture.png").string());
}

void Viewport::write_frame_png(const std::filesystem::path &path) {
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    const auto w = static_cast<std::size_t>(fb_w);
    const auto h = static_cast<std::size_t>(fb_h);
    std::vector<std::uint8_t> pixels(w * h * 4), flipped(w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, fb_w, fb_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    for (std::size_t y = 0; y < h; ++y)
        std::copy_n(&pixels[(h - 1 - y) * w * 4], w * 4, &flipped[y * w * 4]);
    for (std::size_t i = 3; i < flipped.size(); i += 4)
        flipped[i] = 255;
    const auto png = dcc::encode_png_rgba8(
        static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), flipped);
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char *>(png.data()),
               static_cast<std::streamsize>(png.size()));
}

// --- the Logo element -----------------------------------------------------

std::vector<ThemeParam> Viewport::lookdev_params() {
    const auto element = static_cast<LookdevElement>(lookdev_element);
    if (element != LookdevElement::logo)
        return theme_params(theme, element);
    scan_logo_designs();
    std::vector<ThemeParam> out;
    if (logo_designs.empty())
        return out;
    auto &values = current_logo_values();
    for (const auto &p : logo_designs[logo_design].params) {
        if (p.colour) {
            theme_colour_params(out, p.label, values.colours[p.name],
                                p.help.empty() ? p.label : p.help);
            continue;
        }
        float &v = values.numbers[p.name];
        out.push_back({p.label, p.lo, p.hi, [&v] { return v; },
                       [&v](float x) { v = x; }, false, p.help});
    }
    return out;
}

// The current design's values, any it lacks filled from its defaults.
LogoValues &Viewport::current_logo_values() {
    const auto &design = logo_designs[logo_design];
    auto &values = logo_values[design.name];
    for (const auto &p : design.params) {
        if (p.colour)
            values.colours.try_emplace(p.name, p.initial_colour);
        else
            values.numbers.try_emplace(p.name, p.initial);
    }
    return values;
}

// The built-in design and logos/*.frag, re-read when a file changes; a file
// that will not compile keeps its last program and shows the compiler.
void Viewport::scan_logo_designs() {
    const auto now = formwright_sdl::ticks();
    if (!logo_designs.empty() && now - logo_scanned < 500)
        return;
    logo_scanned = now;
    const auto compile = [&](LogoDesign &d) {
        d.params = parse_logo_params(d.source);
        try {
            const auto fragment = logo_fragment(d.source);
            const GLuint program = glass_card_program(fragment.c_str());
            if (d.program != 0)
                glDeleteProgram(d.program);
            d.program = program;
            d.error.clear();
        } catch (const std::exception &error) {
            std::string message = error.what();
            d.error = d.name + ".frag: " +
                      message.substr(0, message.find_first_of("\r\n"));
        }
    };
    if (logo_designs.empty()) {
        LogoDesign builtin;
        builtin.name = "formwright";
        builtin.source = builtin_logo_source();
        compile(builtin);
        logo_designs.push_back(std::move(builtin));
    }
    const auto folder = theme_folder() / "logos";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    std::vector<std::filesystem::path> files;
    for (const auto &entry :
         std::filesystem::directory_iterator(folder, error))
        if (entry.path().extension() == ".frag")
            files.push_back(entry.path());
    std::ranges::sort(files);
    const auto active = logo_designs[logo_design].name;
    std::vector<LogoDesign> next;
    next.push_back(std::move(logo_designs.front()));
    for (const auto &path : files) {
        const auto written = std::filesystem::last_write_time(path, error);
        auto it = std::ranges::find(logo_designs, path, &LogoDesign::path);
        LogoDesign d;
        if (it != logo_designs.end())
            d = std::move(*it);
        if (d.path.empty() || d.written != written) {
            std::ifstream in(path, std::ios::binary);
            std::ostringstream text;
            text << in.rdbuf();
            d.name = path.stem().string();
            d.path = path;
            d.written = written;
            d.source = text.str();
            compile(d);
        }
        next.push_back(std::move(d));
    }
    for (auto &old : logo_designs)
        if (old.program != 0 && std::ranges::none_of(next, [&](auto &d) {
                return d.program == old.program;
            }))
            glDeleteProgram(old.program);
    logo_designs = std::move(next);
    logo_design = 0;
    for (std::size_t i = 0; i < logo_designs.size(); ++i)
        if (logo_designs[i].name == active)
            logo_design = i;
    if (!logo_loaded) {
        logo_loaded = true;
        std::ifstream in(theme_folder() / "logo.json", std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        if (in)
            read_logo_state(text.str());
    }
}

std::string Viewport::logo_state_json() const {
    namespace json = dcc::json;
    auto root = json::Value::object();
    if (!logo_designs.empty())
        root.set("design", json::Value::of(logo_designs[logo_design].name));
    auto all = json::Value::object();
    for (const auto &[name, values] : logo_values) {
        auto one = json::Value::object();
        for (const auto &[key, v] : values.numbers)
            one.set(key, json::Value::of(static_cast<double>(v)));
        for (const auto &[key, c] : values.colours) {
            char hex[8];
            const auto byte = [](float x) {
                return static_cast<int>(
                    std::lround(std::clamp(x, 0.F, 1.F) * 255.F));
            };
            std::snprintf(hex, sizeof hex, "#%02X%02X%02X", byte(c.r),
                          byte(c.g), byte(c.b));
            one.set(key, json::Value::of(std::string(hex)));
        }
        all.set(name, std::move(one));
    }
    root.set("values", std::move(all));
    return json::dump(root, 2) + "\n";
}

void Viewport::read_logo_state(const std::string &text) {
    namespace json = dcc::json;
    try {
        const auto root = json::parse(text, "logo.json");
        if (const auto *values = root.get("values"))
            for (const auto &[name, one] : values->members)
                for (const auto &[key, v] : one.members) {
                    if (v.kind == json::Kind::number)
                        logo_values[name].numbers[key] =
                            static_cast<float>(v.number);
                    else if (v.kind == json::Kind::string &&
                             v.text.size() == 7 && v.text[0] == '#')
                        logo_values[name].colours[key] = {
                            static_cast<float>(
                                std::stoi(v.text.substr(1, 2), nullptr, 16)) /
                                255.F,
                            static_cast<float>(
                                std::stoi(v.text.substr(3, 2), nullptr, 16)) /
                                255.F,
                            static_cast<float>(
                                std::stoi(v.text.substr(5, 2), nullptr, 16)) /
                                255.F};
                }
        if (const auto *design = root.get("design"))
            for (std::size_t i = 0; i < logo_designs.size(); ++i)
                if (logo_designs[i].name == design->text)
                    logo_design = i;
    } catch (const std::exception &error) {
        say_error(std::string("logo.json: ") + error.what());
    }
}

// One logo, its square at (x, y) and `size` across in UI units, y down;
// `height` is the window's in the same units.
void Viewport::draw_logo(const LogoDesign &design, const LogoValues &values,
                         float x, float y, float size, int height) {
    if (design.program == 0)
        return;
    const float to_fb = ui_scale;
    const float fb_size = size * to_fb;
    const float fb_x = x * to_fb;
    const float fb_y = (static_cast<float>(height) - y - size) * to_fb;
    glUseProgram(design.program);
    glUniform4f(glGetUniformLocation(design.program, "logo_rect"), fb_x, fb_y,
                fb_size, 0.F);
    glUniform1f(glGetUniformLocation(design.program, "logo_px"),
                2.F / std::max(fb_size, 1.F));
    for (const auto &[name, v] : values.numbers)
        glUniform1f(glGetUniformLocation(design.program, name.c_str()), v);
    for (const auto &[name, c] : values.colours)
        glUniform3f(glGetUniformLocation(design.program, name.c_str()), c.r,
                    c.g, c.b);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(glass_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

// A large logo on the dark ground, and a row at the sizes it is used at --
// on dark, then on light -- so it can be judged where it will be seen.
void Viewport::draw_logo_element(float region_width, int width, int height) {
    if (logo_designs.empty())
        return;
    const float w =
        region_width > 0.F ? region_width : static_cast<float>(width);
    const auto h = static_cast<float>(height);
    std::vector<UiVertex> ground;
    ui_rect(ground, 0.F, 0.F, w, h, kCanvas.r, kCanvas.g, kCanvas.b, 0.5F,
            2.F);
    const float strip_y = h - 190.F;
    ui_rect(ground, 0.F, strip_y + 86.F, w, 104.F, 0.95F, 0.95F, 0.96F, 1.F);
    draw_ui_batch(ground, width, height);
    const auto &design = logo_designs[logo_design];
    const auto &values = current_logo_values();
    const float big = std::min(w - 80.F, strip_y - 80.F);
    draw_logo(design, values, (w - big) * 0.5F, 40.F, big, height);
    const float sizes[]{128.F, 64.F, 48.F, 32.F, 24.F, 16.F};
    for (int band = 0; band < 2; ++band) {
        float x = 40.F;
        const float row_y = strip_y + static_cast<float>(band) * 96.F;
        for (const float s : sizes) {
            const float shown = std::min(s, 80.F); // 128 shown at 80 here
            draw_logo(design, values, x, row_y + (80.F - shown) * 0.5F, shown,
                      height);
            x += shown + 24.F;
        }
    }
}

// The current design at 512 as a PNG, and at 16 to 256 as an ICO, in
// logo_export/ in the theme folder.
void Viewport::export_logo() {
    if (logo_designs.empty() || logo_designs[logo_design].program == 0) {
        say("This logo does not compile; nothing to export");
        return;
    }
    const auto &design = logo_designs[logo_design];
    const auto &values = current_logo_values();
    const auto render = [&](int size) {
        GLuint fbo = 0, tex = 0;
        make_color_target(fbo, tex, size, size);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, size, size);
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(design.program);
        glUniform4f(glGetUniformLocation(design.program, "logo_rect"), 0.F,
                    0.F, static_cast<float>(size), 0.F);
        glUniform1f(glGetUniformLocation(design.program, "logo_px"),
                    2.F / static_cast<float>(size));
        for (const auto &[name, v] : values.numbers)
            glUniform1f(glGetUniformLocation(design.program, name.c_str()), v);
        for (const auto &[name, c] : values.colours)
            glUniform3f(glGetUniformLocation(design.program, name.c_str()),
                        c.r, c.g, c.b);
        glDisable(GL_BLEND);
        glBindVertexArray(glass_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        const auto n = static_cast<std::size_t>(size);
        std::vector<std::uint8_t> pixels(n * n * 4), rows(n * n * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE,
                     pixels.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &tex);
        // Flipped to top-down, and to straight alpha as PNG keeps it.
        for (std::size_t y = 0; y < n; ++y)
            for (std::size_t x = 0; x < n * 4; x += 4) {
                const auto *src = &pixels[(n - 1 - y) * n * 4 + x];
                auto *dst = &rows[y * n * 4 + x];
                const float a = static_cast<float>(src[3]) / 255.F;
                for (int c = 0; c < 3; ++c) {
                    const float straight =
                        a > 0.F ? static_cast<float>(src[c]) / a : 0.F;
                    dst[c] = static_cast<std::uint8_t>(
                        std::min(255.F, std::round(straight)));
                }
                dst[3] = src[3];
            }
        return dcc::encode_png_rgba8(static_cast<std::uint32_t>(size),
                                     static_cast<std::uint32_t>(size), rows);
    };
    const auto folder = theme_folder() / "logo_export";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const auto write = [&](const std::filesystem::path &path,
                           const std::vector<std::uint8_t> &bytes) {
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    };
    write(folder / (design.name + ".png"), render(512));
    std::vector<std::pair<int, std::vector<std::uint8_t>>> icons;
    for (const int s : {16, 24, 32, 48, 64, 128, 256})
        icons.emplace_back(s, render(s));
    write(folder / (design.name + ".ico"), ico_from_pngs(icons));
    std::ofstream(folder / (design.name + ".json")) << logo_state_json();
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    glViewport(0, 0, fb_w, fb_h);
    say("Exported " + design.name + ".png and .ico to " + folder.string());
}

// Frame time, frame rate and GPU time per pass, with the last two seconds
// of frame times as a graph against the 60 and 30 fps lines.
void Viewport::draw_lookdev_metrics(std::vector<UiVertex> &ui, float x,
                                    float y, float w) {
    const std::size_t n = frame_ms_history.size();
    const std::size_t filled = std::min(frame_ms_at, n);
    float total = 0.F, worst = 0.F;
    for (std::size_t i = 0; i < filled; ++i) {
        total += frame_ms_history[i];
        worst = std::max(worst, frame_ms_history[i]);
    }
    const float mean = filled > 0 ? total / static_cast<float>(filled) : 0.F;
    char line[160];
    std::snprintf(
        line, sizeof line,
        "%.1f ms  %.0f fps   worst %.0f ms   GPU scene %.2f  ui %.2f",
        static_cast<double>(mean),
        static_cast<double>(mean > 0.F ? 1000.F / mean : 0.F),
        static_cast<double>(worst), static_cast<double>(scene_timer.ms()),
        static_cast<double>(ui_timer.ms()));
    ui_text(ui, x, y, clip_text(line, w, 0.72F), kFgSecondary.r,
            kFgSecondary.g, kFgSecondary.b, 0.9F, 0.72F);
    // Where the scene's GPU time goes.
    std::snprintf(line, sizeof line,
                  "scene: prep %.1f  meshes %.1f  outline %.1f  sculpt %.1f  "
                  "grid %.1f  overlays %.1f",
                  static_cast<double>(scene_marks.span(0)),
                  static_cast<double>(scene_marks.span(1)),
                  static_cast<double>(scene_marks.span(2)),
                  static_cast<double>(scene_marks.span(3)),
                  static_cast<double>(scene_marks.span(4)),
                  static_cast<double>(scene_marks.span(5)));
    ui_text(ui, x, y + 18.F, clip_text(line, w, 0.66F), kMuted.r, kMuted.g,
            kMuted.b, 0.9F, 0.66F);
    // The graph: 0 to 50 ms, newest on the right.
    const float gy = y + 40.F, gh = 30.F;
    ui_rect(ui, x, gy, w, gh, 1.F, 1.F, 1.F, 0.04F);
    const auto at = [&](float ms) {
        return gy + gh - std::clamp(ms / 50.F, 0.F, 1.F) * gh;
    };
    ui_rect(ui, x, at(16.7F), w, 1.F, 0.4F, 0.8F, 0.5F, 0.35F);
    ui_rect(ui, x, at(33.3F), w, 1.F, 0.9F, 0.6F, 0.3F, 0.35F);
    const float bar = w / static_cast<float>(n);
    for (std::size_t i = 0; i < filled; ++i) {
        const std::size_t age = filled - 1 - i;
        const float ms = frame_ms_history[(frame_ms_at - 1 - age) % n];
        const float top = at(ms);
        const bool slow = ms > 33.3F;
        ui_rect(ui, x + static_cast<float>(n - 1 - age) * bar, top,
                std::max(bar - 0.5F, 0.5F), gy + gh - top,
                slow ? kDanger.r : kAccent.r, slow ? kDanger.g : kAccent.g,
                slow ? kDanger.b : kAccent.b, 0.8F);
    }
}

} // namespace formwright_viewport
