// The unsaved-work confirmation. It used to be SDL's message box, which on
// Windows is a raw dialog template with no visual styles -- a window from
// another decade sitting in front of this one. It is drawn here instead, in
// the viewport's own panel idiom, over its own blurred backdrop.
//
// The cost of drawing it is that it cannot be a blocking call that returns
// what the user picked: the frame has to keep running behind it. So the exit
// is deferred instead. Every way out -- quitting, Escape, opening another
// file -- calls request_exit, which asks about unsaved paint and then about
// an unsaved sculpt, and leaves only once both have been answered.
#include "viewport_app.hpp"

#include <utility>

namespace formwright_viewport {

namespace {
constexpr float kTitleH = 38.F; // title top to the first body line
constexpr float kBodyLine = 22.F;
constexpr float kBodyToRow = 30.F; // last body line to the buttons
constexpr float kRowToHint = 26.F; // buttons to the hint line
constexpr float kHintH = 18.F;
constexpr float kMinW = 380.F;
// Export for Engine and Game-Ready Copy's size rows.
constexpr float kBodyToSizes = 18.F;
constexpr float kSizePitch = 30.F;
constexpr float kChipH = 22.F;
constexpr float kChipGap = 6.F;
constexpr const char *kTriangleLabels[]{"5k", "20k", "50k", "100k"};
constexpr const char *kTextureLabels[]{"1K",    "2K",    "4K",
                                       "256/m", "512/m", "1024/m"};
// Wide enough that every reason below sits on one line: a two-line wrap that
// leaves "it." alone on the second reads as a mistake.
constexpr float kMaxW = 640.F;

} // namespace

// The button labels, in the order they are drawn and numbered. 2 is the
// default: the choice that loses nothing.
const char *Viewport::confirm_button_label(int button) const {
    // Fewer-Islands Unwrap's question: how to start its charts. Smooth is
    // the default, the quickest and the best on most sculpts measured.
    if (confirm_unwrap)
        return button == 0   ? "Smooth shape"
               : button == 1 ? "Bumpy shape"
                             : "Try both";
    if (button == 0)
        return "Cancel";
    if (button == 1)
        return "Discard";
    return "Save first";
}

// One layout, used to draw and to hit-test, so what is on screen and what a
// click lands on cannot drift apart.
Viewport::ConfirmLayout Viewport::confirm_layout() {
    const auto &d = theme.dialog;
    ConfirmLayout out{};
    int frame_w{}, frame_h{};
    drawable_size(frame_w, frame_h);
    // The button row sets the floor on the width and the reason sets the rest,
    // up to the cap where a line stops being comfortable to read.
    float row = 0.F;
    for (int i = 0; i < 3; ++i) {
        out.button_w[i] =
            std::max(96.F, text_width(confirm_button_label(i), 1.F) + 32.F);
        row += out.button_w[i] + (i < 2 ? d.button_gap : 0.F);
    }
    // The size rows, when the question is an export's.
    const bool sizes = confirm_unwrap && confirm_for_export;
    float size_row = 0.F;
    if (sizes) {
        out.size_label_w = std::max(text_width("Triangles", 1.F),
                                    text_width("Textures", 1.F)) +
                           14.F;
        for (int r = 0; r < 2; ++r) {
            float width = out.size_label_w;
            const auto count = r == 0 ? std::size(kTriangleLabels)
                                      : std::size(kTextureLabels);
            for (std::size_t i = 0; i < count; ++i) {
                const float w =
                    std::max(44.F, text_width(r == 0 ? kTriangleLabels[i]
                                                     : kTextureLabels[i],
                                              1.F) +
                                       20.F);
                out.chip_w[r].push_back(w);
                width += w + kChipGap;
            }
            size_row = std::max(size_row, width);
        }
        out.chip_h = kChipH;
    }
    out.w = std::min(
        kMaxW,
        std::max({kMinW, row + d.padding * 2.F, size_row + d.padding * 2.F,
                  text_width(confirm_reason, d.body_size) + d.padding * 2.F}));
    // Never wider than the window it is centred in.
    out.w =
        std::min(out.w, std::max(kMinW, static_cast<float>(frame_w) - 40.F));
    const auto lines =
        wrap_text(confirm_reason, out.w - d.padding * 2.F, d.body_size);
    out.lines = static_cast<int>(lines.size());
    out.note = confirm_note.empty() ? 0.F : kBodyLine;
    const float sizes_h = sizes ? kBodyToSizes + 2.F * kSizePitch : 0.F;
    out.h = d.padding + kTitleH + static_cast<float>(out.lines) * kBodyLine +
            out.note + sizes_h + kBodyToRow + d.button_height + kRowToHint +
            kHintH + d.padding;
    out.x = std::round((static_cast<float>(frame_w) - out.w) * 0.5F);
    out.y = std::round((static_cast<float>(frame_h) - out.h) * 0.5F);
    out.body_y = out.y + d.padding + kTitleH;
    const float after_body =
        out.body_y + static_cast<float>(out.lines) * kBodyLine + out.note;
    if (sizes)
        for (int r = 0; r < 2; ++r) {
            out.size_y[r] =
                after_body + kBodyToSizes + static_cast<float>(r) * kSizePitch;
            float at = out.x + d.padding + out.size_label_w;
            for (const float w : out.chip_w[r]) {
                out.chip_x[r].push_back(at);
                at += w + kChipGap;
            }
        }
    out.button_y = after_body + sizes_h + kBodyToRow;
    out.hint_y = out.button_y + d.button_height + kRowToHint;
    float at_x = out.x + d.padding;
    for (int i = 0; i < 3; ++i) {
        out.button_x[i] = at_x;
        at_x += out.button_w[i] + d.button_gap;
    }
    return out;
}

std::pair<int, int> Viewport::confirm_chip_at(float px, float py) {
    const auto box = confirm_layout();
    for (int r = 0; r < 2; ++r) {
        if (box.chip_x[r].empty() || py < box.size_y[r] ||
            py > box.size_y[r] + box.chip_h)
            continue;
        for (std::size_t i = 0; i < box.chip_x[r].size(); ++i)
            if (px >= box.chip_x[r][i] &&
                px <= box.chip_x[r][i] + box.chip_w[r][i])
                return {r, static_cast<int>(i)};
    }
    return {-1, -1};
}

// Which button a point is over, or -1.
int Viewport::confirm_button_at(float px, float py) {
    const auto &d = theme.dialog;
    const auto box = confirm_layout();
    if (py < box.button_y || py > box.button_y + d.button_height)
        return -1;
    for (int i = 0; i < 3; ++i)
        if (px >= box.button_x[i] && px <= box.button_x[i] + box.button_w[i])
            return i;
    return -1;
}

// Every exit from the viewport comes through here. An empty path quits; a path
// is the file the next run opens, which is how opening a scene has always
// worked -- the process leaves and comes back with it.
void Viewport::request_exit(std::filesystem::path open_path) {
    // Close any stroke still open first. It is about to be asked about, so it
    // has to have landed: a tube in particular still owes its clay the
    // distance its ghost is showing, and the flush is what writes it.
    end_sculpt_stroke();
    confirm_path = std::move(open_path);
    confirm_stage = 0;
    confirm_advance();
}

// Ask whatever still needs asking, in the order the work was made, and leave
// when nothing does. Each stage is marked asked before the question goes up,
// so a Discard cannot put the same question back.
void Viewport::confirm_advance() {
    // An exit asked while the unwrap question was up replaces it.
    confirm_unwrap = false;
    confirm_for_export = false;
    if (confirm_stage < 1) {
        confirm_stage = 1;
        // Painted texels never reach the transactional journal, so nothing
        // else in the process would notice them going away; `paint_unsaved` is
        // the session's own record of whether the layers still match the file
        // they were saved to.
        if (paint.active() && paint_unsaved) {
            confirm_open = true;
            confirm_is_sculpt = false;
            confirm_reason =
                confirm_path.empty()
                    ? "Closing Formwright ends this paint session."
                    : "Opening another file ends this paint session.";
            confirm_focus = 2;
            confirm_hover = -1;
            confirm_note.clear();
            return;
        }
    }
    if (confirm_stage < 2) {
        confirm_stage = 2;
        if (sculpt && sculpt_unsaved) {
            confirm_open = true;
            confirm_is_sculpt = true;
            confirm_reason = confirm_path.empty()
                                 ? "Closing Formwright discards the sculpt "
                                   "unless the project is saved."
                                 : "Opening another file discards the "
                                   "sculpt unless the project is saved.";
            confirm_focus = 2;
            confirm_hover = -1;
            confirm_note.clear();
            return;
        }
    }
    confirm_open = false;
    if (!confirm_path.empty())
        pending_open_path = confirm_path;
    running = false;
}

// 0 cancel, 1 discard, 2 save or export first.
void Viewport::confirm_choose(int button) {
    if (!confirm_open)
        return;
    if (confirm_unwrap) {
        confirm_open = false;
        confirm_unwrap = false;
        const auto seeds = button == 0   ? UnwrapSeeds::smooth
                           : button == 1 ? UnwrapSeeds::bumpy
                                         : UnwrapSeeds::both;
        if (std::exchange(confirm_for_export, false))
            start_engine_export(seeds);
        else
            unwrap_selected(dcc::UvUnwrapMethod::automatic_xatlas, seeds);
        return;
    }
    if (button == 0) {
        // Cancel abandons the exit itself, not just this question: someone who
        // will not discard the sculpt did not mean to close the paint session
        // they just agreed to either.
        confirm_open = false;
        confirm_path.clear();
        confirm_note.clear();
        confirm_stage = 0;
        return;
    }
    if (button == 2) {
        // A save that failed leaves the work unsaved, and going on would throw
        // it away -- so the question stays up, and says so on the panel
        // itself. The toast export_sculpt raises is behind the scrim; this is
        // not.
        // The sculpt is saved the way Ctrl+S saves it: into the scene, then
        // the whole project, voxels and their paint with it. (It used to
        // export a bare OBJ, which kept neither the paint nor the project.)
        if (confirm_is_sculpt)
            static_cast<void>(commit_sculpt_to_scene());
        if (!save_painted() || paint_unsaved ||
            (confirm_is_sculpt && sculpt_unsaved)) {
            confirm_note = confirm_is_sculpt
                               ? "Not saved -- the sculpt is still unsaved."
                               : "Not saved -- the painting is still unsaved.";
            return;
        }
    }
    confirm_open = false;
    confirm_advance();
}

// While it is up the confirmation owns the window. Everything it does not use
// is swallowed rather than passed on: behind it is a viewport whose brushes
// would otherwise go on changing the very work it is asking about. Window
// events are the exception -- a resize still has to reach the renderer.
bool Viewport::confirm_event(const SDL_Event &event) {
    if (!confirm_open)
        return false;
#if FORMWRIGHT_SDL3
    if (event.type >= SDL_EVENT_WINDOW_FIRST &&
        event.type <= SDL_EVENT_WINDOW_LAST)
        return false;
#else
    if (event.type == SDL_WINDOWEVENT)
        return false;
#endif
    if (event.type == SDL_MOUSEMOTION) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::motion_x(event),
                    formwright_sdl::motion_y(event), mx, my);
        confirm_hover =
            confirm_button_at(static_cast<float>(mx), static_cast<float>(my));
        if (confirm_hover >= 0)
            confirm_focus = confirm_hover;
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONDOWN &&
        event.button.button == SDL_BUTTON_LEFT) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::button_x(event),
                    formwright_sdl::button_y(event), mx, my);
        if (const auto [row, index] = confirm_chip_at(static_cast<float>(mx),
                                                      static_cast<float>(my));
            row >= 0) {
            (row == 0 ? engine_triangles_choice : engine_texture_choice) =
                static_cast<std::size_t>(index);
            return true;
        }
        if (const int hit = confirm_button_at(static_cast<float>(mx),
                                              static_cast<float>(my));
            hit >= 0)
            confirm_choose(hit);
        return true;
    }
    if (event.type == SDL_KEYDOWN) {
        switch (formwright_sdl::key_sym(event)) {
        case SDLK_ESCAPE:
            if (confirm_unwrap) {
                // Nothing to keep or lose: Escape just withdraws the
                // question, where for unsaved work it is Cancel.
                confirm_open = false;
                confirm_unwrap = false;
                say(!std::exchange(confirm_for_export, false)
                        ? "Unwrap cancelled"
                    : engine_into_scene ? "Game-ready copy cancelled"
                                        : "Export cancelled");
            } else {
                confirm_choose(0);
            }
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            confirm_choose(confirm_focus);
            break;
        case SDLK_LEFT:
            confirm_focus = confirm_focus > 0 ? confirm_focus - 1 : 0;
            break;
        case SDLK_RIGHT:
            confirm_focus = confirm_focus < 2 ? confirm_focus + 1 : 2;
            break;
        case SDLK_TAB:
            confirm_focus = (confirm_focus + 1) % 3;
            break;
        case SDLK_t:
            // The size rows, from the keyboard: T the triangles, X the
            // textures, each to its next choice and round.
            if (confirm_unwrap && confirm_for_export)
                engine_triangles_choice = (engine_triangles_choice + 1) %
                                          kEngineTriangleChoices.size();
            break;
        case SDLK_x:
            if (confirm_unwrap && confirm_for_export)
                engine_texture_choice =
                    (engine_texture_choice + 1) % kEngineTextureRow;
            break;
        default:
            break;
        }
        return true;
    }
    return true;
}

