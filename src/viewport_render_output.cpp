#include "viewport_app.hpp"

namespace formwright_viewport {
namespace {
constexpr float kHeaderHeight = 48.F;
constexpr float kButtonX = 12.F, kButtonY = 8.F, kButtonHeight = 30.F;
constexpr float kMenuY = 44.F, kRowHeight = 44.F, kPadding = 6.F;

float button_width(int width) {
    return std::min(280.F, std::max(120.F, static_cast<float>(width) - 24.F));
}
float menu_width(int width) {
    return std::min(400.F, std::max(120.F, static_cast<float>(width) - 24.F));
}

// While a compositor node is previewed: one chip per output it has, when
// it has more than one, then Result, right-aligned in the header.
struct PreviewChip {
    float x{}, w{};
    std::string label;
    int output = -1; // -1: the Composite result
};
std::vector<PreviewChip> preview_chips(const std::vector<std::string> &labels,
                                       int width) {
    std::vector<PreviewChip> chips;
    // The output chips only while they fit beside the Output button; a
    // click on an output row in the node picks one either way.
    float room = static_cast<float>(width) - 12.F - button_width(width) -
                 24.F - text_width("Show Result", 0.8F) - 26.F;
    if (labels.size() > 1)
        for (std::size_t i = 0; i < labels.size(); ++i)
            room -= text_width(labels[i], 0.8F) + 26.F;
    if (labels.size() > 1 && room >= 0.F)
        for (std::size_t i = 0; i < labels.size(); ++i)
            chips.push_back({0.F, 0.F, labels[i], static_cast<int>(i)});
    chips.push_back({0.F, 0.F, "Show Result", -1});
    float x = static_cast<float>(width) - 12.F;
    for (auto c = chips.rbegin(); c != chips.rend(); ++c) {
        c->w = text_width(c->label, 0.8F) + 20.F;
        x -= c->w;
        c->x = x;
        x -= 6.F;
    }
    return chips;
}
} // namespace

bool Viewport::render_output_menu_event(const SDL_Event &event) {
    if (!render_view_open)
        return false;
    const bool compositor = composite_graph != nullptr;
    const auto viewers = composite_graph
                             ? dcc::composite::viewer_names(*composite_graph)
                             : std::vector<std::string>{};
    const auto choices = dcc::render_output_options(compositor, viewers,
                                                    render_passes_available());
    render_output_menu.focused = std::clamp(
        render_output_menu.focused, 0, static_cast<int>(choices.size()) - 1);
    const int current = render_output_mode();
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) {
            if (render_output_menu.open)
                select_render_output(choices[static_cast<std::size_t>(
                                                 render_output_menu.focused)]
                                         .mode);
            else
                render_output_menu.show(current, compositor, viewers,
                                        render_passes_available());
            return true;
        }
        if (!render_output_menu.open)
            return false;
        if (key == SDLK_ESCAPE) {
            render_output_menu.open = false;
            return true;
        }
        if (key == SDLK_UP || key == SDLK_k || key == SDLK_DOWN ||
            key == SDLK_j) {
            render_output_menu.move(key == SDLK_UP || key == SDLK_k ? -1 : 1,
                                    compositor, viewers,
                                    render_passes_available());
            return true;
        }
    }
    if (event.type == SDL_MOUSEWHEEL && render_output_menu.open) {
        const auto amount = formwright_sdl::wheel_y(event);
        if (amount != 0.F)
            render_output_menu.move(amount > 0.F ? -1 : 1, compositor, viewers,
                                    render_passes_available());
        return true;
    }
    const bool hovering = event.type == SDL_MOUSEMOTION;
    if (hovering && !render_output_menu.open)
        return false;
    if (!hovering && (event.type != SDL_MOUSEBUTTONDOWN ||
                      event.button.button != SDL_BUTTON_LEFT))
        return false;
    int x{}, y{}, width{}, height{};
    scale_mouse(hovering ? formwright_sdl::motion_x(event)
                         : formwright_sdl::button_x(event),
                hovering ? formwright_sdl::motion_y(event)
                         : formwright_sdl::button_y(event),
                x, y);
    drawable_size(width, height);
    const int capacity = std::max(1, (height - 80) / 44);
    render_output_menu.ensure_visible(capacity,
                                      static_cast<int>(choices.size()));

    const float px = static_cast<float>(x), py = static_cast<float>(y);
    if (!hovering && !render_output_menu.open &&
        !render_preview_node.empty() && py >= kButtonY &&
        py <= kButtonY + kButtonHeight)
        for (const auto &chip : preview_chips(
                 compositor_output_labels(render_preview_node), width))
            if (px >= chip.x && px <= chip.x + chip.w) {
                if (chip.output < 0)
                    preview_compositor_node({}, 0);
                else
                    preview_compositor_node(
                        render_preview_node,
                        static_cast<std::size_t>(chip.output));
                return true;
            }
    if (!hovering && px >= kButtonX + button_width(width) + 12.F &&
        px <= kButtonX + button_width(width) + 180.F && py >= kButtonY &&
        py <= kButtonY + kButtonHeight && composite_graph &&
        dcc::composite::has_file_outputs(*composite_graph)) {
        save_compositor_outputs();
        return true;
    }
    if (!hovering && px >= kButtonX && px <= kButtonX + button_width(width) &&
        py >= kButtonY && py <= kButtonY + kButtonHeight) {
        if (render_output_menu.open)
            render_output_menu.open = false;
        else
            render_output_menu.show(current, compositor, viewers,
                                    render_passes_available());
        return true;
    }
    if (!render_output_menu.open)
        return false;
    const float rows_y = kMenuY + kPadding;
    if (px >= kButtonX && px <= kButtonX + menu_width(width) && py >= rows_y &&
        py < rows_y + kRowHeight *
                          static_cast<float>(std::min(
                              capacity, static_cast<int>(choices.size())))) {
        const auto row = static_cast<std::size_t>((py - rows_y) / kRowHeight) +
                         static_cast<std::size_t>(render_output_menu.scroll);
        if (choices[row].enabled) {
            if (hovering)
                render_output_menu.focused = static_cast<int>(row);
            else
                select_render_output(choices[row].mode);
        }
    } else if (!hovering) {
        render_output_menu.open = false;
    }
    return true;
}

