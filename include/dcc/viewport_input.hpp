#pragma once
// Viewport policy that needs no window to run, and so can be tested without
// one: which panel owns a key, and how a drawn tube follows the pointer.
#include "dcc/core.hpp"
#include "dcc/surface_brush_modes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcc {

// A paint session deliberately keeps its GPU targets when paint mode is left,
// but a tombstoned scene object must never keep sampling those targets.  The
// object arrays are stable-indexed, so deletion is represented by this mask.
inline bool paint_target_available(int object, std::size_t object_count,
                                   std::span<const char> deleted) {
    return object >= 0 && static_cast<std::size_t>(object) < object_count &&
           static_cast<std::size_t>(object) < deleted.size() &&
           deleted[static_cast<std::size_t>(object)] == 0;
}

enum class KeyboardOwner {
    transform,
    text,
    console,
    paint,
    sculpt,
    fixture,
    outliner,
    viewport
};

// Navigation makes the cursor the one active selection. Clicking is different:
// Ctrl-click and Shift-click deliberately build a set, so callers invoke this
// only after keyboard or wheel navigation and only a real move collapses it.
inline void sync_outliner_navigation_selection(int cursor_before, int cursor,
                                               int object_count,
                                               std::set<int> &selection) {
    if (cursor == cursor_before || cursor < 0 || cursor >= object_count)
        return;
    selection.clear();
    selection.insert(cursor);
}

// Panels own their actual bindings, not every unrecognised key. Text entry and
// transforms are genuinely modal; a visible outliner is not.
struct KeyboardContext {
    bool transform{};
    bool text_entry{};
    bool console{};
    bool outliner{};
    bool paint_active{};
    bool brush_on{};
    bool picker_open{};
    // Sculpt and the paint brush are alternative uses of the same pointer and
    // the same number row, so the viewport never has both live at once. A
    // paint session outlives paint mode, though, so `paint_active` and this
    // can both be set; keyboard_owner below says which of the two keeps a
    // shared binding.
    bool sculpt_active{};
    int console_kind{};
    // UV editing is a mode like sculpt and paint: while it is on, the atlas
    // and the island keys are the viewport's, not a visible panel's.
    bool uv_mode{};
    // The open sculpt session is on the surface mesh, not the voxel volume.
    // Each representation owns its explicit remesh and preview controls.
    bool surface_sculpt{};
    // Mesh component edit. F3 enters it; while it is on, selection and split
    // outrank paint and the outliner.
    bool mesh_edit{};
    // Surface sculpt with the Pose brush, whose G, R, S and T pose the
    // weighted region rather than the object.
    bool pose_brush{};
    // A selected light or camera shows its settings alongside the outliner.
    // Its editing keys belong to that panel until it is dismissed.
    bool fixture_panel{};
    bool fixture_typing{};
    // A stroke path or a voxel stamp being placed in the view: Enter lays
    // it and Backspace takes a step back there, even with the outliner open.
    bool placing{};
};

[[nodiscard]] constexpr KeyboardOwner
keyboard_owner(KeyboardContext context, bool console_binding,
               bool paint_binding, bool sculpt_binding = false) {
    if (context.transform)
        return KeyboardOwner::transform;
    if (context.text_entry)
        return KeyboardOwner::text;
    if (context.console && console_binding)
        return KeyboardOwner::console;
    // Sculpt outranks paint where the two overlap. Leaving paint mode keeps
    // the session alive -- the textures and the stroke history survive the
    // trip -- so a retained session would otherwise go on claiming Ctrl+Z and
    // the number row out from under a sculpt that is the mode actually in use.
    if (sculpt_binding)
        return KeyboardOwner::sculpt;
    if (paint_binding)
        return KeyboardOwner::paint;
    if (context.outliner)
        return KeyboardOwner::outliner;
    return KeyboardOwner::viewport;
}

