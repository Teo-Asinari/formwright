// The agent inbox: how a session outside the app drives it
// (docs/AGENT_DRIVEN_WORKFLOW.md).
//
// A request is a JSON file dropped in <dir>/inbox; its reply appears in
// <dir>/outbox under the same name. <dir> is --agent DIR, or by default
// %LOCALAPPDATA%\Formwright\agent (agent-headless for a --headless instance;
// ~/.config/formwright elsewhere). Files are claimed by renaming, so two
// instances sharing an inbox never both run a request.
//
// Requests run one at a time, between frames, on the main thread: what a
// request does is what a key press does at the same moment. Keys, the mouse
// and strokes are injected as ordinary SDL events -- strokes through the
// session replay -- so everything the hand can do, an agent can do, through
// the same code. Positions are screenshot pixels, top left at 0, 0.
#include "viewport_agent.hpp"

#include "gpu_path_trace.hpp"

#include "dcc/viewport_keymap.hpp"
#include "dcc/viewport_stats.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>
#include <tuple>
#include <utility>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace formwright_viewport {
namespace {

using Request = Viewport::AgentRequest;
using dcc::rec::Json;
using dcc::rec::Value;

constexpr const char *kShadeNames[]{"wireframe", "solid", "material",
                                    "rendered", "path traced"};

struct MethodDoc {
    const char *name, *args, *does;
};
constexpr MethodDoc kMethods[]{
    {"ping", "",
     "who is listening: pid, project, headless, and the last frame's CPU "
     "ms in the scene, UI and the rest"},
    {"methods", "", "this list"},
    {"state", "",
     "mode, shading, camera, screen size, objects, open panels, recent "
     "messages, RAM"},
    {"props", "", "every property: name, its range or choices, its value"},
    {"get", "names?: [name or prefix.]",
     "properties by name or prefix (all when omitted)"},
    {"set", "values: {name: value}",
     "sets properties in order, as their panels would"},
    {"select", "objects: [name or index]",
     "selects objects, as clicking their outliner rows; the first is the "
     "active one"},
    {"commands", "all?: bool",
     "the palette's commands in this mode, and the named key actions live "
     "now (all: every action, with the scope it needs)"},
    {"command", "name: string",
     "runs a palette command, as Enter on it, or a named key action, as "
     "its key; an action whose scope is not live is refused"},
    {"keys", "keys: [\"ctrl+s\", \"tab\", \"shift+a\", ...]",
     "presses each chord in turn, a frame apart"},
    {"text", "text: string", "types text into the focused field"},
    {"mouse",
     "actions: [{move|click|down|up|wheel: [x, y]} | {drag: "
     "[[x, y], [x, y]], steps?}], button?, mods?, amount?",
     "pointer input, one event a frame"},
    {"stroke",
     "strokes: [{points: [[x, y, pressure?]], duration?} | {samples: "
     "[[t, x, y, pressure, tilt_x, tilt_y]], camera?, brush?}], speed?, "
     "protect?",
     "sculpt or paint strokes through the replay path, in the current mode "
     "and object; answers when they have landed. They leave what the hand "
     "sculpted unchanged unless protect: false"},
    {"screenshot", "path?: string, clean?: bool",
     "writes the next frame as PNG; clean: the scene alone, without the "
     "interface or the scene's overlays"},
    {"record", "path?: string, stop?: bool, fps?: number, clean?: bool",
     "writes every frame as PNG to a folder, with frames.txt giving each "
     "frame's time, until record stop: true; answers the folder and frames. "
     "With fps, strokes replay on the recording's clock (1/fps a frame), so "
     "the frames play back smoothly at that rate however slowly they drew. "
     "clean: the scene alone, without the interface, the brush reticle, "
     "the tube's ghost or gizmos"},
    {"view_lock", "on: bool",
     "on: every frame is drawn from the camera as it is now, while strokes "
     "still replay from their own cameras; off: back to the working camera"},
    {"glide",
     "frames: number, yaw?, pitch?, distance?, target?: [x, y, z] | poses: "
     "[[x, y, z, yaw, pitch, distance]]",
     "eases the camera to the given pose over that many frames, one step a "
     "frame, or takes the poses one a frame (a recorded path); answers when "
     "it arrives"},
    {"wait", "frames: number", "lets frames pass"},
    {"propose", "label: string",
     "holds what follows for the user: a proposal they keep (Enter) or "
     "reject (Ctrl+Backspace), which puts everything back -- sculpt, paint, "
     "scene, World and settings"},
    {"accept", "", "keeps the open proposal"},
    {"reject", "",
     "throws the open proposal away: the project reopens as it was when "
     "proposed. Answers before reopening; ping answers once it is back"},
    {"contributions", "limit?: number",
     "the contribution log: who made which change (hand, agent, replay); "
     "the last entries (50) and totals by author and type"},
    {"open", "path: string, force?: bool",
     "opens a project (force skips the unsaved-work question)"},
    {"quit", "force?: bool", "closes the app"},
};

std::filesystem::path default_agent_dir(bool headless) {
    const char *name = headless ? "agent-headless" : "agent";
#if defined(_WIN32)
    const char *base = SDL_getenv("LOCALAPPDATA");
    return base == nullptr ? std::filesystem::path{}
                           : std::filesystem::path(base) / "Formwright" / name;
#else
    const char *home = SDL_getenv("HOME");
    return home == nullptr
               ? std::filesystem::path{}
               : std::filesystem::path(home) / ".config" / "formwright" / name;
#endif
}

int process_id() {
#if defined(_WIN32)
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

// Written beside and renamed over, so a reader never sees half a reply.
void write_atomic(const std::filesystem::path &path, const std::string &text) {
    auto partial = path;
    partial += ".partial";
    {
        std::ofstream out(partial, std::ios::binary);
        out << text;
    }
    std::error_code ec;
    std::filesystem::rename(partial, path, ec);
}

std::string lower(std::string text) {
    for (char &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string quoted_array(const std::vector<std::string> &items) {
    std::string out = "[";
    for (const auto &item : items)
        out += (out.size() > 1 ? "," : "") + dcc::rec::quote(item);
    return out + "]";
}

std::string scope_names(std::uint64_t scopes) {
    std::vector<std::string> names;
    for (std::size_t i = 0; i < static_cast<std::size_t>(dcc::KeyScope::count);
         ++i)
        if (const auto scope = static_cast<dcc::KeyScope>(i);
            (scopes & dcc::key_scope_bit(scope)) != 0)
            names.emplace_back(dcc::key_scope_name(scope));
    return quoted_array(names);
}

// --- keys --------------------------------------------------------------

std::uint16_t modifier(const std::string &token) {
    if (token == "ctrl" || token == "control")
        return KMOD_LCTRL;
    if (token == "shift")
        return KMOD_LSHIFT;
    if (token == "alt")
        return KMOD_LALT;
    return 0;
}

SDL_Keycode key_named(const std::string &token) {
    static const std::pair<const char *, const char *> kAliases[]{
        {"esc", "Escape"},       {"enter", "Return"},  {"del", "Delete"},
        {"pgup", "PageUp"},      {"pgdn", "PageDown"}, {"pageup", "PageUp"},
        {"pagedown", "PageDown"}};
    if (token.size() == 1)
        return static_cast<SDL_Keycode>(token[0]);
    for (const auto &[alias, name] : kAliases)
        if (token == alias)
            return SDL_GetKeyFromName(name);
    if (token == "plus")
        return static_cast<SDL_Keycode>('+');
    // The keypad and the bare Ctrls, which SDL names with spaces and pluses.
    static const std::pair<const char *, const char *> kSpelled[]{
        {"kp_plus", "Keypad +"},   {"kp_minus", "Keypad -"},
        {"kp_period", "Keypad ."}, {"kp_enter", "Keypad Enter"},
        {"lctrl", "Left Ctrl"},    {"rctrl", "Right Ctrl"}};
    for (const auto &[spelled, name] : kSpelled)
        if (token == spelled)
            return SDL_GetKeyFromName(name);
    if (token.size() == 4 && token.starts_with("kp_") &&
        std::isdigit(static_cast<unsigned char>(token[3])))
        return SDL_GetKeyFromName(("Keypad " + token.substr(3)).c_str());
    return SDL_GetKeyFromName(token.c_str());
}

struct Chord {
    SDL_Keycode key{};
    std::uint16_t mods{};
};

// "ctrl+shift+z", "f12", "tab", "["; "+" alone is "plus".
std::optional<Chord> parse_chord(const std::string &text) {
    Chord chord;
    std::stringstream parts(lower(text));
    std::string token, key;
    while (std::getline(parts, token, '+')) {
        if (const auto mod = modifier(token); mod != 0)
            chord.mods = static_cast<std::uint16_t>(chord.mods | mod);
        else
            key = token;
    }
    chord.key = key.empty() ? SDLK_UNKNOWN : key_named(key);
    if (chord.key == SDLK_UNKNOWN)
        return std::nullopt;
    return chord;
}

// The text a real keyboard would also send for this chord, if any.
std::string chord_text(const Chord &chord) {
    if ((chord.mods & (KMOD_CTRL | KMOD_ALT)) != 0 || chord.key < 32 ||
        chord.key > 126)
        return {};
    auto c = static_cast<char>(chord.key);
    if ((chord.mods & KMOD_SHIFT) != 0)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return std::string(1, c);
}

// --- answering ---------------------------------------------------------

using Handler = void (*)(Viewport &, Request &);

void reply_with(Request &r, std::string result) {
    r.steps.push_back({[&r, result = std::move(result)] {
        r.result = result;
        return true;
    }});
}

// Lets frames pass, so what was pushed has been handled and drawn.
void settle(Request &r, int frames) {
    auto left = std::make_shared<int>(frames);
    r.steps.push_back({[left] { return --*left <= 0; }});
}

void op_ping(Viewport &v, Request &r) {
    reply_with(
        r,
        Json()
            .str("app", "formwright")
            .integer("pid", process_id())
            .str("project", v.preview.empty() ? std::string()
                                              : v.paint_project_path.string())
            .boolean("headless", v.headless)
            .integer("frame", static_cast<std::int64_t>(v.agent_frame_count))
            // The last frame's CPU time in the scene, the UI and the rest,
            // so a panel or mode that slows every frame can be found.
            .num("scene_cpu_ms", v.scene_cpu_ms)
            .num("ui_cpu_ms", v.ui_cpu_ms)
            .num("other_cpu_ms", v.other_cpu_ms)
            .num("scene_cpu_peak", std::exchange(v.scene_cpu_peak, 0.0))
            .num("ui_cpu_peak", std::exchange(v.ui_cpu_peak, 0.0))
            .num("other_cpu_peak", std::exchange(v.other_cpu_peak, 0.0))
            .str("dir", v.agent_inbox().string())
            .text());
}

void op_methods(Viewport &, Request &r) {
    std::string list = "[";
    for (const auto &m : kMethods)
        list += (list.size() > 1 ? "," : "") + Json()
                                                   .str("name", m.name)
                                                   .str("args", m.args)
                                                   .str("does", m.does)
                                                   .text();
    reply_with(r, Json().raw("methods", list + "]").text());
}

// How much of an object was sculpted by hand: triangles marked, of all.
// The live surface sculpt for the object being sculpted, its draws
// otherwise.
std::pair<std::size_t, std::size_t> hand_marks(const Viewport &v,
                                               std::size_t object) {
    if (v.sculpt_on && v.surface_mode && v.surface &&
        static_cast<int>(object) == v.sculpt_object)
        return {v.surface->surface().hand_count(),
                v.surface->surface().triangle_count()};
    const auto &node = v.scene.objects[object];
    std::size_t marked = 0, total = 0;
    for (std::size_t d = node.first_draw;
         d < std::min<std::size_t>(node.first_draw + node.draw_count,
                                   v.scene.draws.size());
         ++d) {
        const auto &draw = v.scene.draws[d];
        total += draw.index_count / 3U;
        marked += static_cast<std::size_t>(
            std::count(draw.hand.begin(), draw.hand.end(), std::uint8_t{1}));
    }
    return {marked, total};
}

// Exact world-space corner statistics, including the live sculpt. This lets
// input-driven regressions compare a sculpt before and after committing it.
std::string selected_world_geometry(Viewport &v, std::size_t object) {
    std::array<double, 3> sum{};
    dcc::Vec3 low{1e30F, 1e30F, 1e30F}, high{-1e30F, -1e30F, -1e30F};
    std::uint64_t count = 0;
    const auto add_point = [&](dcc::Vec3 p) {
        sum[0] += p.x;
        sum[1] += p.y;
        sum[2] += p.z;
        low = {std::min(low.x, p.x), std::min(low.y, p.y),
               std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y),
                std::max(high.z, p.z)};
        ++count;
    };
    if (v.sculpt_on && static_cast<int>(object) == v.sculpt_object &&
        v.sculpt) {
        if (v.surface_mode && v.surface) {
            const auto &surface = v.surface->surface();
            for (std::uint32_t t = 0; t < surface.triangle_capacity(); ++t)
                if (surface.triangle_alive(t))
                    for (const auto vertex : surface.triangle(t))
                        add_point(surface.position(vertex));
        } else {
            const auto mesh = v.sculpt->mesh();
            for (const auto vertex : mesh.indices)
                add_point(mesh.vertices[vertex].position);
        }
    } else {
        const auto &node = v.scene.objects[object];
        for (std::uint32_t d = 0; d < node.draw_count; ++d) {
            const auto &draw = v.scene.draws[node.first_draw + d];
            for (std::uint32_t k = 0; k < draw.index_count; ++k)
                add_point(mat4_point(
                    v.object_model[object],
                    v.scene.vertices[v.scene.indices[draw.first_index + k]]
                        .position));
        }
    }
    if (count == 0)
        return "null";
    const double divisor = static_cast<double>(count);
    return Json()
        .nums("centroid",
              {sum[0] / divisor, sum[1] / divisor, sum[2] / divisor})
        .nums("low", {low.x, low.y, low.z})
        .nums("high", {high.x, high.y, high.z})
        .integer("corners", static_cast<std::int64_t>(count))
        .text();
}

std::string objects_json(Viewport &v) {
    if (v.models_dirty)
        v.rebuild_models();
    std::string out = "[";
    for (std::size_t i = 0; i < v.scene.objects.size(); ++i) {
        const bool selected = v.selected_objects.contains(static_cast<int>(i));
        Json object;
        object.integer("index", static_cast<std::int64_t>(i))
            .str("name", v.scene.objects[i].name)
            .boolean("selected", selected)
            .integer("parent", v.scene.objects[i].parent)
            .boolean("collection", v.scene.objects[i].kind ==
                                       dcc::PreviewNodeKind::collection)
            .boolean("hide_viewport", v.scene.objects[i].hide_viewport)
            .boolean("hide_render", v.scene.objects[i].hide_render)
            .boolean("exclude", v.scene.objects[i].exclude)
            .boolean("hide_select", v.scene.objects[i].hide_select)
            .boolean("holdout", v.scene.objects[i].holdout)
            .boolean("indirect_only", v.scene.objects[i].indirect_only)
            .boolean("shadow_catcher", v.scene.objects[i].shadow_catcher)
            .boolean("flat_shading", v.scene.objects[i].flat_shading)
            .integer("color_tag", v.scene.objects[i].color_tag)
            .boolean("deleted",
                     i < v.object_deleted.size() && v.object_deleted[i] != 0)
            .integer("draws", v.scene.objects[i].draw_count)
            .integer("first_draw", v.scene.objects[i].first_draw);
        if (i < v.object_model.size() && i < v.object_frames.size()) {
            const auto at =
                mat4_point(v.object_model[i], v.object_frames[i].center);
            object.nums("world_center", {at.x, at.y, at.z});
            // The world model's 3x3, column by column, so a check can tell
            // which way the object's axes point.
            const auto origin = mat4_point(v.object_model[i], {});
            object.nums("world_origin", {origin.x, origin.y, origin.z});
            const auto &m = v.object_model[i].m;
            object.nums("world_axes", {m[0], m[1], m[2], m[4], m[5], m[6],
                                       m[8], m[9], m[10]});
        }
        if (i < v.object_xform.size()) {
            const auto &t = v.object_xform[i];
            object.nums("location",
                        {t.translation.x, t.translation.y, t.translation.z});
            object.nums("rotation",
                        {t.rotation.x, t.rotation.y, t.rotation.z});
            object.nums("scale", {t.scale.x, t.scale.y, t.scale.z});
        }
        if (const auto [marked, total] = hand_marks(v, i); marked != 0)
            object.integer("hand_triangles", static_cast<std::int64_t>(marked))
                .num("hand_fraction",
                     static_cast<double>(marked) / static_cast<double>(total));
        if (v.sculpt_on && v.surface_mode && v.surface &&
            static_cast<int>(i) == v.sculpt_object) {
            // For checking what a stroke changed: the whole surface, and the
            // hand's triangles alone, corners and positions.
            const auto &m = v.surface->surface();
            std::uint64_t h = 1469598103934665603ULL;
            const auto mix = [&h](std::uint32_t word) {
                h = (h ^ word) * 1099511628211ULL;
            };
            for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t) {
                if (!m.triangle_alive(t) || !m.triangle_hand(t))
                    continue;
                mix(t);
                for (const auto c : m.triangle(t)) {
                    const auto p = m.position(c);
                    mix(c);
                    mix(std::bit_cast<std::uint32_t>(p.x));
                    mix(std::bit_cast<std::uint32_t>(p.y));
                    mix(std::bit_cast<std::uint32_t>(p.z));
                }
            }
            char hex[2][17];
            std::snprintf(hex[0], sizeof hex[0], "%016llx",
                          static_cast<unsigned long long>(m.state_hash()));
            std::snprintf(hex[1], sizeof hex[1], "%016llx",
                          static_cast<unsigned long long>(h));
            object.str("surface_hash", hex[0]).str("hand_hash", hex[1]);
        }
        if (selected)
            object.raw("world_geometry", selected_world_geometry(v, i));
        out += (out.size() > 1 ? "," : "") + object.text();
    }
    return out + "]";
}

// The open paint stack, top layer last, as the layer panel lists it.
std::string layers_json(Viewport &v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.paint.layers.size(); ++i) {
        const auto &l = v.paint.layers[i];
        out +=
            (out.size() > 1 ? "," : "") +
            Json()
                .str("name", l.name)
                .boolean("visible", l.visible)
                .num("opacity", l.opacity)
                .str("blend", dcc::layer_blend_name(l.blend))
                .str("channels", layer_channel_letters(l))
                .nums("influence", {l.channel_weight(0), l.channel_weight(1),
                                    l.channel_weight(2), l.channel_weight(3),
                                    l.channel_weight(4), l.channel_weight(5),
                                    l.channel_weight(6)})
                .boolean("active", i == v.paint.active_layer)
                .text();
    }
    return out + "]";
}

// Each paint channel: armed (a stroke writes it) and selected (the one the
// colour/value rows edit).
std::string paint_channels_json(Viewport &v) {
    std::string out = "[";
    for (std::size_t c = 0; c < kChannelCount; ++c)
        out += (c ? "," : "") + Json()
                                    .str("name", kChannelNames[c])
                                    .boolean("armed", v.channel_armed[c])
                                    .boolean("selected", v.paint_channel == c)
                                    .text();
    return out + "]";
}

// Explicit agent reads inspect CPU bake output without forcing a rebake.
std::string paint_bake_json(Viewport &v) {
    Json maps;
    for (const auto &[name, map] : v.paint.bake) {
        std::uint64_t hash = 1469598103934665603ULL;
        for (const float value : map.pixels)
            hash = (hash ^ std::bit_cast<std::uint32_t>(value)) *
                   1099511628211ULL;
        char hex[32];
        std::snprintf(hex, sizeof hex, "%016llx",
                      static_cast<unsigned long long>(hash));
        std::vector<double> samples;
        if (map.width && map.height)
            for (const float row : {.25F, .75F})
                for (const float column : {.125F, .375F, .625F, .875F}) {
                    const auto x = static_cast<std::uint32_t>(
                        column * static_cast<float>(map.width));
                    const auto y = static_cast<std::uint32_t>(
                        row * static_cast<float>(map.height));
                    for (std::uint32_t c = 0; c < 4; ++c)
                        samples.push_back(map.at(x, y, c));
                }
        maps.raw(name, Json()
                           .integer("width", map.width)
                           .integer("height", map.height)
                           .str("hash", hex)
                           .nums("samples", samples)
                           .text());
    }
    return Json()
        .boolean("current", v.paint_bake_current())
        .integer("undo_count",
                 static_cast<std::int64_t>(v.paint_history.undo_count()))
        .integer("redo_count",
                 static_cast<std::int64_t>(v.paint_history.redo_count()))
        .integer("generation",
                 static_cast<std::int64_t>(v.paint.bake_generation))
        .integer("source", v.paint.bake_source_used)
        .integer("bake_source", v.paint.bake_source)
        .integer("object", v.paint.bake_object)
        .integer("geometry_revision",
                 static_cast<std::int64_t>(v.geometry_revision))
        .integer("transform_revision",
                 static_cast<std::int64_t>(v.transform_revision))
        .raw("maps", maps.text())
        .text();
}

// The World / Compositor node editor: which graph, where its header strip
// is (UI units), its nodes and what its graph was refused for.
std::string node_editor_json(Viewport &v) {
    auto &ed = v.node_editor;
    std::string names = "[";
    if (const auto *nodes = ed.open ? ed.nodes() : nullptr)
        for (const auto &[name, node] : nodes->members)
            names += (names.size() > 1 ? "," : "") +
                     Json()
                         .str("name", name)
                         .str("type", node.get("type") != nullptr
                                          ? node.get("type")->text
                                          : std::string())
                         .text();
    const float bar =
        ed.maximized
            ? 0.F
            : std::round(static_cast<float>(ed.height) * (1.F - ed.share));
    return Json()
        .boolean("open", ed.open)
        .boolean("compositor", ed.kind == NodeEditorKind::compositor)
        .boolean("surface", ed.kind == NodeEditorKind::surface)
        .boolean("shading_workspace", v.shading_workspace)
        .integer("material", ed.material)
        .num("bar_top", bar)
        .str("path", v.node_editor_path().string())
        .str("error", ed.error)
        .raw("nodes", names + "]")
        .raw("picker", ed.open ? v.node_picker_json() : std::string("null"))
        .raw("items", ed.open ? v.node_items_json() : std::string("[]"))
        .text();
}

// The light or camera settings panel: whether it shows and has the keys,
// the row they edit, and each row's name and value as drawn.
std::string fixture_json(Viewport &v) {
    std::string rows = "[";
    const bool open = v.fixture_panel_open();
    for (int row = 0; open && row < v.fixture_row_count(); ++row) {
        const char *name = "";
        char value[32];
        v.fixture_row_text(row, name, value, sizeof value);
        rows += (rows.size() > 1 ? "," : "") +
                Json().str("name", name).str("value", value).text();
    }
    return Json()
        .boolean("open", open)
        .boolean("focused", v.fixture_panel_focused())
        .num("field", v.fixture_field)
        .raw("rows", rows + "]")
        .text();
}

std::string uv_editor_json(Viewport &v) {
    if (v.edit_mode)
        v.ensure_uv_diagnostics();
    Json out;
    out.str("visualization",
            v.uv_visualization == dcc::UvVisualization::islands   ? "islands"
            : v.uv_visualization == dcc::UvVisualization::density ? "density"
            : v.uv_visualization == dcc::UvVisualization::islands_density
                ? "islands_density"
                : "stretch")
        .num("density_reference",
             v.uv_density_reference() * v.uv_texture_resolution())
        .num("average_density",
             v.uv_average_density * v.uv_texture_resolution())
        .num("min_density", v.uv_min_density * v.uv_texture_resolution())
        .num("max_density", v.uv_max_density * v.uv_texture_resolution())
        .num("max_stretch", v.uv_max_stretch)
        .integer("invalid_triangles",
                 static_cast<std::int64_t>(v.uv_invalid_triangles))
        .integer("diagnostic_rebuilds",
                 static_cast<std::int64_t>(v.uv_diagnostics_rebuilds))
        .boolean("active", v.edit_mode)
        .str("atlas", v.atlas_view == Viewport::AtlasView::large    ? "large"
                      : v.atlas_view == Viewport::AtlasView::docked ? "docked"
                                                                    : "off")
        .nums("rect", {v.atlas_x, v.atlas_y, v.atlas_side, v.atlas_side})
        .nums("panel", {v.atlas_panel_x, v.atlas_panel_y, v.atlas_panel_w,
                        v.atlas_panel_h})
        .boolean("floating", v.atlas_floating)
        .num("checker_squares", v.uv_checker_squares)
        .integer("islands", static_cast<std::int64_t>(v.uv_layout.islands))
        .integer("selected",
                 v.selected_island == std::numeric_limits<std::uint32_t>::max()
                     ? -1
                     : static_cast<std::int64_t>(v.selected_island));
    if (v.edit_mode && v.atlas_side > 0 &&
        v.selected_island < v.uv_layout.islands) {
        const auto centre = v.uv_selection_centre();
        out.nums("selection_uv_center", {centre[0], centre[1]});
        float lo_u = std::numeric_limits<float>::max(), lo_v = lo_u;
        float hi_u = -lo_u, hi_v = -lo_u;
        for (std::size_t t = 0; t < v.uv_layout.triangle_islands.size(); ++t) {
            if (!v.uv_island_selected(v.uv_layout.triangle_islands[t]))
                continue;
            for (std::size_t k = 0; k < 3; ++k) {
                const auto &corner =
                    v.uv_vertices[v.uv_path_indices[t * 3 + k]];
                lo_u = std::min(lo_u, corner.u);
                hi_u = std::max(hi_u, corner.u);
                lo_v = std::min(lo_v, corner.v);
                hi_v = std::max(hi_v, corner.v);
            }
        }
        out.nums("selection_uv_bounds", {lo_u, lo_v, hi_u, hi_v});
        out.nums("gizmo_center",
                 {v.atlas_x +
                      ((centre[0] - v.atlas_centre.x) * v.atlas_zoom + .5F) *
                          v.atlas_side,
                  v.atlas_y +
                      (.5F - (centre[1] - v.atlas_centre.y) * v.atlas_zoom) *
                          v.atlas_side});
        out.num("gizmo_arm",
                Viewport::kAtlasGizmoArmPx * v.theme.atlas.gizmo_size);
    }
    if (v.edit_mode) {
        std::uint64_t mapping = 1469598103934665603ULL, geometry = mapping;
        const auto mix = [](std::uint64_t &hash, float value) {
            hash = (hash ^ std::bit_cast<std::uint32_t>(value)) *
                   1099511628211ULL;
        };
        for (auto index : v.uv_path_indices) {
            const auto &vertex = v.uv_vertices[index];
            mix(mapping, vertex.u);
            mix(mapping, vertex.v);
            mix(geometry, vertex.position.x);
            mix(geometry, vertex.position.y);
            mix(geometry, vertex.position.z);
        }
        char a[17], b[17];
        std::snprintf(a, sizeof a, "%016llx",
                      static_cast<unsigned long long>(mapping));
        std::snprintf(b, sizeof b, "%016llx",
                      static_cast<unsigned long long>(geometry));
        out.str("mapping_hash", a)
            .str("geometry_hash", b)
            .integer("triangles",
                     static_cast<std::int64_t>(v.uv_path_indices.size() / 3));
    }
    out.boolean("unwrapping", v.uv_unwrap_job != nullptr)
        .integer("selection_count",
                 static_cast<std::int64_t>(v.selected_uv_islands.size()))
        .integer("transform_axis", v.uv_xf_axis)
        .str("transform_numeric", v.uv_xf_numeric)
        .integer("transform", static_cast<int>(v.uv_xf));
    const auto marker_screen = [&](const char *name, dcc::Vec3 point) {
        float x{}, y{};
        if (v.project_to_screen(point, x, y))
            out.nums(name, {x * v.ui_scale, y * v.ui_scale});
    };
    if (v.uv_path_hover_valid)
        marker_screen("hover_screen", v.uv_path_hover_point);
    if (v.uv_path_has_anchor)
        marker_screen("anchor_screen", v.uv_path_anchor_point);
    out.boolean("seam_tool", v.uv_path_active)
        .boolean("seam_anchor", v.uv_path_has_anchor)
        .integer("seam_marks",
                 static_cast<std::int64_t>(v.marked_uv_seams.size()))
        .integer("scene_seams",
                 static_cast<std::int64_t>(v.scene.seams.size()))
        .integer("path_corners",
                 static_cast<std::int64_t>(v.uv_path_graph.corner_count()));
    return out.text();
}

void op_state(Viewport &v, Request &r) {
    int w{}, h{};
    v.framebuffer_size(w, h);
    std::uint64_t voxel_paint_hash = 1469598103934665603ULL;
    if (v.sculpt)
        v.sculpt->material().each(
            [&](dcc::VoxelCoord cell, const dcc::VoxelPbr &paint) {
                for (const auto axis : {cell.x, cell.y, cell.z})
                    voxel_paint_hash =
                        (voxel_paint_hash ^ static_cast<std::uint32_t>(axis)) *
                        1099511628211ULL;
                for (const auto byte : dcc::voxel_pbr_bytes(paint))
                    voxel_paint_hash =
                        (voxel_paint_hash ^ byte) * 1099511628211ULL;
            });
    // The live session's custom relief, hashed patch by patch and summed,
    // so the hash does not depend on the order patches are stored in.
    std::uint64_t relief_hash = 0;
    if (v.sculpt)
        v.sculpt->relief().each([&](dcc::VoxelCoord cell,
                                    const dcc::ReliefPatch &patch) {
            std::uint64_t digest = 1469598103934665603ULL;
            for (const auto axis : {cell.x, cell.y, cell.z})
                digest = (digest ^ static_cast<std::uint32_t>(axis)) *
                         1099511628211ULL;
            for (const auto value : patch.height)
                digest = (digest ^ static_cast<std::uint16_t>(value)) *
                         1099511628211ULL;
            for (const auto &t : patch.paint)
                for (const auto byte : {t.color[0], t.color[1], t.color[2],
                                        t.coverage, t.roughness, t.metallic})
                    digest = (digest ^ byte) * 1099511628211ULL;
            relief_hash += digest;
        });
    const Json panels = Json()
                            .boolean("outliner", v.outliner_open)
                            .boolean("sculpt_isolate", v.sculpt_isolate)
                            .boolean("memory", v.show_memory)
                            .boolean("lookdev", v.lookdev_open)
                            .boolean("world_editor", v.node_editor.open)
                            .boolean("render_view", v.render_view_open)
                            .boolean("palette", v.command_palette.open)
                            .boolean("confirm", v.confirm_open);
    reply_with(
        r,
        Json()
            .str("project", v.preview.empty() ? std::string()
                                              : v.paint_project_path.string())
            .str("mode", v.rec_mode())
            .str("shading", kShadeNames[static_cast<std::size_t>(v.shade)])
            .object("camera", v.rec_camera())
            .nums("screen", {static_cast<double>(w), static_cast<double>(h)})
            .num("ui_scale", v.ui_scale)
            .boolean("unsaved", v.paint_unsaved || v.sculpt_unsaved)
            .boolean("replaying", v.replay != nullptr)
            .object("panels", panels)
            .raw("mesh_edit", Json()
                                  .boolean("active", v.mesh_edit)
                                  .boolean("cut", v.plane_cut)
                                  .boolean("ready", v.plane_cut_ready)
                                  .boolean("caps", v.plane_cut_cap)
                                  .integer("axis", v.plane_cut_axis)
                                  .text())
            .raw("sculpt",
                 Json()
                     .boolean("voxel_size_overlay",
                              v.show_voxel_size && v.sculpt_on &&
                                  !v.surface_mode && v.sculpt != nullptr)
                     .num("active_voxel_size",
                          v.sculpt_on && !v.surface_mode && v.sculpt
                              ? v.sculpt->volume().voxel_size()
                              : 0)
                     .num("remesh_voxel_size", v.active_remesh_voxel())
                     .boolean("remesh_preview", v.show_remesh_guide)
                     .num("brush_min", v.sculpt ? v.sculpt->brush_min() : 0.F)
                     .num("brush_max", v.sculpt ? v.sculpt->brush_max() : 0.F)
                     .integer("revision", v.sculpt ? static_cast<std::int64_t>(
                                                         v.sculpt->revision())
                                                   : 0)
                     .str("paint_hash", std::to_string(voxel_paint_hash))
                     .str("relief_hash", std::to_string(relief_hash))
                     .integer("relief_cells",
                              v.sculpt ? static_cast<std::int64_t>(
                                             v.sculpt->relief().patch_count())
                                       : 0)
                     .integer("scene_reliefs", static_cast<std::int64_t>(
                                                   v.scene.reliefs.size()))
                     .integer("paint_samples",
                              v.sculpt
                                  ? static_cast<int>(
                                        v.sculpt->material().sample_count())
                                  : 0)
                     .text())
            .raw("uv", uv_editor_json(v))
            .raw("paint_timing",
                 Json()
                     .boolean("synchronized", v.show_paint_timing)
                     .boolean("landed", v.paint_last_stroke_landed)
                     .integer("resolution", v.paint.resolution)
                     .num("coverage_build_ms", v.paint_coverage_build_ms)
                     .integer("cpu_coverage",
                              static_cast<std::int64_t>(
                                  v.paint_last_stroke.cpu_coverage))
                     .integer("gpu_coverage",
                              static_cast<std::int64_t>(
                                  v.paint_last_stroke.gpu_coverage))
                     .integer("strokes", static_cast<std::int64_t>(
                                             v.paint_strokes_finished))
                     .num("coverage_ms", v.paint_last_stroke.coverage_ms)
                     .num("undo_ms", v.paint_last_stroke.undo_ms)
                     .num("undo_wait_ms", v.paint_last_stroke.undo_wait_ms)
                     .num("undo_commit_ms", v.paint_last_stroke.undo_commit_ms)
                     .num("submit_ms", v.paint_last_stroke.submit_ms)
                     .num("composite_ms", v.paint_last_stroke.composite_ms)
                     .num("total_ms", v.paint_last_stroke.total_ms)
                     .integer("dabs", static_cast<std::int64_t>(
                                          v.paint_last_stroke.dabs))
                     .integer("flushes", static_cast<std::int64_t>(
                                             v.paint_last_stroke.flushes))
                     .integer("tiles", static_cast<std::int64_t>(
                                           v.paint_last_stroke.tiles))
                     .text())
            .raw("node_editor", node_editor_json(v))
            .raw("fixture", fixture_json(v))
            .raw("workspace", v.workspace_json())
            .raw("objects", objects_json(v))
            .raw("layers", layers_json(v))
            .raw("paint_channels", paint_channels_json(v))
            .nums("view_shift", {v.view_shift[0], v.view_shift[1]})
            .raw("paint_bake", paint_bake_json(v))
            .raw("retopo", v.retopo_json())
            .raw("bake",
                 Json()
                     .boolean("available", v.bake_tab_available())
                     .boolean("running", v.bake_panel.result.valid())
                     .num("progress",
                          v.bake_panel.total > 0 && v.bake_panel.progress
                              ? static_cast<double>(
                                    v.bake_panel.progress->load()) /
                                    static_cast<double>(v.bake_panel.total)
                              : 0.0)
                     .str("source",
                          [&v] {
                              const int s = v.bake_resolved_source(v.cursor);
                              return s >= 0 ? v.scene
                                                  .objects[static_cast<
                                                      std::size_t>(s)]
                                                  .name
                                            : std::string();
                          }())
                     .raw("maps", quoted_array(v.bake_panel.maps))
                     .raw("report", quoted_array(v.bake_panel.report))
                     .num("miss_fraction", v.bake_panel.miss_fraction)
                     .integer("replaced", static_cast<std::int64_t>(
                                              v.bake_panel.replaced.size()))
                     .text())
            .raw("keys_live", scope_names(v.key_scopes()))
            .str("contributions", v.contrib_path().string())
            .raw("proposal",
                 v.proposal.open ? Json()
                                       .str("id", v.proposal.id)
                                       .str("label", v.proposal.label)
                                       .text()
                                 : std::string("null"))
            .raw("messages",
                 quoted_array({v.agent_log.begin(), v.agent_log.end()}))
            .integer("ram", static_cast<std::int64_t>(
                                dcc::viewport_stats::process_ram_bytes()))
            // The live path trace: samples so far, and on what.
            .raw("trace",
                 Json()
                     .boolean("running", v.live_trace != nullptr)
                     .integer("samples",
                              static_cast<std::int64_t>(v.live_samples))
                     // Moves on with every image a CPU denoiser publishes,
                     // so a caller can wait for the denoised one.
                     .integer("image", static_cast<std::int64_t>(
                                           v.live_trace_revision))
                     .boolean("gpu", v.live_trace_on_gpu)
                     .boolean("hardware", v.gpu_live_tracer &&
                                              v.gpu_live_tracer->hardware())
                     .str("error", v.live_trace_error)
                     .text())
            .text());
}

void op_props(Viewport &v, Request &r) {
    std::string list = "[";
    for (const auto &p : agent_props(v))
        list += (list.size() > 1 ? "," : "") + Json()
                                                   .str("name", p.name)
                                                   .str("about", p.about)
                                                   .raw("value", p.get())
                                                   .text();
    reply_with(r, Json().raw("props", list + "]").text());
}

// Names, or a prefix ending in "." ("render."); everything when empty.
void op_get(Viewport &v, Request &r) {
    const auto &names = r.body["names"];
    Json out;
    for (const auto &p : agent_props(v)) {
        bool wanted = names.size() == 0;
        for (std::size_t i = 0; i < names.size() && !wanted; ++i) {
            const auto &n = names[i].str();
            wanted = p.name == n ||
                     (!n.empty() && n.back() == '.' && p.name.starts_with(n));
        }
        if (wanted)
            out.raw(p.name, p.get());
    }
    reply_with(r, out.text());
}

// In the order given, each as its panel would set it (undo included). Every
// name is checked first; a value a property refuses stops the rest, and the
// error says which were set.
void op_set(Viewport &v, Request &r) {
    const auto &values = r.body["values"];
    auto table = agent_props(v);
    std::vector<std::pair<const AgentProp *, const Value *>> plan;
    for (const auto &field : values.fields) {
        const auto it =
            std::find_if(table.begin(), table.end(), [&](const AgentProp &p) {
                return p.name == field.key;
            });
        if (it == table.end())
            throw std::runtime_error("no property " + field.key +
                                     " (props lists them)");
        plan.emplace_back(&*it, &field.value);
    }
    std::string done;
    for (const auto &[prop, value] : plan) {
        if (const auto error = prop->set(*value); !error.empty())
            throw std::runtime_error(prop->name + ": " + error +
                                     (done.empty()
                                          ? "; nothing was set"
                                          : "; set before it:" + done));
        done += " " + prop->name;
    }
    v.scene_input = true;
    settle(r, 2);
    std::vector<std::string> names;
    for (const auto &[prop, value] : plan)
        names.push_back(prop->name);
    r.steps.push_back({[&v, &r, names] {
        Json out;
        for (const auto &p : agent_props(v))
            if (std::find(names.begin(), names.end(), p.name) != names.end())
                out.raw(p.name, p.get());
        r.result = out.text();
        return true;
    }});
}

int object_named(Viewport &v, const Value &which) {
    if (which.kind == Value::Kind::number) {
        const auto i = static_cast<int>(which.number);
        if (i >= 0 && i < static_cast<int>(v.scene.objects.size()))
            return i;
    }
    for (std::size_t i = 0; i < v.scene.objects.size(); ++i)
        if (v.scene.objects[i].name == which.str())
            return static_cast<int>(i);
    throw std::runtime_error("no object " +
                             (which.kind == Value::Kind::number
                                  ? dcc::rec::number(which.number)
                                  : "\"" + which.str() + "\"") +
                             " (state lists them)");
}

void op_select(Viewport &v, Request &r) {
    const auto &objects = r.body["objects"];
    std::vector<int> chosen;
    for (std::size_t i = 0; i < objects.size(); ++i)
        chosen.push_back(object_named(v, objects[i]));
    if (chosen.empty())
        throw std::runtime_error("select wants objects");
    r.steps.push_back({[&v, chosen] {
        v.select_fixture(chosen.front());
        v.selected_objects.insert(chosen.begin(), chosen.end());
        return true;
    }});
    settle(r, 2);
    r.steps.push_back({[&v, &r, chosen] {
        std::vector<std::string> names;
        for (const int i : chosen)
            names.push_back(v.scene.objects[static_cast<std::size_t>(i)].name);
        r.result = Json().raw("selected", quoted_array(names)).text();
        return true;
    }});
}

void op_contributions(Viewport &v, Request &r) {
    const auto path = v.contrib_path();
    std::vector<std::string> lines;
    std::map<std::string, std::int64_t> totals;
    if (std::ifstream in(path, std::ios::binary); in)
        for (std::string line; std::getline(in, line);) {
            if (line.empty())
                continue;
            try {
                const auto entry = dcc::rec::parse(line);
                ++totals[entry["author"].str() + "." + entry["type"].str()];
            } catch (const std::exception &) {
                continue; // a line cut short by a crash
            }
            lines.push_back(std::move(line));
        }
    const auto limit =
        static_cast<std::size_t>(std::max(0.0, r.body["limit"].num(50.0)));
    std::string entries = "[";
    for (std::size_t i = lines.size() - std::min(limit, lines.size());
         i < lines.size(); ++i)
        entries += (entries.size() > 1 ? "," : "") + lines[i];
    Json counts;
    for (const auto &[key, count] : totals)
        counts.integer(key, count);
    reply_with(r,
               Json()
                   .str("path", path.string())
                   .integer("count", static_cast<std::int64_t>(lines.size()))
                   .object("totals", counts)
                   .raw("entries", entries + "]")
                   .text());
}

void op_propose(Viewport &v, Request &r) {
    const auto label = r.body["label"].str();
    if (label.empty())
        throw std::runtime_error("propose wants a label");
    r.steps.push_back({[&v, &r, label] {
        v.propose(label, "agent");
        r.result = Json().str("id", v.proposal.id).str("label", label).text();
        return true;
    }});
}

void op_accept(Viewport &v, Request &r) {
    r.steps.push_back({[&v, &r] {
        const auto label = v.proposal.label;
        v.accept_proposal("agent");
        r.result = Json().str("kept", label).text();
        return true;
    }});
}

void op_reject(Viewport &v, Request &r) {
    r.steps.push_back({[&v, &r] {
        const auto label = v.proposal.label;
        v.reject_proposal("agent");
        r.result =
            Json().str("rejected", label).boolean("reopening", true).text();
        return true;
    }});
}

void op_commands(Viewport &v, Request &r) {
    std::string list = "[";
    for (const auto &c :
         dcc::viewport_command_catalog(v.command_palette_mode()))
        list += (list.size() > 1 ? "," : "") +
                Json().str("name", c.name).str("key", c.key).text();
    const bool all = r.body["all"].yes();
    const auto live = v.key_scopes();
    std::string actions = "[";
    for (const auto &a : dcc::key_actions()) {
        if (!all && (live & dcc::key_scope_bit(a.scope)) == 0)
            continue;
        Json action;
        action.str("name", std::string(a.name))
            .str("key", std::string(a.chord))
            .str("about", std::string(a.about));
        if (!a.also.empty())
            action.str("also", std::string(a.also));
        if (all)
            action.str("scope", std::string(dcc::key_scope_name(a.scope)));
        actions += (actions.size() > 1 ? "," : "") + action.text();
    }
    reply_with(r, Json()
                      .raw("commands", list + "]")
                      .raw("actions", actions + "]")
                      .raw("live", scope_names(live))
                      .text());
}

void press(Viewport &v, Request &r, const Chord &chord) {
    r.steps.push_back({[&v, chord] {
        // For the contribution log; a key some window took before the log saw
        // it must not mark a later one of the hand's.
        if (v.agent_keys.size() > 16)
            v.agent_keys.pop_front();
        v.agent_keys.push_back(chord.key);
        SDL_SetModState(static_cast<SDL_Keymod>(chord.mods));
        v.agent_mods = true;
        formwright_sdl::push_agent_key(v.window, true, chord.key, chord.mods);
        if (const auto text = chord_text(chord);
            !text.empty() && formwright_sdl::text_input_active(v.window)) {
            v.agent_texts.push_back(text);
            formwright_sdl::push_agent_text(v.window, v.agent_texts.back());
        }
        formwright_sdl::push_agent_key(v.window, false, chord.key, chord.mods);
        return true;
    }});
}

// A named key action, pressed as its key once its scope is live: the name
// says what the key is for, and a key pressed in the wrong place would do
// something else.
bool run_key_action(Viewport &v, Request &r, const std::string &name) {
    const auto actions = dcc::key_actions();
    const auto it = std::ranges::find(actions, name, &dcc::KeyAction::name);
    if (it == actions.end())
        return false;
    const auto live = v.key_scopes();
    if ((live & dcc::key_scope_bit(it->scope)) == 0)
        throw std::runtime_error(name + " works in " +
                                 std::string(dcc::key_scope_name(it->scope)) +
                                 "; live now: " + scope_names(live));
    const auto chord = parse_chord(std::string(it->chord));
    if (!chord)
        throw std::runtime_error(name + ": cannot press " +
                                 std::string(it->chord));
    press(v, r, *chord);
    settle(r, 2);
    reply_with(
        r, Json().str("ran", name).str("key", std::string(it->chord)).text());
    return true;
}

void op_command(Viewport &v, Request &r) {
    if (run_key_action(v, r, r.body["name"].str()))
        return;
    const auto name = lower(r.body["name"].str());
    for (const auto &c :
         dcc::viewport_command_catalog(v.command_palette_mode()))
        if (lower(c.name) == name) {
            r.steps.push_back({[&v, c] {
                v.run_palette_command(c);
                return true;
            }});
            settle(r, 2);
            reply_with(r, Json().str("ran", c.name).text());
            return;
        }
    throw std::runtime_error("no command \"" + r.body["name"].str() +
                             "\" in this mode (commands lists them)");
}

void op_keys(Viewport &v, Request &r) {
    const auto &keys = r.body["keys"];
    std::vector<Chord> chords;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto chord = parse_chord(keys[i].str());
        if (!chord)
            throw std::runtime_error("unknown key \"" + keys[i].str() + "\"");
        chords.push_back(*chord);
    }
    for (const auto &chord : chords)
        press(v, r, chord);
    settle(r, 2);
    reply_with(
        r, Json()
               .integer("pressed", static_cast<std::int64_t>(chords.size()))
               .text());
}

