#pragma once
// The viewport's one window onto SDL. It builds against SDL3 where that is
// installed -- which is what brings pen pressure to Linux and WSL -- and
// against SDL2 otherwise. Windows always uses SDL2, whose native WM_POINTER
// path already reads the pen. Only the names the viewport uses are bridged.
#define SDL_MAIN_HANDLED
#if FORMWRIGHT_SDL3
#if defined(_WIN32)
#error "Windows builds use SDL2 and its native pointer path"
#endif
#define SDL_ENABLE_OLD_NAMES
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#else
#include <SDL.h>
#if defined(_WIN32)
#include <SDL_syswm.h>
#endif
#endif

#include <cstdint>
#include <string>

#if FORMWRIGHT_SDL3
// SDL3 maps the SDL2 names the viewport uses (event types, KMOD_*, SDLK_QUOTE,
// SDL_GL_DeleteContext, ...) onto their new ones itself, given
// SDL_ENABLE_OLD_NAMES before its headers. System-message events have no SDL3
// counterpart; nothing compares equal to this.
#define SDL_SYSWMEVENT 0xFFFFFFFFU
#endif

namespace formwright_sdl {

inline bool init_video() {
#if FORMWRIGHT_SDL3
    return SDL_Init(SDL_INIT_VIDEO);
#else
    return SDL_Init(SDL_INIT_VIDEO) == 0;
#endif
}
inline void enable_drop_events() {
#if FORMWRIGHT_SDL3
    SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, true);
#else
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
#endif
}
// Milliseconds, as the 32-bit count the viewport's timers are kept in.
inline std::uint32_t ticks() {
    return static_cast<std::uint32_t>(SDL_GetTicks());
}

inline SDL_Window *create_window(const char *title, int width, int height,
                                 std::uint64_t flags) {
#if FORMWRIGHT_SDL3
    SDL_Window *window = SDL_CreateWindow(title, width, height,
                                          static_cast<SDL_WindowFlags>(flags));
    if (window != nullptr)
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED,
                              SDL_WINDOWPOS_CENTERED);
    return window;
#else
    return SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED,
                            SDL_WINDOWPOS_CENTERED, width, height,
                            static_cast<Uint32>(flags));