// SDL printable keys use ASCII. Normalize the three non-printable bindings at
// the window boundary so this policy can be tested without a window system.
inline constexpr int kInputUp = -1;
inline constexpr int kInputDown = -2;
inline constexpr int kInputEscape = 27;
inline constexpr int kInputF1 = -4;
inline constexpr int kInputF2 = -5;
inline constexpr int kInputF3 = -6;
inline constexpr int kInputLeft = -7;
inline constexpr int kInputRight = -8;
inline constexpr int kInputF9 = -9;
// ASCII DEL, which is also SDL's keycode for Delete.
inline constexpr int kInputDelete = 127;
[[nodiscard]] constexpr KeyboardOwner keyboard_owner(KeyboardContext context,
                                                     int key, bool ctrl,
                                                     bool shift, bool alt) {
    if (context.transform)
        return KeyboardOwner::transform;
    if (context.text_entry)
        return KeyboardOwner::text;
    if (context.fixture_typing)
        return KeyboardOwner::fixture;
    if (context.placing && !ctrl && !alt && (key == '\r' || key == '\b'))
        return KeyboardOwner::viewport;
    const bool fixture_binding =
        context.fixture_panel && !ctrl && !alt &&
        (key == 'j' || key == 'k' || key == kInputUp || key == kInputDown ||
         key == ',' || key == '.' || key == kInputLeft || key == kInputRight ||
         key == '-' || key == '=' || key == '\r' ||
         (!shift && (key == kInputEscape || key == kInputF9)));
    if (fixture_binding)
        return KeyboardOwner::fixture;
    const bool console_binding =
        !ctrl && !alt &&
        (key == 'j' || key == 'k' || key == kInputUp || key == kInputDown ||
         key == '\r' ||
         (context.console_kind == 1 && key >= '1' && key <= '5') ||
         (context.console_kind == 2 && key >= '1' && key <= '7') ||
         (context.console_kind == 5 &&
          (key == 'h' || key == 'l' || key == kInputLeft ||
           key == kInputRight || key == ' ')));
    const bool paint_binding =
        (key == 'p' && !ctrl) ||
        (context.paint_active && ctrl &&
         (key == 'z' || (key == 'y' && !shift && !alt) || key == 'n' ||
          key == 'j' || key == 'k' || key == 'h' || key == 's' || key == 'l' ||
          // Layer blend and opacity, fill layers, masks, generators.
          key == 'b' || (key == 'a' && !shift) || key == 'n' || key == 'j' ||
          key == '9' || key == '0' || key == 'f' || key == 'u' || key == 'm' ||
          key == 'g' || key == 'e' || (key == 'c' && alt) ||
          // Deleting the active layer, anchoring its mask.
          key == kInputDelete || key == 'i' ||
          // The parameter panel: pick with ; and ', change with [ and ].
          key == ';' || key == '\'' || key == '[' || key == ']')) ||
        (context.paint_active && context.brush_on && !ctrl && alt &&
         (key == 'g' || key == 'r' || key == 's' || key == 'a')) ||
        (context.paint_active && context.brush_on && !ctrl && !alt &&
         ((key >= '1' && key <= '7') ||
          // Shift+8 9 0 arm the emission and subsurface subchannels.
          (shift && (key == '8' || key == '9' || key == '0')) ||
          (key == 'k' && !shift) || key == 'c' || key == 'b' ||
          (key == 'a' && !shift) || key == 'n' || key == 'j' || key == ',' ||
          key == '.' || key == ';' || key == '\'' ||
          // Symmetry: X, Shift+X/Y/Z. Plain Y stays the sculpt mode key and
          // plain Z the shading console.
          key == 'x' || (shift && (key == 'y' || key == 'z')) || key == '9' ||
          key == '0' || (context.picker_open && key == '\r')));
    // The mode key is a binding even with no session open -- it is how one
    // starts. Everything else is scoped to a live session, so nothing here can
    // shadow a viewport binding while sculpt mode is off.
    const bool sculpt_binding =
        // Shift+Y is a symmetry axis below, so the mode key gives it up. Plain
        // Y is still what turns sculpting on from a cold viewport.
        (key == 'y' && !ctrl && !alt && !shift) ||
        (context.sculpt_active && key == '/' && !ctrl && !alt && !shift) ||
        (context.sculpt_active && key == 'b' && !ctrl) ||
        (context.sculpt_active && ctrl && (key == 'z' || key == 'e')) ||
        // Ctrl+L and Ctrl+Alt+L clear loose voxel pieces.
        (context.sculpt_active && !context.surface_sculpt && ctrl && !shift &&
         key == 'l') ||
        (context.sculpt_active && !context.surface_sculpt && ctrl && shift &&
         !alt && key == 'r') ||
        (context.sculpt_active && !context.surface_sculpt && ctrl && !alt &&
         !shift && (key == 'r' || key == '[' || key == ']')) ||
        (context.sculpt_active && context.surface_sculpt && ctrl &&
         (key == 'r' || key == '[' || key == ']')) ||
        (context.sculpt_active && !ctrl && !alt &&
         ((key >= '1' && key <= '8') || key == ',' || key == '.' ||
          key == '[' || key == ']' || key == ';' || key == '\'' ||
          key == 'f' || key == 'x' || key == '-' || key == '=' ||
          // The pen: 9 cycles the pressure curve, 0 lets pressure size the
          // brush.
          key == '9' || key == '0' ||
          // T cycles the tool: brush, shape stamp, tube. V holds a brush
          // inverted, which Ctrl does for the length of one stroke.
          // Shift+T stays the viewport's texel checker, as Shift+D stays its
          // shadow toggle.
          (key == 't' && !shift) || key == 'v' ||
          // Symmetry axes. X has always been plain `x`; Shift+X/Y/Z name the
          // three of them the way x/y/z name an axis in a pose or a transform.
          // Shift+Z is taken from the shading console here, which plain `z`
          // still opens, because a sculpt is where an axis key belongs.
          (key == 'y' && shift) || (key == 'z' && shift) ||
          // M cycles voxel stroke paths. Shift+M arms the surface box mask.
          (key == 'm' && (context.surface_sculpt ? shift : !shift)) ||
          (key == 'c' && context.surface_sculpt && shift) ||
          // A loads a sculpt alpha image. Shift+A stays the viewport's add
          // console.
          (key == 'a' && !shift) || (key == 'n') ||
          // D switches voxels and surface; Q cycles surface detail; W inverts
          // the surface mask (Shift+W clears it). Shift+D stays the
          // viewport's.
          (key == 'd' && !shift) || key == 'q' || key == 'w')) ||
        (context.sculpt_active && alt && !ctrl &&
         (key == 'g' || key == 'r' || key == 's')) ||
        // Surface radial symmetry (O, Shift+O) and symmetrize (Alt+X/Y/Z).
        // The outliner keeps O while voxel sculpting.
        (context.sculpt_active && context.surface_sculpt && !ctrl &&
         (key == 'o' ||
          (alt && (key == 'x' || key == 'y' || key == 'z' || key == 'q')))) ||
        // Surface visibility (H) and face sets (K), with every modifier; J
        // steps dab jitter, Shift+J random alpha rotation and Alt+J the mud.
        (context.sculpt_active && context.surface_sculpt &&
         (key == 'h' || key == 'k' || (key == 'j' && !ctrl))) ||
        // Alt+M shows the hand's marks; Ctrl+Alt+M clears them.
        (context.sculpt_active && context.surface_sculpt && alt && !shift &&
         key == 'm') ||
        // Shift+S smooths the surface mask, or the Pose weights.
        (context.sculpt_active && context.surface_sculpt && shift && !ctrl &&
         !alt && key == 's') ||
        // The Pose brush poses with G, R, S, Shift+R (bend), T (twist) and
        // Shift+T (warp). Those were the object's transforms and the texel
        // checker, so the pose the brush had weighted could never be moved.
        (context.sculpt_active && context.surface_sculpt &&
         context.pose_brush && !ctrl && !alt &&
         (key == 'g' || key == 'r' || key == 's' || key == 't'));
    // Unwrap is the viewport's even with the outliner open -- but not while
    // typing, when a U in a name or a search unwrapped the selection.
    const bool unwrap_binding =
        key == 'u' && !ctrl && !context.transform && !context.text_entry;
    if (unwrap_binding)
        return KeyboardOwner::viewport;
    // Tab switches mode from anywhere, and in UV mode the atlas view, the seam
    // tool and the island transforms belong to the viewport: an open outliner
    // must not turn G into "jump to the top of the tree" while an island is
    // selected. Modal contexts still outrank both, as they do for every mode.
    // Leaving Paint retains its textures and history, but Object/UV undo
    // must follow scene edits rather than a dormant layer stack.
    const bool retained_paint_undo =
        context.paint_active && !context.brush_on && !context.sculpt_active &&
        ctrl && !alt && (key == 'z' || (key == 'y' && !shift));
    // Ctrl+J, with Shift or Alt, is Join outside Paint. The layer keys on the
    // same chords are the brush's: a dormant session swallowed Join, silently,
    // in Object mode and in sculpt alike.
    const bool retained_paint_join =
        context.paint_active && !context.brush_on && ctrl && key == 'j';
    const bool mode_binding = key == '\t';
    const bool uv_binding =
        context.uv_mode && !ctrl && !alt &&
        (key == 'i' || key == 'e' || key == 'g' || key == 'r' || key == 's');
    if ((mode_binding || uv_binding || retained_paint_undo ||
         retained_paint_join) &&
        !context.transform && !context.text_entry)
        return KeyboardOwner::viewport;
    const bool mesh_binding =
        key == kInputF3 ||
        (context.mesh_edit && !context.transform && !context.text_entry &&
         (((key == '1' || key == '2' || key == '3' || key == 'l' ||
            key == 'p' || key == 'k' || key == '[' || key == ']') &&
           !ctrl && !alt) ||
          (key == 'a' && !ctrl && !shift) || (key == 'a' && alt && !ctrl) ||
          (key == 'i' && ctrl && !shift && !alt)));
    if (mesh_binding && !context.transform && !context.text_entry)
        return KeyboardOwner::viewport;
    return keyboard_owner(context, console_binding, paint_binding,
                          sculpt_binding);
}