// One event per character: an SDL2 text event holds 31 bytes.
void op_text(Viewport &v, Request &r) {
    const auto &text = r.body["text"].str();
    const auto before = v.agent_texts.size();
    for (std::size_t i = 0; i < text.size();) {
        std::size_t n = 1;
        while (i + n < text.size() &&
               (static_cast<unsigned char>(text[i + n]) & 0xC0U) == 0x80U)
            ++n;
        v.agent_texts.push_back(text.substr(i, n));
        i += n;
    }
    // Only what this request typed: the deque keeps earlier keys' text too.
    const auto count =
        static_cast<std::ptrdiff_t>(v.agent_texts.size() - before);
    r.steps.push_back({[&v, count] {
        for (auto it = v.agent_texts.end() - count; it != v.agent_texts.end();
             ++it)
            formwright_sdl::push_agent_text(v.window, *it);
        return true;
    }});
    settle(r, 2);
    reply_with(r, Json().integer("typed", count).text());
}

// --- the mouse ---------------------------------------------------------

// A screenshot pixel as a window position.
std::pair<float, float> window_point(Viewport &v, const Value &at) {
    int fw{}, fh{}, ww{}, wh{};
    v.framebuffer_size(fw, fh);
    SDL_GetWindowSize(v.window, &ww, &wh);
    return {static_cast<float>(at[0].num()) * static_cast<float>(ww) /
                static_cast<float>(fw),
            static_cast<float>(at[1].num()) * static_cast<float>(wh) /
                static_cast<float>(fh)};
}

