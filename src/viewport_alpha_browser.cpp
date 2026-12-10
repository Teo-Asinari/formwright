// The alpha library panel: every brush image under the folders added to it
// as a thumbnail, narrowed by folder and typed search, loaded as the alpha
// or the stencil with a click. The system's file dialog shows no preview for
// a PSD (ZBrush packs ship them), so thumbnails are drawn here, with the
// same reader the brush uses: on a worker, each appearing as it is done,
// cached on disk by path, size and time.
#include "viewport_app.hpp"

#include "dcc/brush_image.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <thread>

namespace formwright_viewport {

struct Viewport::AlphaThumbJob {
    int size{};
    int width{}, height{};
    std::vector<std::filesystem::path> paths;
    std::mutex lock;
    std::vector<std::uint8_t> rgba; // the atlas, rows top first
    std::atomic<std::size_t> done{0};
    std::atomic<bool> cancel{false};
};

namespace {
constexpr int kAtlasColumns = 8;
constexpr std::size_t kShownLimit = 240;
constexpr std::size_t kLibraryLimit = 4096;
constexpr float kCell = 104.F;
constexpr float kGap = 10.F;
constexpr float kLabelH = 18.F;
constexpr int kColumns = 4;
constexpr float kPad = 14.F;
constexpr float kRow = 30.F;
constexpr float kChipH = 24.F;
constexpr std::uint32_t kThumbVersion = 1;

std::filesystem::path thumbnail_cache_dir() {
    const auto base = user_settings_path("thumbnails");
    return base.empty() ? base : base / "alphas";
}

std::uint64_t fnv(std::string_view text, std::uint64_t h) {
    for (const char c : text)
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return h;
}

bool is_brush_image(const std::filesystem::path &path) {
    const auto ext = ascii_lower(path.extension().string());
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".psd" ||
           ext == ".tga" || ext == ".bmp" || ext == ".mclp";
}

// Packs carry small previews of their own (a "Thumbnails" folder beside
// "Alphas"); listing them would show every alpha twice.
bool is_preview_folder(const std::filesystem::path &path) {
    const auto name = ascii_lower(path.filename().string());
    return name == "thumbnails" || name == "thumbs" || name == "previews" ||
           name == "preview";
}

std::string root_name(const std::filesystem::path &root) {
    auto name = root.filename().string();
    // 3DCoat's and ZBrush's alpha folders are all called alike: the chip
    // names the install they belong to ("3DCoat-2025", "3DCoat2026").
    const auto lower = ascii_lower(name);
    if (lower == "alphas" &&
        ascii_lower(root.parent_path().filename().string()) == "userprefs")
        return root.parent_path().parent_path().filename().string();
    if (lower == "zalphas")
        return root.parent_path().filename().string();
    return name.empty() ? root.string() : name;
}

// Folders the library always looks in, when they exist, beside the ones
// added to it: Formwright' own alphas folder,
// every installed 3DCoat's alphas (Program Files\3DCoat*\UserPrefs\Alphas,
// and the user's Documents\3DCoat*\UserPrefs\Alphas) and ZBrush's ZAlphas.
std::vector<std::filesystem::path> default_alpha_roots() {
    std::vector<std::filesystem::path> candidates;
    if (const auto own = user_settings_path("alphas"); !own.empty())
        candidates.push_back(own);
#if defined(_WIN32)
    const char *home = SDL_getenv("USERPROFILE");
#endif
    std::error_code ec;
#if defined(_WIN32)
    // Each install or version folder that starts with the app's name.
    const auto installs = [&](const std::filesystem::path &parent,
                              std::string_view prefix,
                              const std::filesystem::path &inside) {
        for (std::filesystem::directory_iterator it(parent, ec), end;
             !ec && it != end; it.increment(ec))
            if (ascii_lower(it->path().filename().string())
                    .starts_with(prefix))
                candidates.push_back(it->path() / inside);
        ec.clear();
    };
    const std::filesystem::path alphas =
        std::filesystem::path("UserPrefs") / "Alphas";
    if (const char *programs = SDL_getenv("ProgramFiles")) {
        installs(programs, "3dcoat", alphas);
        installs(programs, "maxon zbrush", "ZAlphas");
        installs(std::filesystem::path(programs) / "Pixologic", "zbrush",
                 "ZAlphas");
    }
    if (home != nullptr)
        installs(std::filesystem::path(home) / "Documents", "3dcoat", alphas);
#endif
    std::vector<std::filesystem::path> out;
    for (const auto &path : candidates)
        if (std::filesystem::is_directory(path, ec))
            out.push_back(path);
    return out;
}

bool same_folder(const std::filesystem::path &a,
                 const std::filesystem::path &b) {
    std::error_code ec;
    return a == b || std::filesystem::equivalent(a, b, ec);
}

bool contains_text(std::string_view haystack, std::string_view needle) {
    return ascii_lower(haystack).find(ascii_lower(needle)) !=
           std::string::npos;
}

// A brush image as a `size` square, grey, top row first: what the brush
// reads (luminance, or the alpha channel when the luminance is flat and the
// alpha is not), stretched to its brightest value so dark packs read, and
// fitted inside the square with its aspect kept.
std::vector<std::uint8_t> draw_alpha_thumbnail(const std::filesystem::path &p,
                                               int size) {
    const auto image = dcc::load_brush_image(p);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size) *
                                      static_cast<std::size_t>(size) * 4,
                                  0);
    for (std::size_t i = 3; i < out.size(); i += 4)
        out[i] = 255;
    if (image.empty())
        return out;
    const auto range = [&](dcc::BrushImageChannel channel) {
        float lo = 1e9F, hi = -1e9F;
        for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
            const float v = channel == dcc::BrushImageChannel::alpha
                                ? image.rgba[i + 3]
                                : image.rgba[i] * 0.2126F +
                                      image.rgba[i + 1] * 0.7152F +
                                      image.rgba[i + 2] * 0.0722F;
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        return std::pair{lo, hi};
    };
    const auto luma = range(dcc::BrushImageChannel::grayscale);
    const auto alpha = range(dcc::BrushImageChannel::alpha);
    const bool use_alpha =
        luma.second - luma.first < 1e-3F && alpha.second - alpha.first > 1e-3F;
    const float peak = std::max(use_alpha ? alpha.second : luma.second, 1e-3F);
    const float aspect =
        float(image.width) / float(std::max<std::uint32_t>(image.height, 1));
    const int w =
        aspect >= 1.F
            ? size
            : std::max(1, int(std::lround(static_cast<float>(size) * aspect)));
    const int h =
        aspect >= 1.F
            ? std::max(1, int(std::lround(static_cast<float>(size) / aspect)))
            : size;
    const int ox = (size - w) / 2, oy = (size - h) / 2;
    for (int y = 0; y < h; ++y) {
        // Image rows run bottom up; the thumbnail's top down.
        const auto sy0 = static_cast<std::uint32_t>(
            std::size_t(h - 1 - y) * image.height / std::size_t(h));
        const auto sy1 = std::max<std::uint32_t>(
            sy0 + 1, static_cast<std::uint32_t>(
                         std::size_t(h - y) * image.height / std::size_t(h)));
        for (int x = 0; x < w; ++x) {
            const auto sx0 = static_cast<std::uint32_t>(
                std::size_t(x) * image.width / std::size_t(w));
            const auto sx1 = std::max<std::uint32_t>(
                sx0 + 1,
                static_cast<std::uint32_t>(std::size_t(x + 1) * image.width /
                                           std::size_t(w)));
            float sum = 0.F;
            std::size_t n = 0;
            for (auto sy = sy0; sy < std::min(sy1, image.height); ++sy)
                for (auto sx = sx0; sx < std::min(sx1, image.width); ++sx) {
                    const auto i = (std::size_t(sy) * image.width + sx) * 4;
                    sum += use_alpha ? image.rgba[i + 3]
                                     : image.rgba[i] * 0.2126F +
                                           image.rgba[i + 1] * 0.7152F +
                                           image.rgba[i + 2] * 0.0722F;
                    ++n;
                }
            const float v =
                n ? std::clamp(sum / float(n) / peak, 0.F, 1.F) : 0.F;
            const auto g = static_cast<std::uint8_t>(std::lround(v * 255.F));
            auto *px = out.data() + (std::size_t(oy + y) * std::size_t(size) +
                                     std::size_t(ox + x)) *
                                        4;
            px[0] = px[1] = px[2] = g;
        }
    }
    return out;
}

