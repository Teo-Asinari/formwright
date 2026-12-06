// The material browser: thumbnails of the material and smart-material
// libraries, drawn through the UI's image slot from one atlas texture.
#include "viewport_app.hpp"

#include "dcc/smart_material.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace formwright_viewport {

namespace {
constexpr int kAtlasColumns = 8;
constexpr std::size_t kBrowserLimit = 96;
constexpr float kCell = 120.F;
constexpr float kGap = 12.F;
constexpr float kLabelH = 20.F;
constexpr int kColumns = 5;
constexpr float kPad = 16.F;
constexpr float kHeading = 30.F;
// The title bar: the browser's name, what a click does, and a close button.
constexpr float kTitleH = 52.F;
// Bumped when thumbnails are drawn differently, so cached ones are redrawn.
constexpr std::uint32_t kThumbVersion = 4;

std::string read_file(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::filesystem::path thumbnail_cache_dir() {
#if defined(_WIN32)
    const char *base = SDL_getenv("LOCALAPPDATA");
    if (base == nullptr)
        return {};
    return std::filesystem::path(base) / "Formwright" / "thumbnails";
#else
    const char *home = SDL_getenv("HOME");
    if (home == nullptr)
        return {};
    return std::filesystem::path(home) / ".cache" / "formwright" / "thumbnails";
#endif
}

std::uint64_t fnv(std::string_view text, std::uint64_t h) {
    for (const char c : text)
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return h;
}

// A material's (or smart material's) thumbnail at `size` pixels: rendered
// and shaded at twice that and box-filtered down, so fine patterns do not
// alias and edges stay smooth. RGBA8, v-up rows.
std::vector<std::uint8_t> render_thumbnail(const std::string &text, bool smart,
                                           int size, std::string &name) {
    const auto big = static_cast<std::uint32_t>(size * 2);
    const auto swatch = dcc::material_preview_inputs(big);
    std::map<std::string, dcc::GraphImage> channels;
    if (smart) {
        const auto m = dcc::smart_material_from_json(text);
        if (!m.name.empty())
            name = m.name;
        channels = dcc::render_smart_material_channels(m, big, swatch);
    } else {
        const auto g = dcc::material_graph_from_json(text);
        if (!g.name.empty())
            name = g.name;
        channels = dcc::render_material_graph(g, big, swatch);
    }
    const auto shaded = dcc::shade_material_thumbnail(channels, big);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size) *
                                  static_cast<std::size_t>(size) * 4);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            for (std::uint32_t k = 0; k < 4; ++k) {
                float sum = 0.F;
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx)
                        sum += shaded.rgba(x * 2 + dx, y * 2 + dy)[k];
                out[(static_cast<std::size_t>(y) *
                         static_cast<std::size_t>(size) +
                     static_cast<std::size_t>(x)) *
                        4 +
                    k] =
                    static_cast<std::uint8_t>(std::lround(
                        std::clamp(sum * 0.25F, 0.F, 1.F) * 255.F));
            }
    return out;
}

// One entry's thumbnail, from the disk cache when its file, the size and
// the drawing are unchanged; rendered (and cached) otherwise.
std::vector<std::uint8_t> cached_thumbnail(const std::filesystem::path &path,
                                           bool smart, int size,
                                           std::string &name) {
    const auto text = read_file(path);
    std::uint64_t key = fnv(text, 1469598103934665603ULL);
    key = fnv(std::to_string(size) + "/" + std::to_string(kThumbVersion) +
                  (smart ? "s" : "m"),
              key);
    const auto dir = thumbnail_cache_dir();
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx",
                  static_cast<unsigned long long>(key));
    const auto file = dir.empty() ? std::filesystem::path{}
                                  : dir / (std::string(hex) + ".rgba");
    const auto bytes =
        static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4;
    if (!file.empty()) {
        std::ifstream in(file, std::ios::binary);
        std::string stored_name;
        if (in && std::getline(in, stored_name)) {
            std::vector<std::uint8_t> pixels(bytes);
            in.read(reinterpret_cast<char *>(pixels.data()),
                    static_cast<std::streamsize>(bytes));
            if (in.gcount() == static_cast<std::streamsize>(bytes)) {
                if (!stored_name.empty())
                    name = stored_name;
                return pixels;
            }
        }
    }
    auto pixels = render_thumbnail(text, smart, size, name);
    if (!file.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const auto partial = file.string() + ".partial";
        {
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            out << name << '\n';
            out.write(reinterpret_cast<const char *>(pixels.data()),
                      static_cast<std::streamsize>(pixels.size()));
        }
        std::filesystem::rename(partial, file, ec);
    }
    return pixels;
}
} // namespace

