// Inner-edge resize grips for docked Outliner panes and the UV tool shelf.
#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>

namespace formwright_viewport {
std::array<float, 4> Viewport::panel_resize_box(int panel) {
    const auto screen = ui_screen();
    bool shown = false;
    float left{}, width{};
    if (panel == 2) {
        shown = workspace_shelf_shown();
        width = workspace_shelf_width;
        left = dock_x(width, 0.F, screen[0]);
    } else {
        shown = panel == 1 ? outliner_open : second_outliner;
        width = outliner_width;
        left =
            panel == 1 ? outliner_x(screen[0]) : second_outliner_x(screen[0]);
    }
    const float edge = right_handed ? left : left + width;
    const float bottom =
        node_editor.open
            ? std::min(screen[1] - kStatusH,
                       std::round(screen[1] * (1.F - node_editor.share)) - 6.F)
            : screen[1] - kStatusH;
    return {edge - 4.F, kWorkspacePanelTop + 4.F, shown ? 8.F : 0.F,
            std::max(0.F, bottom - kWorkspacePanelTop - 8.F)};
}

bool Viewport::panel_resize_event(const SDL_Event &event) {
    if (event.type == SDL_KEYDOWN && panel_resize.panel != 0) {
        if (formwright_sdl::key_sym(event) == SDLK_ESCAPE) {
            (panel_resize.panel == 2 ? workspace_shelf_width
                                     : outliner_width) = panel_resize.original;
            panel_resize.panel = 0;
            say("Panel resize cancelled");
        }
        return true;
    }
    const bool motion = event.type == SDL_MOUSEMOTION;
    const bool down = event.type == SDL_MOUSEBUTTONDOWN;
    const bool up = event.type == SDL_MOUSEBUTTONUP;
    if (!motion && !down && !up)
        return panel_resize.panel != 0 &&
               (event.type == SDL_KEYUP || event.type == SDL_TEXTINPUT ||
                event.type == SDL_MOUSEWHEEL);
    int mx{}, my{};
    scale_mouse(
        motion ? formwright_sdl::motion_x(event) : formwright_sdl::button_x(event),
        motion ? formwright_sdl::motion_y(event) : formwright_sdl::button_y(event),
        mx, my);
    const float x = static_cast<float>(mx), y = static_cast<float>(my);
    if (panel_resize.panel != 0) {
        if (motion) {
            const bool shelf = panel_resize.panel == 2;
            const float count = static_cast<float>((outliner_open ? 1 : 0) +
                                                   (second_outliner ? 1 : 0));
            const float other =
                (shelf                     ? count * outliner_width
                 : workspace_shelf_shown() ? workspace_shelf_width
                                           : 0.F) +
                (workspace_properties ? 350.F : 0.F);
            const float minimum = shelf ? 160.F : 240.F;
            const float maximum =
                std::clamp((ui_screen()[0] - other - 320.F) /
                               (shelf ? 1.F : std::max(1.F, count)),
                           minimum, shelf ? 420.F : 640.F);
            auto &width = shelf ? workspace_shelf_width : outliner_width;
            width = std::clamp(panel_resize.original +
                                   panel_resize.direction *
                                       (x - panel_resize.start_x),
                               minimum, maximum);
            workspace_pointer = {x, y};
            atlas_geometry_ready = false;
        }
        if (up && event.button.button == SDL_BUTTON_LEFT) {
            panel_resize.panel = 0;
            save_panel_widths();
        }
        return true;
    }
    if (!down || event.button.button != SDL_BUTTON_LEFT || lookdev_open ||
        console_open || (node_editor.open && node_editor.maximized) ||
        workspace_menu >= 0 || workspace_edit || command_palette.open ||
        confirm_open || sculpt_stroke || stroke_active || drag != Drag::none ||
        uv_xf != UvXf::none)
        return false;
    // The outermost visible pane wins at a shared panel boundary.
    for (const int panel : {2, 3, 1}) {
        const auto box = panel_resize_box(panel);
        if (box[2] == 0 || x < box[0] || x >= box[0] + box[2] || y < box[1] ||
            y >= box[1] + box[3])
            continue;
        panel_resize = {panel, x,
                        panel == 2 ? workspace_shelf_width : outliner_width,
                        right_handed ? -1.F : 1.F};
        say("Drag to resize panel; Esc cancels. View > Reset Panel Widths "
            "restores defaults.");
        return true;
    }
    return false;
}

void Viewport::draw_panel_resize_handles(std::vector<UiVertex> &ui) {
    for (const int panel : {1, 3, 2}) {
        const auto box = panel_resize_box(panel);
        if (box[2] == 0)
            continue;
        const bool hover = workspace_pointer[0] >= box[0] &&
                           workspace_pointer[0] < box[0] + box[2] &&
                           workspace_pointer[1] >= box[1] &&
                           workspace_pointer[1] < box[1] + box[3];
        const auto ink =
            hover || panel_resize.panel == panel ? kAccent : kMuted;
        const float center = box[0] + 4.F, mid = box[1] + box[3] * 0.5F;
        // The drag target is inset 4 px at each end; the divider line is
        // not, so it meets the header and the status bar without a gap.
        ui_rect(ui, center - 1.F, box[1] - 4.F, 2.F, box[3] + 8.F, ink.r,
                ink.g, ink.b, hover ? 0.7F : 0.18F);
        for (const float offset : {-6.F, 0.F, 6.F})
            ui_rect(ui, center - 3.F, mid + offset, 6.F, 2.F, ink.r, ink.g,
                    ink.b, 0.8F);
        WorkspaceControl control;
        control.label = panel == 2 ? "Resize Tool Shelf" : "Resize Outliner";
        control.hint = "Drag the divider to change width; Esc cancels. "
                       "View > Reset Panel Widths restores defaults.";
        control.box = box;
        workspace_controls.push_back(std::move(control));
    }
}
} // namespace formwright_viewport