// From the disk cache while the file and the size are unchanged.
std::vector<std::uint8_t> alpha_thumbnail(const std::filesystem::path &path,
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
    auto pixels = draw_alpha_thumbnail(path, size);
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
} // namespace

void Viewport::load_alpha_roots() {
    if (alpha_roots_loaded)
        return;
    alpha_roots_loaded = true;
    std::ifstream in(user_settings_path("alpha_folders.txt"),
                     std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (line.empty())
            continue;
        const std::u8string utf8(line.begin(), line.end());
        alpha_roots.emplace_back(utf8);
    }
}

void Viewport::save_alpha_roots() const {
    const auto file = user_settings_path("alpha_folders.txt");
    if (file.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    for (const auto &root : alpha_roots) {
        const auto utf8 = root.u8string();
        out.write(reinterpret_cast<const char *>(utf8.data()),
                  static_cast<std::streamsize>(utf8.size()));
        out << '\n';
    }
}

void Viewport::add_alpha_root(const std::filesystem::path &folder) {
    load_alpha_roots();
    std::error_code ec;
    if (folder.empty() || !std::filesystem::is_directory(folder, ec)) {
        say("Not a folder: " + folder.string());
        return;
    }
    const auto canonical = std::filesystem::weakly_canonical(folder, ec);
    const auto &added = ec ? folder : canonical;
    if (std::find(alpha_roots.begin(), alpha_roots.end(), added) ==
        alpha_roots.end())
        alpha_roots.push_back(added);
    save_alpha_roots();
    rescan_alpha_library();
    alpha_browser_folder = root_name(added);
    alpha_browser_scroll = 0.F;
    std::size_t count = 0;
    for (const auto &entry : alpha_entries)
        if (entry.folder == alpha_browser_folder ||
            entry.folder.rfind(alpha_browser_folder + "/", 0) == 0)
            ++count;
    say("Alpha library: " + root_name(added) + ", " + std::to_string(count) +
        (count == 1 ? " image" : " images"));
}

void Viewport::remove_alpha_root(const std::string &name) {
    load_alpha_roots();
    const auto defaults = default_alpha_roots();
    const auto before = alpha_roots.size();
    // A default folder stays: it is looked in whether listed or not.
    std::erase_if(alpha_roots, [&](const std::filesystem::path &root) {
        return root_name(root) == name &&
               std::none_of(
                   defaults.begin(), defaults.end(),
                   [&](const auto &d) { return same_folder(root, d); });
    });
    if (alpha_roots.size() == before)
        return;
    save_alpha_roots();
    alpha_browser_folder.clear();
    rescan_alpha_library();
    say("Removed " + name + " from the alpha library (the files stay)");
}

void Viewport::rescan_alpha_library() {
    load_alpha_roots();
    std::vector<std::filesystem::path> roots = alpha_roots;
    std::error_code ec;
    const auto defaults = default_alpha_roots();
    alpha_removable_roots.clear();
    for (const auto &root : alpha_roots)
        if (std::none_of(defaults.begin(), defaults.end(),
                         [&](const auto &d) { return same_folder(root, d); }))
            alpha_removable_roots.push_back(root_name(root));
    for (const auto &fixed : defaults)
        if (std::none_of(roots.begin(), roots.end(),
                         [&](const auto &r) { return same_folder(r, fixed); }))
            roots.push_back(fixed);
    std::vector<AlphaEntry> found;
    for (const auto &root : roots) {
        const auto label = root_name(root);
        for (std::filesystem::recursive_directory_iterator
                 it(root,
                    std::filesystem::directory_options::skip_permission_denied,
                    ec),
             end;
             !ec && it != end && found.size() < kLibraryLimit;
             it.increment(ec)) {
            if (it->is_directory(ec)) {
                if (is_preview_folder(it->path()))
                    it.disable_recursion_pending();
                continue;
            }
            if (!is_brush_image(it->path()) || !it->is_regular_file(ec))
                continue;
            AlphaEntry entry;
            entry.name = it->path().stem().string();
            entry.path = it->path();
            const auto relative =
                std::filesystem::relative(it->path().parent_path(), root, ec);
            entry.folder = label;
            if (!ec && relative != ".")
                entry.folder += "/" + relative.generic_string();
            ec.clear();
            found.push_back(std::move(entry));
        }
        ec.clear();
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) {
        return a.folder != b.folder ? a.folder < b.folder : a.name < b.name;
    });
    alpha_entries = std::move(found);
    alpha_browser_stale = true;
}