void Viewport::draw_render_output_menu(std::vector<UiVertex> &ui, int width,
                                       int height) {
    const bool compositor = composite_graph != nullptr;
    const auto viewers = composite_graph
                             ? dcc::composite::viewer_names(*composite_graph)
                             : std::vector<std::string>{};
    const auto choices = dcc::render_output_options(compositor, viewers,
                                                    render_passes_available());
    const int current = render_output_mode();
    std::string name = "Combined";
    for (const auto &choice : choices)
        if (choice.mode == current)
            name = choice.name;
    if (!render_preview_node.empty()) {
        const auto labels = compositor_output_labels(render_preview_node);
        name = render_preview_node +
               (labels.size() > 1 && render_preview_output < labels.size()
                    ? " -- " + labels[render_preview_output]
                    : std::string());
    }
    const float bw = button_width(width);
    ui_rect(ui, 0.F, 0.F, static_cast<float>(width), kHeaderHeight,
            kElevated.r, kElevated.g, kElevated.b, 0.5F, 2.F);
    ui_round_rect(ui, kButtonX, kButtonY, bw, kButtonHeight, 4.F, kHighlight.r,
                  kHighlight.g, kHighlight.b, 0.5F, 2.F);
    ui_text(ui, kButtonX + 10.F, kButtonY + 7.F,
            clip_text("Output: " + name, bw - 40.F, 0.9F), kFg.r, kFg.g, kFg.b,
            1.F, 0.9F);
    ui_text(ui, kButtonX + bw - 22.F, kButtonY + 7.F,
            render_output_menu.open ? "^" : "v", kFg.r, kFg.g, kFg.b, 1.F,
            0.9F);
    if (width > 490 && composite_graph &&
        dcc::composite::has_file_outputs(*composite_graph)) {
        const float x = kButtonX + bw + 12.F;
        ui_round_rect(ui, x, kButtonY, 168.F, kButtonHeight, 4.F, kHighlight.r,
                      kHighlight.g, kHighlight.b, 0.5F, 2.F);
        ui_text(ui, x + 8.F, kButtonY + 8.F, "Write File Outputs", kFg.r,
                kFg.g, kFg.b, 1.F, 0.8F);
    }
    if (!render_preview_node.empty())
        for (const auto &chip : preview_chips(
                 compositor_output_labels(render_preview_node), width)) {
            const bool on =
                chip.output == static_cast<int>(render_preview_output);
            const Rgb fill = on ? kAccent : kHighlight;
            ui_round_rect(ui, chip.x, kButtonY, chip.w, kButtonHeight, 4.F,
                          fill.r, fill.g, fill.b, on ? 0.8F : 0.5F, 2.F);
            ui_text(ui, chip.x + 10.F, kButtonY + 8.F, chip.label, kFg.r,
                    kFg.g, kFg.b, 1.F, 0.8F);
        }
    if (!render_output_menu.open)
        return;
    const int capacity = std::max(1, (height - 80) / 44);
    render_output_menu.ensure_visible(capacity,
                                      static_cast<int>(choices.size()));
    const int visible_rows =
        std::min(capacity, static_cast<int>(choices.size()));
    const float mw = menu_width(width);
    const float mh =
        kPadding * 2.F + kRowHeight * static_cast<float>(visible_rows) + 25.F;
    ui_glass_quad(ui, kButtonX, kMenuY, mw, mh, 5.F, kSurface.r, kSurface.g, kSurface.b, 0.5F);
    for (int row = 0; row < visible_rows; ++row) {
        const auto i =
            static_cast<std::size_t>(render_output_menu.scroll + row);
        const auto &choice = choices[i];
        const float y =
            kMenuY + kPadding + kRowHeight * static_cast<float>(row);
        if (static_cast<int>(i) == render_output_menu.focused)
            ui_round_rect(ui, kButtonX + 5.F, y, mw - 10.F, kRowHeight - 2.F,
                          3.F, kHighlight.r, kHighlight.g, kHighlight.b, 0.5F,
                          2.F);
        const auto ink = choice.enabled ? kFg : kMuted;
        const float opacity = choice.enabled ? 1.F : 0.6F;
        if (choice.mode == current)
            ui_text(ui, kButtonX + 11.F, y + 5.F, "*", ink.r, ink.g, ink.b,
                    opacity, 0.85F);
        ui_text(ui, kButtonX + 30.F, y + 4.F, std::string(choice.name), ink.r,
                ink.g, ink.b, opacity, 0.9F);
        ui_text(ui, kButtonX + 30.F, y + 24.F,
                clip_text(std::string(choice.description), mw - 42.F, 0.7F),
                kMuted.r, kMuted.g, kMuted.b, opacity, 0.7F);
    }
    ui_text(ui, kButtonX + 12.F, kMenuY + mh - 20.F,
            "Enter choose   Up/Down navigate   Esc close", kMuted.r, kMuted.g,
            kMuted.b, 1.F, 0.65F);
}

} // namespace formwright_viewport
