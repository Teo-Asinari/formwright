// The keymap (include/dcc/viewport_keymap.hpp) against the code that acts on
// the keys. Three checks:
//   - every key a handler in src/ tests for is named, in a scope that handler
//     serves -- a new binding without a name fails here;
//   - every named key is tested for by a handler of its scope -- a stale name
//     fails here;
//   - every named key that keyboard_owner routes reaches the owner its scope
//     says -- a binding that can never fire fails here.
#include "dcc/viewport_input.hpp"
#include "dcc/viewport_keymap.hpp"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using dcc::KeyAction;
using dcc::KeyboardContext;
using dcc::KeyboardOwner;
using dcc::KeyScope;

int failures = 0;

void fail(const std::string &message) {
    std::cerr << message << '\n';
    ++failures;
}

struct Chord {
    bool ctrl{}, shift{}, alt{};
    std::string key;
};

std::vector<std::string> split(std::string_view text, char by) {
    std::vector<std::string> out;
    std::string part;
    for (const char c : text) {
        if (c == by) {
            if (!part.empty())
                out.push_back(part);
            part.clear();
        } else {
            part.push_back(c);
        }
    }
    if (!part.empty())
        out.push_back(part);
    return out;
}

std::optional<Chord> parse(std::string_view text) {
    Chord chord;
    for (const auto &token : split(text, '+')) {
        if (token == "ctrl")
            chord.ctrl = true;
        else if (token == "shift")
            chord.shift = true;
        else if (token == "alt")
            chord.alt = true;
        else if (!chord.key.empty())
            return std::nullopt;
        else
            chord.key = token;
    }
    if (chord.key.empty())
        return std::nullopt;
    return chord;
}

std::vector<Chord> chords_of(const KeyAction &action) {
    std::vector<Chord> out;
    std::vector<std::string> texts{std::string(action.chord)};
    for (const auto &also : split(action.also, ' '))
        texts.push_back(also);
    for (const auto &text : texts) {
        if (const auto chord = parse(text))
            out.push_back(*chord);
        else
            fail(std::string(action.name) + ": cannot read the chord \"" +
                 text + "\"");
    }
    return out;
}

// SDL's keycode names, as the agent's chords spell them. Letters and digits
// are themselves.
const std::map<std::string, std::string> &sdl_names() {
    static const std::map<std::string, std::string> names{
        {"COMMA", ","},
        {"PERIOD", "."},
        {"SEMICOLON", ";"},
        {"QUOTE", "'"},
        {"LEFTBRACKET", "["},
        {"RIGHTBRACKET", "]"},
        {"MINUS", "-"},
        {"EQUALS", "="},
        {"PLUS", "plus"},
        {"SLASH", "/"},
        {"SPACE", "space"},
        {"TAB", "tab"},
        {"RETURN", "enter"},
        {"ESCAPE", "esc"},
        {"BACKSPACE", "backspace"},
        {"DELETE", "del"},
        {"HOME", "home"},
        {"END", "end"},
        {"PAGEUP", "pgup"},
        {"PAGEDOWN", "pgdn"},
        {"UP", "up"},
        {"DOWN", "down"},
        {"LEFT", "left"},
        {"RIGHT", "right"},
        {"LCTRL", "lctrl"},
        {"RCTRL", "rctrl"},
        {"KP_ENTER", "kp_enter"},
        {"KP_PLUS", "kp_plus"},
        {"KP_MINUS", "kp_minus"},
        {"KP_PERIOD", "kp_period"}};
    return names;
}

std::optional<std::string> key_token(const std::string &sdl) {
    if (sdl.size() == 1 && std::isalnum(static_cast<unsigned char>(sdl[0])))
        return std::string(1, static_cast<char>(std::tolower(
                                  static_cast<unsigned char>(sdl[0]))));
    if (sdl.size() >= 2 && sdl[0] == 'F' &&
        std::isdigit(static_cast<unsigned char>(sdl[1])))
        return "f" + sdl.substr(1);
    if (sdl.size() == 4 && sdl.starts_with("KP_") &&
        std::isdigit(static_cast<unsigned char>(sdl[3])))
        return "kp_" + sdl.substr(3);
    if (const auto it = sdl_names().find(sdl); it != sdl_names().end())
        return it->second;
    return std::nullopt;
}

bool known_key(const std::string &token) {
    if (token.size() == 1)
        return std::isprint(static_cast<unsigned char>(token[0])) != 0;
    if (token.size() >= 2 && token[0] == 'f' &&
        std::isdigit(static_cast<unsigned char>(token[1])))
        return true;
    if (token.size() == 4 && token.starts_with("kp_") &&
        std::isdigit(static_cast<unsigned char>(token[3])))
        return true;
    for (const auto &[sdl, name] : sdl_names())
        if (name == token)
            return true;
    return false;
}