// How a drawn tube follows the pointer. 3D-Coat does not lay clay where the
// cursor is: the cursor is a target the tube converges on, and what has been
// written trails it. The lag is what smooths the stroke -- the written path is
// an exponential average of the pointer's, so tremor never reaches the clay --
// and the gap between the two is the span the viewport draws its ghost over.
struct TubeFollow {
    // Seconds for the gap to fall to 1/e of itself. Short enough that a pause
    // closes the tube almost at once, long enough to swallow a shaky hand.
    float response{0.18F};
    // A floor on the speed, in brush radii per second, so a wide tube closes a
    // wide gap as readily as a narrow one closes a narrow gap. Without it the
    // exponential's tail crawls: closing the last fraction of a radius would
    // take longer than the whole stroke before it, and the tube would never
    // quite arrive.
    float min_speed{0.25F};
};

// Where the tube's written end lands after `dt` seconds of converging on
// `target`. It never passes the target: the step is capped at the gap, which
// is also what lets the floor above finish the tail exactly rather than
// leaving the tube asymptotically short. A dt of zero, or a gap that is not a
// number, leaves the end where it is.
[[nodiscard]] inline Vec3 tube_follow_advance(Vec3 end, Vec3 target,
                                              float radius, float dt,
                                              TubeFollow follow = {}) {
    const float dx = target.x - end.x, dy = target.y - end.y,
                dz = target.z - end.z;
    const float gap = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(gap) || !(dt > 0.F))
        return end;
    if (!(gap > 0.F))
        return target;
    const float eased =
        gap * (1.F - std::exp(-dt / std::max(follow.response, 1e-4F)));
    const float step =
        std::max(eased, follow.min_speed * std::max(radius, 0.F) * dt);
    if (!(step < gap))
        return target;
    const float fraction = step / gap;
    return {end.x + dx * fraction, end.y + dy * fraction,
            end.z + dz * fraction};
}

