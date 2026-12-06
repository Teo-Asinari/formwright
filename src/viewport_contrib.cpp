// The contribution log (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4): who made
// each change to a project, the hand or the agent.
//
// <project>.contrib.jsonl, beside the project, one JSON object a line,
// appended as the work happens and kept across sessions:
//   - a stroke, sculpt or paint: its mode, object, brush and where on screen
//     it went;
//   - a named key action (include/dcc/viewport_keymap.hpp), by its name;
//   - an agent request that changes something without a key or a stroke:
//     set, select, open, a palette command.
// Every line says who: "hand", "agent", or "replay" for a recorded session
// played back. Strokes are seen from outside, once a frame, as the session
// recorder sees them (src/viewport_record.cpp), and it is always on; F10's
// recording is the detailed, replayable record of one sitting.
#include "viewport_app.hpp"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace formwright_viewport {
namespace {

std::string local_time() {
    const std::time_t t = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, "%Y-%m-%dT%H:%M:%S");
    return out.str();
}

// A key as the keymap spells it.
std::string key_token(SDL_Keycode key) {
    switch (key) {
    case SDLK_SPACE:
        return "space";
    case SDLK_TAB:
        return "tab";
    case SDLK_RETURN:
        return "enter";
    case SDLK_ESCAPE:
        return "esc";
    case SDLK_BACKSPACE:
        return "backspace";
    case SDLK_DELETE:
        return "del";
    case SDLK_HOME:
        return "home";
    case SDLK_END:
        return "end";
    case SDLK_PAGEUP:
        return "pgup";
    case SDLK_PAGEDOWN:
        return "pgdn";
    case SDLK_UP:
        return "up";
    case SDLK_DOWN:
        return "down";
    case SDLK_LEFT:
        return "left";
    case SDLK_RIGHT:
        return "right";
    case SDLK_KP_ENTER:
        return "kp_enter";
    case SDLK_KP_PLUS:
        return "kp_plus";
    case SDLK_KP_MINUS:
        return "kp_minus";
    case SDLK_KP_PERIOD:
        return "kp_period";
    case SDLK_KP_0:
        return "kp_0";
    case SDLK_PLUS:
        return "plus";
    default:
        break;
    }
    if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
        return "kp_" + std::to_string(key - SDLK_KP_1 + 1);
    if (key >= SDLK_F1 && key <= SDLK_F12)
        return "f" + std::to_string(key - SDLK_F1 + 1);
    if (key > 32 && key < 127)
        return std::string(1, static_cast<char>(key));
    return {};
}

bool chord_is(std::string_view chord, std::string_view token, bool ctrl,
              bool shift, bool alt) {
    bool c = false, s = false, a = false;
    std::string_view key;
    while (!chord.empty()) {
        const auto plus = chord.find('+');
        // A trailing "+" alone would be the key itself; the keymap spells it
        // "plus", so every "+" here separates.
        const auto part = chord.substr(0, plus);
        if (part == "ctrl")
            c = true;
        else if (part == "shift")
            s = true;
        else if (part == "alt")
            a = true;
        else
            key = part;
        if (plus == std::string_view::npos)
            break;
        chord.remove_prefix(plus + 1);
    }
    return key == token && c == ctrl && s == shift && a == alt;
}

bool matches(const dcc::KeyAction &action, std::string_view token, bool ctrl,
             bool shift, bool alt) {
    if (chord_is(action.chord, token, ctrl, shift, alt))
        return true;
    std::string_view also = action.also;
    while (!also.empty()) {
        const auto space = also.find(' ');
        if (chord_is(also.substr(0, space), token, ctrl, shift, alt))
            return true;
        if (space == std::string_view::npos)
            break;
        also.remove_prefix(space + 1);
    }
    return false;
}

// Whether a press routed to `owner` can be this scope's: where two live
// scopes name one key, the one whose handler gets the key is the action.
bool owner_takes(dcc::KeyScope scope, dcc::KeyboardOwner owner) {
    using S = dcc::KeyScope;
    using O = dcc::KeyboardOwner;
    switch (scope) {
    case S::sculpt:
    case S::sculpt_voxel:
    case S::sculpt_surface:
    case S::pose_brush:
        return owner == O::sculpt;
    case S::paint:
    case S::paint_session:
        return owner == O::paint;
    case S::console:
    case S::console_shading:
    case S::console_channel:
    case S::render_settings:
        return owner == O::console;
    case S::outliner:
        return owner == O::outliner;
    case S::object:
    case S::uv:
    case S::seam_path:
    case S::mesh_edit:
    case S::stroke_path:
    case S::live_stamp:
        return owner == O::viewport;
    case S::transform:
        return owner == O::transform;
    case S::text:
        return owner == O::text;
    default:
        // Taken before the owner is asked.
        return true;
    }
}

} // namespace