// The handlers, and the scopes each one serves.
std::uint64_t scopes(std::initializer_list<KeyScope> list) {
    std::uint64_t bits = 0;
    for (const auto scope : list)
        bits |= dcc::key_scope_bit(scope);
    return bits;
}

const std::map<std::string, std::uint64_t> &handlers() {
    using S = KeyScope;
    static const std::map<std::string, std::uint64_t> map{
        {"handle_events",
         scopes({S::anywhere, S::mode, S::outliner, S::paint, S::paint_session,
                 S::console, S::console_shading, S::console_channel,
                 S::render_settings, S::adjust, S::fixture,
                 S::transform, S::text, S::replay, S::proposal})},
        {"console_choice_event",
         scopes({S::object, S::console, S::console_shading, S::console_channel,
                 S::anywhere})},
        // The routing handle_events asks, which spells a few keys for it.
        {"key_owner",
         scopes({S::anywhere, S::mode, S::outliner, S::console, S::text,
                 S::transform, S::mesh_edit, S::fixture})},
        {"viewport_key",
         scopes({S::anywhere, S::mode, S::object, S::uv, S::seam_path,
                 S::stroke_path, S::live_stamp})},
        {"run_palette_command", scopes({S::mode})},
        // Visible controls invoke the same keys; numeric fields and menus
        // consume the standard text/menu navigation keys while focused.
        {"panel_resize_event", scopes({S::anywhere})},
        {"workspace_keyboard", scopes({S::text, S::console})},
        // Blender's keys over a number field the pointer rests on.
        {"workspace_number_key", scopes({S::number_field})},
        {"outliner_key", scopes({S::outliner})},
        // The stamp library panel takes typing for its search, and Escape,
        // Enter and Backspace while open.
        {"stamp_browser_event", scopes({S::text, S::sculpt_voxel})},
        // The alpha library panel likewise: search typing, Escape, Enter
        // and Backspace while open, from sculpt or paint.
        {"alpha_browser_event", scopes({S::text, S::sculpt, S::paint})},
        // The material library: search typing, Escape, Enter.
        {"material_library_event", scopes({S::text, S::sculpt, S::paint})},
        {"workspace_object", scopes({S::object})},
        {"workspace_remesh_rows", scopes({S::object, S::sculpt_surface})},
        {"workspace_tool_rows",
         scopes({S::sculpt, S::sculpt_surface, S::mode})},
        {"workspace_shelf",
         scopes({S::object, S::uv, S::sculpt_surface, S::mode})},
        // Escape cancels a row being dragged.
        {"outliner_drag_event", scopes({S::outliner})},
        // A rejected proposal puts the mode back as Y and D would.
        {"apply_proposal_restore", scopes({S::mode, S::sculpt})},
        {"propose", scopes({S::mode, S::sculpt})},
        // Join as voxels opens the result in sculpt, as Y would.
        {"join_selected", scopes({S::mode})},
        {"sculpt_key",
         scopes({S::mode, S::sculpt, S::sculpt_voxel, S::sculpt_surface,
                 S::pose_brush, S::pose_transform, S::stencil_transform})},
        {"face_set_key", scopes({S::sculpt_surface})},
        {"ctrl_tap", scopes({S::sculpt})},
        {"begin_stencil_transform", scopes({S::sculpt, S::paint})},
        {"gesture_key", scopes({S::gesture})},
        {"filter_key", scopes({S::filter})},
        {"mesh_edit_key", scopes({S::mesh_edit, S::plane_cut})},
        {"retopo_key", scopes({S::retopo})},
        // Its buttons press the paint keys they name.
        {"paint_shelf", scopes({S::paint, S::paint_session})},
        {"lookdev_key", scopes({S::lookdev})},
        {"node_editor_key", scopes({S::world_editor})},
        {"node_key", scopes({S::world_editor})},
        {"node_typing_key", scopes({S::world_typing})},
        {"node_search_key", scopes({S::world_search})},
        {"render_settings_key",
         scopes({S::render_settings, S::console, S::anywhere})},
        {"confirm_event", scopes({S::confirm})},
        {"render_view_event", scopes({S::anywhere, S::render_view})},
        {"render_output_menu_event", scopes({S::render_view})},
        {"load_with_progress", scopes({S::loading})},
        {"run_blocking", scopes({S::loading})},
        {"import_notes_event", scopes({S::import_notes})},
        {"welcome_event", scopes({S::welcome})},
        // Sculpt in clay presses Y, as the mode menu does.
        {"welcome_choose", scopes({S::mode})},
    };
    return map;
}