// Drawn last in the UI batch, so it sits over every panel. The scrim is what
// makes it modal to the eye: the viewport is still there, still lit, but
// plainly not the thing being asked about.
void Viewport::draw_confirm(std::vector<UiVertex> &ui) {
    // Lookdev shows it, unanswerable, while its element is being tuned.
    const bool sample =
        lookdev_open &&
        lookdev_element == static_cast<int>(LookdevElement::dialog);
    if (!confirm_open && !sample)
        return;
    const auto &d = theme.dialog;
    const auto box = confirm_layout();
    int frame_w{}, frame_h{};
    drawable_size(frame_w, frame_h);
    ui_rect(ui, 0.F, 0.F, static_cast<float>(frame_w),
            static_cast<float>(frame_h), 0.F, 0.F, 0.F, d.backdrop);
    // The outliner's darkened glass, as every floating panel has.
    ui_glass_quad(ui, box.x, box.y, box.w, box.h, d.radius, kSurface.r,
                  kSurface.g, kSurface.b, d.opacity);
    ui_text(ui, box.x + d.padding, box.y + d.padding,
            confirm_unwrap
                ? (!confirm_for_export ? "Fewer-Islands Unwrap"
                   : engine_into_scene ? (engine_refresh_target >= 0
                                              ? "Refresh Game-Ready Copy"
                                              : "Game-Ready Copy")
                                       : "Export for Engine")
            : confirm_is_sculpt ? "Unsaved sculpt"
                                : "Unsaved painting",
            kFg.r, kFg.g, kFg.b, 1.F, d.title_size);
    const auto lines =
        wrap_text(confirm_reason, box.w - d.padding * 2.F, d.body_size);
    for (std::size_t i = 0; i < lines.size(); ++i)
        ui_text(ui, box.x + d.padding,
                box.body_y + static_cast<float>(i) * kBodyLine, lines[i],
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F,
                d.body_size);
    if (!confirm_note.empty())
        ui_text(ui, box.x + d.padding,
                box.body_y + static_cast<float>(box.lines) * kBodyLine,
                confirm_note, kDanger.r, kDanger.g, kDanger.b, 1.F,
                d.body_size);
    // The size rows: a label, then its chips, the chosen one filled with
    // the accent.
    for (int r = 0; r < 2; ++r) {
        if (box.chip_x[r].empty())
            continue;
        ui_text(ui, box.x + d.padding,
                text_top_centred(box.size_y[r] + box.chip_h * 0.5F),
                r == 0 ? "Triangles" : "Textures", kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b);
        const auto chosen =
            r == 0 ? engine_triangles_choice : engine_texture_choice;
        for (std::size_t i = 0; i < box.chip_x[r].size(); ++i) {
            const bool on = i == chosen;
            ui_round_rect(
                ui, box.chip_x[r][i], box.size_y[r], box.chip_w[r][i],
                box.chip_h, box.chip_h * 0.5F, on ? kAccent.r : kHighlight.r,
                on ? kAccent.g : kHighlight.g, on ? kAccent.b : kHighlight.b,
                on ? 0.85F : 0.35F, 2.F);
            const char *label =
                r == 0 ? kTriangleLabels[i] : kTextureLabels[i];
            const Rgb tint = on ? kFg : kFgSecondary;
            ui_text(ui,
                    box.chip_x[r][i] +
                        (box.chip_w[r][i] - text_width(label, 1.F)) * 0.5F,
                    text_top_centred(box.size_y[r] + box.chip_h * 0.5F), label,
                    tint.r, tint.g, tint.b);
        }
    }
    for (int i = 0; i < 3; ++i) {
        const bool focused = confirm_focus == i;
        // The accent marks the default the way it marks a selection everywhere
        // else, rather than a second colour meaning something new here. It is
        // laid down first and the fill covers all but its edge, which is the
        // ring.
        if (focused)
            ui_round_rect(ui, box.button_x[i] - 1.5F, box.button_y - 1.5F,
                          box.button_w[i] + 3.F, d.button_height + 3.F,
                          d.button_radius + 1.5F, kAccent.r, kAccent.g,
                          kAccent.b, 0.8F);
        ui_round_rect(ui, box.button_x[i], box.button_y, box.button_w[i],
                      d.button_height, d.button_radius, kHighlight.r,
                      kHighlight.g, kHighlight.b,
                      (focused ? 1.F : 0.75F) * 0.5F, 2.F);
        const char *label = confirm_button_label(i);
        // Discarding is the one choice that cannot be taken back. The delete
        // console already marks its destructive choice as the only red text on
        // the panel; this is the same rule, not a new one.
        const Rgb tint = i == 1 && !confirm_unwrap ? kDanger
                         : focused                 ? kFg
                                                   : kFgSecondary;
        ui_text(ui,
                box.button_x[i] +
                    (box.button_w[i] - text_width(label, 1.F)) * 0.5F,
                text_top_centred(box.button_y + d.button_height * 0.5F) +
                    d.label_nudge,
                label, tint.r, tint.g, tint.b);
    }
    const std::string hint =
        confirm_unwrap
            ? std::string("Esc cancels     Enter ") +
                  (!confirm_for_export ? "unwraps"
                   : engine_into_scene
                       ? (engine_refresh_target >= 0 ? "refreshes the copy"
                                                     : "makes the copy")
                       : "exports") +
                  (confirm_for_export ? "     T triangles     X textures"
                                      : "     Tab moves")
            : std::string("Esc cancels     Enter ") + "saves first" +
                  "     Tab moves";
    ui_text(ui, box.x + d.padding, box.hint_y, hint, kMuted.r, kMuted.g,
            kMuted.b, 1.F, d.hint_size);
}

} // namespace formwright_viewport
