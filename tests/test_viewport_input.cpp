#include "dcc/surface_sculpt.hpp"
#include "dcc/uv_overlay_style.hpp"
#include "dcc/viewport_input.hpp"
#include "dcc/voxel_sculpt.hpp"
#include "icons_layout.inc"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <vector>

namespace {
void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
} // namespace
void panels_fit_the_window() {
    using dcc::fit_panel_rows;
    using Kind = dcc::PanelRowKind;
    // Sixteen rows: 2 and 3 minor readouts, 4..13 the layer list with the
    // active layer at row 11.
    Kind kinds[16]{};
    kinds[2] = kinds[3] = Kind::minor;
    for (std::size_t i = 4; i < 14; ++i)
        kinds[i] = Kind::layer;
    const auto shows = [](const std::vector<dcc::PanelRow> &rows,
                          std::size_t source) {
        return std::ranges::any_of(rows, [&](const dcc::PanelRow &row) {
            return row.hidden == 0 && row.source == source;
        });
    };
    const auto accounted = [](const std::vector<dcc::PanelRow> &rows) {
        std::size_t total = 0;
        for (const auto &row : rows)
            total += row.hidden != 0 ? row.hidden : 1;
        return total;
    };
    const auto all = fit_panel_rows(kinds, 11, 20);
    check(all.size() == 16 && all[15].source == 15 && all[15].hidden == 0,
          "A panel that fits shows every row");
    const auto cut = fit_panel_rows(kinds, 11, 12);
    check(cut.size() == 12 && accounted(cut) == 16,
          "A tall panel is cut to the window, markers counting the rest");
    check(shows(cut, 11) && shows(cut, 2) && shows(cut, 0) && shows(cut, 15),
          "The layer list gives way first, around the active layer");
    const auto tight = fit_panel_rows(kinds, 11, 7);
    check(tight.size() == 7 && accounted(tight) == 14 && !shows(tight, 2) &&
              !shows(tight, 3) && shows(tight, 11) && shows(tight, 15),
          "Minor readouts go before the layer list and the bottom rows");
    // The closing message survives the cut.
    kinds[15] = Kind::note;
    const auto noted = fit_panel_rows(kinds, 11, 4);
    check(noted.size() == 4 && noted[3].source == 15 && noted[2].hidden != 0 &&
              accounted(noted) == 14,
          "A cut keeps the closing note below its marker");
    kinds[15] = Kind::normal;
    const auto tiny = fit_panel_rows(kinds, 11, 3);
    check(tiny.size() == 3 && tiny.back().hidden != 0 && shows(tiny, 0) &&
              accounted(tiny) == 14,
          "A tiny window keeps the top rows and says how many are hidden");
}

void fixture_settings_keep_their_keys() {
    using Owner = dcc::KeyboardOwner;
    dcc::KeyboardContext context{};
    context.outliner = true;
    context.fixture_panel = true;
    const auto owner = [&](int key, bool ctrl = false, bool shift = false,
                           bool alt = false) {
        return dcc::keyboard_owner(context, key, ctrl, shift, alt);
    };
    for (int key : std::initializer_list<int>{
             'j', 'k', dcc::kInputUp, dcc::kInputDown, ',', '.',
             dcc::kInputLeft, dcc::kInputRight, '-', '=', '\r',
             dcc::kInputEscape, dcc::kInputF9})
        check(owner(key) == Owner::fixture,
              "Light/camera settings keep field, edit and close keys with "
              "the outliner open");
    check(owner('.', false, true) == Owner::fixture,
          "Shift keeps the panel's fine nudges");
    check(owner('j', true) != Owner::fixture &&
              owner(dcc::kInputF9, false, true) != Owner::fixture &&
              owner('g', false, false, true) != Owner::fixture,
          "Panel editing must not steal modified shortcuts");
    check(owner('g') == Owner::outliner,
          "Unrelated keys still reach the outliner");
    context.fixture_typing = true;
    for (int key : std::initializer_list<int>{'1', 'u', '\b', '\r',
                                              dcc::kInputEscape, '\t'})
        check(owner(key) == Owner::fixture,
              "Typed fixture values keep all keys until committed or "
              "cancelled");
    check(owner('u', true) == Owner::fixture,
          "Ctrl+U clears a fixture value instead of reaching the outliner");
    context.text_entry = true;
    check(owner('j') == Owner::text,
          "Search and rename outrank fixture settings");
    context.transform = true;
    check(owner('j') == Owner::transform,
          "A live transform outranks fixture settings");
    context = {};
    context.outliner = true;
    check(owner('j') == Owner::outliner &&
              owner(dcc::kInputEscape) == Owner::outliner,
          "Dismissing fixture settings returns navigation to the outliner");
}

