// Onboarding: the Simple interface and the quick-start tutorial.
//
// Simple hides what a newcomer does not need on day one -- the outliner, the
// Object and Render menus, the World editor, UV Edit, Shading and Retopo in
// the mode menu, and the Object, World and Render tabs of Properties -- and
// changes nothing else: every key still works, and View > Full Interface puts
// it all back. The public edition starts in Simple; this one starts Full.
// The choice is kept in simple_ui.txt beside the other settings. Agents and
// headless sessions always start Full, so their scripts see one layout;
// FORMWRIGHT_SIMPLE_UI=1 overrides that, for screenshots.
//
// The tutorial is a coach card at the bottom of the window. Each step says
// what to do and moves on by itself when the app sees it done, so it teaches
// by doing rather than by reading. It never takes the keyboard: the card's
// two buttons are the only things it answers.
#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>

namespace formwright_viewport {

namespace {
constexpr bool kSimpleUiDefault = true;

std::filesystem::path simple_ui_file() {
    return user_settings_path("simple_ui.txt");
}

struct TutorialStep {
    const char *title;
    const char *body;
};
constexpr TutorialStep kTutorialSteps[]{
    {"Look around",
     "Drag with the middle mouse button (or the left button on empty "
     "space) to orbit. Shift+middle-drag pans, the wheel zooms."},
    {"Start sculpting",
     "Press Y, or pick Sculpt in the mode menu at the top left. The cube "
     "becomes voxel clay."},
    {"Shape the clay",
     "Drag over the clay to build it up: make three strokes. Keys 1-8 "
     "pick brushes, V subtracts, right-drag sizes the brush."},
    {"Paint a material",
     "Press T until the tool reads Paint, choose a material in the Tool "
     "panel on the right, and paint a stroke. The material lives in the "
     "clay itself."},
    {"Finish the sculpt",
     "Press Tab (or Y) to put the sculpt back onto the object."},
    {"Make it game-ready",
     "Choose File > Game-Ready Copy. It builds a light copy beside your "
     "sculpt with the paint baked into textures."},
    {"Texture paint the copy",
     "The copy is selected and has UVs. Press P to paint its textures, "
     "then paint a stroke on it."},
    {"Paint in full PBR",
     "A stroke can write colour, roughness, metallic, height and more at "
     "once. Click 'Paints' at the top (or press Shift+1-7) to arm another "
     "channel, then paint a stroke."},
};
constexpr int kTutorialStepCount = static_cast<int>(std::size(kTutorialSteps));
constexpr float kTutorialW = 520.F;
constexpr float kTutorialButtonH = 30.F;
} // namespace

// The onboarding cards' panel: solid near-black with a fine rim. Glass read
// as blotchy behind text this size, and these cards are read, not glanced at.
void ui_card(std::vector<UiVertex> &ui, float x, float y, float w, float h,
             float radius) {
    ui_round_rect(ui, x - 1.F, y - 1.F, w + 2.F, h + 2.F, radius + 1.F, 0.19F,
                  0.19F, 0.21F, 1.F);
    ui_round_rect(ui, x, y, w, h, radius, 0.055F, 0.055F, 0.063F, 0.98F);
}

void Viewport::load_simple_ui() {
    if (headless || !agent_dir.empty()) {
        simple_ui = SDL_getenv("FORMWRIGHT_SIMPLE_UI") != nullptr;
    } else {
        simple_ui = kSimpleUiDefault;
        const auto path = simple_ui_file();
        std::ifstream in(path);
        std::string value;
        if (!path.empty() && in >> value)
            simple_ui = value == "1";
    }
    if (simple_ui)
        outliner_open = false;
}

void Viewport::set_simple_ui(bool on) {
    simple_ui = on;
    outliner_open = !on;
    if (on && (workspace_tab == 0 || workspace_tab == 3 || workspace_tab == 4))
        workspace_tab = 1;
    if (!headless && agent_dir.empty()) {
        const auto path = simple_ui_file();
        if (!path.empty()) {
            std::error_code ignored;
            std::filesystem::create_directories(path.parent_path(), ignored);
            std::ofstream(path, std::ios::trunc) << (on ? "1\n" : "0\n");
        }
    }
    say(on ? "Simple interface. View > Full Interface shows everything"
           : "Full interface. View > Simple Interface hides the extras");
}

void Viewport::start_tutorial() {
    welcome_open = false;
    tutorial_enter(0);
    say("Quick start: follow the card at the bottom");
}

void Viewport::tutorial_enter(int step) {
    tutorial_step = step;
    tutorial_yaw0 = yaw;
    tutorial_pitch0 = pitch;
    tutorial_strokes = 0;
    tutorial_was_stroking = sculpt_stroke || stroke_active;
    tutorial_armed0 = channel_armed;
    tutorial_paint0 = sculpt ? sculpt->material_revision() : 0;
    tutorial_objects0 = object_count();
    paint_armed_seen = false;
    // A step already done moves on at once, so someone who sculpts ahead of
    // the card is not asked to do it again.
    if (step == 1 && sculpt_on && !surface_mode)
        tutorial_step = 2;
}

// Once a frame: has the step been done?
void Viewport::tutorial_tick() {
    if (tutorial_step < 0 || tutorial_step >= kTutorialStepCount)
        return;
    // Sculpt strokes and texture paint strokes, counted as they end.
    const bool stroking = sculpt_stroke || stroke_active;
    if (tutorial_was_stroking && !stroking)
        ++tutorial_strokes;
    tutorial_was_stroking = stroking;
    bool done = false;
    switch (tutorial_step) {
    case 0:
        done = std::abs(yaw - tutorial_yaw0) > 0.35F ||
               std::abs(pitch - tutorial_pitch0) > 0.25F;
        break;
    case 1:
        done = sculpt_on && !surface_mode;
        break;
    case 2:
        done = sculpt_on && tutorial_strokes >= 3;
        break;
    case 3:
        done = sculpt_on && sculpt && !sculpt_stroke &&
               sculpt->material_revision() != tutorial_paint0;
        break;
    case 4:
        done = !sculpt_on;
        break;
    case 5:
        done = object_count() > tutorial_objects0;
        break;
    case 6:
        done = paint.painting() && tutorial_strokes >= 1;
        break;
    case 7:
        // A channel armed since the step began, and a stroke after it.
        if (channel_armed != tutorial_armed0 && !paint_armed_seen) {
            paint_armed_seen = true;
            tutorial_strokes = 0;
        }
        done = paint.painting() && paint_armed_seen && tutorial_strokes >= 1;
        break;
    default:
        break;
    }
    if (done)
        tutorial_enter(tutorial_step + 1);
}

Viewport::TutorialLayout Viewport::tutorial_layout() {
    const auto &d = theme.dialog;
    TutorialLayout out{};
    int frame_w{}, frame_h{};
    drawable_size(frame_w, frame_h);
    out.w = std::min(kTutorialW, static_cast<float>(frame_w) - 40.F);
    const bool finished = tutorial_step >= kTutorialStepCount;
    const char *body =
        finished ? "File > Export glTF writes a .glb for Unity, Unreal, "
                   "Godot or Blender. Ctrl+S saves the project. Ctrl+P "
                   "finds any command."
                 : kTutorialSteps[tutorial_step].body;
    out.lines = wrap_text(body, out.w - d.padding * 2.F, d.body_size);
    out.h = d.padding + 50.F + static_cast<float>(out.lines.size()) * 22.F +
            14.F + kTutorialButtonH + d.padding * 0.75F;
    out.x = std::round((static_cast<float>(frame_w) - out.w) * 0.5F);
    out.y = std::round(static_cast<float>(frame_h) - kStatusH - out.h - 16.F);
    out.button_y = out.y + out.h - d.padding * 0.75F - kTutorialButtonH;
    out.end_w = text_width(finished ? "Close" : "End tutorial", 1.F) + 28.F;
    out.end_x = out.x + out.w - d.padding - out.end_w;
    out.skip_w = finished ? 0.F : text_width("Skip step", 1.F) + 28.F;
    out.skip_x = out.end_x - 10.F - out.skip_w;
    return out;
}

bool Viewport::tutorial_event(const SDL_Event &event) {
    if (tutorial_step < 0)
        return false;
    int mx{}, my{};
    if (event.type == SDL_MOUSEMOTION) {
        scale_mouse(formwright_sdl::motion_x(event),
                    formwright_sdl::motion_y(event), mx, my);
    } else if (event.type == SDL_MOUSEBUTTONDOWN &&
               event.button.button == SDL_BUTTON_LEFT) {
        scale_mouse(formwright_sdl::button_x(event),
                    formwright_sdl::button_y(event), mx, my);
    } else {
        return false;
    }
    const auto box = tutorial_layout();
    const float px = static_cast<float>(mx), py = static_cast<float>(my);
    const bool on_row =
        py >= box.button_y && py <= box.button_y + kTutorialButtonH;
    const int hit =
        !on_row                                          ? -1
        : px >= box.end_x && px <= box.end_x + box.end_w ? 1
        : box.skip_w > 0.F && px >= box.skip_x && px <= box.skip_x + box.skip_w
            ? 0
            : -1;
    if (event.type == SDL_MOUSEMOTION) {
        tutorial_hover = hit;
        return false;
    }
    const bool inside = px >= box.x && px <= box.x + box.w && py >= box.y &&
                        py <= box.y + box.h;
    if (hit == 1) {
        tutorial_step = -1;
        say("Tutorial closed. Help > Quick Start Tutorial starts it again");
    } else if (hit == 0) {
        tutorial_enter(tutorial_step + 1);
    }
    // A click on the card is the card's, even between its buttons; anywhere
    // else it is the scene's.
    return inside;
}

void Viewport::draw_tutorial(std::vector<UiVertex> &ui) {
    if (tutorial_step < 0)
        return;
    tutorial_tick();
    if (tutorial_step < 0)
        return;
    const auto &d = theme.dialog;
    const auto box = tutorial_layout();
    const bool finished = tutorial_step >= kTutorialStepCount;
    ui_card(ui, box.x, box.y, box.w, box.h, d.radius);
    const float left = box.x + d.padding;
    const std::string kicker =
        finished ? std::string("Quick start: done")
                 : "Quick start: step " + std::to_string(tutorial_step + 1) +
                       " of " + std::to_string(kTutorialStepCount);
    ui_text(ui, left, box.y + d.padding - 6.F, kicker, kAccent.r, kAccent.g,
            kAccent.b, 1.F, d.hint_size);
    ui_text(ui, left, box.y + d.padding + 14.F,
            finished ? "You made a game-ready asset"
                     : kTutorialSteps[tutorial_step].title,
            kFg.r, kFg.g, kFg.b, 1.F, d.title_size);
    // Progress: a short bar per step, the done ones lit.
    for (int i = 0; i < kTutorialStepCount; ++i) {
        const float bx = box.x + box.w - d.padding -
                         static_cast<float>(kTutorialStepCount - i) * 22.F;
        const bool lit = i < tutorial_step;
        const bool now = i == tutorial_step;
        ui_round_rect(ui, bx, box.y + d.padding, 16.F, 4.F, 2.F,
                      lit || now ? kAccent.r : kMuted.r,
                      lit || now ? kAccent.g : kMuted.g,
                      lit || now ? kAccent.b : kMuted.b,
                      now   ? 0.6F
                      : lit ? 1.F
                            : 0.45F);
    }
    const float body_y = box.y + d.padding + 50.F;
    for (std::size_t i = 0; i < box.lines.size(); ++i)
        ui_text(ui, left, body_y + static_cast<float>(i) * 22.F, box.lines[i],
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F,
                d.body_size);
    const auto draw_button = [&](float x, float w, const char *label,
                                 bool hover) {
        ui_round_rect(ui, x, box.button_y, w, kTutorialButtonH,
                      d.button_radius, kHighlight.r, kHighlight.g,
                      kHighlight.b, hover ? 0.9F : 0.45F, 2.F);
        const Rgb tint = hover ? kFg : kFgSecondary;
        ui_text(ui, x + (w - text_width(label, 1.F)) * 0.5F,
                text_top_centred(box.button_y + kTutorialButtonH * 0.5F) +
                    d.label_nudge,
                label, tint.r, tint.g, tint.b);
    };
    if (!finished)
        draw_button(box.skip_x, box.skip_w, "Skip step", tutorial_hover == 0);
    draw_button(box.end_x, box.end_w, finished ? "Close" : "End tutorial",
                tutorial_hover == 1);
}

} // namespace formwright_viewport