// Each SDLK_ name the sources test for, by the function testing it.
std::map<std::string, std::set<std::string>> scan_sources() {
    std::map<std::string, std::set<std::string>> found;
    const std::filesystem::path src =
        std::filesystem::path(FORMWRIGHT_SOURCE_DIR) / "src";
    for (const auto &entry : std::filesystem::directory_iterator(src)) {
        const auto name = entry.path().filename().string();
        // The agent and the contribution log spell keys rather than handling
        // them.
        if (entry.path().extension() != ".cpp" ||
            name == "viewport_agent.cpp" || name == "viewport_contrib.cpp")
            continue;
        std::ifstream in(entry.path());
        std::string line, function = "<" + name + " outside a function>";
        bool inside = false;
        while (std::getline(in, line)) {
            if (!inside && !line.empty() &&
                std::isspace(static_cast<unsigned char>(line[0])) == 0) {
                if (const auto at = line.find("Viewport::");
                    at != std::string::npos &&
                    line.find('(', at) != std::string::npos &&
                    line.back() != ';') {
                    const auto from = at + 10;
                    function = line.substr(from, line.find('(', from) - from);
                    inside = true;
                }
            }
            if (inside && line == "}") {
                inside = false;
                function = "<" + name + " outside a function>";
                continue;
            }
            for (auto at = line.find("SDLK_"); at != std::string::npos;
                 at = line.find("SDLK_", at + 5)) {
                auto end = at + 5;
                while (end < line.size() &&
                       (std::isalnum(static_cast<unsigned char>(line[end])) ||
                        line[end] == '_'))
                    ++end;
                found[function].insert(line.substr(at + 5, end - at - 5));
            }
        }
    }
    return found;
}

void every_handled_key_is_named() {
    // key token -> scopes naming it
    std::map<std::string, std::uint64_t> named;
    for (const auto &action : dcc::key_actions())
        for (const auto &chord : chords_of(action))
            named[chord.key] |= dcc::key_scope_bit(action.scope);
    std::map<std::string, std::uint64_t> handled; // key -> scopes handling it
    for (const auto &[function, keys] : scan_sources()) {
        const auto it = handlers().find(function);
        if (it == handlers().end()) {
            fail(function +
                 " tests for keys but is not a handler tests/test_keymap.cpp "
                 "knows: add it, with the scopes it serves");
            continue;
        }
        for (const auto &sdl : keys) {
            const auto token = key_token(sdl);
            if (!token) {
                fail(function + ": SDLK_" + sdl +
                     " has no chord spelling in tests/test_keymap.cpp");
                continue;
            }
            handled[*token] |= it->second;
            if ((named[*token] & it->second) == 0)
                fail(function + " handles the " + *token +
                     " key, but no action in include/dcc/viewport_keymap.hpp "
                     "names it in a scope " +
                     function + " serves");
        }
    }
    const auto digit = [](const std::string &key) {
        return key.size() == 1 &&
               std::isdigit(static_cast<unsigned char>(key[0])) != 0;
    };
    std::uint64_t digits_handled = 0;
    for (const auto &[key, bits] : handled)
        if (digit(key))
            digits_handled |= bits;
    for (const auto &action : dcc::key_actions())
        for (const auto &chord : chords_of(action)) {
            const auto bit = dcc::key_scope_bit(action.scope);
            // Digits are often tested as a range, SDLK_1 to SDLK_8.
            const bool seen =
                (handled[chord.key] & bit) != 0 ||
                (digit(chord.key) && (digits_handled & bit) != 0);
            if (!seen)
                fail(std::string(action.name) + " names the " + chord.key +
                     " key, but no " +
                     std::string(dcc::key_scope_name(action.scope)) +
                     " handler tests for it");
        }
}

void names_are_well_formed() {
    std::set<std::string_view> names;
    std::set<std::pair<KeyScope, std::string>> taken;
    for (const auto &action : dcc::key_actions()) {
        if (!names.insert(action.name).second)
            fail("Two actions are named " + std::string(action.name));
        if (action.name.find('.') == std::string_view::npos ||
            action.name.find(' ') != std::string_view::npos)
            fail(std::string(action.name) +
                 ": a name is group.verb, with no spaces");
        if (action.about.empty())
            fail(std::string(action.name) + " says nothing about itself");
        for (const auto &chord : chords_of(action)) {
            if (!known_key(chord.key))
                fail(std::string(action.name) + ": the agent cannot press \"" +
                     chord.key + "\"");
            const auto spelled = std::string(chord.ctrl ? "ctrl+" : "") +
                                 (chord.shift ? "shift+" : "") +
                                 (chord.alt ? "alt+" : "") + chord.key;
            if (!taken.insert({action.scope, spelled}).second)
                fail(spelled + " is named twice in " +
                     std::string(dcc::key_scope_name(action.scope)));
        }
    }
}