std::vector<std::uint8_t>
material_thumbnail_rgba(const std::filesystem::path &path, bool smart,
                        int size, std::string &name) {
    return cached_thumbnail(path, smart, size, name);
}

// Lists the libraries and starts their thumbnails on a worker, at the size
// the cells are drawn in pixels. Only when the libraries or the UI scale
// changed, never per frame.
void Viewport::rebuild_browser() {
    browser_entries.clear();
    for (const auto &path : material_library())
        browser_entries.push_back({path, false, path.stem().string()});
    for (const auto &path : smart_material_library())
        browser_entries.push_back({path, true, path.stem().string()});
    if (browser_entries.size() > kBrowserLimit)
        browser_entries.resize(kBrowserLimit);
    const int size =
        std::clamp(static_cast<int>(std::lround(kCell * ui_scale)), 64, 384);
    browser_thumb_size = size;
    browser_stale = false;
    const auto entries = browser_entries;
    browser_pending = std::async(std::launch::async, [entries, size] {
        BrowserAtlas atlas;
        atlas.size = size;
        const int rows =
            std::max(1, static_cast<int>((entries.size() + kAtlasColumns - 1) /
                                         kAtlasColumns));
        atlas.width = kAtlasColumns * size;
        atlas.height = rows * size;
        atlas.rgba.assign(static_cast<std::size_t>(atlas.width) *
                              static_cast<std::size_t>(atlas.height) * 4,
                          40);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            std::string name = entries[i].name;
            std::vector<std::uint8_t> thumb;
            try {
                thumb = cached_thumbnail(entries[i].path, entries[i].smart,
                                         size, name);
            } catch (const std::exception &) {
                atlas.names.push_back(name + " (unreadable)");
                continue;
            }
            atlas.names.push_back(name);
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

// Uploads the thumbnails once the worker has them.
void Viewport::collect_browser() {
    if (!browser_pending.valid() ||
        browser_pending.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
        return;
    const auto atlas = browser_pending.get();
    for (std::size_t i = 0;
         i < browser_entries.size() && i < atlas.names.size(); ++i)
        browser_entries[i].name = atlas.names[i];
    if (browser_atlas == 0)
        glGenTextures(1, &browser_atlas);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, browser_atlas);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, atlas.width, atlas.height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, atlas.rgba.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    browser_atlas_rows = std::max(1, atlas.height / std::max(atlas.size, 1));
}

// One derivation of where everything is, for the draw and the hit test.
Viewport::BrowserLayout Viewport::browser_layout() {
    int w{}, h{};
    drawable_size(w, h);
    BrowserLayout out;
    // Beside the tool shelf, not over it, and as many columns as fit
    // before the Properties panel.
    const float shelf = workspace_shelf_shown() ? workspace_shelf_width : 0.F;
    const float dock = (outliner_open ? outliner_width : 0.F) +
                       (second_outliner ? outliner_width : 0.F) + shelf;
    const float far_side = properties_on_screen ? 350.F : 0.F;
    const float room = static_cast<float>(w) - dock - far_side - 32.F;
    out.columns = std::clamp(
        static_cast<int>((room - kPad * 2.F + kGap) / (kCell + kGap)), 2,
        kColumns);
    out.w = kPad * 2.F + static_cast<float>(out.columns) * kCell +
            static_cast<float>(out.columns - 1) * kGap;
    out.x = dock_x(out.w, 16.F + shelf, static_cast<float>(w));
    out.y = kWorkspacePanelTop + 8.F;
    out.close = {out.x + out.w - 40.F, out.y + 10.F, 30.F, 30.F};
    const float bottom = static_cast<float>(h) - kStatusH - 8.F;
    float y = out.y + kTitleH + 4.F - browser_scroll;
    const auto section = [&](bool smart, float &heading) {
        heading = y;
        y += kHeading;
        int column = 0;
        for (std::size_t i = 0; i < browser_entries.size(); ++i) {
            if (browser_entries[i].smart != smart)
                continue;
            if (column == out.columns) {
                column = 0;
                y += kCell + kLabelH + kGap;
            }
            out.cells.push_back(
                {i, out.x + kPad + static_cast<float>(column) * (kCell + kGap),
                 y});
            ++column;
        }
        y += kCell + kLabelH + kGap;
    };
    section(false, out.materials_y);
    section(true, out.smart_y);
    out.save_y = y;
    // All of it, then as much as the window shows; the wheel scrolls the
    // rest into view.
    const float content = y + browser_scroll + 32.F + kPad - out.y;
    out.h = std::min(content, bottom - out.y);
    const float most = std::max(0.F, content - out.h);
    if (browser_scroll > most) {
        browser_scroll = most;
        return browser_layout();
    }
    return out;
}

void Viewport::draw_browser(std::vector<UiVertex> &ui) {
    if (!browser_open || !paint.active())
        return;
    // A changed library or UI scale redraws the thumbnails at the size the
    // cells now take on screen.
    const int size =
        std::clamp(static_cast<int>(std::lround(kCell * ui_scale)), 64, 384);
    if ((browser_stale || size != browser_thumb_size) &&
        !browser_pending.valid())
        rebuild_browser();
    collect_browser();
    const auto box = browser_layout();
    const float top = box.y + kTitleH, bottom = box.y + box.h - 4.F;
    const auto in_view = [&](float y0, float y1) {
        return y0 >= top && y1 <= bottom;
    };
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 8.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.96F, 2.F);
    // Title bar: what this is, what a click does, and how to close it.
    ui_text(ui, box.x + kPad, box.y + 8.F, "Material Library", kFg.r, kFg.g,
            kFg.b, 1.F, 1.F);
    ui_text(ui, box.x + kPad, box.y + 30.F,
            clip_text("Click: add as a layer. Esc closes.",
                      box.w - kPad * 2.F - 40.F, 0.72F),
            kMuted.r, kMuted.g, kMuted.b, 1.F, 0.72F);
    {
        const auto &c = box.close;
        int mx{}, my{}, sx{}, sy{};
        formwright_sdl::mouse_state(&mx, &my);
        scale_mouse(mx, my, sx, sy);
        const auto fx = static_cast<float>(sx), fy = static_cast<float>(sy);
        const bool over =
            fx >= c[0] && fx < c[0] + c[2] && fy >= c[1] && fy < c[1] + c[3];
        ui_soft_round_rect(ui, c[0], c[1], c[2], c[3], 6.F, kFg,
                           over ? 0.16F : 0.07F);
        const float cx = c[0] + c[2] * 0.5F, cy = c[1] + c[3] * 0.5F;
        ui_line(ui, cx - 6.F, cy - 6.F, cx + 6.F, cy + 6.F, 1.8F, kFg.r, kFg.g,
                kFg.b);
        ui_line(ui, cx - 6.F, cy + 6.F, cx + 6.F, cy - 6.F, 1.8F, kFg.r, kFg.g,
                kFg.b);
    }
    ui_rect(ui, box.x + kPad, box.y + kTitleH - 1.F, box.w - kPad * 2.F, 1.F,
            kBorder.r, kBorder.g, kBorder.b, 0.8F);
    if (in_view(box.materials_y, box.materials_y + 20.F))
        ui_text(ui, box.x + kPad, box.materials_y + 4.F, "Materials", kFg.r,
                kFg.g, kFg.b, 1.F, 0.85F);
    if (in_view(box.smart_y, box.smart_y + 20.F))
        ui_text(ui, box.x + kPad, box.smart_y + 4.F,
                "Smart materials (several layers with masks)", kFg.r, kFg.g,
                kFg.b, 1.F, 0.85F);
    const bool ready = browser_atlas != 0 && !browser_pending.valid();
    const float du = 1.F / static_cast<float>(kAtlasColumns);
    const float dv = 1.F / static_cast<float>(browser_atlas_rows);
    for (const auto &cell : box.cells) {
        if (!in_view(cell.y, cell.y + kCell + kLabelH))
            continue;
        const auto i = cell.index;
        if (!ready) {
            // Placeholder until the thumbnails land.
            ui_round_rect(ui, cell.x, cell.y, kCell, kCell, 6.F, kFg.r, kFg.g,
                          kFg.b, 0.06F);
            ui_text(ui, cell.x, cell.y + kCell + 2.F,
                    clip_text(browser_entries[i].name, kCell, 0.72F),
                    kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F,
                    0.72F);
            continue;
        }
        const float u0 = static_cast<float>(i % kAtlasColumns) * du;
        const float v0 = static_cast<float>(i / kAtlasColumns) * dv;
        const UiVertex q[6] = {
            {cell.x, cell.y, u0, v0, 1, 1, 1, 1, 3},
            {cell.x + kCell, cell.y, u0 + du, v0, 1, 1, 1, 1, 3},
            {cell.x + kCell, cell.y + kCell, u0 + du, v0 + dv, 1, 1, 1, 1, 3},
            {cell.x, cell.y, u0, v0, 1, 1, 1, 1, 3},
            {cell.x + kCell, cell.y + kCell, u0 + du, v0 + dv, 1, 1, 1, 1, 3},
            {cell.x, cell.y + kCell, u0, v0 + dv, 1, 1, 1, 1, 3},
        };
        ui.insert(ui.end(), q, q + 6);
        ui_text(ui, cell.x, cell.y + kCell + 2.F,
                clip_text(browser_entries[i].name, kCell, 0.72F),
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.72F);
    }
    if (in_view(box.save_y, box.save_y + 28.F)) {
        ui_round_rect(ui, box.x + kPad, box.save_y, box.w - kPad * 2.F, 28.F,
                      6.F, kAccent.r, kAccent.g, kAccent.b, 0.22F);
        ui_text(ui, box.x + kPad + 10.F, box.save_y + 4.F,
                "Save this stack as a smart material", kFg.r, kFg.g, kFg.b);
    }
}

bool Viewport::browser_press(float px, float py) {
    if (!browser_open || !paint.active())
        return false;
    const auto box = browser_layout();
    if (px < box.x || px > box.x + box.w || py < box.y || py > box.y + box.h)
        return false;
    const auto &c = box.close;
    if (px >= c[0] && px < c[0] + c[2] && py >= c[1] && py < c[1] + c[3]) {
        browser_open = false;
        return true;
    }
    for (const auto &cell : box.cells) {
        if (px < cell.x || px > cell.x + kCell || py < cell.y ||
            py > cell.y + kCell || cell.y < box.y + kTitleH ||
            cell.y + kCell > box.y + box.h)
            continue;
        const auto &entry = browser_entries[cell.index];
        if (entry.smart) {
            static_cast<void>(apply_smart_material(entry.path));
        } else if (add_fill_layer_from(read_file(entry.path))) {
            say("Added " + paint.layers.back().name);
        }
        return true;
    }
    if (py >= box.save_y && py <= box.save_y + 28.F &&
        box.save_y + 28.F <= box.y + box.h) {
        save_smart_material();
        browser_stale = true;
    }
    return true;
}

bool Viewport::browser_wheel(float px, float py, float amount) {
    if (!browser_open || !paint.active())
        return false;
    const auto box = browser_layout();
    if (px < box.x || px > box.x + box.w || py < box.y || py > box.y + box.h)
        return false;
    browser_scroll = std::max(0.F, browser_scroll - amount * 60.F);
    return true;
}

} // namespace formwright_viewport