std::filesystem::path Viewport::contrib_path() const {
    if (paint_project_path.empty())
        return {};
    auto path = paint_project_path;
    path.replace_extension();
    path += ".contrib.jsonl";
    return path;
}

void Viewport::log_contribution(std::string_view author,
                                const dcc::rec::Json &entry) {
    const auto path = contrib_path();
    if (path.empty())
        return;
    const auto now = local_time();
    if (contrib_session.empty())
        contrib_session = now;
    std::string line = dcc::rec::Json()
                           .str("t", now)
                           .str("session", contrib_session)
                           .str("author", author)
                           .text();
    if (const auto fields = entry.text(); fields.size() > 2)
        line = line.substr(0, line.size() - 1) + "," + fields.substr(1);
    // What the hand changes soon after keeping a proposal corrects it: the
    // strongest signal of taste there is. Looking about and moving through
    // panels is not a change.
    // A recorded session played back is the hand's work too.
    if ((author == "hand" || author == "replay") && !correction_of.empty() &&
        std::chrono::steady_clock::now() < correction_until) {
        const auto parsed = dcc::rec::parse(line);
        const auto &action = parsed["action"].str();
        constexpr std::string_view kNotChanges[]{
            "view.",        "outliner.",      "ui.",
            "help.",        "palette.",       "record.",
            "console.",     "text.",          "mode.",
            "render_view.", "confirm.",       "import_notes.",
            "proposal.",    "lookdev.toggle", "world_editor.toggle"};
        const bool change =
            parsed["type"].str() == "stroke" ||
            (parsed["type"].str() == "action" &&
             std::none_of(std::begin(kNotChanges), std::end(kNotChanges),
                          [&](std::string_view prefix) {
                              return action.starts_with(prefix);
                          }));
        if (change)
            line = line.substr(0, line.size() - 1) +
                   ",\"correction_of\":" + dcc::rec::quote(correction_of) +
                   "}";
    }
    // Appended and closed each time: a crash keeps every line before it.
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << line << '\n';
}

const dcc::KeyAction *Viewport::key_action_for(SDL_Keycode key, bool ctrl,
                                               bool shift, bool alt) const {
    const auto token = key_token(key);
    if (token.empty())
        return nullptr;
    const auto live = key_scopes();
    const auto owner = key_owner(key, ctrl, shift, alt);
    const dcc::KeyAction *best = nullptr;
    bool best_owned = false;
    for (const auto &action : dcc::key_actions()) {
        if ((live & dcc::key_scope_bit(action.scope)) == 0 ||
            !matches(action, token, ctrl, shift, alt))
            continue;
        // The scope whose handler gets the key; then the more particular one,
        // which the table lists later.
        const bool owned = owner_takes(action.scope, owner);
        if (best == nullptr || (owned && !best_owned) ||
            (owned == best_owned && action.scope >= best->scope)) {
            best = &action;
            best_owned = owned;
        }
    }
    return best;
}

// Before the key is handled, so the scopes are the ones it was pressed in.
void Viewport::contrib_key(const SDL_Event &event) {
    const auto key = formwright_sdl::key_sym(event);
    bool by_agent = false;
    if (!agent_keys.empty() && agent_keys.front() == key) {
        agent_keys.pop_front();
        by_agent = true;
    }
    last_key_by_agent = by_agent;
    if (event.key.repeat != 0)
        return;
    const auto mod = formwright_sdl::key_mod(event);
    const auto *action =
        key_action_for(key, (mod & KMOD_CTRL) != 0, (mod & KMOD_SHIFT) != 0,
                       (mod & KMOD_ALT) != 0);
    // Typing is not a contribution until it is committed, and what it
    // commits is.
    if (action == nullptr || action->scope == dcc::KeyScope::text)
        return;
    log_contribution(by_agent ? "agent"
                     : replay ? "replay"
                              : "hand",
                     dcc::rec::Json()
                         .str("type", "action")
                         .str("action", action->name)
                         .str("key", action->chord)
                         .str("mode", rec_mode()));
}