std::vector<std::size_t> Viewport::alpha_browser_shown() {
    std::vector<std::size_t> out;
    for (std::size_t i = 0;
         i < alpha_entries.size() && out.size() < kShownLimit; ++i) {
        const auto &entry = alpha_entries[i];
        if (!alpha_browser_folder.empty() &&
            entry.folder != alpha_browser_folder &&
            entry.folder.rfind(alpha_browser_folder + "/", 0) != 0)
            continue;
        if (!alpha_browser_search.empty() &&
            !contains_text(entry.name, alpha_browser_search) &&
            !contains_text(entry.folder, alpha_browser_search))
            continue;
        out.push_back(i);
    }
    return out;
}

void Viewport::open_alpha_browser(bool open, bool stencil) {
    if (open)
        alpha_browser_stencil = stencil;
    if (open == alpha_browser_open)
        return;
    alpha_browser_open = open;
    if (open) {
        // Files added by hand since the last look show up.
        rescan_alpha_library();
        alpha_browser_scroll = 0.F;
        browser_open = false;
        material_library_open = false;
        open_stamp_browser(false);
        formwright_sdl::start_text_input();
    } else {
        if (alpha_browser_job)
            alpha_browser_job->cancel = true;
        alpha_browser_job.reset();
        formwright_sdl::stop_text_input();
    }
}

