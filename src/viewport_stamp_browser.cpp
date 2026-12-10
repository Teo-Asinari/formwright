// The stamp library panel: every saved and imported stamp as a thumbnail,
// narrowed by folder (the stamps folder's subfolders) and by typed search,
// picked with a click. Thumbnails are traced on a worker and cached on disk;
// the panel draws through the UI's image slot from one atlas, as the
// material browser does.
#include "viewport_app.hpp"

#include "dcc/stamp_import.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>

namespace formwright_viewport {

namespace {
constexpr int kAtlasColumns = 8;
// At most this many thumbnails in one atlas: the stamps the folder and search
// show, in order. Narrowing shows the rest.
constexpr std::size_t kShownLimit = 240;
constexpr float kCell = 104.F;
constexpr float kGap = 10.F;
constexpr float kLabelH = 18.F;
constexpr int kColumns = 4;
constexpr float kPad = 14.F;
constexpr float kRow = 30.F;
constexpr float kChipH = 24.F;
// Bumped when thumbnails are drawn differently, so cached ones are redrawn.
constexpr std::uint32_t kThumbVersion = 1;

std::filesystem::path thumbnail_cache_dir() {
#if defined(_WIN32)
    const char *base = SDL_getenv("LOCALAPPDATA");
    if (base == nullptr)
        return {};
    return std::filesystem::path(base) / "Formwright" / "thumbnails" /
           "stamps";
#else
    const char *home = SDL_getenv("HOME");
    if (home == nullptr)
        return {};
    return std::filesystem::path(home) / ".cache" / "formwright" /
           "thumbnails" / "stamps";
#endif
}

std::uint64_t fnv(std::string_view text, std::uint64_t h) {
    for (const char c : text)
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return h;
}

// A stamp file's thumbnail, from the disk cache while the file, the size
// and the drawing are unchanged (the key is the path, the file's size and
// time, not its contents, so a large library is not read to check it).
std::vector<std::uint8_t> stamp_thumbnail(const std::filesystem::path &path,
                                          int size) {
    std::error_code ec;
    const auto bytes = std::filesystem::file_size(path, ec);
    const auto time = std::filesystem::last_write_time(path, ec);
    std::uint64_t key = fnv(path.generic_string(), 1469598103934665603ULL);
    key = fnv(std::to_string(bytes) + "/" +
                  std::to_string(time.time_since_epoch().count()) + "/" +
                  std::to_string(size) + "/" + std::to_string(kThumbVersion),
              key);
    const auto dir = thumbnail_cache_dir();
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx",
                  static_cast<unsigned long long>(key));
    const auto file = dir.empty() ? std::filesystem::path{}
                                  : dir / (std::string(hex) + ".rgba");
    const auto length =
        static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4;
    if (!file.empty()) {
        std::ifstream in(file, std::ios::binary);
        std::vector<std::uint8_t> pixels(length);
        if (in && in.read(reinterpret_cast<char *>(pixels.data()),
                          static_cast<std::streamsize>(length)))
            return pixels;
    }
    auto pixels =
        dcc::render_stamp_thumbnail(*dcc::read_voxel_stamp_file(path), size);
    if (!file.empty()) {
        std::filesystem::create_directories(dir, ec);
        const auto partial = file.string() + ".partial";
        {
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char *>(pixels.data()),
                      static_cast<std::streamsize>(pixels.size()));
        }
        std::filesystem::rename(partial, file, ec);
    }
    return pixels;
}

// A cell's licence badge, top left over its thumbnail: where it is, so the
// draw and the click agree.
struct Badge {
    float x, y, w, h;
};
Badge licence_badge(float cell_x, float cell_y, const std::string &label) {
    return {cell_x + 4.F, cell_y + 4.F, text_width(label, 0.62F) + 10.F, 16.F};
}
// Free to use: green; asks for credit: blue; non-commercial or unknown:
// amber, so neither is used by mistake.
Rgb badge_colour(const dcc::StampCredit &credit) {
    const auto badge = dcc::stamp_licence_badge(credit.licence);
    if (badge == "CC0" || badge == "Own")
        return kVoxelGood;
    if (badge == "?" || badge.find("NC") != std::string::npos)
        return kCaution;
    return kAccent;
}