// The pressure the tube is laid with over the span its end still owes the
// pointer when the pen lifts. A pen's pressure falls to nothing in the last
// few reports of a lift, and the tube trails the pointer by up to several
// radii: laying that whole span at the last report's pressure drew a long
// wire off the end of nearly every stroke. Instead the span keeps `held`,
// the pressure from before the lift, and only its last `taper` (world
// units from the end) eases down to `last`, so a stroke still ends in a
// point, a short one. `to_end` is a point's distance from the span's end.
[[nodiscard]] inline float tube_release_pressure(float to_end, float taper,
                                                 float held, float last) {
    if (!(taper > 0.F) || !(to_end < taper))
        return held;
    const float f = std::max(to_end, 0.F) / taper;
    return last + (held - last) * f;
}

// The pressure before a lift: the firmest of the last few reports, which a
// lift's fall (two or three reports) cannot all reach.
constexpr std::size_t kTubeLiftReports = 4;

// A stroke whose path is known before it is laid: a straight run between two
// points, or a curve through several. Freehand needs none of this -- the
// pointer is the path -- but a line and a spline have to be turned back into
// the same stream of points a drag would have produced, so that one writer
// serves all three and a line dab is a dab like any other.
//
// `spacing` is in world units, the distance between the points handed back.
// The session spaces its own dabs along whatever it is given, so this only has
// to be fine enough not to cut a corner: a quarter of the brush radius is the
// viewport's choice.
//
// Two points give a straight segment whatever `curved` says. Three or more
// with `curved` follow a Catmull-Rom through every one of them, which is the
// curve that passes through its controls rather than near them -- what a
// person clicking points on a model means by a spline.
[[nodiscard]] inline std::vector<Vec3>
stroke_path_samples(const std::vector<Vec3> &points, float spacing,
                    bool curved) {
    std::vector<Vec3> out;
    if (points.empty() || !(spacing > 0.F))
        return out;
    if (points.size() == 1) {
        out.push_back(points.front());
        return out;
    }
    const auto lerp = [](Vec3 a, Vec3 b, float t) {
        return Vec3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                    a.z + (b.z - a.z) * t};
    };
    // Catmull-Rom needs a neighbour beyond each end; the ends stand in for
    // their own, which makes the curve leave and arrive straight.
    const auto control = [&](std::size_t i) {
        return points[std::min(i, points.size() - 1)];
    };
    const auto at = [&](std::size_t segment, float t) {
        if (!curved || points.size() < 3)
            return lerp(points[segment], points[segment + 1], t);
        const Vec3 p0 = control(segment == 0 ? 0 : segment - 1);
        const Vec3 p1 = points[segment], p2 = points[segment + 1];
        const Vec3 p3 = control(segment + 2);
        const float t2 = t * t, t3 = t2 * t;
        const auto axis = [&](float a, float b, float c, float d) {
            return 0.5F * ((2.F * b) + (-a + c) * t +
                           (2.F * a - 5.F * b + 4.F * c - d) * t2 +
                           (-a + 3.F * b - 3.F * c + d) * t3);
        };
        return Vec3{axis(p0.x, p1.x, p2.x, p3.x), axis(p0.y, p1.y, p2.y, p3.y),
                    axis(p0.z, p1.z, p2.z, p3.z)};
    };
    out.push_back(points.front());
    for (std::size_t segment = 0; segment + 1 < points.size(); ++segment) {
        // Walked finely and kept by distance, so a tight bend is sampled as
        // evenly as a straight run -- stepping the parameter instead bunches
        // the points where the curve is slow and spreads them where it is
        // fast.
        constexpr int kWalk = 64;
        for (int i = 1; i <= kWalk; ++i) {
            const Vec3 here = at(segment, static_cast<float>(i) / kWalk);
            const Vec3 last = out.back();
            const float dx = here.x - last.x, dy = here.y - last.y,
                        dz = here.z - last.z;
            if (dx * dx + dy * dy + dz * dz >= spacing * spacing)
                out.push_back(here);
        }
    }
    // The last control is where the stroke was asked to end, so it ends there
    // even when the walk left off just short of it.
    const Vec3 last = out.back(), want = points.back();
    const float dx = want.x - last.x, dy = want.y - last.y,
                dz = want.z - last.z;
    if (dx * dx + dy * dy + dz * dz > 1e-12F)
        out.push_back(want);
    return out;
}