// Starts the shown images' thumbnails on a worker. Each lands in the atlas
// as it is done; the panel uploads what has landed once a frame.
void Viewport::rebuild_alpha_browser() {
    if (alpha_browser_job)
        alpha_browser_job->cancel = true;
    const auto shown = alpha_browser_shown();
    const int size =
        std::clamp(static_cast<int>(std::lround(kCell * ui_scale)), 48, 320);
    alpha_browser_thumb_size = size;
    alpha_browser_stale = false;
    auto job = std::make_shared<AlphaThumbJob>();
    job->size = size;
    for (const auto i : shown)
        job->paths.push_back(alpha_entries[i].path);
    const int rows =
        std::max(1, static_cast<int>((job->paths.size() + kAtlasColumns - 1) /
                                     kAtlasColumns));
    job->width = kAtlasColumns * size;
    job->height = rows * size;
    job->rgba.assign(static_cast<std::size_t>(job->width) *
                         static_cast<std::size_t>(job->height) * 4,
                     0);
    alpha_browser_job = job;
    alpha_browser_atlas_paths = job->paths;
    alpha_browser_atlas_rows = rows;
    alpha_browser_uploaded = static_cast<std::size_t>(-1);
    std::thread([job] {
        for (std::size_t i = 0; i < job->paths.size() && !job->cancel; ++i) {
            std::vector<std::uint8_t> thumb;
            try {
                thumb = alpha_thumbnail(job->paths[i], job->size);
            } catch (const std::exception &) {
                // Unreadable: a dim red square says so.
                thumb.assign(
                    std::size_t(job->size) * std::size_t(job->size) * 4, 0);
                for (std::size_t k = 0; k < thumb.size(); k += 4) {
                    thumb[k] = 70;
                    thumb[k + 3] = 255;
                }
            }
            {
                const std::lock_guard guard(job->lock);
                const int ox = static_cast<int>(i % kAtlasColumns) * job->size;
                const int oy = static_cast<int>(i / kAtlasColumns) * job->size;
                for (int y = 0; y < job->size; ++y)
                    std::copy_n(
                        thumb.data() +
                            std::size_t(y) * std::size_t(job->size) * 4,
                        std::size_t(job->size) * 4,
                        job->rgba.data() +
                            (std::size_t(oy + y) * std::size_t(job->width) +
                             std::size_t(ox)) *
                                4);
            }
            job->done = i + 1;
        }
    }).detach();
}

void Viewport::collect_alpha_browser() {
    const auto job = alpha_browser_job;
    if (!job)
        return;
    const std::size_t done = job->done;
    if (done == alpha_browser_uploaded)
        return;
    if (alpha_browser_atlas == 0)
        glGenTextures(1, &alpha_browser_atlas);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, alpha_browser_atlas);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    {
        const std::lock_guard guard(job->lock);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, job->width, job->height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, job->rgba.data());
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    alpha_browser_uploaded = done;
}