bool contains_text(std::string_view haystack, std::string_view needle) {
    return ascii_lower(haystack).find(ascii_lower(needle)) !=
           std::string::npos;
}
} // namespace

// The stamps the folder and the search let through, in library order.
std::vector<std::size_t> Viewport::stamp_browser_shown() {
    ensure_saved_stamps();
    std::vector<std::size_t> out;
    for (std::size_t i = 0;
         i < saved_stamps.size() && out.size() < kShownLimit; ++i) {
        const auto &stamp = saved_stamps[i];
        if (!stamp_browser_folder.empty() &&
            stamp.folder != stamp_browser_folder &&
            stamp.folder.rfind(stamp_browser_folder + "/", 0) != 0)
            continue;
        if (!stamp_browser_search.empty() &&
            !contains_text(stamp.name, stamp_browser_search) &&
            !contains_text(stamp.folder, stamp_browser_search))
            continue;
        out.push_back(i);
    }
    return out;
}

void Viewport::open_stamp_browser(bool open) {
    if (open == stamp_browser_open)
        return;
    stamp_browser_open = open;
    if (open) {
        // Files added or moved by hand since the library was listed show up.
        rescan_saved_stamps();
        stamp_browser_stale = true;
        stamp_browser_scroll = 0.F;
        browser_open = false;
        material_library_open = false;
        formwright_sdl::start_text_input();
    } else {
        formwright_sdl::stop_text_input();
    }
}

// Starts the shown stamps' thumbnails on a worker, at the size the cells take
// on screen. Only when what is shown or the UI scale changed.
void Viewport::rebuild_stamp_browser() {
    const auto shown = stamp_browser_shown();
    const int size =
        std::clamp(static_cast<int>(std::lround(kCell * ui_scale)), 48, 320);
    stamp_browser_thumb_size = size;
    stamp_browser_stale = false;
    std::vector<std::filesystem::path> paths;
    paths.reserve(shown.size());
    for (const auto i : shown)
        paths.push_back(saved_stamps[i].path);
    stamp_browser_building = paths;
    stamp_browser_pending = std::async(std::launch::async, [paths, size] {
        BrowserAtlas atlas;
        atlas.size = size;
        const int rows =
            std::max(1, static_cast<int>((paths.size() + kAtlasColumns - 1) /
                                         kAtlasColumns));
        atlas.width = kAtlasColumns * size;
        atlas.height = rows * size;
        atlas.rgba.assign(static_cast<std::size_t>(atlas.width) *
                              static_cast<std::size_t>(atlas.height) * 4,
                          0);
        for (std::size_t i = 0; i < paths.size(); ++i) {
            std::vector<std::uint8_t> thumb;
            try {
                if (paths[i].empty())
                    continue;
                thumb = stamp_thumbnail(paths[i], size);
            } catch (const std::exception &) {
                continue;
            }
            const int ox = static_cast<int>(i % kAtlasColumns) * size;
            const int oy = static_cast<int>(i / kAtlasColumns) * size;
            for (int y = 0; y < size; ++y) {
                // The UI draws image rows top-down; thumbnails are v-up.
                const auto *src =
                    thumb.data() + static_cast<std::size_t>(y) *
                                       static_cast<std::size_t>(size) * 4;
                auto *dst = atlas.rgba.data() +
                            (static_cast<std::size_t>(oy + size - 1 - y) *
                                 static_cast<std::size_t>(atlas.width) +
                             static_cast<std::size_t>(ox)) *
                                4;
                std::copy(src, src + static_cast<std::size_t>(size) * 4, dst);
            }
        }
        return atlas;
    });
}