#endif
}
inline void drawable_size(SDL_Window *window, int *width, int *height) {
#if FORMWRIGHT_SDL3
    SDL_GetWindowSizeInPixels(window, width, height);
#else
    SDL_GL_GetDrawableSize(window, width, height);
#endif
}
// The display's scaling for this window: physical pixels per logical one
// (2.5 at Windows' 250%). FORMWRIGHT_UI_SCALE overrides it. Elsewhere than
// Windows SDL2 reports no dependable DPI, so it is 1 there unless set.
inline float display_scale(SDL_Window *window) {
    if (const char *forced = SDL_getenv("FORMWRIGHT_UI_SCALE")) {
        const float v = static_cast<float>(SDL_atof(forced));
        if (v >= 0.5F && v <= 4.F)
            return v;
    }
#if FORMWRIGHT_SDL3
    const float s = SDL_GetWindowDisplayScale(window);
    return s >= 0.5F && s <= 4.F ? s : 1.F;
#elif defined(_WIN32)
    float ddpi{}, hdpi{}, vdpi{};
    if (SDL_GetDisplayDPI(SDL_GetWindowDisplayIndex(window), &ddpi, &hdpi,
                          &vdpi) == 0 &&
        hdpi >= 48.F && hdpi <= 384.F)
        return hdpi / 96.F;
    return 1.F;
#else
    (void)window;
    return 1.F;
#endif
}
// Replayed strokes (src/viewport_replay.cpp) arrive as ordinary mouse events
// with this device id, so the stroke code runs exactly as it did for a hand,
// and a real mouse moving meanwhile can be told apart and ignored.
inline constexpr std::uint32_t kReplayMouse = 0x7EC0;
inline bool is_replay_mouse(const SDL_Event &e) {
    switch (e.type) {
    case SDL_MOUSEMOTION:
        return e.motion.which == kReplayMouse;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        return e.button.which == kReplayMouse;
    default:
        return false;
    }
}
// A left-button press, drag or release at window position x, y.
inline void push_replay_mouse(SDL_Window *window, std::uint32_t type, float x,
                              float y) {
    SDL_Event e{};
    e.type = type;
    if (type == SDL_MOUSEMOTION) {
        e.motion.windowID = SDL_GetWindowID(window);
        e.motion.which = kReplayMouse;
#if FORMWRIGHT_SDL3
        e.motion.state = SDL_BUTTON_LMASK;
        e.motion.x = x;
        e.motion.y = y;
#else
        e.motion.state = SDL_BUTTON_LMASK;
        e.motion.x = static_cast<Sint32>(x);
        e.motion.y = static_cast<Sint32>(y);
#endif
    } else {
        e.button.windowID = SDL_GetWindowID(window);
        e.button.which = kReplayMouse;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.clicks = 1;
#if FORMWRIGHT_SDL3
        e.button.down = type == SDL_MOUSEBUTTONDOWN;
        e.button.x = x;
        e.button.y = y;
#else
        e.button.state =
            type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        e.button.x = static_cast<Sint32>(x);
        e.button.y = static_cast<Sint32>(y);
#endif
    }
    SDL_PushEvent(&e);
}
// Agent input (src/viewport_agent.cpp): a press or release of any button,
// or a move with `held` (an SDL_BUTTON mask) down, under the replay device
// id, at window position x, y.
inline void push_agent_mouse(SDL_Window *window, std::uint32_t type,
                             std::uint8_t button, std::uint32_t held, float x,
                             float y) {
    SDL_Event e{};
    e.type = type;
    if (type == SDL_MOUSEMOTION) {
        e.motion.windowID = SDL_GetWindowID(window);
        e.motion.which = kReplayMouse;
        e.motion.state = held;
#if FORMWRIGHT_SDL3
        e.motion.x = x;
        e.motion.y = y;
#else
        e.motion.x = static_cast<Sint32>(x);
        e.motion.y = static_cast<Sint32>(y);
#endif
    } else {
        e.button.windowID = SDL_GetWindowID(window);
        e.button.which = kReplayMouse;
        e.button.button = button;
        e.button.clicks = 1;
#if FORMWRIGHT_SDL3
        e.button.down = type == SDL_MOUSEBUTTONDOWN;
        e.button.x = x;
        e.button.y = y;
#else
        e.button.state =
            type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        e.button.x = static_cast<Sint32>(x);
        e.button.y = static_cast<Sint32>(y);
#endif
    }
    SDL_PushEvent(&e);
}
inline void push_agent_wheel(SDL_Window *window, float amount, float x,
                             float y) {
    SDL_Event e{};
    e.type = SDL_MOUSEWHEEL;
    e.wheel.windowID = SDL_GetWindowID(window);
    e.wheel.which = kReplayMouse;
#if FORMWRIGHT_SDL3
    e.wheel.y = amount;
    e.wheel.mouse_x = x;
    e.wheel.mouse_y = y;
#else
    e.wheel.y = static_cast<Sint32>(amount);
    e.wheel.preciseY = amount;
#if SDL_VERSION_ATLEAST(2, 26, 0)
    e.wheel.mouseX = static_cast<Sint32>(x);
    e.wheel.mouseY = static_cast<Sint32>(y);
#else
    (void)x;
    (void)y;
#endif
#endif
    SDL_PushEvent(&e);
}
inline void push_agent_key(SDL_Window *window, bool down, SDL_Keycode key,
                           std::uint16_t mods) {
    SDL_Event e{};
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.windowID = SDL_GetWindowID(window);
#if FORMWRIGHT_SDL3
    e.key.key = key;
    e.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    e.key.mod = mods;
    e.key.down = down;
#else
    e.key.keysym.sym = key;
    e.key.keysym.scancode = SDL_GetScancodeFromKey(key);
    e.key.keysym.mod = mods;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
#endif
    SDL_PushEvent(&e);
}
// SDL3 keeps the pointer: `text` must outlive the event.
inline void push_agent_text(SDL_Window *window, const std::string &text) {
    SDL_Event e{};
    e.type = SDL_TEXTINPUT;
    e.text.windowID = SDL_GetWindowID(window);
#if FORMWRIGHT_SDL3
    e.text.text = text.c_str();
#else
    SDL_strlcpy(e.text.text, text.c_str(), sizeof(e.text.text));
#endif
    SDL_PushEvent(&e);
}
inline bool text_input_active(SDL_Window *window) {
#if FORMWRIGHT_SDL3
    return SDL_TextInputActive(window);
#else
    (void)window;
    return SDL_IsTextInputActive() == SDL_TRUE;
#endif
}
// SDL3 binds text input to a window; the viewport has exactly one.
inline SDL_Window *&text_window() {
    static SDL_Window *window = nullptr;
    return window;
}
inline void start_text_input() {
#if FORMWRIGHT_SDL3
    if (text_window() != nullptr)
        SDL_StartTextInput(text_window());
#else
    SDL_StartTextInput();
#endif
}
inline void stop_text_input() {
#if FORMWRIGHT_SDL3
    if (text_window() != nullptr)
        SDL_StopTextInput(text_window());
#else
    SDL_StopTextInput();
#endif
}
inline void set_clipboard(const std::string &text) {
    static_cast<void>(SDL_SetClipboardText(text.c_str()));
}
inline std::string clipboard() {
    char *text = SDL_GetClipboardText();
    std::string out = text != nullptr ? text : "";
    SDL_free(text);
    return out;
}
inline void mouse_state(int *x, int *y) {
#if FORMWRIGHT_SDL3
    float fx{}, fy{};
    SDL_GetMouseState(&fx, &fy);
    *x = static_cast<int>(fx);
    *y = static_cast<int>(fy);
#else
    SDL_GetMouseState(x, y);
#endif
}
// Event fields that changed type or name. SDL3 reports pointer positions as
// floats; the viewport works in whole pixels.
inline int motion_x(const SDL_Event &e) {
    return static_cast<int>(e.motion.x);
}
inline int motion_y(const SDL_Event &e) {
    return static_cast<int>(e.motion.y);
}
inline int button_x(const SDL_Event &e) {
    return static_cast<int>(e.button.x);
}
inline int button_y(const SDL_Event &e) {
    return static_cast<int>(e.button.y);
}
inline SDL_Keycode key_sym(const SDL_Event &e) {
#if FORMWRIGHT_SDL3
    return e.key.key;
#else
    return e.key.keysym.sym;
#endif
}
inline SDL_Keymod key_mod(const SDL_Event &e) {
#if FORMWRIGHT_SDL3
    return e.key.mod;
#else
    return static_cast<SDL_Keymod>(e.key.keysym.mod);
#endif
}
inline float wheel_y(const SDL_Event &e) {
#if FORMWRIGHT_SDL3
    return e.wheel.y;
#else
    return e.wheel.preciseY;
#endif
}
// Where a wheel event happened: its own position when SDL reports one (an
// agent's wheel names it), else the pointer's.
inline void wheel_position(const SDL_Event &e, int *x, int *y) {
#if FORMWRIGHT_SDL3
    *x = static_cast<int>(e.wheel.mouse_x);
    *y = static_cast<int>(e.wheel.mouse_y);
#elif SDL_VERSION_ATLEAST(2, 26, 0)
    *x = e.wheel.mouseX;
    *y = e.wheel.mouseY;
#else
    (void)e;
    mouse_state(x, y);
#endif
}
inline const char *drop_path(const SDL_Event &e) {
#if FORMWRIGHT_SDL3
    return e.drop.data;
#else
    return e.drop.file;
#endif
}
// SDL2 hands the dropped path to the application to free; SDL3 keeps it.
inline void drop_release([[maybe_unused]] SDL_Event &e) {
#if !FORMWRIGHT_SDL3
    SDL_free(e.drop.file);
#endif
}
inline bool show_message_box(const SDL_MessageBoxData &box, int *choice) {
#if FORMWRIGHT_SDL3
    return SDL_ShowMessageBox(&box, choice);
#else
    return SDL_ShowMessageBox(&box, choice) == 0;
#endif
}
inline SDL_Surface *create_rgba_surface(int width, int height) {
#if FORMWRIGHT_SDL3
    return SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
#else
    return SDL_CreateRGBSurfaceWithFormat(0, width, height, 32,
                                          SDL_PIXELFORMAT_RGBA32);
#endif
}
inline void destroy_surface(SDL_Surface *surface) {
#if FORMWRIGHT_SDL3
    SDL_DestroySurface(surface);
#else
    SDL_FreeSurface(surface);
#endif
}

} // namespace formwright_sdl