// One derivation of where everything is, for the draw and the hit test.
// title_y: the title; credit_y: the Alpha / Stencil row; footer_y: the
// folder buttons.
Viewport::StampBrowserLayout Viewport::alpha_browser_layout() {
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
    out.credit_y = y; // Load as: Alpha | Stencil
    y += kRow;
    out.search_y = y;
    y += kRow + 4.F;
    std::vector<std::string> folders{""};
    for (const auto &entry : alpha_entries) {
        // The root itself, then each folder with an image in it.
        const auto root = entry.folder.substr(0, entry.folder.find('/'));
        for (const auto &f : {root, entry.folder})
            if (std::find(folders.begin(), folders.end(), f) == folders.end())
                folders.push_back(f);
    }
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
    float gy = y - alpha_browser_scroll;
    const auto shown = alpha_browser_shown();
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
    out.footer_y = gy;
    const float content = gy + alpha_browser_scroll + kRow + kPad - out.y;
    out.h = std::min(content, bottom - out.y);
    const float most = std::max(0.F, content - out.h);
    if (alpha_browser_scroll > most) {
        alpha_browser_scroll = most;
        return alpha_browser_layout();
    }
    out.footer_y = std::min(out.footer_y, out.y + out.h - kRow - kPad + 4.F);
    return out;
}