void Viewport::collect_stamp_browser() {
    if (!stamp_browser_pending.valid() ||
        stamp_browser_pending.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
        return;
    const auto atlas = stamp_browser_pending.get();
    if (stamp_browser_atlas == 0)
        glGenTextures(1, &stamp_browser_atlas);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, stamp_browser_atlas);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, atlas.width, atlas.height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, atlas.rgba.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    stamp_browser_atlas_rows =
        std::max(1, atlas.height / std::max(atlas.size, 1));
    stamp_browser_atlas_paths = std::move(stamp_browser_building);
    stamp_browser_building.clear();
}

// One derivation of where everything is, for the draw and the hit test.
Viewport::StampBrowserLayout Viewport::stamp_browser_layout() {
    int w{}, h{};
    drawable_size(w, h);
    StampBrowserLayout out;
    out.w = kPad * 2.F + kColumns * kCell + (kColumns - 1) * kGap;
    out.x = dock_x(out.w, 16.F, static_cast<float>(w));
    out.y = 56.F;
    const float bottom = static_cast<float>(h) - kStatusH - 8.F;
    float y = out.y + kPad;
    out.title_y = y;
    y += kRow;
    out.search_y = y;
    y += kRow + 4.F;
    // Folder chips, wrapping: All, then each folder with a stamp in it.
    std::vector<std::string> folders{""};
    for (const auto &stamp : saved_stamps)
        if (!stamp.folder.empty() && std::find(folders.begin(), folders.end(),
                                               stamp.folder) == folders.end())
            folders.push_back(stamp.folder);
    float cx = out.x + kPad;
    for (const auto &folder : folders) {
        const std::string label = folder.empty() ? "All" : folder;
        const float cw =
            std::min(out.w - kPad * 2.F, text_width(label, 0.8F) + 20.F);
        if (cx + cw > out.x + out.w - kPad && cx > out.x + kPad) {
            cx = out.x + kPad;
            y += kChipH + 6.F;
        }
        out.chips.push_back({folder, cx, y, cw});
        cx += cw + 6.F;
    }
    y += kChipH + 10.F;
    out.grid_top = y;
    float gy = y - stamp_browser_scroll;
    const auto shown = stamp_browser_shown();
    int column = 0;
    for (const auto i : shown) {
        if (column == kColumns) {
            column = 0;
            gy += kCell + kLabelH + kGap;
        }
        out.cells.push_back(
            {i, out.x + kPad + static_cast<float>(column) * (kCell + kGap),
             gy});
        ++column;
    }
    if (!shown.empty())
        gy += kCell + kLabelH + kGap;
    out.credit_y = gy;
    gy += 2.F * kRow;
    out.footer_y = gy;
    const float content = gy + stamp_browser_scroll + kRow + kPad - out.y;
    out.h = std::min(content, bottom - out.y);
    const float most = std::max(0.F, content - out.h);
    if (stamp_browser_scroll > most) {
        stamp_browser_scroll = most;
        return stamp_browser_layout();
    }
    // The footer stays in view: pinned to the bottom when the grid scrolls.
    out.footer_y = std::min(out.footer_y, out.y + out.h - kRow - kPad + 4.F);
    out.credit_y = std::min(out.credit_y, out.footer_y - 2.F * kRow);
    return out;
}

