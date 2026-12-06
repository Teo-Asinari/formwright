// The welcome card: what a session started with no file shows once the
// splash has gone. A newcomer used to get a cube and no hint of what to do
// with it; the card offers the three ways in -- sculpt the cube as clay,
// open a model or project, or pick up a recent one -- and goes away at the
// first key it does not use, so it never stands between someone who knows
// the app and their work.
//
// Recent files are the projects saved and the files opened, newest first,
// in recent_files.txt beside the other settings. "Don't show at startup"
// writes welcome_off.txt there.
#include "viewport_app.hpp"

#include <algorithm>
#include <fstream>

namespace formwright_viewport {

namespace {
constexpr float kWelcomeTitleH = 40.F;
constexpr float kWelcomeBodyH = 44.F;
constexpr float kWelcomeRowH = 62.F;
constexpr float kWelcomeRowGap = 4.F;
constexpr float kWelcomeSectionH = 30.F;
constexpr float kWelcomeHintGap = 18.F;
constexpr float kWelcomeHintH = 18.F;
constexpr float kWelcomeCardW = 580.F;
constexpr std::size_t kWelcomeRecentShown = 5;
constexpr std::size_t kWelcomeRecentKept = 10;

std::filesystem::path recent_file() {
    return user_settings_path("recent_files.txt");
}
std::filesystem::path welcome_off_file() {
    return user_settings_path("welcome_off.txt");
}
} // namespace

void Viewport::load_recent_files() {
    recent_files.clear();
    const auto path = recent_file();
    if (path.empty())
        return;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line) &&
           recent_files.size() < kWelcomeRecentKept) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        const std::filesystem::path file(
            std::u8string(line.begin(), line.end()));
        std::error_code ignored;
        if (std::filesystem::is_regular_file(file, ignored))
            recent_files.push_back(file);
    }
}

void Viewport::remember_recent(const std::filesystem::path &file) {
    if (file.empty() || headless || !agent_dir.empty())
        return;
    std::error_code ignored;
    auto absolute = std::filesystem::absolute(file, ignored);
    if (absolute.empty())
        return;
    // A recovery copy or the untitled working copy is not a place anyone
    // chose; neither belongs in the list.
    const auto name = absolute.filename().string();
    if (name.find(".recovery.") != std::string::npos)
        return;
    std::erase(recent_files, absolute);
    recent_files.insert(recent_files.begin(), absolute);
    if (recent_files.size() > kWelcomeRecentKept)
        recent_files.resize(kWelcomeRecentKept);
    const auto path = recent_file();
    if (path.empty())
        return;
    std::filesystem::create_directories(path.parent_path(), ignored);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (const auto &entry : recent_files) {
        const auto text = entry.u8string();
        out.write(reinterpret_cast<const char *>(text.data()),
                  static_cast<std::streamsize>(text.size()));
        out << '\n';
    }
}

void Viewport::open_welcome() {
    const auto off = welcome_off_file();
    std::error_code ignored;
    if (!off.empty() && std::filesystem::exists(off, ignored))
        return;
    welcome_open = true;
    welcome_focus = 0;
    welcome_hover = -1;
}

std::vector<Viewport::WelcomeRow> Viewport::welcome_rows() const {
    std::vector<WelcomeRow> rows;
    rows.push_back({"Take the quick tour",
                    "Eight short steps: sculpt, paint, make it game-ready",
                    WelcomeAction::tour,
                    {}});
    rows.push_back({"Sculpt in clay",
                    "Turn the cube into voxel clay and start shaping it",
                    WelcomeAction::sculpt,
                    {}});
    rows.push_back({"Open a model or project...",
                    "glTF, OBJ, Blender .blend or a saved project (Ctrl+O)",
                    WelcomeAction::open,
                    {}});
    for (std::size_t i = 0; i < recent_files.size() && i < kWelcomeRecentShown;
         ++i)
        rows.push_back({recent_files[i].filename().string(),
                        recent_files[i].parent_path().string(),
                        WelcomeAction::recent, recent_files[i]});
    rows.push_back(
        {"Start with the empty scene", "", WelcomeAction::close, {}});
    rows.push_back(
        {"Don't show this at startup", "", WelcomeAction::never, {}});
    return rows;
}

