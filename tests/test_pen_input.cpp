// SDL3 pen input, measured: pressure, contact and tilt reach the tablet state
// the paint and sculpt strokes read -- fed directly, and round-tripped through
// SDL's own event queue so the event layout is SDL's, not an assumption.
#include "pen_input.hpp"

#include <cmath>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("pen input test failed at line " +
                                 std::to_string(where.line()));
}
SDL_Event axis(SDL_PenAxis which, float value) {
    SDL_Event e{};
    e.type = SDL_EVENT_PEN_AXIS;
    e.paxis.axis = which;
    e.paxis.value = value;
    return e;
}
SDL_Event of_type(Uint32 type) {
    SDL_Event e{};
    e.type = type;
    return e;
}
} // namespace

int main() {
    using formwright_sdl::TabletState;
    using formwright_sdl::update_pen;
    TabletState state;
    require(!state.pen && state.pressure == 1.F);

    update_pen(axis(SDL_PEN_AXIS_PRESSURE, 0.35F), state);
    require(std::abs(state.pressure - 0.35F) < 1e-6F);
    update_pen(of_type(SDL_EVENT_PEN_DOWN), state);
    require(state.pen);
    // Motion carries the contact state; lifting mid-motion ends the stroke's
    // pen.
    SDL_Event moving = of_type(SDL_EVENT_PEN_MOTION);
    moving.pmotion.pen_state = SDL_PEN_INPUT_DOWN;
    update_pen(moving, state);
    require(state.pen);
    moving.pmotion.pen_state = 0;
    update_pen(moving, state);
    require(!state.pen);
    update_pen(of_type(SDL_EVENT_PEN_DOWN), state);
    update_pen(axis(SDL_PEN_AXIS_XTILT, 45.F), state);
    update_pen(axis(SDL_PEN_AXIS_YTILT, -90.F), state);
    require(std::abs(state.tilt_x - 0.5F) < 1e-6F &&
            std::abs(state.tilt_y + 1.F) < 1e-6F);
    update_pen(axis(SDL_PEN_AXIS_PRESSURE, 1.7F), state); // clamped
    require(state.pressure == 1.F);
    update_pen(of_type(SDL_EVENT_PEN_UP), state);
    require(!state.pen);
    update_pen(of_type(SDL_EVENT_PEN_DOWN), state);
    update_pen(of_type(SDL_EVENT_PEN_PROXIMITY_OUT), state);
    require(!state.pen);
    require(formwright_sdl::is_pen_event(of_type(SDL_EVENT_PEN_AXIS)) &&
            !formwright_sdl::is_pen_event(of_type(SDL_EVENT_MOUSE_MOTION)));

    // Through SDL's queue: what a real pen's events look like after SDL has
    // them.
    if (!SDL_Init(SDL_INIT_EVENTS)) {
        std::cout << "event queue unavailable, skipping the round trip: "
                  << SDL_GetError() << '\n';
    } else {
        TabletState queued;
        SDL_Event down = of_type(SDL_EVENT_PEN_DOWN),
                  press = axis(SDL_PEN_AXIS_PRESSURE, 0.6F);
        require(SDL_PushEvent(&down) && SDL_PushEvent(&press));
        SDL_Event got{};
        int seen = 0;
        while (SDL_PollEvent(&got))
            if (formwright_sdl::is_pen_event(got)) {
                update_pen(got, queued);
                ++seen;
            }
        require(seen == 2 && queued.pen &&
                std::abs(queued.pressure - 0.6F) < 1e-6F);
        SDL_Quit();
    }
    std::cout << "pen input tests passed\n";
}