void Viewport::draw_stamp_browser(std::vector<UiVertex> &ui) {
    if (!stamp_browser_open)
        return;
    if (!sculpt_on || surface_mode || sculpt_tool != SculptTool::stamp) {
        open_stamp_browser(false);
        return;
    }
    const int size =
        std::clamp(static_cast<int>(std::lround(kCell * ui_scale)), 48, 320);
    if ((stamp_browser_stale || size != stamp_browser_thumb_size) &&
        !stamp_browser_pending.valid())
        rebuild_stamp_browser();
    collect_stamp_browser();
    const auto box = stamp_browser_layout();
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 8.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.92F, 2.F);
    ui_text(ui, box.x + kPad, box.title_y + 4.F, "Stamp library", kFg.r, kFg.g,
            kFg.b);
    ui_text(ui, box.x + box.w - kPad - text_width("Esc closes", 0.72F),
            box.title_y + 6.F, "Esc closes", kMuted.r, kMuted.g, kMuted.b, 1.F,
            0.72F);
    // The search field: whatever is typed while the panel is open.
    ui_round_rect(ui, box.x + kPad, box.search_y, box.w - kPad * 2.F,
                  kRow - 4.F, 5.F, kFg.r, kFg.g, kFg.b, 0.07F);
    const bool typed = !stamp_browser_search.empty();
    const bool caret = (formwright_sdl::ticks() / 530U) % 2U == 0U;
    ui_text(ui, box.x + kPad + 8.F, box.search_y + 3.F,
            typed ? stamp_browser_search + (caret ? "|" : "")
                  : std::string("Type to search names and folders"),
            typed ? kFg.r : kMuted.r, typed ? kFg.g : kMuted.g,
            typed ? kFg.b : kMuted.b, 1.F, 0.85F);
    for (const auto &chip : box.chips) {
        const bool on = chip.folder == stamp_browser_folder;
        ui_round_rect(ui, chip.x, chip.y, chip.w, kChipH, 12.F,
                      on ? kAccent.r : kFg.r, on ? kAccent.g : kFg.g,
                      on ? kAccent.b : kFg.b, on ? 0.35F : 0.08F);
        ui_text(ui, chip.x + 10.F, chip.y + 3.F,
                chip.folder.empty() ? "All" : chip.folder, kFg.r, kFg.g, kFg.b,
                1.F, 0.8F);
    }
    const float top = box.grid_top, bottom = box.credit_y - 4.F;
    const bool ready =
        stamp_browser_atlas != 0 && !stamp_browser_pending.valid();
    const float du = 1.F / static_cast<float>(kAtlasColumns);
    const float dv = 1.F / static_cast<float>(stamp_browser_atlas_rows);
    if (box.cells.empty())
        ui_text(ui, box.x + kPad, top + 6.F,
                saved_stamps.empty()
                    ? "No stamps yet: save a sculpt or import a part."
                    : "No stamp matches.",
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.85F);
    for (const auto &cell : box.cells) {
        if (cell.y < top || cell.y + kCell + kLabelH > bottom)
            continue;
        const auto &stamp = saved_stamps[cell.index];
        const bool chosen = saved_stamp_index == static_cast<int>(cell.index);
        ui_round_rect(ui, cell.x - 3.F, cell.y - 3.F, kCell + 6.F,
                      kCell + kLabelH + 4.F, 6.F, chosen ? kAccent.r : kFg.r,
                      chosen ? kAccent.g : kFg.g, chosen ? kAccent.b : kFg.b,
                      chosen ? 0.30F : 0.05F);
        // Its slot in the atlas, if the atlas holds it yet.
        std::size_t slot = stamp_browser_atlas_paths.size();
        if (ready && !stamp.path.empty())
            for (std::size_t k = 0; k < stamp_browser_atlas_paths.size(); ++k)
                if (stamp_browser_atlas_paths[k] == stamp.path) {
                    slot = k;
                    break;
                }
        if (slot < stamp_browser_atlas_paths.size()) {
            const float u0 = static_cast<float>(slot % kAtlasColumns) * du;
            const float v0 = static_cast<float>(slot / kAtlasColumns) * dv;
            const UiVertex q[6] = {
                {cell.x, cell.y, u0, v0, 1, 1, 1, 1, 3},
                {cell.x + kCell, cell.y, u0 + du, v0, 1, 1, 1, 1, 3},
                {cell.x + kCell, cell.y + kCell, u0 + du, v0 + dv, 1, 1, 1, 1,
                 3},
                {cell.x, cell.y, u0, v0, 1, 1, 1, 1, 3},
                {cell.x + kCell, cell.y + kCell, u0 + du, v0 + dv, 1, 1, 1, 1,
                 3},
                {cell.x, cell.y + kCell, u0, v0 + dv, 1, 1, 1, 1, 3},
            };
            ui.insert(ui.end(), q, q + 6);
        } else {
            ui_round_rect(ui, cell.x, cell.y, kCell, kCell, 6.F, kFg.r, kFg.g,
                          kFg.b, 0.05F);
        }
        ui_text(ui, cell.x, cell.y + kCell + 1.F,
                clip_text(stamp.unreadable ? stamp.name + " (unreadable)"
                                           : stamp.name,
                          kCell, 0.72F),
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.72F);
        const auto label = dcc::stamp_licence_badge(stamp.credit.licence);
        const auto b = licence_badge(cell.x, cell.y, label);
        const auto tint = badge_colour(stamp.credit);
        ui_round_rect(ui, b.x, b.y, b.w, b.h, 8.F, kCanvas.r, kCanvas.g,
                      kCanvas.b, 0.75F);
        ui_text(ui, b.x + 5.F, b.y + 1.F, label, tint.r, tint.g, tint.b, 1.F,
                0.62F);
    }
    // The chosen stamp's credit, and the project's.
    if (saved_stamp_index >= 0 &&
        static_cast<std::size_t>(saved_stamp_index) < saved_stamps.size()) {
        const auto &c =
            saved_stamps[static_cast<std::size_t>(saved_stamp_index)].credit;
        std::string line = c.title.empty() ? std::string("Stamp") : c.title;
        if (!c.author.empty())
            line += "  by " + c.author;
        line += "  -  " + c.licence;
        ui_text(ui, box.x + kPad, box.credit_y + 4.F,
                clip_text(line, box.w - kPad * 2.F, 0.72F), kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b, 1.F, 0.72F);
    } else {
        ui_text(ui, box.x + kPad, box.credit_y + 4.F,
                "Click a badge to set a stamp's licence", kMuted.r, kMuted.g,
                kMuted.b, 1.F, 0.72F);
    }
    std::size_t owed = 0;
    for (const auto &c : project_credits)
        owed += c.needs_attribution() ? 1U : 0U;
    ui_text(ui, box.x + kPad, box.credit_y + kRow + 3.F,
            owed == 0 ? std::string("This project owes no credits")
                      : "This project credits " + std::to_string(owed) +
                            (owed == 1 ? " part" : " parts") +
                            " (written beside exports)",
            kMuted.r, kMuted.g, kMuted.b, 1.F, 0.72F);
    if (owed != 0) {
        const float cw = text_width("Copy credits", 0.72F) + 16.F;
        ui_round_rect(ui, box.x + box.w - kPad - cw, box.credit_y + kRow, cw,
                      kRow - 8.F, 6.F, kAccent.r, kAccent.g, kAccent.b, 0.22F);
        ui_text(ui, box.x + box.w - kPad - cw + 8.F, box.credit_y + kRow + 3.F,
                "Copy credits", kFg.r, kFg.g, kFg.b, 1.F, 0.72F);
    }
    ui_round_rect(ui, box.x + kPad, box.footer_y, box.w - kPad * 2.F,
                  kRow - 4.F, 6.F, kAccent.r, kAccent.g, kAccent.b, 0.22F);
    ui_text(ui, box.x + kPad + 10.F, box.footer_y + 3.F,
            "Import part as stamp...", kFg.r, kFg.g, kFg.b, 1.F, 0.85F);
}