Viewport::WelcomeLayout Viewport::welcome_layout() {
    const auto &d = theme.dialog;
    WelcomeLayout out{};
    int frame_w{}, frame_h{};
    drawable_size(frame_w, frame_h);
    const auto rows = welcome_rows();
    out.w = std::min(kWelcomeCardW,
                     std::max(320.F, static_cast<float>(frame_w) - 40.F));
    float y = d.padding + kWelcomeTitleH + kWelcomeBodyH;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const bool first_recent =
            rows[i].action == WelcomeAction::recent &&
            (i == 0 || rows[i - 1].action != WelcomeAction::recent);
        if (first_recent || rows[i].action == WelcomeAction::close)
            y += kWelcomeSectionH;
        const float h = rows[i].detail.empty() ? 40.F : kWelcomeRowH;
        out.row_y.push_back(y);
        out.row_h.push_back(h);
        y += h + kWelcomeRowGap;
    }
    out.hint_y = y + kWelcomeHintGap;
    out.h = out.hint_y + kWelcomeHintH + d.padding;
    out.x = std::round((static_cast<float>(frame_w) - out.w) * 0.5F);
    out.y = std::round((static_cast<float>(frame_h) - out.h) * 0.5F);
    out.y = std::max(out.y, 20.F);
    for (auto &row : out.row_y)
        row += out.y;
    out.hint_y += out.y;
    return out;
}

int Viewport::welcome_row_at(float px, float py) {
    const auto box = welcome_layout();
    if (px < box.x + 12.F || px > box.x + box.w - 12.F)
        return -1;
    for (std::size_t i = 0; i < box.row_y.size(); ++i)
        if (py >= box.row_y[i] && py <= box.row_y[i] + box.row_h[i])
            return static_cast<int>(i);
    return -1;
}

void Viewport::welcome_choose(int index) {
    const auto rows = welcome_rows();
    if (index < 0 || index >= static_cast<int>(rows.size()))
        return;
    const auto row = rows[static_cast<std::size_t>(index)];
    welcome_open = false;
    switch (row.action) {
    case WelcomeAction::tour:
        start_tutorial();
        break;
    case WelcomeAction::sculpt:
        if (!sculpt_on)
            sculpt_key(SDLK_y, false, false);
        break;
    case WelcomeAction::open:
        if (auto chosen = ask_for_scene_file(); !chosen.empty())
            request_exit(std::move(chosen));
        else
            welcome_open = true; // cancelled: the card is still the way in
        break;
    case WelcomeAction::recent:
        request_exit(row.path);
        break;
    case WelcomeAction::close:
        break;
    case WelcomeAction::never: {
        const auto off = welcome_off_file();
        if (!off.empty()) {
            std::error_code ignored;
            std::filesystem::create_directories(off.parent_path(), ignored);
            std::ofstream(off, std::ios::trunc) << "off\n";
        }
        say("The welcome card stays off. Ctrl+O opens files, Ctrl+P finds "
            "any command");
        break;
    }
    }
}