std::uint8_t button_named(const std::string &name) {
    if (name == "right")
        return SDL_BUTTON_RIGHT;
    if (name == "middle")
        return SDL_BUTTON_MIDDLE;
    return SDL_BUTTON_LEFT;
}

std::uint16_t mods_named(const std::string &text) {
    std::uint16_t mods = 0;
    std::stringstream parts(lower(text));
    std::string token;
    while (std::getline(parts, token, '+'))
        mods = static_cast<std::uint16_t>(mods | modifier(token));
    return mods;
}

struct MouseEvent {
    std::uint32_t type{};
    std::uint8_t button{};
    std::uint32_t held{};
    float x{}, y{}, wheel{};
    std::uint16_t mods{};
};

void push_mouse(Viewport &v, const MouseEvent &e) {
    SDL_SetModState(static_cast<SDL_Keymod>(e.mods));
    v.agent_mods = true;
    if (e.type == SDL_MOUSEWHEEL)
        formwright_sdl::push_agent_wheel(v.window, e.wheel, e.x, e.y);
    else
        formwright_sdl::push_agent_mouse(v.window, e.type, e.button, e.held,
                                         e.x, e.y);
}

void drag_events(Viewport &v, const Value &a, MouseEvent e,
                 std::vector<MouseEvent> &out) {
    const auto [x0, y0] = window_point(v, a["drag"][0]);
    const auto [x1, y1] = window_point(v, a["drag"][1]);
    const int steps = std::clamp(static_cast<int>(a["steps"].num(12)), 1, 600);
    e.x = x0;
    e.y = y0;
    e.type = SDL_MOUSEBUTTONDOWN;
    out.push_back(e);
    e.type = SDL_MOUSEMOTION;
    e.held = 1U << (e.button - 1U);
    for (int i = 1; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        e.x = x0 + (x1 - x0) * t;
        e.y = y0 + (y1 - y0) * t;
        out.push_back(e);
    }
    e.type = SDL_MOUSEBUTTONUP;
    e.held = 0;
    out.push_back(e);
}

