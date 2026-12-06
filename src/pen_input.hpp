#pragma once
// What the pen is doing -- in contact or not, how hard, how tilted -- for the
// paint and sculpt strokes. Windows fills it from native WM_POINTER messages
// (see the viewport); with SDL3 every other platform fills it from SDL's pen
// events, which is what gives Linux and WSL pressure at all: SDL2 reports
// stylus pressure only for touch devices, never for a tablet pen.
#include "sdl_compat.hpp"

#include <algorithm>

#if defined(_WIN32) || FORMWRIGHT_SDL3
#define FORMWRIGHT_HAS_PEN 1
#else
#define FORMWRIGHT_HAS_PEN 0
#endif

namespace formwright_sdl {

struct TabletState {
    float pressure{1.F};
    float tilt_x{}, tilt_y{}; // -1..1, from degrees over 90
    bool pen{};               // the pen tip is down
};

#if FORMWRIGHT_SDL3
inline bool is_pen_event(const SDL_Event &e) {
    return e.type == SDL_EVENT_PEN_DOWN || e.type == SDL_EVENT_PEN_UP ||
           e.type == SDL_EVENT_PEN_MOTION || e.type == SDL_EVENT_PEN_AXIS ||
           e.type == SDL_EVENT_PEN_PROXIMITY_OUT;
}
// SDL3 still synthesizes mouse events from the pen, so strokes need nothing
// else: this only keeps the pressure and contact that ride alongside them.
inline void update_pen(const SDL_Event &e, TabletState &state) {
    switch (e.type) {
    case SDL_EVENT_PEN_DOWN:
        state.pen = true;
        break;
    case SDL_EVENT_PEN_UP:
    case SDL_EVENT_PEN_PROXIMITY_OUT:
        state.pen = false;
        break;
    case SDL_EVENT_PEN_MOTION:
        state.pen = (e.pmotion.pen_state & SDL_PEN_INPUT_DOWN) != 0;
        break;
    case SDL_EVENT_PEN_AXIS:
        if (e.paxis.axis == SDL_PEN_AXIS_PRESSURE)
            state.pressure = std::clamp(e.paxis.value, 0.F, 1.F);
        else if (e.paxis.axis == SDL_PEN_AXIS_XTILT)
            state.tilt_x = std::clamp(e.paxis.value / 90.F, -1.F, 1.F);
        else if (e.paxis.axis == SDL_PEN_AXIS_YTILT)
            state.tilt_y = std::clamp(e.paxis.value / 90.F, -1.F, 1.F);
        break;
    default:
        break;
    }
}
#endif

} // namespace formwright_sdl