// Hit-test for the sculpt brush palette. Matches the panel laid out in
// viewport_ui.cpp: header 48 px, row 34 px, optional two 280 px columns
// with 9 rows each. Returns -1 if the click missed a row.
// The surface palette runs down columns of nine; the voxel one is a single
// column. Both the drawing and the click test take their shape from here.
inline constexpr int kPaletteColumnRows = 9;
inline constexpr float kPaletteColumnWidth = 280.F;
[[nodiscard]] inline int sculpt_palette_columns(bool columns, int count) {
    return columns ? (count + kPaletteColumnRows - 1) / kPaletteColumnRows : 1;
}
[[nodiscard]] inline int sculpt_palette_choice(float mx, float my,
                                               float menu_x, float menu_y,
                                               bool columns, int count) {
    constexpr float kHeader = 48.F;
    constexpr float kRowH = 34.F;
    const int column_count = sculpt_palette_columns(columns, count);
    const float menu_w =
        kPaletteColumnWidth * static_cast<float>(column_count);
    if (mx < menu_x || mx > menu_x + menu_w)
        return -1;
    const int row = static_cast<int>((my - menu_y - kHeader) / kRowH);
    const int rows = columns ? kPaletteColumnRows : count;
    if (row < 0 || row >= rows)
        return -1;
    const int column = static_cast<int>((mx - menu_x) / kPaletteColumnWidth);
    if (column < 0 || column >= column_count)
        return -1;
    const int choice = row + column * kPaletteColumnRows;
    if (choice < 0 || choice >= count)
        return -1;
    return choice;
}

// Command palette: a window-free index of viewport actions. The overlay types
// into this policy and invokes the same handler identity the bound key uses.
enum class ViewportCommandId : std::uint8_t {
    object_mode,
    uv_edit,
    sculpt,
    paint,
    add,
    save,
    save_as,
    load_alpha,
    load_stencil,
    toggle_stencil,
    open,
    rename,
    outliner,
    shading,
    help,
    brush,
    render,
    render_settings,
    export_gltf,
    handedness,
    world_editor,
    shading_workspace,
    uv_unwrap,
    uv_smart_project,
    uv_auto_unwrap,
    shade_flat,
    shade_smooth,
    bake,
    retopo,
    export_obj,
    separate_loose,
    uv_merged_unwrap,
    export_engine,
    game_copy,
    view_render
};

enum class CommandPaletteMode : std::uint8_t {
    object,
    uv,
    sculpt_voxel,
    sculpt_surface,
    paint
};

struct ViewportCommand {
    ViewportCommandId id{};
    int brush_index{-1};
    const char *name{};
    const char *key{};
};