// Each action becomes events; a press and its release are a frame apart.
void action_events(Viewport &v, const Value &a, std::vector<MouseEvent> &out) {
    MouseEvent e;
    e.button = button_named(a["button"].str());
    e.mods = mods_named(a["mods"].str());
    if (a.has("drag"))
        return drag_events(v, a, e, out);
    static constexpr const char *kKinds[]{"move", "click", "down", "up",
                                          "wheel"};
    const auto kind = std::find_if(std::begin(kKinds), std::end(kKinds),
                                   [&](const char *k) { return a.has(k); });
    if (kind == std::end(kKinds))
        throw std::runtime_error("a mouse action wants move, click, down, "
                                 "up, drag or wheel");
    std::tie(e.x, e.y) = window_point(v, a[*kind]);
    const std::string_view k = *kind;
    e.type = k == "move"    ? SDL_MOUSEMOTION
             : k == "up"    ? SDL_MOUSEBUTTONUP
             : k == "wheel" ? SDL_MOUSEWHEEL
                            : SDL_MOUSEBUTTONDOWN;
    e.wheel = static_cast<float>(a["amount"].num(1));
    out.push_back(e);
    if (k == "click") {
        e.type = SDL_MOUSEBUTTONUP;
        out.push_back(e);
    }
}

void op_mouse(Viewport &v, Request &r) {
    // Leave what the hand sculpted alone unless told otherwise.
    v.agent_protect = r.body["protect"].yes(true);
    const auto &actions = r.body["actions"];
    auto events = std::make_shared<std::vector<MouseEvent>>();
    for (std::size_t i = 0; i < actions.size(); ++i)
        action_events(v, actions[i], *events);
    auto next = std::make_shared<std::size_t>(0);
    r.steps.push_back({[&v, events, next] {
        if (*next < events->size())
            push_mouse(v, (*events)[(*next)++]);
        return *next >= events->size();
    }});
    settle(r, 2);
    reply_with(
        r, Json()
               .integer("events", static_cast<std::int64_t>(events->size()))
               .text());
}