void Viewport::draw_alpha_browser(std::vector<UiVertex> &ui) {
    if (!alpha_browser_open)
        return;
    if (!paint.painting() && !sculpt_on) {
        open_alpha_browser(false);
        return;
    }
    const int size =
        std::clamp(static_cast<int>(std::lround(kCell * ui_scale)), 48, 320);
    if (alpha_browser_stale || size != alpha_browser_thumb_size)
        rebuild_alpha_browser();
    collect_alpha_browser();
    const auto box = alpha_browser_layout();
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 8.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.92F, 2.F);
    ui_text(ui, box.x + kPad, box.title_y + 4.F, "Alpha library", kFg.r, kFg.g,
            kFg.b);
    ui_text(ui, box.x + box.w - kPad - text_width("Esc closes", 0.72F),
            box.title_y + 6.F, "Esc closes", kMuted.r, kMuted.g, kMuted.b, 1.F,
            0.72F);
    // Load as: Alpha | Stencil.
    {
        ui_text(ui, box.x + kPad, box.credit_y + 4.F, "Click loads as",
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.8F);
        float cx = box.x + kPad + text_width("Click loads as", 0.8F) + 12.F;
        for (const bool stencil : {false, true}) {
            const char *label = stencil ? "Stencil" : "Alpha";
            const float cw = text_width(label, 0.8F) + 20.F;
            const bool on = alpha_browser_stencil == stencil;
            ui_round_rect(ui, cx, box.credit_y, cw, kChipH, 12.F,
                          on ? kAccent.r : kFg.r, on ? kAccent.g : kFg.g,
                          on ? kAccent.b : kFg.b, on ? 0.35F : 0.08F);
            ui_text(ui, cx + 10.F, box.credit_y + 3.F, label, kFg.r, kFg.g,
                    kFg.b, 1.F, 0.8F);
            cx += cw + 6.F;
        }
    }
    ui_round_rect(ui, box.x + kPad, box.search_y, box.w - kPad * 2.F,
                  kRow - 4.F, 5.F, kFg.r, kFg.g, kFg.b, 0.07F);
    const bool typed = !alpha_browser_search.empty();
    const bool caret = (formwright_sdl::ticks() / 530U) % 2U == 0U;
    ui_text(ui, box.x + kPad + 8.F, box.search_y + 3.F,
            typed ? alpha_browser_search + (caret ? "|" : "")
                  : std::string("Type to search names and folders"),
            typed ? kFg.r : kMuted.r, typed ? kFg.g : kMuted.g,
            typed ? kFg.b : kMuted.b, 1.F, 0.85F);
    for (const auto &chip : box.chips) {
        const bool on = chip.folder == alpha_browser_folder;
        ui_round_rect(ui, chip.x, chip.y, chip.w, kChipH, 12.F,
                      on ? kAccent.r : kFg.r, on ? kAccent.g : kFg.g,
                      on ? kAccent.b : kFg.b, on ? 0.35F : 0.08F);
        ui_text(ui, chip.x + 10.F, chip.y + 3.F,
                clip_text(chip.folder.empty() ? "All" : chip.folder,
                          chip.w - 14.F, 0.8F),
                kFg.r, kFg.g, kFg.b, 1.F, 0.8F);
    }
    const float top = box.grid_top, bottom = box.footer_y - 4.F;
    const std::size_t done =
        alpha_browser_job ? std::min<std::size_t>(alpha_browser_job->done,
                                                  alpha_browser_uploaded)
                          : 0;
    const float du = 1.F / static_cast<float>(kAtlasColumns);
    const float dv = 1.F / static_cast<float>(alpha_browser_atlas_rows);
    if (box.cells.empty())
        ui_text(ui, box.x + kPad, top + 6.F,
                alpha_roots.empty() && alpha_entries.empty()
                    ? "No folders yet: Add folder... below, e.g. your alpha "
                      "packs' folder."
                    : "No image matches.",
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.85F);
    for (std::size_t k = 0; k < box.cells.size(); ++k) {
        const auto &cell = box.cells[k];
        if (cell.y < top || cell.y + kCell + kLabelH > bottom)
            continue;
        const auto &entry = alpha_entries[cell.index];
        const auto &in_use =
            alpha_browser_stencil ? paint_stencil_path : paint_alpha_path;
        const bool chosen =
            !in_use.empty() && std::filesystem::path(in_use) == entry.path;
        ui_round_rect(ui, cell.x - 3.F, cell.y - 3.F, kCell + 6.F,
                      kCell + kLabelH + 4.F, 6.F, chosen ? kAccent.r : kFg.r,
                      chosen ? kAccent.g : kFg.g, chosen ? kAccent.b : kFg.b,
                      chosen ? 0.30F : 0.05F);
        // Cells and the atlas follow the same order, so cell k is slot k.
        if (alpha_browser_atlas != 0 && k < done &&
            k < alpha_browser_atlas_paths.size() &&
            alpha_browser_atlas_paths[k] == entry.path) {
            const float u0 = static_cast<float>(k % kAtlasColumns) * du;
            const float v0 = static_cast<float>(k / kAtlasColumns) * dv;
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
            ui_text(ui, cell.x + 8.F, cell.y + kCell * 0.5F - 8.F, "...",
                    kMuted.r, kMuted.g, kMuted.b, 1.F, 0.72F);
        }
        ui_text(ui, cell.x, cell.y + kCell + 1.F,
                clip_text(entry.name, kCell, 0.72F), kFgSecondary.r,
                kFgSecondary.g, kFgSecondary.b, 1.F, 0.72F);
    }
    // Add folder... | Remove (the chosen root, unless it is a default).
    const bool root_chosen =
        !alpha_browser_folder.empty() &&
        alpha_browser_folder.find('/') == std::string::npos &&
        std::find(alpha_removable_roots.begin(), alpha_removable_roots.end(),
                  alpha_browser_folder) != alpha_removable_roots.end();
    const float half = (box.w - kPad * 2.F - 8.F) * 0.5F;
    ui_round_rect(ui, box.x + kPad, box.footer_y, half, kRow - 4.F, 6.F,
                  kAccent.r, kAccent.g, kAccent.b, 0.22F);
    ui_text(ui, box.x + kPad + 10.F, box.footer_y + 3.F, "Add folder...",
            kFg.r, kFg.g, kFg.b, 1.F, 0.85F);
    if (root_chosen) {
        ui_round_rect(ui, box.x + kPad + half + 8.F, box.footer_y, half,
                      kRow - 4.F, 6.F, kFg.r, kFg.g, kFg.b, 0.08F);
        ui_text(
            ui, box.x + kPad + half + 18.F, box.footer_y + 3.F,
            clip_text("Remove " + alpha_browser_folder, half - 20.F, 0.85F),
            kFg.r, kFg.g, kFg.b, 1.F, 0.85F);
    }
}