// Compact visible mode switcher. Shortcuts remain accelerators; these hit
// targets make the four top-level workspaces discoverable without adding a
// permanent tool ribbon.
[[nodiscard]] inline std::optional<ViewportCommandId>
mode_switcher_hit(float x, float y, float /* viewport_width */,
                  float left_inset = 0.F) {
    constexpr float width = 328.F;
    constexpr float top = 12.F;
    constexpr float height = 30.F;
    constexpr float item = width / 4.F;
    constexpr float margin = 12.F;
    const float left = left_inset + margin;
    if (x < left || x >= left + width || y < top || y >= top + height)
        return std::nullopt;
    static constexpr ViewportCommandId ids[]{
        ViewportCommandId::object_mode, ViewportCommandId::uv_edit,
        ViewportCommandId::sculpt, ViewportCommandId::paint};
    const auto index = static_cast<std::size_t>((x - left) / item);
    return ids[std::min(index, std::size(ids) - 1)];
}

inline std::string command_ascii_lower(std::string_view text) {
    std::string out(text);
    for (char &c : out)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return out;
}

[[nodiscard]] inline ViewportCommandId
command_id_for_key(int key, bool ctrl, bool shift, bool alt = false) {
    if (key == 'y' && !ctrl && !shift && !alt)
        return ViewportCommandId::sculpt;
    if (key == 's' && ctrl && shift)
        return ViewportCommandId::save_as;
    if (key == 's' && ctrl && !shift)
        return ViewportCommandId::save;
    if (key == 'e' && ctrl && shift && !alt)
        return ViewportCommandId::export_gltf;
    if (key == 'a' && !ctrl && !shift && !alt)
        return ViewportCommandId::load_alpha;
    if (key == 'n' && !ctrl && !shift && !alt)
        return ViewportCommandId::load_stencil;
    if (key == 'n' && !ctrl && shift && !alt)
        return ViewportCommandId::toggle_stencil;
    if (key == kInputF2 && !ctrl && !alt)
        return ViewportCommandId::rename;
    if (key == 'p' && !ctrl && !shift && !alt)
        return ViewportCommandId::paint;
    if (key == 'a' && shift && !ctrl && !alt)
        return ViewportCommandId::add;
    if (key == 'o' && ctrl && !shift)
        return ViewportCommandId::open;
    if (key == '\t' && shift && !ctrl)
        return ViewportCommandId::outliner;
    if (key == '\t' && !shift && !ctrl)
        return ViewportCommandId::object_mode;
    if (key == 'z' && !ctrl && !shift && !alt)
        return ViewportCommandId::shading;
    if (key == kInputF1 && !ctrl)
        return ViewportCommandId::help;
    return ViewportCommandId::help;
}