// --- strokes -----------------------------------------------------------

using Sample = std::array<float, 6>; // t x y pressure tilt_x tilt_y

// `points` [[x, y, pressure?]] as a polyline drawn at an even speed over
// `duration` seconds, sampled every 2 px as a hand's pointer would be: the
// brush spaces its dabs along the samples it is given, so three corners
// alone made a stroke of three dabs.
std::vector<Sample> polyline_samples(const Value &points, double duration) {
    std::vector<Sample> corners;
    for (std::size_t i = 0; i < points.size(); ++i)
        corners.push_back({0.F, static_cast<float>(points[i][0].num()),
                           static_cast<float>(points[i][1].num()),
                           static_cast<float>(points[i][2].num(1.0)), 0.F,
                           0.F});
    float length = 0.F;
    for (std::size_t i = 1; i < corners.size(); ++i)
        length += std::hypot(corners[i][1] - corners[i - 1][1],
                             corners[i][2] - corners[i - 1][2]);
    std::vector<Sample> out;
    float along = 0.F;
    for (std::size_t i = 0; i + 1 < corners.size(); ++i) {
        const auto &a = corners[i];
        const auto &b = corners[i + 1];
        const float span = std::hypot(b[1] - a[1], b[2] - a[2]);
        const int steps = std::max(1, static_cast<int>(std::ceil(span / 2.F)));
        for (int k = 0; k < steps; ++k) {
            const float f = static_cast<float>(k) / static_cast<float>(steps);
            const float at = along + span * f;
            out.push_back(
                {static_cast<float>(duration) * at / std::max(length, 1e-3F),
                 a[1] + (b[1] - a[1]) * f, a[2] + (b[2] - a[2]) * f,
                 a[3] + (b[3] - a[3]) * f, 0.F, 0.F});
        }
        along += span;
    }
    if (!corners.empty())
        out.push_back({static_cast<float>(duration), corners.back()[1],
                       corners.back()[2], corners.back()[3], 0.F, 0.F});
    return out;
}