int main() {
    fixture_settings_keep_their_keys();
    panels_fit_the_window();
    using dcc::keyboard_owner;
    using dcc::KeyboardContext;
    using dcc::KeyboardOwner;
    {
        constexpr auto boundary =
            dcc::uv_overlay_style(dcc::UvOverlayRole::open_boundary);
        constexpr auto generated =
            dcc::uv_overlay_style(dcc::UvOverlayRole::generated_seam);
        constexpr auto committed =
            dcc::uv_overlay_style(dcc::UvOverlayRole::committed_seam);
        constexpr auto live =
            dcc::uv_overlay_style(dcc::UvOverlayRole::live_path);
        constexpr auto selection =
            dcc::uv_overlay_style(dcc::UvOverlayRole::selection);
        check(boundary.width_px < generated.width_px &&
                  generated.width_px < committed.width_px,
              "UV boundary, generated cut, and committed seam widths must "
              "read in that order");
        check(committed.r != selection.r || committed.g != selection.g ||
                  committed.b != selection.b,
              "Committed seams must not reuse selection cyan");
        check(live.r != committed.r || live.g != committed.g ||
                  live.b != committed.b,
              "The live seam path must be distinct from a committed seam");
    }
    {
        std::set<int> selection{1, 3};
        dcc::sync_outliner_navigation_selection(1, 2, 4, selection);
        check(selection == std::set<int>{2},
              "Outliner navigation must make the cursor the sole selection");
        dcc::sync_outliner_navigation_selection(2, 2, 4, selection);
        check(selection == std::set<int>{2},
              "A cursor that did not move must leave a click selection alone");
        dcc::sync_outliner_navigation_selection(2, 4, 4, selection);
        check(selection == std::set<int>{2},
              "An invalid cursor must not erase the current selection");
    }
    KeyboardContext painting{false, false, true,  true, true,
                             true,  false, false, 0};
    for (int key : {'s', 'z', 'n', 'j', 'k', 'h', 'l', ';', '\'', '[', ']'})
        check(
            keyboard_owner(painting, key, true, false, false) ==
                KeyboardOwner::paint,
            "Ctrl paint edits must pass through an open console and outliner");
    for (int key : {'p', ',', '.', ';', '\'', '9', '0', 'c', '1', '6', '7'})
        check(keyboard_owner(painting, key, false, false, false) ==
                  KeyboardOwner::paint,
              "Brush controls must pass through unrelated panels");
    check(keyboard_owner(painting, 'x', false, false, false) ==
                  KeyboardOwner::paint &&
              keyboard_owner(painting, 'z', false, true, false) ==
                  KeyboardOwner::paint,
          "Paint symmetry keys belong to the brush");
    check(keyboard_owner(painting, 'z', false, false, false) !=
              KeyboardOwner::paint,
          "Plain Z stays the shading console while painting");
    painting.console_kind = 2;
    check(keyboard_owner(painting, '3', false, false, false) ==
              KeyboardOwner::console,
          "Channel console must consume its number choices");
    painting.text_entry = true;
    for (int key : {'1', '.', ',', 'c'})
        check(keyboard_owner(painting, key, false, false, false) ==
                  KeyboardOwner::text,
              "Search input must not also alter brush controls");
    painting.text_entry = false;
    painting.console = false;
    check(keyboard_owner(painting, 'k', false, false, false) ==
              KeyboardOwner::paint,
          "Picker toggle must beat outliner navigation while painting");
    painting.brush_on = false;
    for (const bool uv : {false, true}) {
        painting.uv_mode = uv;
        for (const bool redo : {false, true})
            check(keyboard_owner(painting, 'z', true, redo, false) ==
                      KeyboardOwner::viewport,
                  "Retained paint must leave Object/UV undo/redo to scene "
                  "history");
    }
    painting.uv_mode = false;
    check(keyboard_owner(painting, 'k', false, false, false) ==
              KeyboardOwner::outliner,
          "Outliner navigation must resume when the brush is off");
    check(keyboard_owner(painting, 's', true, false, false) ==
              KeyboardOwner::paint,
          "Brush-off paint must still be saveable");
    const KeyboardContext panels{false, false, true, true};
    check(keyboard_owner(panels, false, true) == KeyboardOwner::paint,
          "Visible console and outliner must not swallow brush/undo/save "
          "bindings");
    check(keyboard_owner(panels, true, true) == KeyboardOwner::console,
          "Console choice/navigation keys must still select console items");
    check(keyboard_owner(panels, false, false) == KeyboardOwner::outliner,
          "Unclaimed keys must reach outliner navigation");
    check(keyboard_owner(panels, 'u', false, false, false) ==
              KeyboardOwner::viewport,
          "Unwrap must remain reachable with the outliner open");
    check(keyboard_owner({false, true, true, true}, false, true) ==
              KeyboardOwner::text,
          "Typing search/colour values must not change brush channels or "
          "radius");
    check(keyboard_owner({true, true, true, true}, true, true) ==
              KeyboardOwner::transform,
          "Modal transform must retain numeric input and axis keys");
    check(keyboard_owner({}, false, false) == KeyboardOwner::viewport,
          "Unclaimed viewport bindings must remain reachable");

    // Sculpt. The mode key has to work from a cold viewport, and once a
    // session is live its brush keys have to survive an open outliner the same
    // way the paint ones do -- that is how the object under the pointer got
    // selected.
    check(keyboard_owner({}, 'y', false, false, false) ==
              KeyboardOwner::sculpt,
          "The sculpt mode key must be reachable with nothing else open");
    KeyboardContext sculpting{};
    sculpting.outliner = true;
    sculpting.console = true;
    sculpting.sculpt_active = true;
    for (int key : {'1', '2', '3', '4', ',', '.'})
        check(keyboard_owner(sculpting, key, false, false, false) ==
                  KeyboardOwner::sculpt,
              "Sculpt brush keys must pass through unrelated panels");
    KeyboardContext shading_menu{};
    shading_menu.console = true;
    shading_menu.console_kind = 1;
    for (int key : {'1', '5'})
        check(keyboard_owner(shading_menu, key, false, false, false) ==
                  KeyboardOwner::console,
              "The shading console owns its digits, through 5 Path Traced");
    KeyboardContext settings_menu{};
    settings_menu.console = true;
    settings_menu.console_kind = 5;
    for (int key : {'h', 'l'})
        check(keyboard_owner(settings_menu, key, false, false, false) ==
                  KeyboardOwner::console,
              "The render settings console owns h and l for changing values");
    for (int key : {'9', '0', 't'})
        check(keyboard_owner(sculpting, key, false, false, false) ==
                  KeyboardOwner::sculpt,
              "The sculpt pen keys (pressure curve, pressure sizes brush) "
              "must reach the session");
    check(keyboard_owner(sculpting, 'v', false, false, false) ==
              KeyboardOwner::sculpt,
          "V holds the brush inverted and must reach the session, not the "
          "outliner's hide");
    check(keyboard_owner(sculpting, 'a', false, false, false) ==
              KeyboardOwner::sculpt,
          "A loads a sculpt alpha and must reach the session");
    check(keyboard_owner(sculpting, 'n', false, false, false) ==
              KeyboardOwner::sculpt,
          "N loads a sculpt stencil and must reach the session");
    check(keyboard_owner(sculpting, 'g', false, false, true) ==
              KeyboardOwner::sculpt,
          "Alt+G moves the stencil while sculpting");
    check(keyboard_owner(sculpting, 'a', false, true, false) !=
              KeyboardOwner::sculpt,
          "Shift+A stays the add console, even while sculpting");
    for (int key : {'d', 'q', 'w'})
        check(keyboard_owner(sculpting, key, false, false, false) ==
                  KeyboardOwner::sculpt,
              "The surface sculpt keys (voxel/surface switch, detail, mask) "
              "must reach the session");
    check(keyboard_owner(sculpting, 'q', false, true, false) ==
              KeyboardOwner::sculpt,
          "Shift+Q must reach sculpt to cycle refine modes");
    check(keyboard_owner(sculpting, 'w', false, true, false) ==
              KeyboardOwner::sculpt,
          "Shift+W clears the surface mask");
    {
        KeyboardContext plain{};
        plain.sculpt_active = true;
        check(keyboard_owner(plain, 'd', false, true, false) ==
                  KeyboardOwner::viewport,
              "Shift+D is the viewport's shadow toggle, sculpting or not");
        check(keyboard_owner(plain, 't', false, true, false) ==
                  KeyboardOwner::viewport,
              "Shift+T is the viewport's texel checker, sculpting or not");
    }
    for (int key : {'z', 'e'})
        check(keyboard_owner(sculpting, key, true, false, false) ==
                  KeyboardOwner::sculpt,
              "Sculpt undo and export must pass through unrelated panels");
    check(keyboard_owner(sculpting, 'r', true, false, false) ==
              KeyboardOwner::sculpt,
          "Voxel sculpt owns Ctrl+R for explicit remeshing");
    check(keyboard_owner(sculpting, 'r', true, true, false) ==
              KeyboardOwner::sculpt,
          "Voxel sculpt owns Ctrl+Shift+R for the active cell-size view");
    {
        // Ctrl+R used to step the app-wide paint resolution from anywhere,
        // silently; it is a setting in the Paint tab now.
        KeyboardContext plain{};
        check(keyboard_owner(plain, 'r', true, false, false) !=
                  KeyboardOwner::paint,
              "Ctrl+R is no paint binding");
        KeyboardContext kept_paint{};
        kept_paint.paint_active = true;
        kept_paint.brush_on = true;
        check(keyboard_owner(kept_paint, 'y', true, false, false) ==
                  KeyboardOwner::paint,
              "Ctrl+Y redoes a paint stroke");
        kept_paint.brush_on = false;
        check(keyboard_owner(kept_paint, 'y', true, false, false) ==
                  KeyboardOwner::viewport,
              "Ctrl+Y with the brush down goes where Ctrl+Z goes");
        check(keyboard_owner(plain, 'r', true, true, false) ==
                  KeyboardOwner::viewport,
              "Ctrl+Shift+R toggles the remesh guide outside surface sculpt");
        check(keyboard_owner(plain, 'r', true, false, true) ==
                  KeyboardOwner::viewport,
              "Ctrl+Alt+R remeshes the selected object");
    }
    for (int key : {'[', ']'})
        check(keyboard_owner(sculpting, key, true, false, false) ==
                  KeyboardOwner::sculpt,
              "Voxel sculpt owns prospective remesh-size keys");
    KeyboardContext surface = sculpting;
    surface.surface_sculpt = true;
    check(keyboard_owner(surface, 'm', false, true, false) ==
              KeyboardOwner::sculpt,
          "Shift+M must reach the surface box mask");
    check(keyboard_owner(surface, 'c', false, true, false) ==
              KeyboardOwner::sculpt,
          "Shift+C must reach topology auto-masking");
    for (int key : {'r', '[', ']'})
        check(keyboard_owner(surface, key, true, false, false) ==
                  KeyboardOwner::sculpt,
              "Surface remesh and size keys must reach the sculpt session");
    check(keyboard_owner(surface, 'r', true, true, false) ==
              KeyboardOwner::sculpt,
          "The remesh guide toggle must reach surface sculpt");
    // Off, the same keys are nobody's but the panel's: sculpt must not shadow
    // outliner navigation or the viewport's own bindings when it is not
    // running.
    sculpting.sculpt_active = false;
    for (int key : {'1', ',', '.', 'd', 'q', 'w', 'v'})
        check(keyboard_owner(sculpting, key, false, false, false) ==
                  KeyboardOwner::outliner,
              "Sculpt keys must not be claimed with no session open");
    check(keyboard_owner(sculpting, 'z', true, false, false) ==
              KeyboardOwner::outliner,
          "Sculpt undo must not shadow scene undo with no session open");
    // A paint session survives leaving paint mode, so it can still be open
    // while sculpting. Where the two overlap the mode actually in use wins,
    // and the paint bindings sculpt does not claim still reach the retained
    // session.
    KeyboardContext both{};
    both.paint_active = both.sculpt_active = true;
    for (int key : {'1', ',', '.'})
        check(keyboard_owner(both, key, false, false, false) ==
                  KeyboardOwner::sculpt,
              "A live sculpt keeps the number row against a retained paint "
              "session");
    {
        KeyboardContext live_paint;
        live_paint.paint_active = live_paint.brush_on = true;
        check(keyboard_owner(live_paint, dcc::kInputDelete, true, false,
                             false) == KeyboardOwner::paint,
              "Ctrl+Delete deletes the active paint layer");
        check(keyboard_owner(live_paint, 'j', true, true, false) ==
                  KeyboardOwner::paint,
              "Ctrl+Shift+J moves the active paint layer");
        check(keyboard_owner(KeyboardContext{}, dcc::kInputDelete, true, false,
                             false) != KeyboardOwner::paint,
              "Ctrl+Delete is not paint's without a session");
        // Leaving Paint keeps its session, and its layer keys share Join's
        // chords: with the brush down they are Join's, in Object mode and in
        // sculpt, or Ctrl+Shift+J did nothing at all.
        KeyboardContext retained;
        retained.paint_active = true;
        for (const bool shift : {false, true})
            check(keyboard_owner(retained, 'j', true, shift, false) ==
                      KeyboardOwner::viewport,
                  "Ctrl+J and Ctrl+Shift+J join with a dormant paint session");
        check(keyboard_owner(retained, 'j', true, false, true) ==
                  KeyboardOwner::viewport,
              "Ctrl+Alt+J carves with a dormant paint session");
        retained.sculpt_active = true;
        check(keyboard_owner(retained, 'j', true, true, false) !=
                  KeyboardOwner::paint,
              "A dormant paint session does not take Ctrl+Shift+J in sculpt");
        check(keyboard_owner(retained, 'k', true, true, false) ==
                  KeyboardOwner::paint,
              "The other layer keys stay with the session");
    }
    {
        // A stamp or stroke path being placed takes Enter and Backspace
        // from an open outliner, whose Enter would only frame its row.
        KeyboardContext placing;
        placing.sculpt_active = placing.outliner = placing.placing = true;
        check(keyboard_owner(placing, '\r', false, false, false) ==
                  KeyboardOwner::viewport,
              "Enter lays what is being placed with the outliner open");
        check(keyboard_owner(placing, '\b', false, false, false) ==
                  KeyboardOwner::viewport,
              "Backspace steps back what is being placed");
        placing.placing = false;
        check(keyboard_owner(placing, '\r', false, false, false) ==
                  KeyboardOwner::outliner,
              "Otherwise Enter stays the outliner's");
    }
    check(keyboard_owner(both, 'z', true, false, false) ==
              KeyboardOwner::sculpt,
          "Ctrl+Z belongs to the mode in use, not to a session left open");
    check(
        keyboard_owner(both, 's', true, false, false) == KeyboardOwner::paint,
        "Saving a retained paint session must stay reachable while sculpting");
    check(keyboard_owner(both, 'p', false, false, false) ==
              KeyboardOwner::paint,
          "The paint mode key must stay reachable while sculpting");
    check(keyboard_owner(both, 'r', true, false, false) ==
              KeyboardOwner::sculpt,
          "Voxel remesh owns Ctrl+R with a paint session kept");
    both.surface_sculpt = true;
    check(keyboard_owner(both, 'r', true, false, false) ==
              KeyboardOwner::sculpt,
          "Surface sculpt remesh owns Ctrl+R with a paint session kept");
    // Modal contexts outrank sculpt exactly as they outrank paint.
    KeyboardContext typing{};
    typing.text_entry = true;
    typing.sculpt_active = true;
    for (int key : {'y', '1', ','})
        check(keyboard_owner(typing, key, false, false, false) ==
                  KeyboardOwner::text,
              "Typed text must not also drive the sculpt brush");
    KeyboardContext moving{};
    moving.transform = true;
    moving.sculpt_active = true;
    check(keyboard_owner(moving, '2', false, false, false) ==
              KeyboardOwner::transform,
          "A modal transform keeps its numeric input against sculpt");

    // The UV island overlay is a viewport binding, not a mode of its own, so
    // nothing here claims it. What this pins is that none of the things that
    // could claim it does: an open console, a live brush and a live sculpt all
    // let it past, which is the half of "reachable" the policy is responsible
    // for. The other half is the outliner, which is not modal -- it takes the
    // key and then declines it, and only the viewport's own fall-through
    // finishes the job. So the honest assertion is that it lands on the
    // outliner and not on any of the modes.
    KeyboardContext busy{};
    busy.console = true;
    busy.paint_active = busy.brush_on = true;
    for (const bool shift : {false, true})
        check(
            keyboard_owner(busy, 'i', false, shift, false) ==
                KeyboardOwner::viewport,
            "The UV island toggle must pass an open console and a live brush");
    busy.paint_active = busy.brush_on = false;
    busy.sculpt_active = true;
    check(keyboard_owner(busy, 'i', false, false, false) ==
              KeyboardOwner::viewport,
          "The UV island toggle must survive sculpt mode too");
    busy.outliner = true;
    check(keyboard_owner(busy, 'i', false, false, false) ==
              KeyboardOwner::outliner,
          "A visible outliner is offered the key before the viewport falls "
          "back to it");
    check(keyboard_owner(busy, 'u', true, false, true) ==
              KeyboardOwner::outliner,
          "Ctrl+Alt+U seam-path binding must reach the viewport through the "
          "outliner");

    // UV editing is a mode of its own. Its key has to work from anywhere, and
    // inside it the atlas, the seam tool and the island transforms are the
    // viewport's -- an open outliner would otherwise take G and scroll the
    // tree instead of moving the selected island.
    KeyboardContext uv{};
    uv.console = true;
    uv.outliner = true;
    check(keyboard_owner(uv, '\t', false, false, false) ==
              KeyboardOwner::viewport,
          "The mode key must reach the viewport with panels open");
    check(keyboard_owner(uv, 'g', false, false, false) ==
              KeyboardOwner::outliner,
          "Outside UV mode the outliner keeps its own navigation keys");
    uv.uv_mode = true;
    for (int key : {'i', 'e', 'g', 'r', 's'})
        check(keyboard_owner(uv, key, false, false, false) ==
                  KeyboardOwner::viewport,
              "UV mode keys must reach the viewport through an open outliner "
              "and console");
    check(keyboard_owner(uv, 's', true, false, false) !=
              KeyboardOwner::viewport,
          "Ctrl+S is not an island scale: it stays the window's save binding");
    KeyboardContext uv_typing{};
    uv_typing.uv_mode = true;
    uv_typing.text_entry = true;
    for (int key : {'g', 'i', '\t'})
        check(keyboard_owner(uv_typing, key, false, false, false) ==
                  KeyboardOwner::text,
              "Typed text outranks the UV mode, as it does every other mode");
    KeyboardContext uv_moving{};
    uv_moving.uv_mode = true;
    uv_moving.transform = true;
    check(keyboard_owner(uv_moving, 'g', false, false, false) ==
              KeyboardOwner::transform,
          "A modal transform keeps its keys against the UV mode");

    // Symmetry axes. The dab has always mirrored on all three; Shift names
    // them, which costs the mode key its shifted spelling and the shading
    // console its shifted Z.
    KeyboardContext axes{};
    axes.sculpt_active = true;
    for (int key : {'y', 'z'})
        check(keyboard_owner(axes, key, false, true, false) ==
                  KeyboardOwner::sculpt,
              "Shift+Y and Shift+Z must reach sculpt as symmetry axes");
    check(keyboard_owner(axes, 'x', false, false, false) ==
              KeyboardOwner::sculpt,
          "Plain X stays the symmetry key it always was");
    check(keyboard_owner(axes, 'y', false, false, false) ==
              KeyboardOwner::sculpt,
          "Plain Y stays the sculpt mode key");
    check(keyboard_owner({}, 'y', false, false, false) ==
              KeyboardOwner::sculpt,
          "The mode key still works from a cold viewport");
    check(keyboard_owner({}, 'y', false, true, false) != KeyboardOwner::sculpt,
          "Shift+Y is not the mode key: with no session there is no axis to "
          "flip");
    check(keyboard_owner({}, 'z', false, true, false) != KeyboardOwner::sculpt,
          "Shift+Z only belongs to sculpt while a session is live");
    check(keyboard_owner(axes, 'z', false, false, false) !=
              KeyboardOwner::sculpt,
          "Plain Z stays the shading console, sculpting or not");
    check(keyboard_owner({}, dcc::kInputF3, false, false, false) ==
              KeyboardOwner::viewport,
          "F3 enters mesh edit from object mode");
    KeyboardContext mesh_edit{false, false, false, true,  false, false,
                              false, false, 0,     false, false, true};
    check(keyboard_owner(mesh_edit, 'k', false, false, false) ==
              KeyboardOwner::viewport,
          "Mesh edit owns planar cut even with the outliner open");
    check(keyboard_owner(mesh_edit, 'p', false, false, false) ==
              KeyboardOwner::viewport,
          "Mesh edit splits with P instead of entering paint");
    check(keyboard_owner(mesh_edit, '1', false, false, false) ==
              KeyboardOwner::viewport,
          "Mesh edit owns the component mode keys");
    check(keyboard_owner(mesh_edit, 'g', false, false, false) ==
              KeyboardOwner::outliner,
          "Mesh edit must not swallow transform keys");
    check(keyboard_owner(mesh_edit, 'a', false, true, false) !=
              KeyboardOwner::viewport,
          "Shift+A stays add, not select-all, during mesh edit");

    // The tube's convergence. The pointer is a target the written end walks
    // toward; the gap between them is what the viewport draws its ghost over,
    // and it is the whole reason a tube comes out smoother than the hand that
    // drew it.
    // Lifting the pen: the span still owed keeps the pressure from before the
    // lift, and only the last taper eases to the final report.
    using dcc::tube_release_pressure;
    check(tube_release_pressure(2.F, 0.5F, 0.7F, 0.F) == 0.7F,
          "Beyond the taper the owed span keeps the held pressure");
    check(tube_release_pressure(0.F, 0.5F, 0.7F, 0.F) == 0.F,
          "The very end reaches the last report's pressure");
    check(std::abs(tube_release_pressure(0.25F, 0.5F, 0.7F, 0.1F) - 0.4F) <
              1e-6F,
          "Halfway through the taper is halfway between the two");
    check(tube_release_pressure(0.1F, 0.F, 0.7F, 0.F) == 0.7F,
          "No taper leaves the held pressure throughout");
    using dcc::tube_follow_advance;
    using dcc::TubeFollow;
    using dcc::Vec3;
    const Vec3 origin{0.F, 0.F, 0.F};
    const Vec3 target{1.F, 0.F, 0.F};
    const float radius = 0.2F;

    check(tube_follow_advance(origin, target, radius, 0.F).x == 0.F,
          "A frame of no time moves no clay");
    check(tube_follow_advance(origin, target, radius, -0.5F).x == 0.F,
          "A clock that ran backwards must not move the tube either");
    check(tube_follow_advance(origin, origin, radius, 0.016F) == origin,
          "A tube already at its target stays there");

    // It trails: one frame closes part of the gap, never all of it and never
    // more than it.
    const auto one_frame = tube_follow_advance(origin, target, radius, 0.016F);
    check(one_frame.x > 0.F && one_frame.x < 1.F,
          "A frame must close part of the gap and stop short of the pointer");
    check(one_frame.y == 0.F && one_frame.z == 0.F,
          "The advance runs along the gap and nowhere else");
    const auto slow =
        tube_follow_advance(origin, {0.01F, 0.F, 0.F}, radius, 0.016F);
    check(slow.x > 0.F && slow.x < 0.003F,
          "Small pointer motions must be smoothed too, not consumed by the "
          "minimum speed in a single frame");

    // Frame rate must not change the shape of a stroke: two half-steps have to
    // land where one whole step does. Checked with the speed floor off, which
    // is the part of the curve that is exactly a decaying exponential.
    const TubeFollow eased{0.12F, 0.F};
    const auto whole =
        tube_follow_advance(origin, target, radius, 0.032F, eased);
    const auto halved = tube_follow_advance(
        tube_follow_advance(origin, target, radius, 0.016F, eased), target,
        radius, 0.016F, eased);
    check(std::fabs(whole.x - halved.x) < 1e-5F,
          "Splitting a frame in two must not change where the tube gets to");

    // And it arrives. The floor is what finishes the tail the exponential only
    // approaches, so a pen held still closes the tube in bounded time rather
    // than creeping at it forever.
    Vec3 end = origin;
    int frames = 0;
    for (; frames < 600 && !(end == target); ++frames)
        end = tube_follow_advance(end, target, radius, 0.016F);
    check(end == target,
          "A held pointer must close the tube exactly, not approach it");
    check(frames < 120,
          "Closing a gap of five radii must not take two seconds");

    Vec3 crawling = origin;
    for (int i = 0; i < 600; ++i)
        crawling =
            tube_follow_advance(crawling, target, radius, 0.016F, eased);
    check(crawling.x < 1.F, "Without the floor the tail is asymptotic -- "
                            "which is what the floor is for");

    // Line and spline paths, resampled into the same stream of points a drag
    // would have produced.
    using dcc::stroke_path_samples;
    const auto straight =
        stroke_path_samples({{0.F, 0.F, 0.F}, {1.F, 0.F, 0.F}}, 0.1F, false);
    check(straight.size() >= 10,
          "A unit line at 0.1 spacing is about ten points");
    check(straight.front() == Vec3{0.F, 0.F, 0.F} &&
              straight.back() == Vec3{1.F, 0.F, 0.F},
          "A line starts and ends on the points it was given");
    for (const auto &p : straight)
        check(p.y == 0.F && p.z == 0.F,
              "A straight run must not wander off its own line");
    // Evenly spaced: no gap longer than the spacing, which is what stops a dab
    // being skipped, and none far shorter, which is what stops them piling up.
    for (std::size_t i = 1; i < straight.size(); ++i) {
        const float step = straight[i].x - straight[i - 1].x;
        check(step > 0.F && step < 0.2F,
              "A line's points must not bunch or leave gaps");
    }

    // Two points are a straight segment whether or not a curve was asked for.
    check(stroke_path_samples({{0.F, 0.F, 0.F}, {1.F, 0.F, 0.F}}, 0.1F, true)
                  .size() == straight.size(),
          "A curve through two points is the line between them");

    // Three points with a bend: the curve passes through the middle control,
    // which is what a spline means to someone clicking points on a model.
    const std::vector<Vec3> bend{
        {0.F, 0.F, 0.F}, {1.F, 1.F, 0.F}, {2.F, 0.F, 0.F}};
    const auto curved = stroke_path_samples(bend, 0.1F, true);
    const auto cornered = stroke_path_samples(bend, 0.1F, false);
    check(curved.front() == bend.front() && curved.back() == bend.back(),
          "A spline starts and ends on its first and last control");
    // The curve runs through the control; the samples are a discretization of
    // it, so the nearest of them is within one spacing rather than exactly on
    // it.
    float nearest = 1e9F;
    for (const auto &p : curved)
        nearest =
            std::min(nearest, std::fabs(p.x - 1.F) + std::fabs(p.y - 1.F));
    check(nearest < 0.1F,
          "Catmull-Rom goes through its controls, not near them");
    // And it is a curve, not the polyline: between two controls it stands off
    // the straight line joining them. It peaks at the control, not past it, so
    // the test is the bow in between rather than a higher crest.
    float bow = 0.F;
    for (const auto &p : curved)
        if (p.x > 0.1F && p.x < 0.9F)
            bow = std::max(bow, p.y - p.x);
    check(bow > 0.02F,
          "A spline bows off the straight path a polyline would take");
    check(curved.size() > cornered.size(),
          "The curve is longer than the corner it replaces");

    check(stroke_path_samples({}, 0.1F, false).empty(),
          "No controls is no stroke");
    check(stroke_path_samples({{1.F, 2.F, 3.F}}, 0.1F, true).size() == 1,
          "One control is one dab, not a path");
    check(stroke_path_samples({{0.F, 0.F, 0.F}, {1.F, 0.F, 0.F}}, 0.F, false)
              .empty(),
          "A spacing of zero would be an unbounded number of points");

    // Garbage in from a lost raycast must not write a tube to nowhere.
    const Vec3 nowhere{std::numeric_limits<float>::quiet_NaN(), 0.F, 0.F};
    check(tube_follow_advance(origin, nowhere, radius, 0.016F) == origin,
          "A target that is not a number leaves the tube where it is");

    using dcc::command_id_for_key;
    using dcc::command_palette_hit;
    using dcc::command_palette_key;
    using dcc::CommandPalette;
    using dcc::CommandPaletteMode;
    using dcc::CommandPaletteResult;
    using dcc::filter_viewport_commands;
    using dcc::kInputEscape;
    using dcc::kInputF2;
    using dcc::mode_switcher_hit;
    using dcc::ViewportCommandId;

    check(mode_switcher_hit(12.F, 20.F, 960.F) ==
              ViewportCommandId::object_mode,
          "The first visible mode target selects Object");
    check(mode_switcher_hit(94.F, 20.F, 960.F) == ViewportCommandId::uv_edit,
          "The second visible mode target selects UV Edit");
    check(mode_switcher_hit(176.F, 20.F, 960.F) == ViewportCommandId::sculpt,
          "The third visible mode target selects Sculpt");
    check(mode_switcher_hit(258.F, 20.F, 960.F) == ViewportCommandId::paint,
          "The fourth visible mode target selects Paint");
    check(!mode_switcher_hit(10.F, 20.F, 960.F) &&
              mode_switcher_hit(312.F, 20.F, 960.F, 300.F) ==
                  ViewportCommandId::object_mode,
          "Clicks outside the mode switcher remain viewport input");

    using dcc::viewport_command_catalog;
    const auto catalog = viewport_command_catalog(CommandPaletteMode::object);
    const auto surface_catalog =
        viewport_command_catalog(CommandPaletteMode::sculpt_surface);
    std::size_t surface_brushes = 0;
    for (const auto &command : surface_catalog)
        if (command.id == ViewportCommandId::brush) {
            check(command.brush_index == static_cast<int>(surface_brushes),
                  "Surface Tool panel brushes keep their engine IDs");
            check(std::string_view(command.name) ==
                      dcc::kSurfaceBrushNames[surface_brushes],
                  "Surface palette, Tool panel and search share brush names");
            ++surface_brushes;
        }
    check(surface_brushes == dcc::kSurfaceBrushCount,
          "Every surface brush, including Elastic Grab, is in the Tool panel "
          "and command search");
    const auto empty = filter_viewport_commands(catalog, "");
    const auto has_name = [&](const char *name) {
        for (const auto &command : empty)
            if (std::string(command.name) == name)
                return true;
        return false;
    };
    for (const char *name : {"Object", "UV Edit", "Sculpt", "Paint", "Add",
                             "Save", "Save As", "Load Alpha", "Open", "Rename",
                             "Outliner", "Shading", "Help", "Swap Handedness"})
        check(has_name(name), "Empty query must list the U1 commands");
    {
        const auto shade = filter_viewport_commands(catalog, "shade");
        const auto named = [&](const char *name) {
            return std::ranges::any_of(shade, [&](const auto &command) {
                return std::string_view(command.name) == name;
            });
        };
        check(named("Shade Flat") && named("Shade Smooth"),
              "Object mode offers per-object Shade Flat and Shade Smooth");
        const auto paint_catalog =
            viewport_command_catalog(CommandPaletteMode::paint);
        check(std::ranges::none_of(paint_catalog,
                                   [](const auto &command) {
                                       return command.id ==
                                              ViewportCommandId::shade_flat;
                                   }),
              "Paint mode keeps its own command list");
    }
    std::cout
        << "palette empty query includes Object, UV Edit, Sculpt, Paint, "
           "Add, Save, Open, Rename, Outliner, Shading, Help\n";

    const auto sculpt_hits = filter_viewport_commands(catalog, "sculpt");
    check(!sculpt_hits.empty() &&
              sculpt_hits.front().id == ViewportCommandId::sculpt,
          "Query sculpt must resolve to the sculpt-mode command");
    check(sculpt_hits.front().id == command_id_for_key('y', false, false),
          "Sculpt command identity must match the Y key handler");
    std::cout << "palette query sculpt -> " << sculpt_hits.front().name << " "
              << sculpt_hits.front().key << "\n";

    const auto save_hits = filter_viewport_commands(catalog, "save");
    check(!save_hits.empty() &&
              save_hits.front().id == ViewportCommandId::save,
          "Query save must resolve to save");
    check(save_hits.front().id == command_id_for_key('s', true, false),
          "Save command identity must match the Ctrl+S handler");
    const auto gltf_hits = filter_viewport_commands(catalog, "export gltf");
    check(!gltf_hits.empty() &&
              gltf_hits.front().id == ViewportCommandId::export_gltf,
          "the palette offers glTF export");
    check(command_id_for_key('e', true, true) ==
              ViewportCommandId::export_gltf,
          "Ctrl+Shift+E is glTF export");
    check(command_id_for_key('e', true, false) !=
              ViewportCommandId::export_gltf,
          "Ctrl+E alone stays the sculpt's OBJ export");
    const auto save_as_hits = filter_viewport_commands(catalog, "save as");
    check(!save_as_hits.empty() &&
              save_as_hits.front().id == ViewportCommandId::save_as,
          "Query save as must resolve to save as");
    check(save_as_hits.front().id == command_id_for_key('s', true, true),
          "Save As command identity must match the Ctrl+Shift+S handler");
    const auto alpha_hits = filter_viewport_commands(catalog, "alpha");
    check(!alpha_hits.empty() &&
              alpha_hits.front().id == ViewportCommandId::load_alpha,
          "Query alpha must resolve to load alpha");
    check(alpha_hits.front().id == command_id_for_key('a', false, false),
          "Load Alpha command identity must match the A key handler");
    const auto stencil_hits = filter_viewport_commands(catalog, "stencil");
    check(!stencil_hits.empty() &&
              stencil_hits.front().id == ViewportCommandId::load_stencil,
          "Query stencil must resolve to load stencil");
    check(command_id_for_key('n', false, true) ==
              ViewportCommandId::toggle_stencil,
          "Shift+N toggles the stencil");
    std::cout << "palette query alpha -> " << alpha_hits.front().name << " "
              << alpha_hits.front().key << "\n";
    std::cout << "palette query save as -> " << save_as_hits.front().name
              << " " << save_as_hits.front().key << "\n";
    check(dcc::with_project_extension("shot.obj").filename() == "shot.andcc",
          "Save As must write an .andcc even if the chosen name has another "
          "suffix");
    check(dcc::project_status_label("/tmp/hero.andcc") == "hero.andcc",
          "The status bar shows the current project filename");
    std::cout << "palette query save -> " << save_hits.front().name << " "
              << save_hits.front().key << "\n";

    const auto render_hits = filter_viewport_commands(catalog, "render");
    check(!render_hits.empty() &&
              render_hits.front().id == ViewportCommandId::render,
          "Query render must resolve to the path traced render");
    const auto settings_hits =
        filter_viewport_commands(catalog, "render settings");
    check(!settings_hits.empty() &&
              settings_hits.front().id == ViewportCommandId::render_settings,
          "Query render settings must resolve to the render settings menu");
    const auto rename_hits = filter_viewport_commands(catalog, "rename");
    check(!rename_hits.empty() &&
              rename_hits.front().id == ViewportCommandId::rename,
          "Query rename must resolve to rename");
    check(rename_hits.front().id == command_id_for_key(kInputF2, false, false),
          "Rename command identity must match the F2 handler");
    std::cout << "palette query rename -> " << rename_hits.front().name << " "
              << rename_hits.front().key << "\n";

    CommandPalette palette;
    check(command_palette_key(palette, ':', false, false) ==
                  CommandPaletteResult::opened &&
              palette.open,
          "Colon opens the command palette");
    check(command_palette_key(palette, kInputEscape, false, false) ==
                  CommandPaletteResult::closed &&
              !palette.open && !palette.quit_requested,
          "Escape on an open palette closes it and does not quit");
    std::cout << "palette Escape closes, does not quit\n";
    check(command_palette_key(palette, 'p', true, false) ==
              CommandPaletteResult::opened,
          "Ctrl+P opens the command palette");
    for (char c : std::string("sculpt"))
        check(command_palette_key(palette, c, false, false) ==
                  CommandPaletteResult::typed,
              "Typing filters the palette");
    const auto hit = command_palette_hit(palette, CommandPaletteMode::object);
    check(hit && hit->id == ViewportCommandId::sculpt,
          "Invoking a sculpt query must select the sculpt handler");
    check(command_palette_key(palette, '\r', false, false) ==
              CommandPaletteResult::invoked,
          "Enter invokes the selected command");
    std::cout << "palette invoke sculpt uses Y handler identity\n";

    check(kIconVoxelBrushCount == static_cast<int>(dcc::kSculptBrushModeCount),
          "voxel brush icons must cover every voxel mode");
    check(kIconSurfaceBrushCount == static_cast<int>(dcc::kSurfaceBrushCount),
          "surface brush icons must cover every surface mode");
    check(kIconPaintChannelCount == 7,
          "paint channel icons must cover every channel");
    for (int i = 0; i < kIconVoxelBrushCount; ++i)
        check(kIconVoxelBrush[i].w > 0 && kIconVoxelBrush[i].h > 0,
              "each voxel brush icon must have a non-empty atlas rect");
    for (int i = 0; i < kIconSurfaceBrushCount; ++i)
        check(kIconSurfaceBrush[i].w > 0 && kIconSurfaceBrush[i].h > 0,
              "each surface brush icon must have a non-empty atlas rect");
    for (int i = 0; i < kIconPaintChannelCount; ++i)
        check(kIconPaintChannel[i].w > 0 && kIconPaintChannel[i].h > 0,
              "each paint channel icon must have a non-empty atlas rect");
    std::cout << "brush icons: " << kIconVoxelBrushCount << " voxel, "
              << kIconSurfaceBrushCount << " surface, "
              << kIconPaintChannelCount << " paint\n";

    check(dcc::sculpt_palette_choice(20.F, 120.F + 48.F + 2.F, 16.F, 120.F,
                                     false, 11) == 0,
          "A click in the first voxel palette row selects brush 0");
    check(dcc::sculpt_palette_choice(20.F, 120.F + 48.F + 34.F * 3.F + 2.F,
                                     16.F, 120.F, false, 11) == 3,
          "A click in voxel row 3 selects Flatten and still sets "
          "sculpt_brush.mode");
    check(dcc::sculpt_palette_choice(16.F + 280.F + 10.F, 120.F + 48.F + 2.F,
                                     16.F, 120.F, true, 18) == 9,
          "A click in the second surface column selects Mask");
    check(dcc::sculpt_palette_choice(
              16.F + 560.F + 10.F, 120.F + 48.F + 2.F, 16.F, 120.F, true,
              static_cast<int>(dcc::kSurfaceBrushCount)) == 18,
          "A click in the third surface column selects Face Sets");
    check(dcc::sculpt_palette_choice(16.F + 560.F + 10.F,
                                     120.F + 48.F + 34.F * 8.F + 2.F, 16.F,
                                     120.F, true, 26) == -1,
          "A click below the last brush of a short column misses");
    check(dcc::sculpt_palette_choice(0.F, 0.F, 16.F, 120.F, false, 11) == -1,
          "A click outside the palette misses");
    std::cout << "palette click path still maps rows to brush modes\n";

    const std::vector<char> deleted{0, 1, 0};
    check(dcc::paint_target_available(0, 3, deleted),
          "A live paint target must remain available");
    check(!dcc::paint_target_available(1, 3, deleted),
          "A deleted paint target must be suspended");
    check(!dcc::paint_target_available(-1, 3, deleted) &&
              !dcc::paint_target_available(3, 3, deleted),
          "An invalid paint target must never reach rendering");
    std::cout << "paint target deletion suspends texture substitution\n";
}