bool Viewport::stamp_browser_event(const SDL_Event &event) {
    if (!stamp_browser_open)
        return false;
    if (event.type == SDL_TEXTINPUT) {
        if (stamp_browser_search.size() < 64) {
            stamp_browser_search += event.text.text;
            stamp_browser_stale = true;
            stamp_browser_scroll = 0.F;
        }
        return true;
    }
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        if (key == SDLK_ESCAPE) {
            if (!stamp_browser_search.empty()) {
                stamp_browser_search.clear();
                stamp_browser_stale = true;
            } else {
                open_stamp_browser(false);
            }
            return true;
        }
        if (key == SDLK_BACKSPACE) {
            if (!stamp_browser_search.empty()) {
                // Whole UTF-8 characters.
                do
                    stamp_browser_search.pop_back();
                while (
                    !stamp_browser_search.empty() &&
                    (static_cast<unsigned char>(stamp_browser_search.back()) &
                     0xC0U) == 0x80U);
                stamp_browser_stale = true;
            }
            return true;
        }
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            // Enter picks the first match.
            const auto shown = stamp_browser_shown();
            if (!shown.empty()) {
                saved_stamp_index = static_cast<int>(shown.front());
                say("Stamp: " + saved_stamps[shown.front()].name);
                open_stamp_browser(false);
            }
            return true;
        }
        // Typing goes to the search; other keys are left alone so the
        // ordinary shortcuts (Ctrl+Z, view keys) still work.
        const bool plain = (formwright_sdl::key_mod(event) &
                            (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) == 0;
        return plain && key >= 32 && key < 127;
    }
    if (event.type == SDL_MOUSEWHEEL) {
        int sx{}, sy{}, bx{}, by{};
        formwright_sdl::wheel_position(event, &sx, &sy);
        scale_mouse(sx, sy, bx, by);
        const auto box = stamp_browser_layout();
        if (static_cast<float>(bx) < box.x ||
            static_cast<float>(bx) > box.x + box.w ||
            static_cast<float>(by) < box.y ||
            static_cast<float>(by) > box.y + box.h)
            return false;
        stamp_browser_scroll = std::max(
            0.F, stamp_browser_scroll - formwright_sdl::wheel_y(event) * 60.F);
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONUP)
        return false;
    if (event.type != SDL_MOUSEBUTTONDOWN)
        return false;
    int mx{}, my{};
    scale_mouse(formwright_sdl::button_x(event),
                formwright_sdl::button_y(event), mx, my);
    const float px = static_cast<float>(mx), py = static_cast<float>(my);
    const auto box = stamp_browser_layout();
    if (px < box.x || px > box.x + box.w || py < box.y || py > box.y + box.h) {
        // A press outside closes it and is not also a stamp.
        if (event.button.button == SDL_BUTTON_LEFT) {
            open_stamp_browser(false);
            return true;
        }
        return false;
    }
    if (event.button.button != SDL_BUTTON_LEFT)
        return true;
    for (const auto &chip : box.chips)
        if (px >= chip.x && px <= chip.x + chip.w && py >= chip.y &&
            py <= chip.y + kChipH) {
            stamp_browser_folder = chip.folder;
            stamp_browser_stale = true;
            stamp_browser_scroll = 0.F;
            return true;
        }
    if (py >= box.footer_y && py <= box.footer_y + kRow) {
        open_stamp_browser(false);
        import_stamp_dialog();
        return true;
    }
    if (py >= box.credit_y + kRow && py <= box.credit_y + 2.F * kRow - 8.F) {
        const float cw = text_width("Copy credits", 0.72F) + 16.F;
        const auto text = dcc::stamp_attribution_text(project_credits);
        if (!text.empty() && px >= box.x + box.w - kPad - cw) {
            formwright_sdl::set_clipboard(text);
            say("Credits copied");
        }
        return true;
    }
    for (const auto &cell : box.cells) {
        if (cell.y < box.grid_top || cell.y + kCell + kLabelH > box.credit_y)
            continue;
        const auto b = licence_badge(
            cell.x, cell.y,
            dcc::stamp_licence_badge(saved_stamps[cell.index].credit.licence));
        if (px >= b.x && px <= b.x + b.w && py >= b.y && py <= b.y + b.h) {
            cycle_stamp_licence(cell.index);
            return true;
        }
    }
    for (const auto &cell : box.cells)
        if (px >= cell.x && px <= cell.x + kCell && py >= cell.y &&
            py <= cell.y + kCell + kLabelH && cell.y >= box.grid_top &&
            cell.y + kCell + kLabelH <= box.credit_y) {
            saved_stamp_index = static_cast<int>(cell.index);
            if (saved_stamp_source(cell.index))
                say("Stamp: " + saved_stamps[cell.index].name);
            open_stamp_browser(false);
            return true;
        }
    return true;
}

} // namespace formwright_viewport