bool Viewport::alpha_browser_event(const SDL_Event &event) {
    if (!alpha_browser_open)
        return false;
    if (event.type == SDL_TEXTINPUT) {
        if (alpha_browser_search.size() < 64) {
            alpha_browser_search += event.text.text;
            alpha_browser_stale = true;
            alpha_browser_scroll = 0.F;
        }
        return true;
    }
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        if (key == SDLK_ESCAPE) {
            if (!alpha_browser_search.empty()) {
                alpha_browser_search.clear();
                alpha_browser_stale = true;
            } else {
                open_alpha_browser(false);
            }
            return true;
        }
        if (key == SDLK_BACKSPACE) {
            if (!alpha_browser_search.empty()) {
                do
                    alpha_browser_search.pop_back();
                while (
                    !alpha_browser_search.empty() &&
                    (static_cast<unsigned char>(alpha_browser_search.back()) &
                     0xC0U) == 0x80U);
                alpha_browser_stale = true;
            }
            return true;
        }
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            const auto shown = alpha_browser_shown();
            if (!shown.empty()) {
                try {
                    load_brush_image_file(alpha_entries[shown.front()].path,
                                          alpha_browser_stencil);
                } catch (const std::exception &error) {
                    say(std::string("Could not load it: ") + error.what());
                }
            }
            return true;
        }
        const bool plain = (formwright_sdl::key_mod(event) &
                            (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) == 0;
        return plain && key >= 32 && key < 127;
    }
    if (event.type == SDL_MOUSEWHEEL) {
        int sx{}, sy{}, bx{}, by{};
        formwright_sdl::wheel_position(event, &sx, &sy);
        scale_mouse(sx, sy, bx, by);
        const auto box = alpha_browser_layout();
        if (static_cast<float>(bx) < box.x ||
            static_cast<float>(bx) > box.x + box.w ||
            static_cast<float>(by) < box.y ||
            static_cast<float>(by) > box.y + box.h)
            return false;
        alpha_browser_scroll = std::max(
            0.F, alpha_browser_scroll - formwright_sdl::wheel_y(event) * 60.F);
        return true;
    }
    if (event.type == SDL_MOUSEMOTION) {
        // Over the library, nothing underneath is hovered: its tooltips
        // showed through the panel.
        int mx{}, my{};
        scale_mouse(formwright_sdl::motion_x(event),
                    formwright_sdl::motion_y(event), mx, my);
        const auto box = alpha_browser_layout();
        const bool inside = float(mx) >= box.x && float(mx) <= box.x + box.w &&
                            float(my) >= box.y && float(my) <= box.y + box.h;
        if (inside)
            workspace_pointer = {-1e6F, -1e6F};
        return inside;
    }
    if (event.type != SDL_MOUSEBUTTONDOWN)
        return false;
    int mx{}, my{};
    scale_mouse(formwright_sdl::button_x(event),
                formwright_sdl::button_y(event), mx, my);
    const float px = static_cast<float>(mx), py = static_cast<float>(my);
    const auto box = alpha_browser_layout();
    if (px < box.x || px > box.x + box.w || py < box.y || py > box.y + box.h) {
        // A press outside closes it and is not also a stroke.
        if (event.button.button == SDL_BUTTON_LEFT) {
            open_alpha_browser(false);
            return true;
        }
        return false;
    }
    if (event.button.button != SDL_BUTTON_LEFT)
        return true;
    if (py >= box.credit_y && py <= box.credit_y + kChipH) {
        float cx = box.x + kPad + text_width("Click loads as", 0.8F) + 12.F;
        for (const bool stencil : {false, true}) {
            const float cw =
                text_width(stencil ? "Stencil" : "Alpha", 0.8F) + 20.F;
            if (px >= cx && px <= cx + cw)
                alpha_browser_stencil = stencil;
            cx += cw + 6.F;
        }
        return true;
    }
    for (const auto &chip : box.chips)
        if (px >= chip.x && px <= chip.x + chip.w && py >= chip.y &&
            py <= chip.y + kChipH) {
            alpha_browser_folder = chip.folder;
            alpha_browser_stale = true;
            alpha_browser_scroll = 0.F;
            return true;
        }
    if (py >= box.footer_y && py <= box.footer_y + kRow) {
        const float half = (box.w - kPad * 2.F - 8.F) * 0.5F;
        if (px <= box.x + kPad + half) {
            const auto folder = ask_for_folder("Add a folder of alphas");
            if (!folder.empty())
                add_alpha_root(folder);
        } else if (!alpha_browser_folder.empty() &&
                   alpha_browser_folder.find('/') == std::string::npos) {
            remove_alpha_root(alpha_browser_folder);
        }
        return true;
    }
    for (const auto &cell : box.cells)
        if (px >= cell.x && px <= cell.x + kCell && py >= cell.y &&
            py <= cell.y + kCell + kLabelH && cell.y >= box.grid_top &&
            cell.y + kCell + kLabelH <= box.footer_y) {
            // Stays open, so alphas can be tried one after another.
            try {
                load_brush_image_file(alpha_entries[cell.index].path,
                                      alpha_browser_stencil);
            } catch (const std::exception &error) {
                say(std::string("Could not load it: ") + error.what());
            }
            return true;
        }
    return true;
}

} // namespace formwright_viewport