// A stroke from `points` (above, in screenshot pixels) or `samples` exactly
// as a session records them. Without its own camera a stroke is made in the
// current view, whose logical pixels replay maps samples from.
Viewport::ReplayStroke stroke_from(Viewport &v, const Value &s) {
    Viewport::ReplayStroke out;
    out.mode = s.has("mode") ? s["mode"].str() : v.rec_mode();
    out.object = s.has("object") ? s["object"].str() : v.replay_object_name();
    out.brush = s["brush"];
    const bool own_view = s.has("camera");
    out.camera =
        own_view ? s["camera"] : dcc::rec::parse(v.rec_camera().text());
    if (s.has("points")) {
        out.samples = polyline_samples(s["points"], s["duration"].num(0.6));
    } else {
        const auto &samples = s["samples"];
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto &p = samples[i];
            out.samples.push_back({static_cast<float>(p[0].num()),
                                   static_cast<float>(p[1].num()),
                                   static_cast<float>(p[2].num()),
                                   static_cast<float>(p[3].num(1.0)),
                                   static_cast<float>(p[4].num()),
                                   static_cast<float>(p[5].num())});
        }
    }
    int fw{}, fh{}, lw{}, lh{};
    v.framebuffer_size(fw, fh);
    v.drawable_size(lw, lh);
    const float scale =
        own_view ? 1.F : static_cast<float>(lw) / static_cast<float>(fw);
    for (auto &sample : out.samples) {
        sample[1] *= scale;
        sample[2] *= scale;
    }
    out.duration = out.samples.empty() ? 0.0 : out.samples.back()[0];
    return out;
}