// The key as keyboard_owner sees it, as handle_events normalizes it.
int policy_key(const std::string &key) {
    if (key.size() == 1)
        return key[0];
    if (key == "up")
        return dcc::kInputUp;
    if (key == "down")
        return dcc::kInputDown;
    if (key == "left")
        return dcc::kInputLeft;
    if (key == "right")
        return dcc::kInputRight;
    if (key == "esc")
        return dcc::kInputEscape;
    if (key == "f2")
        return dcc::kInputF2;
    if (key == "f3")
        return dcc::kInputF3;
    if (key == "f9")
        return dcc::kInputF9;
    if (key == "enter" || key == "kp_enter")
        return '\r';
    if (key == "del")
        return dcc::kInputDelete;
    if (key == "tab")
        return '\t';
    if (key == "space")
        return ' ';
    if (key == "backspace")
        return 8;
    return 0;
}

// A context in which the scope is live, and the owner its keys must reach.
std::optional<std::pair<KeyboardContext, KeyboardOwner>>
routed(KeyScope scope) {
    using S = KeyScope;
    KeyboardContext c{};
    switch (scope) {
    case S::object:
        return std::pair{c, KeyboardOwner::viewport};
    case S::uv:
    case S::seam_path:
        c.uv_mode = true;
        return std::pair{c, KeyboardOwner::viewport};
    case S::mesh_edit:
        c.mesh_edit = true;
        return std::pair{c, KeyboardOwner::viewport};
    case S::stroke_path:
    case S::live_stamp:
        c.sculpt_active = true;
        return std::pair{c, KeyboardOwner::viewport};
    case S::outliner:
        c.outliner = true;
        return std::pair{c, KeyboardOwner::outliner};
    case S::fixture:
        c.fixture_panel = true;
        c.outliner = true;
        return std::pair{c, KeyboardOwner::fixture};
    case S::pose_brush:
        c.pose_brush = true;
        [[fallthrough]];
    case S::sculpt_surface:
        c.surface_sculpt = true;
        [[fallthrough]];
    case S::sculpt:
    case S::sculpt_voxel:
        c.sculpt_active = true;
        return std::pair{c, KeyboardOwner::sculpt};
    case S::paint:
        c.brush_on = c.picker_open = true;
        [[fallthrough]];
    case S::paint_session:
        c.paint_active = true;
        return std::pair{c, KeyboardOwner::paint};
    case S::render_settings:
        c.console_kind = 5;
        c.console = true;
        return std::pair{c, KeyboardOwner::console};
    case S::console_channel:
        c.console_kind = 2;
        c.console = true;
        return std::pair{c, KeyboardOwner::console};
    case S::console_shading:
        c.console_kind = 1;
        [[fallthrough]];
    case S::console:
        c.console = true;
        return std::pair{c, KeyboardOwner::console};
    case S::transform:
        c.transform = true;
        return std::pair{c, KeyboardOwner::transform};
    case S::text:
        c.text_entry = true;
        return std::pair{c, KeyboardOwner::text};
    default:
        // Taken before keyboard_owner is asked: the window-level keys, the
        // panels that own the keyboard while open, the modal states.
        return std::nullopt;
    }
}

void named_keys_reach_their_handler() {
    for (const auto &action : dcc::key_actions()) {
        const auto route = routed(action.scope);
        if (!route)
            continue;
        for (const auto &chord : chords_of(action)) {
            // A modifier alone is a tap, seen before any owner is asked.
            if (chord.key == "lctrl" || chord.key == "rctrl")
                continue;
            const auto owner =
                dcc::keyboard_owner(route->first, policy_key(chord.key),
                                    chord.ctrl, chord.shift, chord.alt);
            if (owner != route->second)
                fail(std::string(action.name) + " (" +
                     std::string(action.chord) + ") is never reached in " +
                     std::string(dcc::key_scope_name(action.scope)) +
                     ": keyboard_owner gives the key to another owner");
        }
    }
}

void typing_keeps_its_keys() {
    KeyboardContext typing{};
    typing.text_entry = true;
    if (dcc::keyboard_owner(typing, 'u', false, false, false) !=
        KeyboardOwner::text)
        fail("A U typed into a name or a search must not unwrap");
    KeyboardContext moving{};
    moving.transform = true;
    if (dcc::keyboard_owner(moving, 'u', false, true, false) !=
        KeyboardOwner::transform)
        fail("Shift+U during a transform must not unwrap");
}

} // namespace

int main() {
    names_are_well_formed();
    every_handled_key_is_named();
    named_keys_reach_their_handler();
    typing_keeps_its_keys();
    if (failures != 0) {
        std::cerr << failures << " keymap failure(s)\n";
        return 1;
    }
    std::cout << dcc::key_actions().size() << " named key actions\n";
    return 0;
}