void Viewport::contrib_input(const SDL_Event &event) {
    int x{}, y{};
    if (event.type == SDL_MOUSEMOTION) {
        x = formwright_sdl::motion_x(event);
        y = formwright_sdl::motion_y(event);
    } else if (event.type == SDL_MOUSEBUTTONDOWN ||
               event.type == SDL_MOUSEBUTTONUP) {
        x = formwright_sdl::button_x(event);
        y = formwright_sdl::button_y(event);
    } else {
        return;
    }
    const bool synthetic = formwright_sdl::is_replay_mouse(event);
    // A replay ignores the real pointer, and so does its stroke's footprint.
    if (replay && !synthetic)
        return;
    if (event.type == SDL_MOUSEBUTTONDOWN) {
        contrib_press_synthetic = synthetic;
        // Who the stroke this press may begin is by: the hand's marks what it
        // changes; the agent's leaves the hand's work alone unless told not
        // to. A recorded session played back is the hand's.
        const bool by_agent = synthetic && (replay ? replay->by_agent : true);
        if (surface)
            surface->set_stroke_author(!by_agent, by_agent && agent_protect);
    }
    int mx{}, my{};
    scale_mouse(x, y, mx, my);
    const auto fx = static_cast<float>(mx), fy = static_cast<float>(my);
    auto &box = contrib_frame_box;
    if (!contrib_frame_moved)
        box = {fx, fy, fx, fy};
    box = {std::min(box[0], fx), std::min(box[1], fy), std::max(box[2], fx),
           std::max(box[3], fy)};
    contrib_frame_moved = true;
}

// Once a frame, after the frame's events: strokes starting and finishing.
void Viewport::contrib_frame() {
    const bool stroking = sculpt_stroke || stroke_active;
    const bool began = stroke_serial != contrib_serial_seen;
    contrib_serial_seen = stroke_serial;
    if (contrib_stroke && began)
        finish_contrib_stroke();
    if (began || (stroking && !contrib_stroke)) {
        contrib_stroke = true;
        contrib_stroke_author = replay
                                    ? (replay->by_agent ? "agent" : "replay")
                                : contrib_press_synthetic ? "agent"
                                                          : "hand";
        const int object = sculpt_on ? sculpt_object : paint.object;
        contrib_stroke_entry =
            dcc::rec::Json()
                .str("type", "stroke")
                .str("kind", sculpt_on ? "sculpt" : "paint")
                .str("mode", rec_mode())
                .str("object",
                     object >= 0 && static_cast<std::size_t>(object) <
                                        scene.objects.size()
                         ? scene.objects[static_cast<std::size_t>(object)].name
                         : std::string())
                .object("brush", rec_brush());
        contrib_stroke_start = std::chrono::steady_clock::now();
        contrib_stroke_moved = false;
        contrib_stroke_reached = 0;
        contrib_stroke_peak = 0.F;
    }
    // What the stroke actually did to the surface, dab by dab.
    if (contrib_stroke && sculpt_on && surface_mode && surface) {
        const auto effect = surface->last_effect();
        contrib_stroke_reached =
            std::max(contrib_stroke_reached, effect.vertices);
        contrib_stroke_peak = std::max(contrib_stroke_peak, effect.peak);
    }
    if (contrib_stroke && contrib_frame_moved) {
        auto &box = contrib_stroke_box;
        const auto &add = contrib_frame_box;
        box = contrib_stroke_moved
                  ? std::array<float, 4>{std::min(box[0], add[0]),
                                         std::min(box[1], add[1]),
                                         std::max(box[2], add[2]),
                                         std::max(box[3], add[3])}
                  : add;
        contrib_stroke_moved = true;
    }
    contrib_frame_moved = false;
    if (contrib_stroke && !stroking)
        finish_contrib_stroke();
    // A press that began no stroke leaves no author behind for a later edit.
    if (surface && !surface->stroke_open())
        surface->set_stroke_author(false, false);
}

void Viewport::finish_contrib_stroke() {
    auto entry = contrib_stroke_entry;
    entry.num("duration",
              std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                            contrib_stroke_start)
                  .count());
    if (contrib_stroke_moved) {
        const auto &b = contrib_stroke_box;
        entry.nums("screen", {b[0], b[1], b[2], b[3]});
    }
    if (sculpt_on && surface_mode) {
        entry.num("reached", static_cast<double>(contrib_stroke_reached));
        entry.num("peak", static_cast<double>(contrib_stroke_peak));
        // A stroke that landed and moved nothing should say so, not look like
        // the brush is broken.
        if (contrib_stroke_moved && contrib_stroke_peak <= 0.F)
            say(contrib_stroke_reached > 0
                    ? "Stroke moved nothing: " +
                          std::to_string(contrib_stroke_reached) +
                          " vertices reached, all held still -- a mask or "
                          "auto-mask?"
                    : "Stroke moved nothing: no vertices under the brush");
    }
    log_contribution(contrib_stroke_author, entry);
    contrib_stroke = false;
}

} // namespace formwright_viewport