void op_stroke(Viewport &v, Request &r) {
    // Leave what the hand sculpted alone unless told otherwise.
    v.agent_protect = r.body["protect"].yes(true);
    if (v.replay)
        throw std::runtime_error("a replay is already running");
    if (v.rec_log)
        throw std::runtime_error("stop recording (F10) first");
    auto replay = std::make_shared<std::unique_ptr<Viewport::Replay>>(
        std::make_unique<Viewport::Replay>());
    const auto &strokes = r.body["strokes"];
    double t = 0.0;
    for (std::size_t i = 0; i < strokes.size(); ++i) {
        auto s = stroke_from(v, strokes[i]);
        if (s.samples.size() < 2)
            throw std::runtime_error("stroke " + std::to_string(i) +
                                     " has fewer than two points");
        s.t = t;
        t += s.duration;
        (*replay)->strokes.push_back(std::move(s));
    }
    const double speed = r.body["speed"].num(4.0);
    r.steps.push_back({[&v, replay, speed] {
        if (v.replay_pen_event == 0)
            v.replay_pen_event = SDL_RegisterEvents(1);
        (*replay)->by_agent = true;
        v.begin_replay(std::move(*replay), speed, "the agent");
        return true;
    }});
    r.steps.push_back({[&v] { return !v.replay; }});
    settle(r, 2);
    r.steps.push_back({[&v, &r] {
        r.result = Json()
                       .str("note", v.agent_log.empty() ? std::string()
                                                        : v.agent_log.back())
                       .text();
        return true;
    }});
}

// --- the rest ----------------------------------------------------------

void op_screenshot(Viewport &v, Request &r) {
    auto path = r.body.has("path")
                    ? std::filesystem::path(r.body["path"].str())
                    : v.agent_inbox() / "shots" / (r.id + ".png");
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const bool clean = r.body["clean"].yes(false);
    r.steps.push_back({[&v, path, clean] {
        v.frame_shot = path.string();
        v.frame_shot_clean = clean;
        return true;
    }});
    r.steps.push_back({[&v] { return v.frame_shot.empty(); }});
    reply_with(r, Json().str("path", path.string()).text());
}

void op_record(Viewport &v, Request &r) {
    if (r.body["stop"].yes(false)) {
        if (!v.frame_capture)
            throw std::runtime_error("not recording");
        const auto folder = v.frame_capture->folder().string();
        const int frames = v.frame_capture->frames();
        v.frame_capture.reset(); // waits for the last frames to be written
        reply_with(
            r, Json().str("path", folder).integer("frames", frames).text());
        return;
    }
    if (v.frame_capture)
        throw std::runtime_error("already recording");
    const auto folder = r.body.has("path")
                            ? std::filesystem::path(r.body["path"].str())
                            : v.agent_inbox() / "recordings" / r.id;
    v.frame_capture = std::make_unique<FrameCapture>(folder);
    v.capture_fps = std::max(0.0, r.body["fps"].num(0.0));
    v.capture_clean = r.body["clean"].yes(false);
    v.capture_clock = 0.0;
    reply_with(r, Json().str("path", folder.string()).text());
}

void op_view_lock(Viewport &v, Request &r) {
    if (r.body["on"].yes(true))
        v.view_lock = v.view_pose();
    else
        v.view_lock.reset();
    settle(r, 1);
    reply_with(r, Json().boolean("locked", v.view_lock.has_value()).text());
}

// A camera move made in the app, a step each frame, so a recording gets one
// even step per frame rather than whatever the agent's requests manage.
// One pose a frame: a camera path worked out by the caller, such as a
// recorded orbit smoothed to the capture's rate.
void glide_along(Viewport &v, Request &r) {
    const auto &list = r.body["poses"];
    auto poses = std::make_shared<std::vector<std::array<float, 6>>>();
    for (std::size_t i = 0; i < list.size() && i < 60000; ++i) {
        std::array<float, 6> pose{};
        for (std::size_t k = 0; k < pose.size(); ++k)
            pose[k] = static_cast<float>(list[i][k].num());
        poses->push_back(pose);
    }
    if (poses->empty())
        throw std::runtime_error("glide: poses is empty");
    auto step = std::make_shared<std::size_t>(0);
    r.steps.push_back({[&v, poses, step] {
        const auto &p = (*poses)[(*step)++];
        v.target = {p[0], p[1], p[2]};
        v.yaw = p[3];
        v.pitch = p[4];
        v.distance = std::max(p[5], Viewport::kMinDistance);
        return *step >= poses->size();
    }});
    settle(r, 1);
    reply_with(r, "{}");
}

