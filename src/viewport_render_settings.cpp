#include "viewport_app.hpp"

namespace formwright_viewport {
namespace {

constexpr float kRowHeight = 29.F;
constexpr float kRowsTop = 68.F;
constexpr float kFooter = 48.F;

struct Layout {
    float x{}, y{}, w{}, h{};
    int capacity{};
};

Layout layout(int width, int height, int rows) {
    const float w = std::min(590.F, std::max(240.F, float(width) - 32.F));
    const float available = std::max(160.F, float(height) - 76.F);
    const int capacity = std::max(
        1, std::min(rows, static_cast<int>((available - kRowsTop - kFooter) /
                                           kRowHeight)));
    const float h = kRowsTop + float(capacity) * kRowHeight + kFooter;
    return {(float(width) - w) * 0.5F, (float(height) - h) * 0.5F, w, h,
            capacity};
}

} // namespace

bool Viewport::render_settings_key(SDL_Keycode key, bool shift) {
    static_cast<void>(shift);
    if (!console_open || console_kind != 5 || render_view_open)
        return false;
    if (key == SDLK_ESCAPE) {
        console_open = false;
        return true;
    }
    if (key == SDLK_j || key == SDLK_DOWN || key == SDLK_k || key == SDLK_UP) {
        render_menu.move(key == SDLK_j || key == SDLK_DOWN ? 1 : -1);
        return true;
    }
    const auto rows = render_menu.rows();
    const auto row = rows[static_cast<std::size_t>(render_menu.selected)];
    const bool less = key == SDLK_h || key == SDLK_LEFT;
    const bool more = key == SDLK_l || key == SDLK_RIGHT;
    const bool enter = key == SDLK_RETURN || key == SDLK_KP_ENTER;
    if (!less && !more && !enter && key != SDLK_SPACE)
        return false;
    if (row.setting < 0) {
        const bool open =
            render_menu.expanded[static_cast<std::size_t>(row.group)];
        render_menu.set_expanded(less ? false : more ? true : !open);
    } else if (less || more || enter) {
        adjust_render_setting(row.setting, less ? -1 : 1);
    }
    return true;
}

bool Viewport::render_settings_mouse(const SDL_Event &event) {
    if (!console_open || console_kind != 5 || render_view_open)
        return false;
    if (event.type == SDL_MOUSEWHEEL) {
        render_menu.move(formwright_sdl::wheel_y(event) > 0.F ? -1 : 1);
        return true;
    }
    if (event.type == SDL_MOUSEMOTION || event.type == SDL_MOUSEBUTTONUP)
        return true;
    if (event.type != SDL_MOUSEBUTTONDOWN)
        return false;
    if (event.button.button != SDL_BUTTON_LEFT)
        return true;
    int mx{}, my{}, width{}, height{};
    scale_mouse(formwright_sdl::button_x(event), formwright_sdl::button_y(event),
                mx, my);
    drawable_size(width, height);
    const auto rows = render_menu.rows();
    const auto box = layout(width, height, static_cast<int>(rows.size()));
    render_menu.ensure_visible(box.capacity);
    const float x = static_cast<float>(mx), y = static_cast<float>(my);
    if (x < box.x || x > box.x + box.w || y < box.y || y > box.y + box.h) {
        console_open = false;
        return true;
    }
    if (y < box.y + 44.F && x > box.x + box.w - 48.F) {
        console_open = false;
        return true;
    }
    if (y >= box.y + box.h - kFooter && x > box.x + box.w - 160.F) {
        open_render_view();
        return true;
    }
    const int hit = static_cast<int>((y - box.y - kRowsTop) / kRowHeight);
    if (y < box.y + kRowsTop || hit < 0 || hit >= box.capacity)
        return true;
    render_menu.selected = hit + render_menu.scroll;
    const auto row = rows[static_cast<std::size_t>(render_menu.selected)];
    if (row.setting < 0) {
        render_menu.set_expanded(
            !render_menu.expanded[static_cast<std::size_t>(row.group)]);
    } else if (x > box.x + box.w * 0.48F) {
        const bool less = x > box.x + box.w - 65.F && x < box.x + box.w - 37.F;
        adjust_render_setting(row.setting, less ? -1 : 1);
    }
    return true;
}

void Viewport::draw_render_settings(std::vector<UiVertex> &ui, int width,
                                    int height) {
    const auto rows = render_menu.rows();
    const auto box = layout(width, height, static_cast<int>(rows.size()));
    render_menu.ensure_visible(box.capacity);
    ui_rect(ui, 0.F, 0.F, float(width), float(height), 0.F, 0.F, 0.F, 0.42F);
    ui_glass_quad(ui, box.x, box.y, box.w, box.h, 9.F, kSurface.r, kSurface.g, kSurface.b, 0.5F);
    ui_text(ui, box.x + 20.F, box.y + 16.F, "Render Settings", kFg.r, kFg.g,
            kFg.b, 1.F, 1.05F);
    ui_text(ui, box.x + 20.F, box.y + 43.F, "Click section titles to fold",
            kMuted.r, kMuted.g, kMuted.b, 1.F, 0.73F);
    ui_text(ui, box.x + box.w - 31.F, box.y + 16.F, "x", kMuted.r, kMuted.g,
            kMuted.b, 1.F, 0.9F);
    for (int i = 0; i < box.capacity; ++i) {
        const int index = i + render_menu.scroll;
        const auto row = rows[static_cast<std::size_t>(index)];
        const float y = box.y + kRowsTop + float(i) * kRowHeight;
        const bool active = index == render_menu.selected;
        if (active)
            ui_round_rect(ui, box.x + 10.F, y - 4.F, box.w - 20.F,
                          kRowHeight - 2.F, 4.F, kHighlight.r, kHighlight.g,
                          kHighlight.b, 0.5F, 2.F);
        if (row.setting < 0) {
            const auto group = static_cast<std::size_t>(row.group);
            const auto &section = dcc::render_menu_groups()[group];
            ui_chevron(ui, box.x + 26.F, y - 3.F + (kRowHeight - 5.F) * 0.5F,
                       render_menu.expanded[group], kMuted);
            ui_text(ui, box.x + 43.F, y, std::string(section.name), kFg.r,
                    kFg.g, kFg.b, 1.F, 0.9F);
            const auto count = std::to_string(section.settings.size());
            ui_text(ui, box.x + box.w - 32.F, y, count, kMuted.r, kMuted.g,
                    kMuted.b, 1.F, 0.75F);
            continue;
        }
        const auto full = render_setting_label(row.setting);
        const auto colon = full.find(":  ");
        const auto label = full.substr(0, colon);
        const auto value =
            colon == std::string::npos ? "" : full.substr(colon + 3);
        const float vx = box.x + box.w * 0.48F;
        ui_text(ui, box.x + 43.F, y, clip_text(label, vx - box.x - 55.F, 0.8F),
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.8F);
        ui_round_rect(ui, vx, y - 3.F, box.x + box.w - vx - 18.F,
                      kRowHeight - 5.F, 3.F, kCanvas.r, kCanvas.g, kCanvas.b,
                      0.5F, 2.F);
        ui_text(ui, vx + 9.F, y,
                clip_text(value, box.x + box.w - vx - 86.F, 0.8F), kFg.r,
                kFg.g, kFg.b, 1.F, 0.8F);
        const float mid = y - 3.F + (kRowHeight - 5.F) * 0.5F;
        ui_chevron_left(ui, box.x + box.w - 54.F, mid, kMuted);
        ui_chevron(ui, box.x + box.w - 28.F, mid, false, kMuted);
    }
    if (static_cast<int>(rows.size()) > box.capacity) {
        const float track = float(box.capacity) * kRowHeight;
        const float thumb = track * float(box.capacity) / float(rows.size());
        const float offset =
            track * float(render_menu.scroll) / float(rows.size());
        ui_rect(ui, box.x + box.w - 6.F, box.y + kRowsTop + offset, 3.F, thumb,
                kMuted.r, kMuted.g, kMuted.b, 0.65F);
    }
    const float fy = box.y + box.h - 34.F;
    ui_text(ui, box.x + 20.F, fy + 3.F, "j/k navigate  h/l change  Enter fold",
            kMuted.r, kMuted.g, kMuted.b, 1.F, 0.68F);
    ui_round_rect(ui, box.x + box.w - 153.F, fy - 3.F, 135.F, 29.F, 4.F,
                  kHighlight.r, kHighlight.g, kHighlight.b, 0.5F, 2.F);
    ui_text(ui, box.x + box.w - 138.F, fy + 3.F, "F12  Render", kFg.r, kFg.g,
            kFg.b, 1.F, 0.8F);
}

} // namespace formwright_viewport