[[nodiscard]] inline std::vector<ViewportCommand>
viewport_command_catalog(CommandPaletteMode mode) {
    std::vector<ViewportCommand> out{
        {ViewportCommandId::object_mode, -1, "Object", "Tab"},
        {ViewportCommandId::uv_edit, -1, "UV Edit", "Tab"},
        {ViewportCommandId::sculpt, -1, "Sculpt", "Y"},
        {ViewportCommandId::paint, -1, "Paint", "P"},
        {ViewportCommandId::shading_workspace, -1, "Shading", ""},
        {ViewportCommandId::add, -1, "Add", "Shift+A"},
        {ViewportCommandId::save, -1, "Save", "Ctrl+S"},
        {ViewportCommandId::save_as, -1, "Save As", "Ctrl+Shift+S"},
        {ViewportCommandId::export_gltf, -1, "Export glTF", "Ctrl+Shift+E"},
        {ViewportCommandId::export_obj, -1, "Export OBJ (keeps quads)", ""},
        {ViewportCommandId::export_engine, -1,
         "Export for Engine (decimate, unwrap, bake, glTF)...", ""},
        {ViewportCommandId::game_copy, -1,
         "Game-Ready Copy (decimate, unwrap, bake into the scene)...", ""},
        {ViewportCommandId::separate_loose, -1, "Separate by Loose Parts", ""},
        {ViewportCommandId::load_alpha, -1, "Load Alpha", "A"},
        {ViewportCommandId::load_stencil, -1, "Load Stencil", "N"},
        {ViewportCommandId::toggle_stencil, -1, "Toggle Stencil", "Shift+N"},
        {ViewportCommandId::open, -1, "Open", "Ctrl+O"},
        {ViewportCommandId::rename, -1, "Rename", "F2"},
        {ViewportCommandId::outliner, -1, "Outliner", "Shift+Tab"},
        {ViewportCommandId::shading, -1, "Shading", "Z"},
        {ViewportCommandId::help, -1, "Help", "F1"},
        {ViewportCommandId::render, -1, "Render Image", "F12"},
        {ViewportCommandId::render_settings, -1, "Render Settings",
         "Shift+F12"},
        {ViewportCommandId::view_render, -1, "View Last Render", "Ctrl+F12"},
        {ViewportCommandId::handedness, -1, "Swap Handedness", ""},
        {ViewportCommandId::world_editor, -1, "World Editor", "F4"},
        {ViewportCommandId::bake, -1, "Bake Maps (normal, AO, PBR...)",
         "Ctrl+Alt+B"},
        {ViewportCommandId::retopo, -1, "Retopo (trace a low-poly)", ""},
    };
    if (mode == CommandPaletteMode::object || mode == CommandPaletteMode::uv) {
        out.push_back({ViewportCommandId::uv_unwrap, -1,
                       "UV: Unwrap Along Marked Seams", "U"});
        out.push_back({ViewportCommandId::uv_smart_project, -1,
                       "UV: Smart UV Project", "Alt+U"});
        out.push_back({ViewportCommandId::uv_auto_unwrap, -1,
                       "UV: Auto Chart Unwrap (xatlas)", "Shift+U"});
        out.push_back({ViewportCommandId::uv_merged_unwrap, -1,
                       "UV: Fewer-Islands Unwrap...", ""});
    }
    if (mode == CommandPaletteMode::object) {
        out.push_back({ViewportCommandId::shade_flat, -1, "Shade Flat", ""});
        out.push_back(
            {ViewportCommandId::shade_smooth, -1, "Shade Smooth", ""});
    }
    if (mode == CommandPaletteMode::sculpt_voxel) {
        static constexpr const char *names[] = {
            "Draw",    "Subtract", "Smooth",   "Flatten",
            "Inflate", "Crease",   "Clay Add", "Clay Strips",
            "Pinch",   "Scrape",   "Fill",     "Height Stamp"};
        static constexpr const char *keys[] = {"1", "2", "3", "4", "5", "6",
                                               "7", "8", "",  "",  "",  ""};
        for (int i = 0; i < 12; ++i)
            out.push_back({ViewportCommandId::brush, i, names[i], keys[i]});
    } else if (mode == CommandPaletteMode::sculpt_surface) {
        static constexpr const char *keys[]{"1", "2", "3", "4",
                                            "5", "6", "7", "8"};
        for (std::size_t i = 0; i < kSurfaceBrushCount; ++i)
            out.push_back({ViewportCommandId::brush, static_cast<int>(i),
                           kSurfaceBrushNames[i],
                           i < std::size(keys) ? keys[i] : ""});
    } else if (mode == CommandPaletteMode::paint) {
        static constexpr const char *names[] = {
            "Base Color", "Roughness", "Metallic",  "Normal",
            "Height",     "Emissive",  "Subsurface"};
        static constexpr const char *keys[] = {"1", "2", "3", "4",
                                               "5", "6", "7"};
        for (int i = 0; i < 7; ++i)
            out.push_back({ViewportCommandId::brush, i, names[i], keys[i]});
    }
    return out;
}

[[nodiscard]] inline bool command_matches(const ViewportCommand &command,
                                          std::string_view query) {
    if (query.empty())
        return true;
    const auto needle = command_ascii_lower(query);
    return command_ascii_lower(command.name).find(needle) !=
               std::string::npos ||
           command_ascii_lower(command.key).find(needle) != std::string::npos;
}

[[nodiscard]] inline std::vector<ViewportCommand>
filter_viewport_commands(const std::vector<ViewportCommand> &catalog,
                         std::string_view query) {
    std::vector<ViewportCommand> out;
    for (const auto &command : catalog)
        if (command_matches(command, query))
            out.push_back(command);
    return out;
}

struct CommandPalette {
    bool open{};
    std::string query;
    int selection{};
    bool quit_requested{};
};

enum class CommandPaletteResult : std::uint8_t {
    none,
    opened,
    closed,
    invoked,
    typed,
    moved
};

[[nodiscard]] inline CommandPaletteResult
command_palette_key(CommandPalette &palette, int key, bool ctrl, bool shift) {
    if (!palette.open) {
        if ((ctrl && key == 'p' && !shift) ||
            (!ctrl && (key == ':' || (shift && key == ';')))) {
            palette.open = true;
            palette.query.clear();
            palette.selection = 0;
            palette.quit_requested = false;
            return CommandPaletteResult::opened;
        }
        return CommandPaletteResult::none;
    }
    if (key == kInputEscape) {
        palette.open = false;
        palette.query.clear();
        palette.selection = 0;
        palette.quit_requested = false;
        return CommandPaletteResult::closed;
    }
    if (key == '\r')
        return CommandPaletteResult::invoked;
    if (key == kInputUp) {
        palette.selection = std::max(0, palette.selection - 1);
        return CommandPaletteResult::moved;
    }
    if (key == kInputDown) {
        ++palette.selection;
        return CommandPaletteResult::moved;
    }
    if (key == 8) {
        if (!palette.query.empty())
            palette.query.pop_back();
        palette.selection = 0;
        return CommandPaletteResult::typed;
    }
    if (!ctrl && key >= 32 && key < 127 && key != ':') {
        palette.query.push_back(static_cast<char>(key));
        palette.selection = 0;
        return CommandPaletteResult::typed;
    }
    return CommandPaletteResult::none;
}

