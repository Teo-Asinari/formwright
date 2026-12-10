// The brush material library: every brush material in a folding category
// tree, Favourites and Recent first, with type-to-search and a hover card
// that spells out the material's channels and what it is for. It floats
// beside the panels like the alpha library; a click applies a material and
// leaves the library open, so materials can be tried one after another.

#include "viewport_app.hpp"

#include "dcc/texture_set.hpp"
#include "dcc/voxel_smart_material.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <tuple>

namespace formwright_viewport {

namespace {
constexpr float kWidth = 400.F;
constexpr float kPad = 14.F;
constexpr float kRow = 30.F;
constexpr float kHeadH = 28.F;
constexpr float kItemH = 68.F;
constexpr float kSphere = 60.F;
constexpr float kIndent = 16.F;
constexpr float kStarW = 28.F;
constexpr float kCardW = 300.F;
constexpr std::size_t kRecentLimit = 8;
constexpr const char *kFavourites = "#favourites";
constexpr const char *kRecent = "#recent";
// Closed until opened: no leading #.
constexpr const char *kSmart = "!smart";
const Rgb kStarGold = rgb8(242, 196, 72);

std::filesystem::path marks_path() {
    return user_settings_path("material_marks.txt");
}

// A procedural library material is listed as "Library: Rusted steel"; the
// tree already says it is patterned.
std::string shown_name(const dcc::BrushMaterial &m) {
    constexpr std::string_view prefix = "Library: ";
    return m.name.starts_with(prefix) ? m.name.substr(prefix.size()) : m.name;
}

std::string parent_of(const std::string &path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string leaf_of(const std::string &path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// A five-pointed star, as a fan of ten triangles.
void ui_star(std::vector<UiVertex> &ui, float cx, float cy, float radius,
             Rgb tint, float alpha) {
    std::array<std::array<float, 2>, 10> rim{};
    for (std::size_t k = 0; k < rim.size(); ++k) {
        const float r = k % 2 == 0 ? radius : radius * 0.45F;
        const float a = -1.5707963F + static_cast<float>(k) * 0.6283185F;
        rim[k] = {cx + r * std::cos(a), cy + r * std::sin(a)};
    }
    for (std::size_t k = 0; k < rim.size(); ++k) {
        const auto &a = rim[k];
        const auto &b = rim[(k + 1) % rim.size()];
        ui_triangle(ui, cx, cy, a[0], a[1], b[0], b[1], tint, alpha);
    }
}

std::string hex_colour(const std::array<float, 3> &c) {
    char text[8];
    const auto byte = [](float v) {
        return static_cast<int>(std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
    };
    std::snprintf(text, sizeof text, "#%02X%02X%02X", byte(c[0]), byte(c[1]),
                  byte(c[2]));
    return text;
}

std::string fixed(float v, int digits = 2) {
    char text[32];
    std::snprintf(text, sizeof text, "%.*f", digits, static_cast<double>(v));
    return text;
}

// One cell of brush_preview_atlas, drawn as a textured quad (UI mode 10).
void ui_sphere(std::vector<UiVertex> &ui, std::size_t cell, std::size_t count,
               float x0, float y0, float size) {
    const float du = 1.F / static_cast<float>(kBrushPreviewColumns);
    const auto rows = std::max<std::size_t>(
        1, (count + kBrushPreviewColumns - 1) / kBrushPreviewColumns);
    const float dv = 1.F / static_cast<float>(rows);
    const float u0 = static_cast<float>(cell % kBrushPreviewColumns) * du;
    const float v0 = static_cast<float>(cell / kBrushPreviewColumns) * dv;
    const UiVertex q[6] = {
        {x0, y0, u0, v0, 1, 1, 1, 1, 10},
        {x0 + size, y0, u0 + du, v0, 1, 1, 1, 1, 10},
        {x0 + size, y0 + size, u0 + du, v0 + dv, 1, 1, 1, 1, 10},
        {x0, y0, u0, v0, 1, 1, 1, 1, 10},
        {x0 + size, y0 + size, u0 + du, v0 + dv, 1, 1, 1, 1, 10},
        {x0, y0 + size, u0, v0 + dv, 1, 1, 1, 1, 10},
    };
    ui.insert(ui.end(), q, q + 6);
}
} // namespace

void Viewport::load_material_marks() {
    if (material_marks_loaded)
        return;
    material_marks_loaded = true;
    std::ifstream in(marks_path(), std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const auto tab = line.find('\t');
        if (tab == std::string::npos || tab + 1 >= line.size())
            continue;
        const auto kind = line.substr(0, tab);
        auto name = line.substr(tab + 1);
        if (kind != "favourite" && kind != "recent")
            continue;
        auto &list =
            kind == "favourite" ? material_favourites : material_recent;
        if (std::find(list.begin(), list.end(), name) == list.end())
            list.push_back(std::move(name));
    }
    if (material_recent.size() > kRecentLimit)
        material_recent.resize(kRecentLimit);
}

void Viewport::save_material_marks() const {
    const auto path = marks_path();
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (const auto &name : material_favourites)
        out << "favourite\t" << name << '\n';
    for (const auto &name : material_recent)
        out << "recent\t" << name << '\n';
}

void Viewport::note_recent_material(const std::string &name) {
    load_material_marks();
    if (!material_recent.empty() && material_recent.front() == name)
        return;
    std::erase(material_recent, name);
    material_recent.insert(material_recent.begin(), name);
    if (material_recent.size() > kRecentLimit)
        material_recent.resize(kRecentLimit);
    save_material_marks();
}

void Viewport::toggle_favourite_material(const std::string &name) {
    load_material_marks();
    const auto it = std::find(material_favourites.begin(),
                              material_favourites.end(), name);
    if (it != material_favourites.end()) {
        material_favourites.erase(it);
        say("Removed " + name + " from Favourites");
    } else {
        material_favourites.push_back(name);
        say("Added " + name + " to Favourites");
    }
    save_material_marks();
}

bool Viewport::material_library_folder_open(const std::string &path) const {
    const bool toggled = std::find(material_library_toggled.begin(),
                                   material_library_toggled.end(),
                                   path) != material_library_toggled.end();
    const bool open_by_default = path.starts_with('#');
    return open_by_default != toggled;
}

void Viewport::open_material_library(bool open) {
    if (open == material_library_open)
        return;
    material_library_open = open;
    if (open) {
        ensure_brush_materials();
        load_material_marks();
        open_alpha_browser(false);
        open_stamp_browser(false);
        browser_open = false;
        material_library_scroll = 0.F;
        // The current material's folders open, so the tree starts where
        // the brush is.
        if (brush_material_index >= 0 &&
            static_cast<std::size_t>(brush_material_index) <
                brush_materials.size()) {
            auto path =
                brush_materials[static_cast<std::size_t>(brush_material_index)]
                    .category;
            for (; !path.empty(); path = parent_of(path))
                if (!material_library_folder_open(path))
                    material_library_toggled.push_back(path);
        }
        formwright_sdl::start_text_input();
    } else {
        material_library_mx = material_library_my = -1e6F;
        formwright_sdl::stop_text_input();
    }
}

// One derivation of where everything is, for the draw and the hit test.
Viewport::MaterialLibraryLayout Viewport::material_library_layout() {
    int w{}, h{};
    drawable_size(w, h);
    MaterialLibraryLayout out;
    out.w = kWidth;
    out.x = dock_x(out.w, 16.F, static_cast<float>(w));
    out.y = 56.F;
    const float bottom = static_cast<float>(h) - kStatusH - 8.F;
    out.title_y = out.y + kPad;
    out.search_y = out.title_y + kRow;
    out.list_top = out.search_y + kRow + 4.F;
    float y = out.list_top - material_library_scroll;
    const bool filtering = !material_library_search.empty();
    const auto add_heading = [&](const std::string &path, std::string label,
                                 int depth, std::size_t count) {
        const bool open = filtering || material_library_folder_open(path);
        MaterialLibraryRow row;
        row.heading = true;
        row.path = path;
        row.label = std::move(label);
        row.depth = depth;
        row.count = count;
        row.open = open;
        row.y = y;
        row.h = kHeadH;
        out.rows.push_back(std::move(row));
        y += kHeadH;
        return open;
    };
    const auto add_material = [&](std::size_t i, int depth) {
        MaterialLibraryRow row;
        row.index = static_cast<int>(i);
        row.label = shown_name(brush_materials[i]);
        row.depth = depth;
        row.y = y;
        row.h = kItemH;
        out.rows.push_back(std::move(row));
        y += kItemH;
    };
    const auto find_name = [&](const std::string &name) {
        for (std::size_t i = 0; i < brush_materials.size(); ++i)
            if (brush_materials[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    if (!filtering) {
        for (const auto &[path, label, names] :
             {std::tuple{kFavourites, "Favourites", &material_favourites},
              std::tuple{kRecent, "Recent", &material_recent}}) {
            std::vector<std::size_t> found;
            for (const auto &name : *names)
                if (const int i = find_name(name); i >= 0)
                    found.push_back(static_cast<std::size_t>(i));
            if (found.empty())
                continue;
            if (add_heading(path, label, 0, found.size()))
                for (const auto i : found)
                    add_material(i, 1);
        }
    }
    // Smart materials: layered looks whose wear and dirt follow the form.
    {
        std::vector<std::size_t> found;
        for (std::size_t k = 0; k < smart_entries.size(); ++k) {
            const auto &entry = smart_entries[k];
            dcc::BrushMaterial probe;
            probe.name = entry.name;
            probe.category = "Smart materials";
            probe.uses = "smart layered wear dirt";
            probe.tags = entry.layers;
            if (dcc::brush_material_matches(probe, material_library_search))
                found.push_back(k);
        }
        if (!found.empty() &&
            add_heading(kSmart, "Smart materials (wear and dirt)", 0,
                        found.size()))
            for (const auto k : found) {
                MaterialLibraryRow row;
                row.smart = static_cast<int>(k);
                row.label = smart_entries[k].name;
                row.depth = 1;
                row.y = y;
                row.h = kItemH;
                out.rows.push_back(std::move(row));
                y += kItemH;
            }
    }
    // The tree: each category path and every folder above it, with its
    // material count; materials sit in their exact folder.
    std::map<std::string, std::size_t> totals;
    std::map<std::string, std::vector<std::size_t>> items;
    for (std::size_t i = 0; i < brush_materials.size(); ++i) {
        const auto &m = brush_materials[i];
        if (!dcc::brush_material_matches(m, material_library_search))
            continue;
        const std::string path =
            m.category.empty() ? std::string(dcc::kYourMaterials) : m.category;
        items[path].push_back(i);
        for (auto p = path; !p.empty(); p = parent_of(p))
            ++totals[p];
    }
    const auto walk = [&](const auto &self, const std::string &parent,
                          int depth) -> void {
        std::vector<std::string> children;
        for (const auto &[path, count] : totals)
            if (parent_of(path) == parent)
                children.push_back(path);
        // The user's own first; the rest alphabetically (the map's order).
        std::stable_partition(
            children.begin(), children.end(),
            [](const std::string &p) { return p == dcc::kYourMaterials; });
        for (const auto &path : children) {
            if (!add_heading(path, leaf_of(path), depth, totals[path]))
                continue;
            if (const auto it = items.find(path); it != items.end())
                for (const auto i : it->second)
                    add_material(i, depth + 1);
            self(self, path, depth + 1);
        }
    };
    walk(walk, "", 0);
    // The footer under the list: Re-apply (when the sculpt remembers a
    // smart material), then Import texture folder...
    const bool reapply =
        !remembered_smart_material().empty() && sculpt_on && !surface_mode;
    const float footer = kRow + (reapply ? kRow : 0.F);
    const float content =
        y + material_library_scroll + 8.F + footer + kPad - out.y;
    out.h = std::min(content, bottom - out.y);
    out.footer_y = out.y + out.h - kPad - (kRow - 4.F);
    out.reapply_y = reapply ? out.footer_y - kRow : -1.F;
    out.list_bottom = (reapply ? out.reapply_y : out.footer_y) - 8.F;
    const float most = std::max(0.F, content - out.h);
    if (material_library_scroll > most) {
        material_library_scroll = most;
        return material_library_layout();
    }
    return out;
}

void Viewport::draw_material_library(std::vector<UiVertex> &ui) {
    if (!material_library_open)
        return;
    if (!paint.painting() && !sculpt_on) {
        open_material_library(false);
        return;
    }
    ensure_brush_materials();
    ensure_brush_preview_atlas();
    const auto box = material_library_layout();
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 8.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.94F, 2.F);
    ui_text(ui, box.x + kPad, box.title_y + 4.F, "Materials", kFg.r, kFg.g,
            kFg.b);
    const std::string help = "Right-click: favourite   Esc closes";
    ui_text(ui, box.x + box.w - kPad - text_width(help, 0.72F),
            box.title_y + 6.F, help, kMuted.r, kMuted.g, kMuted.b, 1.F, 0.72F);
    ui_round_rect(ui, box.x + kPad, box.search_y, box.w - kPad * 2.F,
                  kRow - 4.F, 5.F, kFg.r, kFg.g, kFg.b, 0.07F);
    const bool typed = !material_library_search.empty();
    const bool caret = (formwright_sdl::ticks() / 530U) % 2U == 0U;
    ui_text(ui, box.x + kPad + 8.F, box.search_y + 3.F,
            typed ? material_library_search + (caret ? "|" : "")
                  : std::string("Type to search names, uses and tags"),
            typed ? kFg.r : kMuted.r, typed ? kFg.g : kMuted.g,
            typed ? kFg.b : kMuted.b, 1.F, 0.85F);
    {
        const bool over_import =
            material_library_mx >= box.x + kPad &&
            material_library_mx <= box.x + box.w - kPad &&
            material_library_my >= box.footer_y &&
            material_library_my <= box.footer_y + kRow - 4.F;
        ui_round_rect(ui, box.x + kPad, box.footer_y, box.w - kPad * 2.F,
                      kRow - 4.F, 6.F, kAccent.r, kAccent.g, kAccent.b,
                      over_import ? 0.34F : 0.22F);
        ui_text(ui, box.x + kPad + 10.F, box.footer_y + 3.F,
                "Import texture folder...", kFg.r, kFg.g, kFg.b, 1.F, 0.85F);
    }
    if (box.reapply_y >= 0.F) {
        const bool over = material_library_mx >= box.x + kPad &&
                          material_library_mx <= box.x + box.w - kPad &&
                          material_library_my >= box.reapply_y &&
                          material_library_my <= box.reapply_y + kRow - 4.F;
        ui_round_rect(ui, box.x + kPad, box.reapply_y, box.w - kPad * 2.F,
                      kRow - 4.F, 6.F, kFg.r, kFg.g, kFg.b,
                      over ? 0.14F : 0.08F);
        std::string label;
        if (voxel_smart_job) {
            label = "Laying " + voxel_smart_job->name + "...";
        } else {
            const auto path = remembered_smart_material();
            label = "Re-apply " + path.stem().string();
            for (const auto &entry : smart_entries)
                if (entry.path == path)
                    label = "Re-apply " + entry.name + " to the new form";
        }
        ui_text(ui, box.x + kPad + 10.F, box.reapply_y + 3.F,
                clip_text(label, box.w - kPad * 2.F - 20.F, 0.85F), kFg.r,
                kFg.g, kFg.b, 1.F, 0.85F);
    }
    if (box.rows.empty())
        ui_text(ui, box.x + kPad, box.list_top + 6.F, "No material matches.",
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.85F);
    const float mx = material_library_mx, my = material_library_my;
    const MaterialLibraryRow *hovered = nullptr;
    for (const auto &row : box.rows) {
        if (row.y < box.list_top || row.y + row.h > box.list_bottom)
            continue;
        const float x = box.x + kPad + static_cast<float>(row.depth) * kIndent;
        const float right = box.x + box.w - kPad;
        const bool over = mx >= box.x + kPad && mx <= right && my >= row.y &&
                          my < row.y + row.h;
        if (row.heading) {
            if (over)
                ui_round_rect(ui, x - 4.F, row.y + 1.F, right - x + 4.F,
                              row.h - 2.F, 5.F, kFg.r, kFg.g, kFg.b, 0.06F);
            ui_chevron(ui, x + 6.F, row.y + row.h * 0.5F, row.open, kMuted);
            const bool special = row.path.starts_with('#');
            if (row.path == kFavourites)
                ui_star(ui, x + 24.F, row.y + row.h * 0.5F, 6.F, kStarGold,
                        1.F);
            const float lx = x + (row.path == kFavourites ? 36.F : 18.F);
            ui_text(ui, lx, row.y + 5.F, row.label,
                    special ? kFg.r : kFgSecondary.r,
                    special ? kFg.g : kFgSecondary.g,
                    special ? kFg.b : kFgSecondary.b, 1.F, 0.85F);
            const auto count = std::to_string(row.count);
            ui_text(ui, right - text_width(count, 0.72F) - 4.F, row.y + 7.F,
                    count, kMuted.r, kMuted.g, kMuted.b, 1.F, 0.72F);
            continue;
        }
        if (row.smart >= 0) {
            const auto k = static_cast<std::size_t>(row.smart);
            const auto &entry = smart_entries[k];
            const bool laid = remembered_smart_material() == entry.path;
            if (laid || over)
                ui_round_rect(ui, x - 4.F, row.y + 1.F, right - x + 4.F,
                              row.h - 2.F, 6.F, laid ? kAccent.r : kFg.r,
                              laid ? kAccent.g : kFg.g,
                              laid ? kAccent.b : kFg.b, laid ? 0.28F : 0.06F);
            if (over)
                hovered = &row;
            const auto cell = brush_materials.size() + k;
            if (brush_preview_atlas != 0 && cell < brush_preview_count)
                ui_sphere(ui, cell, brush_preview_count, x,
                          row.y + (row.h - kSphere) * 0.5F, kSphere);
            const float text_x = x + kSphere + 10.F;
            const float text_w = right - text_x - 4.F;
            ui_text(ui, text_x, row.y + row.h * 0.5F - 18.F,
                    clip_text(row.label, text_w, 0.88F), kFg.r, kFg.g, kFg.b,
                    1.F, 0.88F);
            std::string layers;
            for (const auto &name : entry.layers)
                layers += (layers.empty() ? "" : ", ") + name;
            ui_text(ui, text_x, row.y + row.h * 0.5F + 1.F,
                    clip_text("Layers: " + layers, text_w, 0.7F), kMuted.r,
                    kMuted.g, kMuted.b, 1.F, 0.7F);
            continue;
        }
        const auto index = static_cast<std::size_t>(row.index);
        const auto &m = brush_materials[index];
        const bool current = row.index == brush_material_index;
        if (current || over)
            ui_round_rect(
                ui, x - 4.F, row.y + 1.F, right - x + 4.F, row.h - 2.F, 6.F,
                current ? kAccent.r : kFg.r, current ? kAccent.g : kFg.g,
                current ? kAccent.b : kFg.b, current ? 0.28F : 0.06F);
        if (over)
            hovered = &row;
        if (brush_preview_atlas != 0 && index < brush_preview_count)
            ui_sphere(ui, index, brush_preview_count, x,
                      row.y + (row.h - kSphere) * 0.5F, kSphere);
        const float text_x = x + kSphere + 10.F;
        const float text_w = right - kStarW - text_x - 4.F;
        ui_text(ui, text_x, row.y + row.h * 0.5F - 18.F,
                clip_text(row.label, text_w, 0.88F), kFg.r, kFg.g, kFg.b, 1.F,
                0.88F);
        const bool patterned = index < brush_material_patterns.size() &&
                               brush_material_patterns[index] > 0;
        std::string note = m.uses;
        if (patterned)
            note = "Patterned. " + note;
        ui_text(ui, text_x, row.y + row.h * 0.5F + 1.F,
                clip_text(note, text_w, 0.7F), kMuted.r, kMuted.g, kMuted.b,
                1.F, 0.7F);
        const bool favourite =
            std::find(material_favourites.begin(), material_favourites.end(),
                      m.name) != material_favourites.end();
        const bool over_star = over && mx >= right - kStarW;
        if (favourite || over)
            ui_star(ui, right - kStarW * 0.5F, row.y + row.h * 0.5F, 7.F,
                    favourite ? kStarGold : kFg,
                    favourite ? 1.F : (over_star ? 0.55F : 0.2F));
    }
    if (hovered == nullptr)
        return;
    if (hovered->smart >= 0) {
        const auto k = static_cast<std::size_t>(hovered->smart);
        const auto &entry = smart_entries[k];
        int sw{}, sh{};
        drawable_size(sw, sh);
        const float card_x = box.x >= kCardW + 24.F ? box.x - kCardW - 8.F
                                                    : box.x + box.w + 8.F;
        const float inner = kCardW - kPad * 2.F;
        const bool voxels = sculpt_on && !surface_mode;
        std::string layers;
        for (const auto &name : entry.layers)
            layers += (layers.empty() ? "" : ", ") + name;
        const auto layer_lines =
            wrap_text("Layers, bottom first: " + layers, inner, 0.78F);
        const auto how = wrap_text(
            voxels ? "A click lays it over the whole voxel sculpt: its masks "
                     "read the sculpt's own edges, crevices, top faces and "
                     "thickness, so wear and dirt land where they would. One "
                     "Ctrl+Z takes it back; Re-apply lays it again after more "
                     "sculpting."
            : paint.painting()
                ? "A click adds its layers to the painted texture."
                : "Lays over a voxel sculpt, or adds layers in Paint.",
            inner, 0.72F);
        const float card_h = kPad * 2.F + 96.F + 10.F +
                             static_cast<float>(layer_lines.size()) * 17.F +
                             8.F + static_cast<float>(how.size()) * 15.F;
        const float card_y = std::clamp(
            hovered->y - 20.F, box.y,
            std::max(box.y, static_cast<float>(sh) - kStatusH - 8.F - card_h));
        ui_round_rect(ui, card_x, card_y, kCardW, card_h, 8.F, kElevated.r,
                      kElevated.g, kElevated.b, 0.97F, 2.F);
        float y = card_y + kPad;
        const auto cell = brush_materials.size() + k;
        if (brush_preview_atlas != 0 && cell < brush_preview_count)
            ui_sphere(ui, cell, brush_preview_count, card_x + kPad, y, 96.F);
        const float head_x = card_x + kPad + 108.F;
        float hy = y + 4.F;
        for (const auto &line :
             wrap_text(entry.name, card_x + kCardW - kPad - head_x, 0.95F)) {
            ui_text(ui, head_x, hy, line, kFg.r, kFg.g, kFg.b, 1.F, 0.95F);
            hy += 19.F;
        }
        ui_text(ui, head_x, hy + 2.F, "Smart material", kAccent.r, kAccent.g,
                kAccent.b, 1.F, 0.72F);
        y += 96.F + 10.F;
        for (const auto &line : layer_lines) {
            ui_text(ui, card_x + kPad, y, line, kFgSecondary.r, kFgSecondary.g,
                    kFgSecondary.b, 1.F, 0.78F);
            y += 17.F;
        }
        y += 8.F;
        for (const auto &line : how) {
            ui_text(ui, card_x + kPad, y, line, kMuted.r, kMuted.g, kMuted.b,
                    1.F, 0.72F);
            y += 15.F;
        }
        return;
    }
    // The card: what the material is and every value it sets.
    const auto index = static_cast<std::size_t>(hovered->index);
    const auto &m = brush_materials[index];
    const bool patterned = index < brush_material_patterns.size() &&
                           brush_material_patterns[index] > 0;
    int screen_w{}, sh{};
    drawable_size(screen_w, sh);
    const float card_x =
        box.x >= kCardW + 24.F ? box.x - kCardW - 8.F : box.x + box.w + 8.F;
    const float inner = kCardW - kPad * 2.F;
    const auto uses =
        wrap_text(m.uses.empty() ? "No notes yet" : m.uses, inner, 0.8F);
    std::vector<std::string> words = m.tags;
    for (auto &t : dcc::brush_material_traits(m))
        if (std::find(words.begin(), words.end(), t) == words.end())
            words.push_back(std::move(t));
    std::string tag_line;
    for (const auto &t : words)
        tag_line += (tag_line.empty() ? "" : ", ") + t;
    const auto tags = wrap_text(tag_line, inner, 0.72F);
    const bool glows = m.emission_strength > 0.F &&
                       m.emission[0] + m.emission[1] + m.emission[2] > 0.F;
    const bool scatters = m.subsurface > 0.F;
    const int channel_lines = 3 + (glows ? 1 : 0) + (scatters ? 2 : 0);
    const auto foot = wrap_text(
        patterned ? "Averages shown. Voxel Paint paints its pattern: "
                    "colour, roughness and metallic per texel, and "
                    "its height as relief."
                  : "Applying sets and arms these channels; normal "
                    "and height stay as they are.",
        inner, 0.7F);
    const float card_h =
        kPad * 2.F + 96.F + 8.F + static_cast<float>(uses.size()) * 18.F +
        (tags.empty() ? 0.F : 6.F + static_cast<float>(tags.size()) * 16.F) +
        10.F + static_cast<float>(channel_lines) * 22.F + 6.F +
        static_cast<float>(foot.size()) * 15.F;
    const float card_y = std::clamp(
        hovered->y - 20.F, box.y,
        std::max(box.y, static_cast<float>(sh) - kStatusH - 8.F - card_h));
    ui_round_rect(ui, card_x, card_y, kCardW, card_h, 8.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.97F, 2.F);
    float y = card_y + kPad;
    if (brush_preview_atlas != 0 && index < brush_preview_count)
        ui_sphere(ui, index, brush_preview_count, card_x + kPad, y, 96.F);
    const float head_x = card_x + kPad + 96.F + 12.F;
    const float head_w = card_x + kCardW - kPad - head_x;
    float hy = y + 4.F;
    for (const auto &line : wrap_text(shown_name(m), head_w, 0.95F)) {
        ui_text(ui, head_x, hy, line, kFg.r, kFg.g, kFg.b, 1.F, 0.95F);
        hy += 19.F;
    }
    hy += 2.F;
    for (const auto &line :
         wrap_text(m.category.empty() ? std::string(dcc::kYourMaterials)
                                      : m.category,
                   head_w, 0.72F)) {
        ui_text(ui, head_x, hy, line, kMuted.r, kMuted.g, kMuted.b, 1.F,
                0.72F);
        hy += 15.F;
    }
    if (patterned || m.custom) {
        hy += 2.F;
        const bool imported = std::find(m.tags.begin(), m.tags.end(),
                                        "texture set") != m.tags.end();
        ui_text(ui, head_x, hy,
                imported    ? "Imported texture set"
                : patterned ? "Procedural pattern"
                            : "Yours",
                kAccent.r, kAccent.g, kAccent.b, 1.F, 0.72F);
    }
    y += 96.F + 8.F;
    for (const auto &line : uses) {
        ui_text(ui, card_x + kPad, y, line, kFgSecondary.r, kFgSecondary.g,
                kFgSecondary.b, 1.F, 0.8F);
        y += 18.F;
    }
    if (!tags.empty()) {
        y += 6.F;
        for (const auto &line : tags) {
            ui_text(ui, card_x + kPad, y, line, kMuted.r, kMuted.g, kMuted.b,
                    1.F, 0.72F);
            y += 16.F;
        }
    }
    y += 10.F;
    const float label_x = card_x + kPad;
    const float value_x = card_x + kPad + 112.F;
    const float bar_w = 90.F;
    const auto label = [&](const char *text) {
        ui_text(ui, label_x, y, text, kMuted.r, kMuted.g, kMuted.b, 1.F,
                0.78F);
    };
    const auto swatch = [&](float x, const std::array<float, 3> &c) {
        ui_round_rect(ui, x, y + 2.F, 14.F, 14.F, 3.F, c[0], c[1], c[2], 1.F);
    };
    const auto bar = [&](float v, float range) {
        const float t = std::clamp(v / range, 0.F, 1.F);
        ui_round_rect(ui, value_x, y + 6.F, bar_w, 6.F, 3.F, kFg.r, kFg.g,
                      kFg.b, 0.1F);
        if (t > 0.F)
            ui_round_rect(ui, value_x, y + 6.F, std::max(6.F, bar_w * t), 6.F,
                          3.F, kAccent.r, kAccent.g, kAccent.b, 0.85F);
        ui_text(ui, value_x + bar_w + 8.F, y, fixed(v), kFg.r, kFg.g, kFg.b,
                1.F, 0.78F);
    };
    label("Base colour");
    swatch(value_x, m.base_color);
    ui_text(ui, value_x + 20.F, y, hex_colour(m.base_color), kFg.r, kFg.g,
            kFg.b, 1.F, 0.78F);
    y += 22.F;
    label("Roughness");
    bar(m.roughness, 1.F);
    y += 22.F;
    label("Metallic");
    bar(m.metallic, 1.F);
    y += 22.F;
    if (glows) {
        label("Emission");
        swatch(value_x, m.emission);
        ui_text(ui, value_x + 20.F, y,
                hex_colour(m.emission) + "  x " +
                    fixed(m.emission_strength, 1),
                kFg.r, kFg.g, kFg.b, 1.F, 0.78F);
        y += 22.F;
    }
    if (scatters) {
        label("Subsurface");
        bar(m.subsurface, 1.F);
        y += 22.F;
        label("Scatter radius");
        swatch(value_x, m.subsurface_radius);
        ui_text(ui, value_x + 20.F, y, "scale " + fixed(m.subsurface_scale, 3),
                kFg.r, kFg.g, kFg.b, 1.F, 0.78F);
        y += 22.F;
    }
    y += 6.F;
    for (const auto &line : foot) {
        ui_text(ui, card_x + kPad, y, line, kMuted.r, kMuted.g, kMuted.b, 1.F,
                0.7F);
        y += 15.F;
    }
}

bool Viewport::material_library_event(const SDL_Event &event) {
    if (!material_library_open)
        return false;
    if (event.type == SDL_TEXTINPUT) {
        if (material_library_search.size() < 64) {
            material_library_search += event.text.text;
            material_library_scroll = 0.F;
        }
        return true;
    }
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        if (key == SDLK_ESCAPE) {
            if (!material_library_search.empty())
                material_library_search.clear();
            else
                open_material_library(false);
            return true;
        }
        if (key == SDLK_BACKSPACE) {
            while (!material_library_search.empty()) {
                const auto last =
                    static_cast<unsigned char>(material_library_search.back());
                material_library_search.pop_back();
                if ((last & 0xC0U) != 0x80U)
                    break;
            }
            material_library_scroll = 0.F;
            return true;
        }
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            // The first material shown: type a few letters, then Enter.
            for (const auto &row : material_library_layout().rows)
                if (!row.heading && row.index >= 0) {
                    apply_brush_material(static_cast<std::size_t>(row.index));
                    break;
                }
            return true;
        }
        const bool plain = (formwright_sdl::key_mod(event) &
                            (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) == 0;
        return plain && key >= 32 && key < 127;
    }
    const auto inside = [](const MaterialLibraryLayout &box, float px,
                           float py) {
        return px >= box.x && px <= box.x + box.w && py >= box.y &&
               py <= box.y + box.h;
    };
    if (event.type == SDL_MOUSEWHEEL) {
        int sx{}, sy{}, bx{}, by{};
        formwright_sdl::wheel_position(event, &sx, &sy);
        scale_mouse(sx, sy, bx, by);
        if (!inside(material_library_layout(), static_cast<float>(bx),
                    static_cast<float>(by)))
            return false;
        material_library_scroll =
            std::max(0.F, material_library_scroll -
                              formwright_sdl::wheel_y(event) * 60.F);
        return true;
    }
    if (event.type == SDL_MOUSEMOTION) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::motion_x(event),
                    formwright_sdl::motion_y(event), mx, my);
        material_library_mx = static_cast<float>(mx);
        material_library_my = static_cast<float>(my);
        // Over the library, nothing underneath is hovered: its tooltips
        // would show through the panel.
        const bool over = inside(material_library_layout(),
                                 material_library_mx, material_library_my);
        if (over)
            workspace_pointer = {-1e6F, -1e6F};
        return over;
    }
    if (event.type != SDL_MOUSEBUTTONDOWN)
        return false;
    int mx{}, my{};
    scale_mouse(formwright_sdl::button_x(event),
                formwright_sdl::button_y(event), mx, my);
    const float px = static_cast<float>(mx), py = static_cast<float>(my);
    const auto box = material_library_layout();
    if (!inside(box, px, py)) {
        // A press outside closes it and is not also a stroke.
        if (event.button.button == SDL_BUTTON_LEFT) {
            open_material_library(false);
            return true;
        }
        return false;
    }
    const bool left = event.button.button == SDL_BUTTON_LEFT;
    const bool right_button = event.button.button == SDL_BUTTON_RIGHT;
    if (!left && !right_button)
        return true;
    if (left && box.reapply_y >= 0.F && py >= box.reapply_y &&
        py <= box.reapply_y + kRow - 4.F) {
        reapply_voxel_smart_material();
        return true;
    }
    if (left && py >= box.footer_y && py <= box.footer_y + kRow - 4.F) {
        const auto folder = ask_for_folder("Import a folder of texture maps");
        if (!folder.empty())
            import_texture_folder(folder);
        return true;
    }
    for (const auto &row : box.rows) {
        if (py < row.y || py >= row.y + row.h || row.y < box.list_top ||
            row.y + row.h > box.list_bottom)
            continue;
        if (row.heading) {
            if (left && !material_library_search.empty())
                return true; // a search shows every folder open
            if (left) {
                const auto it =
                    std::find(material_library_toggled.begin(),
                              material_library_toggled.end(), row.path);
                if (it != material_library_toggled.end())
                    material_library_toggled.erase(it);
                else
                    material_library_toggled.push_back(row.path);
            }
            return true;
        }
        if (row.smart >= 0) {
            if (!left)
                return true;
            const auto &path =
                smart_entries[static_cast<std::size_t>(row.smart)].path;
            if (sculpt_on && !surface_mode)
                apply_voxel_smart_material(path);
            else if (paint.painting())
                static_cast<void>(apply_smart_material(path));
            else
                say("Smart materials lay over a voxel sculpt (D switches to "
                    "voxels) or add layers in Paint");
            return true;
        }
        const auto index = static_cast<std::size_t>(row.index);
        const bool on_star = px >= box.x + box.w - kPad - kStarW;
        if (right_button || on_star)
            toggle_favourite_material(brush_materials[index].name);
        else
            // Stays open, so materials can be tried one after another.
            apply_brush_material(index);
        return true;
    }
    return true;
}

void Viewport::import_texture_folder(const std::filesystem::path &folder) {
    dcc::TextureSetMaterial set;
    try {
        set = dcc::import_texture_set(folder);
    } catch (const std::exception &e) {
        say(std::string("Import: ") + e.what());
        return;
    }
    const auto root = user_settings_path("texture_materials");
    if (root.empty()) {
        say("Import: there is no settings folder to keep it in");
        return;
    }
    // The same folder imported again replaces its copy.
    const auto source_of = [](const std::filesystem::path &dir) {
        std::ifstream in(dir / "material.txt", std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.starts_with("source\t"))
                return line.substr(7);
        }
        return std::string();
    };
    const auto sets_before = texture_set_library();
    std::filesystem::path dir;
    for (const auto &existing : sets_before)
        if (source_of(existing) == set.source)
            dir = existing;
    if (dir.empty()) {
        std::string slug;
        for (const char c : set.name)
            slug += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
        if (slug.empty())
            slug = "texture_set";
        dir = root / slug;
        std::error_code ec;
        for (int n = 2; std::filesystem::exists(dir, ec); ++n)
            dir = root / (slug + "_" + std::to_string(n));
    }
    try {
        dcc::save_texture_set(set, dir);
    } catch (const std::exception &e) {
        say(std::string("Import: ") + e.what());
        return;
    }
    paint_patterns.erase(dir.string());
    // Reload the library, keeping the brush's material and pattern: a new
    // set can sort before the brush's own and renumber it.
    const auto graphs = material_library().size();
    std::filesystem::path pattern_set;
    if (static_cast<std::size_t>(voxel_pattern) > graphs &&
        static_cast<std::size_t>(voxel_pattern) - graphs - 1 <
            sets_before.size())
        pattern_set =
            sets_before[static_cast<std::size_t>(voxel_pattern) - graphs - 1];
    std::string current;
    if (brush_material_index >= 0 &&
        static_cast<std::size_t>(brush_material_index) <
            brush_materials.size())
        current =
            brush_materials[static_cast<std::size_t>(brush_material_index)]
                .name;
    brush_materials.clear();
    brush_material_patterns.clear();
    brush_material_pattern_images.clear();
    brush_materials_loaded = false;
    ensure_brush_materials();
    ++brush_materials_revision;
    brush_material_index = -1;
    for (std::size_t i = 0; i < brush_materials.size(); ++i)
        if (!current.empty() && brush_materials[i].name == current)
            brush_material_index = static_cast<int>(i);
    if (!pattern_set.empty()) {
        const auto sets = texture_set_library();
        const auto it = std::find(sets.begin(), sets.end(), pattern_set);
        voxel_pattern =
            it == sets.end()
                ? 0
                : static_cast<int>(
                      graphs + static_cast<std::size_t>(it - sets.begin())) +
                      1;
    }
    // Show it: the library opens on a search for its name.
    material_library_search = set.name;
    material_library_scroll = 0.F;
    std::string maps;
    for (const char *map : {"base_color", "roughness", "metallic", "height"})
        if (set.images.contains(map))
            maps += std::string(maps.empty() ? "" : ", ") +
                    (std::string_view(map) == "base_color" ? "colour" : map);
    std::string unused;
    for (std::size_t k = 0; k < set.unused.size(); ++k)
        unused += (k == 0                       ? ""
                   : k + 1 == set.unused.size() ? " and "
                                                : ", ") +
                  set.unused[k];
    say("Imported " + set.name + " (" + maps + ") into " + set.category +
        (unused.empty()
             ? std::string()
             : "; its " + unused +
                   (set.unused.size() == 1 ? " map is" : " maps are") +
                   " not painted"));
}

std::filesystem::path Viewport::remembered_smart_material() const {
    if (!sculpt || sculpt_object < 0 ||
        static_cast<std::size_t>(sculpt_object) >= scene.objects.size())
        return {};
    const auto it = voxel_smart_materials.find(
        scene.objects[static_cast<std::size_t>(sculpt_object)].name);
    return it == voxel_smart_materials.end()
               ? std::filesystem::path{}
               : std::filesystem::path(it->second);
}

void Viewport::apply_voxel_smart_material(const std::filesystem::path &path) {
    if (!sculpt || !sculpt_on || surface_mode || sculpt_object < 0 ||
        static_cast<std::size_t>(sculpt_object) >= scene.objects.size()) {
        say("Smart materials lay over a voxel sculpt: D switches to voxels");
        return;
    }
    if (voxel_smart_job) {
        say("Still laying " + voxel_smart_job->name);
        return;
    }
    dcc::SmartMaterial material;
    try {
        std::ifstream file(path, std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        material = dcc::smart_material_from_json(text.str());
    } catch (const std::exception &e) {
        say("Smart material: " + std::string(e.what()));
        return;
    }
    dcc::VoxelSmartOptions options;
    options.frame = sculpt->frame();
    dcc::VoxelDensityField field;
    try {
        field = dcc::capture_voxel_field(sculpt->volume(), options.max_cells);
    } catch (const std::exception &e) {
        say("Smart material: " + std::string(e.what()));
        return;
    }
    VoxelSmartJob job;
    job.path = path;
    job.name = material.name.empty() ? path.stem().string() : material.name;
    job.object = scene.objects[static_cast<std::size_t>(sculpt_object)].name;
    job.revision = sculpt->revision();
    job.start = std::chrono::steady_clock::now();
    if (const auto before = remembered_smart_material(); !before.empty()) {
        try {
            std::ifstream file(before, std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            for (const auto &layer :
                 dcc::smart_material_from_json(text.str()).layers)
                job.replace_relief =
                    job.replace_relief ||
                    (layer.fill && layer.fill->outputs.contains("height"));
        } catch (const std::exception &) {
            // An unreadable earlier material leaves the relief as it is.
        }
    }
    job.result =
        std::async(std::launch::async, [material = std::move(material),
                                        field = std::move(field), options] {
            const auto measured = dcc::measure_voxel_surface(field, options);
            return dcc::lay_smart_material_on_voxels(material, measured,
                                                     options);
        });
    say("Laying " + job.name + " over the sculpt...");
    voxel_smart_job = std::move(job);
}

void Viewport::reapply_voxel_smart_material() {
    const auto path = remembered_smart_material();
    if (path.empty()) {
        say("No smart material laid on this sculpt yet");
        return;
    }
    apply_voxel_smart_material(path);
}

void Viewport::poll_voxel_smart_material() {
    if (!voxel_smart_job ||
        voxel_smart_job->result.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
        return;
    // Not under a stroke: the write is its own undo step.
    if (sculpt && sculpt->stroke_open())
        return;
    auto job = std::move(*voxel_smart_job);
    voxel_smart_job.reset();
    dcc::VoxelSmartLaying laid;
    try {
        laid = job.result.get();
    } catch (const std::exception &e) {
        say("Smart material: " + std::string(e.what()));
        return;
    }
    if (!sculpt || !sculpt_on || surface_mode || sculpt_object < 0 ||
        static_cast<std::size_t>(sculpt_object) >= scene.objects.size() ||
        scene.objects[static_cast<std::size_t>(sculpt_object)].name !=
            job.object) {
        say(job.name + " was not laid: the sculpt closed first");
        return;
    }
    if (sculpt->revision() != job.revision) {
        voxel_smart_materials[job.object] = job.path.string();
        say(job.name + " was not laid: the sculpt changed meanwhile. "
                       "Re-apply lays it on the new form");
        return;
    }
    // Colour, roughness and metallic from the material; each cell's other
    // bytes (emission, subsurface, detail) as they were.
    auto &cells = laid.cells;
    for (auto &[cell, value] : cells) {
        const auto *had = sculpt->material().sample(cell);
        dcc::VoxelPbr kept = had != nullptr ? *had : sculpt->base_material();
        kept.color = value.color;
        kept.roughness = value.roughness;
        kept.metallic = value.metallic;
        value = kept;
    }
    // The fills' height as relief, finer than the voxels, in the same step.
    // Replacing a material that laid relief takes all of it away: cover is
    // full everywhere, the target flat where this material has no height.
    dcc::SculptSession::SurfaceReliefLay relief{laid.relief,
                                                laid.relief_depth};
    if (job.replace_relief) {
        if (relief.depth <= 0.F)
            relief.depth = 1.F;
        relief.target = [height = laid.relief](dcc::Vec3 p) {
            const auto v = height ? height(p) : std::nullopt;
            return std::optional<std::pair<float, float>>{
                std::pair{v ? v->first * v->second : 0.F, 1.F}};
        };
    }
    const bool wrote =
        sculpt->write_material(cells, relief.target ? &relief : nullptr);
    voxel_smart_materials[job.object] = job.path.string();
    const auto seconds = std::chrono::duration<double>(
                             std::chrono::steady_clock::now() - job.start)
                             .count();
    char took[32];
    std::snprintf(took, sizeof took, "%.1f", seconds);
    say(wrote ? job.name + " laid on " + std::to_string(cells.size()) +
                    " surface voxels" +
                    (laid.relief ? std::string(", with relief,") : "") +
                    " in " + took +
                    " s. Ctrl+Z takes it back; Re-apply follows later "
                    "sculpting"
              : job.name + ": nothing changed");
}

} // namespace formwright_viewport