bool Viewport::welcome_event(const SDL_Event &event) {
    if (!welcome_open)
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
        welcome_hover =
            welcome_row_at(static_cast<float>(mx), static_cast<float>(my));
        if (welcome_hover >= 0)
            welcome_focus = welcome_hover;
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONDOWN) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::button_x(event),
                    formwright_sdl::button_y(event), mx, my);
        const int hit =
            welcome_row_at(static_cast<float>(mx), static_cast<float>(my));
        const auto box = welcome_layout();
        const bool inside = static_cast<float>(mx) >= box.x &&
                            static_cast<float>(mx) <= box.x + box.w &&
                            static_cast<float>(my) >= box.y &&
                            static_cast<float>(my) <= box.y + box.h;
        if (event.button.button == SDL_BUTTON_LEFT && hit >= 0)
            welcome_choose(hit);
        else if (!inside)
            welcome_open = false; // a click on the scene: the card steps aside
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONUP || event.type == SDL_MOUSEWHEEL)
        return true;
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        const int count = static_cast<int>(welcome_rows().size());
        const bool modified =
            (SDL_GetModState() & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) != 0;
        if (!modified) {
            switch (key) {
            case SDLK_ESCAPE:
                welcome_open = false;
                return true;
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
                welcome_choose(welcome_focus);
                return true;
            case SDLK_UP:
                welcome_focus = (welcome_focus + count - 1) % count;
                return true;
            case SDLK_DOWN:
            case SDLK_TAB:
                welcome_focus = (welcome_focus + 1) % count;
                return true;
            default:
                break;
            }
        }
        // Any other key means the user knows what they want: the card goes
        // and the key does what it always does.
        welcome_open = false;
        return false;
    }
    return false;
}

void Viewport::draw_welcome(std::vector<UiVertex> &ui) {
    if (!welcome_open ||
        (splash_until != 0 && formwright_sdl::ticks() < splash_until))
        return;
    const auto &d = theme.dialog;
    const auto box = welcome_layout();
    const auto rows = welcome_rows();
    int frame_w{}, frame_h{};
    drawable_size(frame_w, frame_h);
    ui_rect(ui, 0.F, 0.F, static_cast<float>(frame_w),
            static_cast<float>(frame_h), 0.F, 0.F, 0.F, d.backdrop);
    ui_card(ui, box.x, box.y, box.w, box.h, d.radius);
    const float left = box.x + d.padding;
    const float inner = box.w - d.padding * 2.F;
    ui_text(ui, left, box.y + d.padding, "Welcome to Formwright", kFg.r, kFg.g,
            kFg.b, 1.F, d.title_size);
    ui_text(ui, left, box.y + d.padding + kWelcomeTitleH,
            clip_text("Sculpt in clay and paint it with real materials.",
                      inner, d.body_size),
            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, d.body_size);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &row = rows[i];
        const float y = box.row_y[i];
        const float h = box.row_h[i];
        const bool first_recent =
            row.action == WelcomeAction::recent &&
            (i == 0 || rows[i - 1].action != WelcomeAction::recent);
        if (first_recent)
            ui_text(ui, left, y - kWelcomeSectionH + 4.F, "Recent", kMuted.r,
                    kMuted.g, kMuted.b, 1.F, d.hint_size);
        const bool focused = welcome_focus == static_cast<int>(i);
        if (focused)
            ui_round_rect(ui, box.x + 12.F, y, box.w - 24.F, h,
                          d.button_radius, kHighlight.r, kHighlight.g,
                          kHighlight.b, 0.9F, 2.F);
        const bool quiet = row.action == WelcomeAction::close ||
                           row.action == WelcomeAction::never;
        const Rgb tint = quiet     ? (focused ? kFgSecondary : kMuted)
                         : focused ? kFg
                                   : kFgSecondary;
        const float title_y =
            row.detail.empty() ? text_top_centred(y + h * 0.5F) : y + 8.F;
        if (focused && !quiet)
            ui_round_rect(ui, box.x + 12.F, y + 8.F, 3.F, h - 16.F, 1.5F,
                          kAccent.r, kAccent.g, kAccent.b, 0.9F);
        ui_text(ui, left, title_y, clip_text(row.title, inner), tint.r, tint.g,
                tint.b);
        if (!row.detail.empty())
            ui_text(ui, left, y + 35.F,
                    clip_text(row.detail, inner, d.hint_size), kMuted.r,
                    kMuted.g, kMuted.b, 1.F, d.hint_size);
    }
    ui_text(ui, left, box.hint_y,
            "Ctrl+P finds any command     F1 lists the keys     Esc closes",
            kMuted.r, kMuted.g, kMuted.b, 1.F, d.hint_size);
}

} // namespace formwright_viewport