void op_glide(Viewport &v, Request &r) {
    if (r.body.has("poses")) {
        glide_along(v, r);
        return;
    }
    const int frames =
        std::clamp(static_cast<int>(r.body["frames"].num(30)), 1, 6000);
    struct Pose {
        dcc::Vec3 target{};
        float yaw{}, pitch{}, distance{};
    };
    auto from = std::make_shared<std::optional<Pose>>();
    Pose to{v.target, v.yaw, v.pitch, v.distance};
    const auto &b = r.body;
    if (b.has("yaw"))
        to.yaw = static_cast<float>(b["yaw"].num());
    if (b.has("pitch"))
        to.pitch = static_cast<float>(b["pitch"].num());
    if (b.has("distance"))
        to.distance = static_cast<float>(b["distance"].num());
    if (b.has("target"))
        to.target = {static_cast<float>(b["target"][0].num()),
                     static_cast<float>(b["target"][1].num()),
                     static_cast<float>(b["target"][2].num())};
    auto step = std::make_shared<int>(0);
    r.steps.push_back({[&v, from, to, step, frames] {
        if (!*from)
            *from = Pose{v.target, v.yaw, v.pitch, v.distance};
        const auto &a = **from;
        ++*step;
        const float t = static_cast<float>(*step) / static_cast<float>(frames);
        const float e = 0.5F - 0.5F * std::cos(3.14159265F * t);
        const auto mix = [e](float x, float y) { return x + (y - x) * e; };
        v.target = {mix(a.target.x, to.target.x), mix(a.target.y, to.target.y),
                    mix(a.target.z, to.target.z)};
        v.yaw = mix(a.yaw, to.yaw);
        v.pitch = mix(a.pitch, to.pitch);
        v.distance = mix(a.distance, to.distance);
        return *step >= frames;
    }});
    settle(r, 1);
    reply_with(r, "{}");
}

void op_wait(Viewport &, Request &r) {
    settle(r, std::clamp(static_cast<int>(r.body["frames"].num(1)), 1, 6000));
    reply_with(r, "{}");
}

bool unsaved(const Viewport &v) { return v.paint_unsaved || v.sculpt_unsaved; }

void op_open(Viewport &v, Request &r) {
    const std::filesystem::path path = r.body["path"].str();
    if (path.empty())
        throw std::runtime_error("open wants a path");
    if (r.body["force"].yes()) {
        v.pending_open_path = path;
        v.running = false;
    } else {
        v.request_exit(path);
    }
    reply_with(r, Json()
                      .boolean("asked", v.running)
                      .str("note", v.running ? "unsaved work: the question is "
                                               "on screen"
                                             : "reopening; ping until project "
                                               "matches")
                      .text());
}

void op_quit(Viewport &v, Request &r) {
    if (r.body["force"].yes() || !unsaved(v))
        v.running = false;
    else
        v.request_exit({});
    reply_with(r, Json().boolean("quitting", !v.running).text());
}

constexpr std::pair<const char *, Handler> kHandlers[]{
    {"ping", op_ping},
    {"methods", op_methods},
    {"props", op_props},
    {"state", op_state},
    {"get", op_get},
    {"set", op_set},
    {"select", op_select},
    {"commands", op_commands},
    {"command", op_command},
    {"keys", op_keys},
    {"text", op_text},
    {"mouse", op_mouse},
    {"stroke", op_stroke},
    {"screenshot", op_screenshot},
    {"record", op_record},
    {"wait", op_wait},
    {"glide", op_glide},
    {"view_lock", op_view_lock},
    {"open", op_open},
    {"quit", op_quit},
    {"contributions", op_contributions},
    {"propose", op_propose},
    {"accept", op_accept},
    {"reject", op_reject},
};

} // namespace

// A parsed value back as JSON text.
std::string agent_json_text(const dcc::rec::Value &value) {
    using Kind = dcc::rec::Value::Kind;
    switch (value.kind) {
    case Kind::null:
        return "null";
    case Kind::boolean:
        return value.flag ? "true" : "false";
    case Kind::number:
        return dcc::rec::number(value.number);
    case Kind::string:
        return dcc::rec::quote(value.text);
    case Kind::array: {
        std::string out = "[";
        for (const auto &item : value.items)
            out += (out.size() > 1 ? "," : "") + agent_json_text(item);
        return out + "]";
    }
    case Kind::object: {
        std::string out = "{";
        for (const auto &field : value.fields)
            out += (out.size() > 1 ? "," : "") + dcc::rec::quote(field.key) +
                   ":" + agent_json_text(field.value);
        return out + "}";
    }
    }
    return "null";
}

std::filesystem::path Viewport::agent_inbox() const {
    return agent_dir.empty() ? default_agent_dir(headless) : agent_dir;
}

// Claims every request file waiting, in name order.
void Viewport::agent_scan() {
    const auto dir = agent_inbox();
    if (dir.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(dir / "inbox", ec);
    std::filesystem::create_directories(dir / "outbox", ec);
    std::vector<std::filesystem::path> waiting;
    for (const auto &entry : std::filesystem::directory_iterator(
             dir / "inbox", std::filesystem::directory_options::none, ec))
        if (entry.path().extension() == ".json")
            waiting.push_back(entry.path());
    std::sort(waiting.begin(), waiting.end());
    for (const auto &path : waiting) {
        auto claimed = path;
        claimed += ".taken-" + std::to_string(process_id());
        std::filesystem::rename(path, claimed, ec);
        if (ec)
            continue; // another instance took it
        std::ifstream in(claimed, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        in.close();
        std::filesystem::remove(claimed, ec);
        AgentRequest request;
        request.id = path.stem().string();
        try {
            request.body = dcc::rec::parse(text);
            request.method = request.body["method"].str();
            if (request.body["version"].num() != 1.0)
                request.error = "version must be 1";
        } catch (const std::exception &e) {
            request.error = std::string("not JSON: ") + e.what();
        }
        agent_queue.push_back(std::move(request));
    }
}

void Viewport::agent_reply(const AgentRequest &request) {
    const bool ok = request.error.empty();
    // What a request changes without a key or a stroke, which log
    // themselves (src/viewport_contrib.cpp). A palette command's name has no
    // dot; a key action's has one.
    const auto &m = request.method;
    if (ok && (m == "set" || m == "select" || m == "open" ||
               (m == "command" &&
                request.body["name"].str().find('.') == std::string::npos))) {
        std::string args = "{";
        for (const auto &field : request.body.fields)
            if (field.key != "version" && field.key != "method")
                args += (args.size() > 1 ? "," : "") +
                        dcc::rec::quote(field.key) + ":" +
                        agent_json_text(field.value);
        log_contribution("agent", Json()
                                      .str("type", "request")
                                      .str("method", m)
                                      .raw("args", args + "}")
                                      .str("mode", rec_mode()));
    }
    std::string text = "{\"version\":1,\"id\":" + dcc::rec::quote(request.id) +
                       ",\"method\":" + dcc::rec::quote(request.method) +
                       ",\"ok\":" + (ok ? "true" : "false");
    text +=
        ok ? ",\"result\":" + (request.result.empty() ? "{}" : request.result)
           : ",\"error\":" + dcc::rec::quote(request.error);
    write_atomic(agent_inbox() / "outbox" / (request.id + ".json"),
                 text + "}\n");
}

// Once a frame, before the frame's events are read.
void Viewport::agent_frame() {
    ++agent_frame_count;
    apply_proposal_restore();
    if (agent_mods) {
        SDL_SetModState(KMOD_NONE);
        agent_mods = false;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - agent_scanned > std::chrono::milliseconds(100)) {
        agent_scanned = now;
        agent_scan();
    }
    if (agent_queue.empty())
        return;
    frame_event = true;
    auto &r = agent_queue.front();
    try {
        if (!r.started && r.error.empty()) {
            r.started = true;
            const auto handler = std::find_if(
                std::begin(kHandlers), std::end(kHandlers),
                [&](const auto &h) { return r.method == h.first; });
            if (handler == std::end(kHandlers))
                throw std::runtime_error("no method \"" + r.method +
                                         "\" (methods lists them)");
            handler->second(*this, r);
        }
        // One step a frame: a step's events are read before the next's.
        if (r.error.empty() && !r.steps.empty() && r.steps.front().run())
            r.steps.pop_front();
    } catch (const std::exception &e) {
        r.error = e.what();
    }
    if (!r.error.empty() || r.steps.empty()) {
        agent_reply(r);
        agent_queue.pop_front();
        while (agent_texts.size() > 256)
            agent_texts.pop_front();
    }
}

} // namespace formwright_viewport