[[nodiscard]] inline std::filesystem::path
with_project_extension(std::filesystem::path path) {
    if (path.empty())
        return path;
    path.replace_extension(".andcc");
    return path;
}

[[nodiscard]] inline std::string
project_status_label(const std::filesystem::path &path) {
    if (path.empty())
        return {};
    return path.filename().string();
}

[[nodiscard]] inline std::optional<ViewportCommand>
command_palette_hit(const CommandPalette &palette, CommandPaletteMode mode) {
    const auto hits = filter_viewport_commands(viewport_command_catalog(mode),
                                               palette.query);
    if (hits.empty())
        return std::nullopt;
    const auto index =
        std::clamp(palette.selection, 0, static_cast<int>(hits.size()) - 1);
    return hits[static_cast<std::size_t>(index)];
}

// One row of a panel fitted to the window: `source` is a row index, or, when
// `hidden` is non-zero, the row is a marker standing for that many rows cut.
struct PanelRow {
    std::size_t source{};
    std::size_t hidden{};
};
// What a row is to the fitting below: the layer list gives way first, then
// minor readouts, then whatever is at the bottom -- except the message
// closing the panel (`note`), which says what the last key did.
enum class PanelRowKind : std::uint8_t { normal, layer, minor, note };
// The rows a panel shows when it has room for `max_rows` (at least one).
// Everything fits: every row, in order. Otherwise the layer list -- the
// `layer` rows, one contiguous run -- shrinks to a window around `active_row`
// with a marker for each run cut above or below it; then `minor` rows go,
// bottom up and unmarked; and if that is still too tall, rows are cut from
// the end, above any closing note rows, and one marker stands for them.
[[nodiscard]] inline std::vector<PanelRow>
fit_panel_rows(std::span<const PanelRowKind> kinds, std::size_t active_row,
               std::size_t max_rows) {
    const std::size_t n = kinds.size();
    max_rows = std::max<std::size_t>(max_rows, 1);
    const auto first = static_cast<std::size_t>(
        std::ranges::find(kinds, PanelRowKind::layer) - kinds.begin());
    std::size_t last = first;
    while (last < n && kinds[last] == PanelRowKind::layer)
        ++last;
    const std::size_t run = last - first;
    std::size_t lo = first, hi = last;
    if (n > max_rows && run > 1) {
        // Two markers at most: the window gets what is left after them.
        const std::size_t budget = run - std::min(run, n - max_rows);
        const std::size_t kept = std::min(run, budget > 2 ? budget - 2 : 1);
        lo = first;
        if (active_row >= first && active_row < last)
            lo =
                std::clamp(active_row - std::min(active_row - first, kept / 2),
                           first, last - kept);
        hi = lo + kept;
    }
    std::vector<PanelRow> out;
    for (std::size_t i = 0; i < n; ++i) {
        if (i == lo && lo > first)
            out.push_back({0, lo - first});
        if (i < first || i >= last || (i >= lo && i < hi))
            out.push_back({i, 0});
        if (i + 1 == last && hi < last)
            out.push_back({0, last - hi});
    }
    for (std::size_t i = out.size(); i-- > 0 && out.size() > max_rows;)
        if (out[i].hidden == 0 && kinds[out[i].source] == PanelRowKind::minor)
            out.erase(out.begin() + static_cast<std::ptrdiff_t>(i));
    if (out.size() > max_rows) {
        const auto is_note = [&](const PanelRow &row) {
            return row.hidden == 0 && kinds[row.source] == PanelRowKind::note;
        };
        auto tail = out.end();
        while (tail != out.begin() && is_note(*(tail - 1)))
            --tail;
        std::vector<PanelRow> notes(tail, out.end());
        out.erase(tail, out.end());
        // The note keeps at most all but the marker's row.
        if (notes.size() >= max_rows)
            notes.erase(notes.begin(),
                        notes.end() -
                            static_cast<std::ptrdiff_t>(max_rows - 1));
        std::size_t cut = 0;
        while (!out.empty() && out.size() + notes.size() >= max_rows) {
            cut += out.back().hidden != 0 ? out.back().hidden : 1;
            out.pop_back();
        }
        out.push_back({0, cut});
        out.insert(out.end(), notes.begin(), notes.end());
    }
    return out;
}

} // namespace dcc
