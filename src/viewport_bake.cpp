// The Bake tab: maps from a high-poly onto the selected low-poly's UVs, as a
// numbered walk through what a bake needs -- target, source, maps, settings,
// output -- with the next thing to do always named. Normal is the default
// and the most common map; every other map, including the high-poly's PBR
// material channels, is one switch away.
#include "dcc/baking.hpp"
#include "dcc/gltf_io.hpp"
#include "dcc/mesh_decimate.hpp"
#include "dcc/paint_binding.hpp"
#include "dcc/paint_reproject.hpp"
#include "dcc/project.hpp"
#include "viewport_app.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <thread>

namespace formwright_viewport {
namespace {

using Control = Viewport::WorkspaceControl;
using Box = std::array<float, 4>;

Control button(Box box, std::string label, std::function<void()> action) {
    Control c;
    c.box = box;
    c.label = std::move(label);
    c.press = std::move(action);
    return c;
}

struct MapInfo {
    const char *name, *label, *hint;
    // Which preview channel the map feeds on the low-poly's material, or -1.
    int channel;
};
// In the order the tab lists them: the everyday maps first.
constexpr MapInfo kMaps[]{
    {"normal", "Normal",
     "Tangent-space normal: the high-poly's detail as lighting on the "
     "low-poly. The map almost every bake is for.",
     static_cast<int>(kChNormal)},
    {"height", "Height",
     "Distance from the low surface to the high one, 0.5 where they meet.",
     static_cast<int>(kChHeight)},
    {"ambient_occlusion", "AO",
     "Ambient occlusion: how enclosed each point is, dark in creases "
     "and contact.",
     -1},
    {"curvature", "Curvature",
     "Bright on convex edges, dark in concave ones; 0.5 is flat.", -1},
    {"base_color", "Base Color",
     "The high-poly's colour: its voxel paint where it has some, else its "
     "material (constant or texture).",
     static_cast<int>(kChBase)},
    {"roughness", "Roughness",
     "The high-poly's roughness: voxel paint, else its material.",
     static_cast<int>(kChRoughness)},
    {"metallic", "Metallic",
     "The high-poly's metalness: voxel paint, else its material.",
     static_cast<int>(kChMetallic)},
    {"emission", "Emission", "The high-poly's emissive colour map.",
     static_cast<int>(kChEmissive)},
    {"thickness", "Thickness", "How much solid lies behind the surface.", -1},
    {"world_normal", "World Normal", "Object-independent world normals.", -1},
    {"position", "Position", "Position across the bounding box, 0..1.", -1},
    {"material_id", "Material ID", "A flat colour per material slot.", -1},
    {"face_set_id", "Face Set ID", "A flat colour per sculpt face set.", -1},
};
constexpr std::size_t kEverydayMaps = 8; // shown without "More maps"

const MapInfo *map_info(std::string_view name) {
    for (const auto &m : kMaps)
        if (name == m.name)
            return &m;
    return nullptr;
}

std::string size_label(std::uint32_t size) {
    return size >= 1024 ? std::to_string(size / 1024) + "K (" +
                              std::to_string(size) + " px)"
                        : std::to_string(size) + " px";
}

// One object's triangles, compacted and in world space, with what the
// baker reads per triangle and per material slot.
struct Gathered {
    std::vector<dcc::Vec3> positions, normals;
    std::vector<std::array<float, 2>> uvs;
    std::vector<std::uint32_t> indices, material_ids, face_sets;
    std::vector<dcc::BakeMaterial> materials;
    // The texels BakeMaterial images point into.
    std::vector<std::vector<std::uint8_t>> images;
    // The object's volumetric voxel paint, when it has some.
    std::function<std::optional<std::array<float, 8>>(dcc::Vec3, dcc::Vec3)>
        point_material;
    // Its custom surface relief, when it has some.
    std::function<dcc::Vec3(dcc::Vec3, dcc::Vec3)> point_normal;
    [[nodiscard]] dcc::BakeSurface surface() const {
        return {positions, normals,        uvs,
                indices,   material_ids,   face_sets,
                materials, point_material, point_normal};
    }
};

// An object's triangles in world space, so a pair placed or parented
// differently still meets.
void gather(Viewport &v, int object, Gathered &g) {
    const auto &node = v.scene.objects[static_cast<std::size_t>(object)];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        v.scene.draws.size());
    const auto i = static_cast<std::size_t>(object);
    const Mat4 model = i < v.object_model.size() ? v.object_model[i] : Mat4{};
    const auto normals = normal_matrix_of(model);
    std::unordered_map<std::uint32_t, std::uint32_t> remap;
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = v.scene.draws[di];
        // The slot's material, as the viewport shades it: a map
        // replaces its constant.
        dcc::BakeMaterial m;
        m.base_color = {draw.base_color.x, draw.base_color.y,
                        draw.base_color.z};
        m.roughness = draw.roughness;
        m.metallic = draw.metallic;
        const auto image = [&](std::size_t channel) {
            const auto slot = draw.textures[channel];
            if (slot < 0 ||
                static_cast<std::size_t>(slot) >= v.scene.textures.size())
                return dcc::BakeImage{};
            const auto &t = v.scene.textures[static_cast<std::size_t>(slot)];
            g.images.push_back(t.rgba);
            return dcc::BakeImage{t.width, t.height, {}};
        };
        // Spans are bound after every image is in place (below).
        m.base_color_map = image(kChBase);
        m.roughness_map = image(kChRoughness);
        m.metallic_map = image(kChMetallic);
        m.emission_map = image(kChEmissive);
        g.materials.push_back(m);
        const auto first =
            std::min<std::size_t>(draw.first_index, v.scene.indices.size());
        const auto count = std::min<std::size_t>(
            draw.index_count, v.scene.indices.size() - first);
        for (std::size_t t = 0; t < count / 3; ++t) {
            g.material_ids.push_back(
                static_cast<std::uint32_t>(di - node.first_draw));
            g.face_sets.push_back(t < draw.face_sets.size() ? draw.face_sets[t]
                                                            : 0U);
        }
        for (std::size_t k = first; k < first + count; ++k) {
            const auto from = v.scene.indices[k];
            if (from >= v.scene.vertices.size())
                continue;
            const auto [it, fresh] = remap.try_emplace(
                from, static_cast<std::uint32_t>(g.positions.size()));
            if (fresh) {
                const auto &vertex = v.scene.vertices[from];
                g.positions.push_back(mat4_point(model, vertex.position));
                const auto n = vertex.normal;
                g.normals.push_back(normalize(
                    {normals[0] * n.x + normals[3] * n.y + normals[6] * n.z,
                     normals[1] * n.x + normals[4] * n.y + normals[7] * n.z,
                     normals[2] * n.x + normals[5] * n.y + normals[8] * n.z}));
                g.uvs.push_back({vertex.u, vertex.v});
            }
            g.indices.push_back(it->second);
        }
    }
    g.indices.resize(g.indices.size() / 3 * 3);
    g.material_ids.resize(g.indices.size() / 3);
    g.face_sets.resize(g.indices.size() / 3);
    // Now that `images` has stopped growing, point each map at its texels.
    std::size_t next = 0;
    for (auto &m : g.materials)
        for (auto *map : {&m.base_color_map, &m.roughness_map, &m.metallic_map,
                          &m.emission_map})
            if (map->width != 0)
                map->rgba = g.images[next++];
}

} // namespace

bool Viewport::bake_tab_available() {
    if (cursor < 0 || cursor >= object_count() ||
        object_deleted[static_cast<std::size_t>(cursor)] != 0)
        return false;
    const auto &node = scene.objects[static_cast<std::size_t>(cursor)];
    return node.type == dcc::PreviewObjectType::mesh && node.draw_count > 0;
}

void Viewport::open_bake_tab() {
    if (!bake_tab_available()) {
        say("Bake: select the low-poly mesh to bake onto first");
        return;
    }
    workspace_properties = true;
    workspace_tab = 6;
    workspace_property_scroll = 0;
    // The tab is chosen for this object; selecting it again keeps it.
    properties_tab_object = cursor;
}

// The likeliest high-poly for `low_object`: of the meshes whose bounds overlap
// it, the densest. A retopo sits inside its sculpt, so overlap finds the
// pair and density tells which is which.
int Viewport::bake_auto_source(int low_object) {
    if (low_object < 0 || low_object >= object_count())
        return -1;
    const auto bounds = [this](int object) {
        dcc::Vec3 box_lo{1e30F, 1e30F, 1e30F}, box_hi{-1e30F, -1e30F, -1e30F};
        const auto i = static_cast<std::size_t>(object);
        const auto &model = i < object_model.size() ? object_model[i] : Mat4{};
        for (const auto index : object_indices(scene, object)) {
            if (index >= scene.vertices.size())
                continue;
            const auto p = mat4_point(model, scene.vertices[index].position);
            box_lo = {std::min(box_lo.x, p.x), std::min(box_lo.y, p.y),
                      std::min(box_lo.z, p.z)};
            box_hi = {std::max(box_hi.x, p.x), std::max(box_hi.y, p.y),
                      std::max(box_hi.z, p.z)};
        }
        return std::pair{box_lo, box_hi};
    };
    const auto [tlo, thi] = bounds(low_object);
    int best = -1;
    std::size_t best_triangles = 0;
    for (int o = 0; o < object_count(); ++o) {
        const auto &node = scene.objects[static_cast<std::size_t>(o)];
        if (o == low_object ||
            object_deleted[static_cast<std::size_t>(o)] != 0 ||
            node.type != dcc::PreviewObjectType::mesh || node.draw_count == 0)
            continue;
        const auto [box_lo, box_hi] = bounds(o);
        if (box_lo.x > thi.x || box_hi.x < tlo.x || box_lo.y > thi.y ||
            box_hi.y < tlo.y || box_lo.z > thi.z || box_hi.z < tlo.z)
            continue;
        const auto triangles = object_indices(scene, o).size() / 3;
        if (triangles > best_triangles) {
            best = o;
            best_triangles = triangles;
        }
    }
    return best;
}

const Viewport::BakePanel::Facts &Viewport::bake_facts(int low_object) {
    std::size_t deleted = 0;
    for (const char d : object_deleted)
        deleted += d != 0 ? 1U : 0U;
    const std::array<std::uint64_t, 5> key{
        static_cast<std::uint64_t>(low_object), geometry_revision,
        transform_revision, static_cast<std::uint64_t>(object_count()),
        (static_cast<std::uint64_t>(deleted) << 32U) ^ scene.vertices.size()};
    auto &f = bake_panel.facts;
    if (f.valid && f.key == key)
        return f;
    f = {};
    f.key = key;
    f.valid = true;
    std::size_t textured = 0;
    const auto indices = object_indices(scene, low_object);
    for (const auto index : indices)
        if (index < scene.vertices.size() &&
            (scene.vertices[index].u != 0.F || scene.vertices[index].v != 0.F))
            ++textured;
    f.triangles = indices.size() / 3;
    f.has_uvs = textured > 0;
    f.auto_source = bake_auto_source(low_object);
    return f;
}

int Viewport::bake_resolved_source(int low_object) {
    if (bake_panel.source == -2)
        return bake_facts(low_object).auto_source;
    if (bake_panel.source >= object_count() ||
        bake_panel.source == low_object ||
        (bake_panel.source >= 0 &&
         object_deleted[static_cast<std::size_t>(bake_panel.source)] != 0))
        return -1;
    return bake_panel.source;
}

// NOLINTNEXTLINE(readability-function-size)
void Viewport::workspace_bake(std::vector<UiVertex> &ui, float x, float y,
                              float bottom) {
    if (!bake_tab_available())
        return;
    poll_bake();
    const int low_object = cursor;
    const auto &node = scene.objects[static_cast<std::size_t>(low_object)];
    const bool baking = bake_panel.result.valid();
    float row = y;
    constexpr float kW = 294.F, kH = 29.F, kGap = 31.F;
    // One rhythm: controls kGap apart with their text at +7; a note is a
    // line of text on the same left edge as the controls' labels, its text
    // also at +7, so a title sits the same distance below either.
    const auto heading = [&](int step, const char *text) {
        row += 10.F;
        row += ui_section_title(ui, x + 12.F, row, kW, text, step);
    };
    const auto note = [&](const std::string &text, Rgb ink) {
        ui_text(ui, x + 18.F, row + 7.F, clip_text(text, kW - 12.F, 0.8F),
                ink.r, ink.g, ink.b, 1.F, 0.8F);
        row += 24.F;
    };

    // 1: the low-poly, and whether it can take a bake at all.
    heading(1, "Low-poly to bake onto");
    const auto &known = bake_facts(low_object);
    const bool has_uvs = known.has_uvs;
    {
        // The name, and at the right what it holds: one row.
        const std::string facts = std::to_string(known.triangles) +
                                  (has_uvs ? " tris, UVs ready" : " tris");
        const float facts_w = text_width(facts, 0.76F);
        ui_text(ui, x + 18.F, row + 7.F,
                clip_text(node.name, kW - facts_w - 24.F, 0.8F), kFg.r, kFg.g,
                kFg.b, 1.F, 0.8F);
        ui_text(ui, x + 8.F + kW - 10.F - facts_w, row + 8.F, facts, kMuted.r,
                kMuted.g, kMuted.b, 1.F, 0.76F);
        row += kGap;
    }
    if (!has_uvs) {
        note("No UVs yet: a bake lands on the UVs.", kCaution);
        auto unwrap =
            button({x + 8.F, row, kW, kH}, "Open UV Edit to unwrap", [this] {
                for (const auto &c :
                     dcc::viewport_command_catalog(command_palette_mode()))
                    if (c.id == dcc::ViewportCommandId::uv_edit)
                        run_palette_command(c);
            });
        unwrap.hint = "Mark seams and unwrap (U), or Smart UV Project "
                      "(Alt+U), then come back here (Ctrl+Alt+B).";
        workspace_button(ui, std::move(unwrap));
        row += kGap;
    }

    // 2: the high-poly.
    heading(2, "High-poly to bake from");
    const int source = bake_resolved_source(low_object);
    const std::string source_name =
        source >= 0 ? scene.objects[static_cast<std::size_t>(source)].name
                    : std::string("none: the low-poly itself");
    {
        auto pick = button(
            {x + 8.F, row, kW, kH},
            (bake_panel.source == -2 ? "Auto: " : "") + source_name,
            [this, low_object] {
                // Auto, then every other mesh, then the low-poly itself.
                const int count = object_count();
                int next = bake_panel.source;
                for (int step = 0; step < count + 3; ++step) {
                    next = next == -2 ? 0 : next == -1 ? -2 : next + 1;
                    if (next >= count)
                        next = -1;
                    if (next < 0)
                        break;
                    const auto &n =
                        scene.objects[static_cast<std::size_t>(next)];
                    if (next != low_object &&
                        object_deleted[static_cast<std::size_t>(next)] == 0 &&
                        n.type == dcc::PreviewObjectType::mesh &&
                        n.draw_count > 0)
                        break;
                }
                bake_panel.source = next;
            });
        pick.menu_chevron = true;
        pick.enabled = !baking;
        pick.hint = "Click for the next mesh. Auto picks the densest mesh "
                    "overlapping the low-poly. With none, maps are baked from "
                    "the low-poly's own surface.";
        workspace_button(ui, std::move(pick));
        row += kGap;
    }
    if (bake_panel.source == -2 && source < 0)
        note("No other mesh overlaps it: pick one, or bake from itself.",
             kCaution);

    // 3: the maps, two to a row.
    heading(3, "Maps");
    const std::size_t shown =
        bake_panel.more_maps ? std::size(kMaps) : kEverydayMaps;
    for (std::size_t i = 0; i < shown; ++i) {
        const auto &m = kMaps[i];
        // Two columns, each as wide as "Base Color" and its switch need.
        constexpr float kGutter = 4.F;
        const float column = i % 2 == 0 ? 0.F : (kW + kGutter) / 2.F;
        const bool on =
            std::ranges::find(bake_panel.maps, std::string(m.name)) !=
            bake_panel.maps.end();
        auto toggle = button({x + 8.F + column, row, (kW - kGutter) / 2.F, kH},
                             m.label, [this, name = std::string(m.name)] {
                                 const auto at =
                                     std::ranges::find(bake_panel.maps, name);
                                 if (at == bake_panel.maps.end())
                                     bake_panel.maps.push_back(name);
                                 else
                                     bake_panel.maps.erase(at);
                             });
        toggle.toggle = true;
        toggle.active = on;
        toggle.enabled = !baking;
        toggle.hint = m.hint;
        workspace_button(ui, std::move(toggle));
        if (i % 2 == 1 || i + 1 == shown)
            row += kGap;
    }
    {
        auto more =
            button({x + 8.F, row, kW, kH},
                   bake_panel.more_maps ? "Fewer maps" : "More maps",
                   [this] { bake_panel.more_maps = !bake_panel.more_maps; });
        more.fold = bake_panel.more_maps ? 2 : 1;
        more.flat = true;
        more.hint = "Thickness, world normal, position and ID maps";
        workspace_button(ui, std::move(more));
        row += kGap;
    }

    // 4: settings.
    heading(4, "Settings");
    {
        const auto size = kBakeSizes[static_cast<std::size_t>(std::clamp(
            bake_panel.size_choice, 0, int(kBakeSizes.size()) - 1))];
        auto c = button(
            {x + 8.F, row, kW, kH}, "Size: " + size_label(size), [this] {
                bake_panel.size_choice = (bake_panel.size_choice + 1) %
                                         static_cast<int>(kBakeSizes.size());
            });
        c.menu_chevron = true;
        c.enabled = !baking;
        c.hint = "Texture size; click for the next. 2K suits most assets.";
        workspace_button(ui, std::move(c));
        row += kGap;
    }
    {
        Control c;
        c.box = {x + 8.F, row, kW, kH};
        c.label = "Cage %";
        c.value = bake_panel.cage_percent;
        c.minimum = 0.05F;
        c.maximum = 50.F;
        c.step = 0.1F;
        c.enabled = !baking;
        c.hint = "How far outside and inside the low-poly rays look for the "
                 "high-poly, as a percentage of the low-poly's size. Raise "
                 "it if the bake reports misses.";
        c.set = [this](float value) {
            bake_panel.cage_percent = std::clamp(value, 0.05F, 50.F);
        };
        workspace_number(ui, std::move(c));
        row += kGap;
    }
    {
        auto c = button({x + 8.F, row, kW, kH},
                        bake_panel.directx ? "Normals: DirectX (Unreal)"
                                           : "Normals: OpenGL (Blender, glTF)",
                        [this] { bake_panel.directx = !bake_panel.directx; });
        c.menu_chevron = true;
        c.enabled = !baking;
        c.hint =
            "Which way the normal map's green channel points: OpenGL "
            "for Blender, glTF, Unity and Formwright; DirectX for Unreal.";
        workspace_button(ui, std::move(c));
        row += kGap;
    }

    // 5: where the maps go.
    heading(5, "Output");
    {
        auto c = button({x + 8.F, row, kW, kH}, "Use on the low-poly", [this] {
            bake_panel.apply_to_material = !bake_panel.apply_to_material;
        });
        c.toggle = true;
        c.active = bake_panel.apply_to_material;
        c.enabled = !baking;
        c.hint = "Plug the baked normal, height and PBR maps into the "
                 "low-poly's material so Material view shows them at once.";
        workspace_button(ui, std::move(c));
        row += kGap;
    }
    {
        auto c = button({x + 8.F, row, kW, kH}, "Save PNG files", [this] {
            bake_panel.save_files = !bake_panel.save_files;
        });
        c.toggle = true;
        c.active = bake_panel.save_files;
        c.enabled = !baking;
        const auto folder =
            preview.parent_path() / (preview.stem().string() + "_bake");
        c.hint = "Write each map as a PNG to " + folder.string();
        workspace_button(ui, std::move(c));
        row += kGap;
    }

    // The button, or the progress of the bake under way.
    row += 6.F;
    if (baking && bake_panel.target == low_object) {
        const double done =
            bake_panel.total > 0 && bake_panel.progress
                ? static_cast<double>(bake_panel.progress->load()) /
                      static_cast<double>(bake_panel.total)
                : 0.0;
        ui_rect(ui, x + 8.F, row, kW, 8.F, kBorder.r, kBorder.g, kBorder.b,
                0.6F);
        ui_rect(ui, x + 8.F, row, kW * static_cast<float>(done), 8.F,
                kAccent.r, kAccent.g, kAccent.b, 1.F);
        row += 14.F;
        char text[64];
        std::snprintf(text, sizeof text, "Baking... %.0f%%", done * 100.0);
        note(text, kFg);
        auto cancel = button({x + 8.F, row, kW, kH}, "Cancel", [this] {
            if (bake_panel.cancel)
                bake_panel.cancel->store(true);
        });
        cancel.hint = "Stop the bake; nothing is changed.";
        workspace_button(ui, std::move(cancel));
        row += kGap;
    } else {
        const std::size_t count = bake_panel.maps.size();
        auto go = button(
            {x + 8.F, row, kW, 34.F},
            count == 0 ? "Choose a map to bake"
            : count == 1
                ? "Bake " +
                      std::string(map_info(bake_panel.maps[0])
                                      ? map_info(bake_panel.maps[0])->label
                                      : bake_panel.maps[0].c_str())
                : "Bake " + std::to_string(count) + " maps",
            [this] { start_bake(); });
        go.enabled = count > 0 && has_uvs && !baking &&
                     (bake_panel.apply_to_material || bake_panel.save_files);
        // The one thing to press once the steps above are done.
        if (go.enabled)
            ui_round_rect(ui, go.box[0], go.box[1], go.box[2], go.box[3], 6.F,
                          kAccent.r, kAccent.g, kAccent.b, 0.28F);
        go.hint = !has_uvs      ? "Unwrap the low-poly first (step 1)."
                  : count == 0  ? "Switch on at least one map (step 3)."
                  : !go.enabled ? "Choose an output (step 5)."
                                : "Bake now. The UI stays live; Cancel stops "
                                  "it.";
        workspace_button(ui, std::move(go));
        row += 40.F;
    }

    // What the last bake did, and what to do about it.
    if (bake_panel.target == low_object && !baking)
        for (const auto &line : bake_panel.report) {
            if (row + 22.F > bottom)
                break;
            note(line, bake_panel.error ? kCaution : kMuted);
        }
    if (bake_panel.target == low_object && !baking &&
        bake_panel.miss_fraction > 0.005 && row + kH <= bottom) {
        const float raised =
            std::min(50.F, std::max(bake_panel.used_cage * 2.F, 0.1F));
        char text[64];
        std::snprintf(text, sizeof text, "Raise cage to %.2g%% and rebake",
                      static_cast<double>(raised));
        auto retry = button({x + 8.F, row, kW, kH}, text, [this, raised] {
            bake_panel.cage_percent = raised;
            start_bake();
        });
        retry.hint = "Misses are texels where no ray reached the high-poly "
                     "within the cage.";
        workspace_button(ui, std::move(retry));
        row += kGap;
    }
    if (bake_panel.target == low_object && !baking &&
        !bake_panel.replaced.empty() && row + kH <= bottom) {
        auto undo =
            button({x + 8.F, row, kW, kH}, "Put the material back as it was",
                   [this] { revert_bake_material(); });
        undo.hint = "Restore the material maps this bake replaced.";
        workspace_button(ui, std::move(undo));
    }
}

void Viewport::start_bake() {
    if (bake_panel.result.valid() || !bake_tab_available() ||
        bake_panel.maps.empty())
        return;
    if (models_dirty)
        rebuild_models();
    const int low_object = cursor;
    const int source = bake_resolved_source(low_object);
    auto low = std::make_shared<Gathered>();
    gather(*this, low_object, *low);
    low->point_material = voxel_paint_sampler(low_object);
    low->point_normal = relief_sampler(low_object);
    std::shared_ptr<Gathered> high;
    if (source >= 0) {
        high = std::make_shared<Gathered>();
        gather(*this, source, *high);
        high->point_material = voxel_paint_sampler(source);
        high->point_normal = relief_sampler(source);
        if (high->indices.empty())
            high.reset();
    }
    if (low->indices.empty()) {
        say("Bake: the low-poly has no triangles");
        return;
    }
    dcc::UvBakeOptions options;
    options.size = kBakeSizes[static_cast<std::size_t>(
        std::clamp(bake_panel.size_choice, 0, int(kBakeSizes.size()) - 1))];
    options.cage = bake_panel.cage_percent / 100.F;
    options.maps = bake_panel.maps;
    options.directx_normals = bake_panel.directx;
    options.curvature_radius = 0.03F;
    options.dilation = std::max<std::uint32_t>(4, options.size / 256);
    bake_panel.cancel = std::make_shared<std::atomic<bool>>(false);
    bake_panel.progress = std::make_shared<std::atomic<std::uint64_t>>(0);
    options.cancel = bake_panel.cancel.get();
    options.progress = bake_panel.progress.get();
    bake_panel.total = std::uint64_t{options.size} * options.size;
    bake_panel.target = low_object;
    bake_panel.used_source = high ? source : -1;
    bake_panel.size = options.size;
    bake_panel.used_cage = bake_panel.cage_percent;
    bake_panel.started = formwright_sdl::ticks();
    bake_panel.report.clear();
    bake_panel.error = false;
    bake_panel.miss_fraction = 0.0;
    bake_panel.result = std::async(
        std::launch::async, [low, high, options, cancel = bake_panel.cancel,
                             progress = bake_panel.progress] {
            const auto high_surface =
                high ? high->surface() : dcc::BakeSurface{};
            return dcc::bake_uv_maps(low->surface(),
                                     high ? &high_surface : nullptr, options);
        });
    say("Baking " + std::to_string(bake_panel.maps.size()) + " map(s) at " +
        size_label(options.size) + "...");
}

void Viewport::poll_bake() {
    if (!bake_panel.result.valid() ||
        bake_panel.result.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
        return;
    try {
        finish_bake(bake_panel.result.get());
    } catch (const dcc::BakeCancelled &) {
        bake_panel.report = {"Bake cancelled; nothing changed."};
        bake_panel.error = false;
        say("Bake cancelled");
    } catch (const std::exception &error) {
        bake_panel.report = {std::string("Bake failed: ") + error.what()};
        bake_panel.error = true;
        say_error(bake_panel.report.front());
    }
    bake_panel.cancel.reset();
    bake_panel.progress.reset();
}

void Viewport::finish_bake(std::map<std::string, dcc::GraphImage> maps) {
    const double seconds =
        static_cast<double>(formwright_sdl::ticks() - bake_panel.started) /
        1000.0;
    bake_panel.report.clear();
    bake_panel.error = false;
    // The misses: covered texels no ray from the cage reached.
    if (const auto miss = maps.find("miss"); miss != maps.end()) {
        const auto &coverage = maps.at("coverage").pixels;
        std::size_t covered = 0, missed = 0;
        for (std::size_t t = 0; t < coverage.size(); ++t)
            if (coverage[t] > 0.F) {
                ++covered;
                missed += miss->second.pixels[t] > 0.F ? 1U : 0U;
            }
        bake_panel.miss_fraction =
            covered > 0
                ? static_cast<double>(missed) / static_cast<double>(covered)
                : 0.0;
    }
    const auto &target_node =
        scene.objects[static_cast<std::size_t>(bake_panel.target)];
    std::string names;
    for (const auto &name : bake_panel.maps) {
        const auto *info = map_info(name);
        names += (names.empty() ? "" : ", ") +
                 std::string(info != nullptr ? info->label : name.c_str());
    }
    char line[160];
    std::snprintf(line, sizeof line, " at %s in %.1f s",
                  size_label(bake_panel.size).c_str(), seconds);
    bake_panel.report.push_back("Baked " + names + line);
    bake_panel.report.push_back(
        bake_panel.used_source >= 0
            ? "from " + scene
                            .objects[static_cast<std::size_t>(
                                bake_panel.used_source)]
                            .name
            : std::string("from the low-poly itself"));
    if (bake_panel.miss_fraction > 0.005) {
        std::snprintf(line, sizeof line,
                      "%.1f%% of texels missed the high-poly",
                      bake_panel.miss_fraction * 100.0);
        bake_panel.report.emplace_back(line);
    }

    // PNGs beside the project, rows top first as image files have them.
    if (bake_panel.save_files) {
        const auto folder =
            preview.parent_path() / (preview.stem().string() + "_bake");
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        std::size_t written = 0;
        for (const auto &name : bake_panel.maps) {
            const auto found = maps.find(name);
            if (found == maps.end())
                continue;
            const auto &image = found->second;
            auto texels = dcc::graph_image_rgba16(image);
            const std::size_t row = std::size_t{image.width} * 4;
            for (std::size_t y = 0; y < image.height / 2; ++y)
                std::swap_ranges(
                    texels.begin() + static_cast<std::ptrdiff_t>(y * row),
                    texels.begin() +
                        static_cast<std::ptrdiff_t>((y + 1) * row),
                    texels.begin() + static_cast<std::ptrdiff_t>(
                                         (image.height - 1 - y) * row));
            // 16 bits where gradients band at 8; 8 for colour and masks.
            const bool deep = name == "normal" || name == "height" ||
                              name == "world_normal" || name == "position";
            std::vector<std::uint8_t> png;
            if (deep) {
                png =
                    dcc::encode_png_rgba16(image.width, image.height, texels);
            } else {
                std::vector<std::uint8_t> bytes(texels.size());
                for (std::size_t k = 0; k < texels.size(); ++k)
                    bytes[k] = static_cast<std::uint8_t>(
                        (static_cast<unsigned>(texels[k]) + 128U) / 257U);
                png = dcc::encode_png_rgba8(image.width, image.height, bytes);
            }
            const auto path =
                folder / (target_node.name + "_" + name + ".png");
            std::ofstream(path, std::ios::binary)
                .write(reinterpret_cast<const char *>(png.data()),
                       static_cast<std::streamsize>(png.size()));
            ++written;
        }
        bake_panel.report.push_back("Saved " + std::to_string(written) +
                                    (written == 1 ? " PNG to " : " PNGs to ") +
                                    folder.filename().string());
    }

    // Onto the low-poly's material: each map with a channel replaces that
    // channel's texture on every slot of the object.
    bake_panel.replaced.clear();
    if (bake_panel.apply_to_material) {
        const auto first = static_cast<std::size_t>(target_node.first_draw);
        const auto last = std::min<std::size_t>(first + target_node.draw_count,
                                                scene.draws.size());
        std::vector<std::pair<std::size_t, std::int32_t>> slots;
        for (const auto &name : bake_panel.maps) {
            const auto *info = map_info(name);
            const auto found = maps.find(name);
            if (info == nullptr || info->channel < 0 || found == maps.end())
                continue;
            const auto &image = found->second;
            const auto texels = dcc::graph_image_rgba16(image);
            dcc::PreviewTexture texture;
            texture.width = image.width;
            texture.height = image.height;
            texture.rgba.resize(texels.size());
            for (std::size_t k = 0; k < texels.size(); ++k)
                texture.rgba[k] = static_cast<std::uint8_t>(
                    (static_cast<unsigned>(texels[k]) + 128U) / 257U);
            // The viewport shades OpenGL normals.
            if (name == "normal" && bake_panel.directx)
                for (std::size_t k = 1; k < texture.rgba.size(); k += 4)
                    texture.rgba[k] =
                        static_cast<std::uint8_t>(255 - texture.rgba[k]);
            scene.textures.push_back(std::move(texture));
            slots.emplace_back(
                static_cast<std::size_t>(info->channel),
                static_cast<std::int32_t>(scene.textures.size() - 1));
        }
        for (std::size_t di = first; di < last && !slots.empty(); ++di) {
            bake_panel.replaced.push_back({di, scene.draws[di].textures});
            set_draw_textures(di, [&](auto &draw_maps) {
                for (const auto &[channel, slot] : slots)
                    draw_maps[channel] = slot;
            });
        }
        refresh_preview_textures();
        if (!slots.empty())
            bake_panel.report.emplace_back("Applied to " + target_node.name +
                                           "'s material (Z: Material)");
    }
    // Painting on this object: its "Baked details" layer and the smart
    // masks follow the bake's source, as they did when Paint mode chose it.
    if (paint.active() && paint.object == bake_panel.target &&
        paint.bake_source != bake_panel.used_source) {
        paint.bake_source = bake_panel.used_source;
        if (ensure_paint_bake())
            refresh_all_masks();
    }
    say(bake_panel.report.front());
}

// A draw's maps, through its material when no other object shares that
// material -- so the material keeps them -- and on the draw alone when one
// does, so baking onto a retopo never repaints the sculpt it came from.
void Viewport::set_draw_textures(
    std::size_t draw,
    const std::function<
        void(std::array<std::int32_t, dcc::kPreviewChannelCount> &)> &change) {
    if (draw >= scene.draws.size())
        return;
    const auto material = scene.draws[draw].material;
    bool shared = false;
    if (material >= 0) {
        int owner = -1;
        for (int o = 0; o < object_count() && owner < 0; ++o) {
            const auto &n = scene.objects[static_cast<std::size_t>(o)];
            if (draw >= n.first_draw && draw < n.first_draw + n.draw_count)
                owner = o;
        }
        for (int o = 0; o < object_count() && !shared; ++o) {
            if (o == owner)
                continue;
            const auto &n = scene.objects[static_cast<std::size_t>(o)];
            for (std::size_t d = n.first_draw;
                 d < n.first_draw + n.draw_count && d < scene.draws.size();
                 ++d)
                shared = shared || scene.draws[d].material == material;
        }
    }
    if (material >= 0 && !shared) {
        edit_material(
            draw, [&change](dcc::PreviewMaterial &m) { change(m.textures); });
        return;
    }
    change(scene.draws[draw].textures);
    material_changed();
}

void Viewport::revert_bake_material() {
    for (const auto &r : bake_panel.replaced) {
        if (r.draw >= scene.draws.size())
            continue;
        set_draw_textures(r.draw, [&](auto &maps) { maps = r.textures; });
    }
    bake_panel.replaced.clear();
    refresh_preview_textures();
    bake_panel.report = {"Material maps restored"};
    say("Material maps restored");
}

// --- Export for Engine ----------------------------------------------------

struct EngineExportJob {
    std::string name;
    std::filesystem::path path;
    // The triangle budget and texture size the dialog chose. With a density
    // (texels per metre) `texture` is first an estimate for the unwrap's
    // padding, then the size derived from the unwrap, set before the bake
    // stage starts (the progress line reads it from then on).
    std::size_t triangles{};
    std::uint32_t texture{};
    float density{};
    // Game-Ready Copy: the result goes into the scene as a new object
    // beside the source rather than to `path`. The source's pose as the
    // job found it, so the copy lands where the source was then.
    bool into_scene = false;
    int source = -1;
    // An existing copy to refresh in place, or -1 for a new one.
    int refresh = -1;
    std::string refresh_name;
    Mat4 inverse_model{};
    // For a file: the source's viewport model and its imported rest matrix,
    // which the glTF node carries instead of world-space vertices.
    Mat4 model{};
    std::array<float, 16> source_rest{};
    dcc::Transform source_xform{};
    dcc::Vec3 source_center{};
    // Filled by the worker for into_scene: the low-poly in world space,
    // one draw whose texture slots index `result.textures`.
    dcc::PreviewScene result;
    // A refresh's paint, read when the job starts, and the worker's carry
    // of it onto the new copy (install_game_copy redoes it if the copy was
    // painted on meanwhile).
    std::optional<CopyPaint> copy_paint;
    std::optional<dcc::PaintedTextureSet> carried;
    // And its composite, bound onto the new maps at install.
    std::optional<dcc::PaintedComposite> carried_composite;
    bool said_waiting = false;
    // 0 decimating, 1 unwrapping, 2 baking, 3 writing.
    std::atomic<int> stage{0};
    std::atomic<int> permille{0};
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    std::atomic<std::uint64_t> bake_texels{0};
    std::string error, report;
    int shown_stage = -1, shown_percent = -1;
    std::chrono::steady_clock::time_point started{};
    std::jthread worker; // last, so it is joined before the rest goes
};

namespace {
constexpr const char *kEngineStages[]{"decimating", "unwrapping", "baking",
                                      "writing"};
constexpr const char *kCopyStages[]{"decimating", "unwrapping", "baking",
                                    "finishing"};

// A baked map as an 8-bit preview texture, rows as the bake made them
// (bottom-left origin, which is what PreviewTexture stores).
dcc::PreviewTexture to_texture(const dcc::GraphImage &image) {
    const auto texels = dcc::graph_image_rgba16(image);
    dcc::PreviewTexture texture;
    texture.width = image.width;
    texture.height = image.height;
    texture.rgba.resize(texels.size());
    for (std::size_t k = 0; k < texels.size(); ++k)
        texture.rgba[k] = static_cast<std::uint8_t>(
            (static_cast<unsigned>(texels[k]) + 128U) / 257U);
    return texture;
}
} // namespace

std::array<std::uint64_t, 3> Viewport::paint_mark() const {
    const auto *last = paint_history.last_undo();
    return {paint_history.undo_count(), paint_history.redo_count(),
            last != nullptr ? last->sequence : 0};
}

std::optional<CopyPaint> Viewport::read_copy_paint(int copy) {
    if (copy < 0 || copy >= object_count())
        return std::nullopt;
    const auto &node = scene.objects[static_cast<std::size_t>(copy)];
    if (node.draw_count == 0 || node.first_draw >= scene.draws.size())
        return std::nullopt;
    CopyPaint out;
    if (paint.active() && paint.object == copy) {
        // The open session is the newest paint.
        out.set.object = node.name;
        out.set.resolution = static_cast<std::uint32_t>(paint.resolution);
        for (const auto &layer : paint.layers)
            out.set.layers.push_back(read_painted_layer(layer));
        out.set.shared = paint_shared;
        out.set.seed = paint.seed;
        out.from_session = true;
        out.mark = paint_mark();
    } else if (opened_project) {
        if (const auto *saved = painted_set_for(*opened_project, copy))
            out.set = *saved;
    }
    if (out.set.layers.empty() || out.set.resolution == 0)
        return std::nullopt;
    // The old copy in the sculpt's raw frame, as the new one arrives
    // (install_game_copy undoes the model), so they line up even if the
    // sculpt or the copy has been moved since.
    std::map<std::uint32_t, std::uint32_t> local;
    for (std::uint32_t d = 0; d < node.draw_count; ++d) {
        const auto &draw = scene.draws[node.first_draw + d];
        for (std::uint32_t k = 0; k < draw.index_count; ++k) {
            const auto g = scene.indices[draw.first_index + k];
            const auto [it, fresh] = local.try_emplace(
                g, static_cast<std::uint32_t>(out.positions.size()));
            if (fresh) {
                const auto &v = scene.vertices[g];
                out.positions.push_back(v.position);
                out.normals.push_back(v.normal);
                out.uvs.push_back({v.u, v.v});
            }
            out.indices.push_back(it->second);
        }
    }
    // Paint's Base seed: the one kept with the stack (the copy's bake as
    // Paint first saw it), else the copy's maps now -- which publishing may
    // have overwritten with the composite, so strokes on Base then read as
    // seed and give way to the new bake.
    out.old_seed =
        out.set.seed.size() >= kCoreChannelCount
            ? out.set.seed
            : seed_channels(scene.draws[node.first_draw], scene.textures);
    return out;
}

dcc::PaintedTextureSet
Viewport::carry_copy_paint(const CopyPaint &paint, const dcc::BakeSurface &to,
                           std::vector<dcc::PaintedChannel> new_seed,
                           const std::atomic<bool> *cancel) {
    const dcc::BakeSurface from{paint.positions, paint.normals, paint.uvs,
                                paint.indices};
    dcc::UvBakeOptions options;
    options.size = paint.set.resolution;
    options.maps = {"source_uv"};
    // Both are decimations of the sculpt; a little more reach than a
    // material bake's covers what sculpting between them moved.
    options.cage = 0.05F;
    options.dilation = std::max<std::uint32_t>(4, options.size / 256);
    options.cancel = cancel;
    const auto maps = dcc::bake_uv_maps(to, &from, options);
    auto out = dcc::reproject_painted_set(paint.set, maps.at("source_uv"),
                                          paint.old_seed, new_seed);
    out.seed = std::move(new_seed);
    return out;
}

std::vector<dcc::PaintedChannel>
Viewport::seed_channels(const dcc::PreviewDraw &draw,
                        std::span<const dcc::PreviewTexture> textures) {
    std::vector<dcc::PaintedChannel> out(dcc::painted_channel_count);
    for (std::size_t c = 0; c < dcc::painted_channel_count; ++c) {
        auto &channel = out[c];
        channel.width = channel.height = 1;
        if (c >= kCoreChannelCount) {
            channel.rgba = {0, 0, 0, 0};
            continue;
        }
        const auto map = c < dcc::kPreviewChannelCount ? draw.textures[c] : -1;
        if (map >= 0 && static_cast<std::size_t>(map) < textures.size()) {
            const auto &t = textures[static_cast<std::size_t>(map)];
            channel.width = t.width;
            channel.height = t.height;
            channel.rgba = t.rgba;
            continue;
        }
        const auto value = channel_default(draw, c);
        const auto byte = [](float x) {
            return static_cast<std::uint8_t>(
                std::lround(std::clamp(x, 0.F, 1.F) * 255.F));
        };
        channel.rgba = {byte(value.r), byte(value.g), byte(value.b), 255};
    }
    return out;
}

int Viewport::game_copy_of(int source) const {
    if (source < 0 || source >= static_cast<int>(scene.objects.size()))
        return -1;
    const auto name =
        scene.objects[static_cast<std::size_t>(source)].name + "_game";
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i) {
        const auto at = static_cast<std::size_t>(i);
        if (i != source && at < object_deleted.size() &&
            object_deleted[at] == 0 &&
            scene.objects[at].type == dcc::PreviewObjectType::mesh &&
            scene.objects[at].name == name)
            return i;
    }
    return -1;
}

int Viewport::game_copy_source(int copy) const {
    if (copy < 0 || copy >= static_cast<int>(scene.objects.size()))
        return -1;
    // `<sculpt>_game`, or `<sculpt>_game.001` and on for a second copy.
    const auto &name = scene.objects[static_cast<std::size_t>(copy)].name;
    auto at = name.rfind("_game");
    if (at == std::string::npos || at == 0)
        return -1;
    const auto tail = std::string_view(name).substr(at + 5);
    if (!tail.empty() &&
        !(tail.size() == 4 && tail[0] == '.' &&
          std::all_of(tail.begin() + 1, tail.end(),
                      [](char c) { return c >= '0' && c <= '9'; })))
        return -1;
    const auto source = name.substr(0, at);
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i) {
        const auto o = static_cast<std::size_t>(i);
        if (i != copy && o < object_deleted.size() && object_deleted[o] == 0 &&
            scene.objects[o].type == dcc::PreviewObjectType::mesh &&
            scene.objects[o].name == source)
            return i;
    }
    return -1;
}

std::size_t Viewport::game_copy_layers(int copy) const {
    if (copy < 0)
        return 0;
    if (paint.active() && paint.object == copy)
        return paint.layers.size();
    if (opened_project)
        if (const auto *set = painted_set_for(*opened_project, copy))
            return set->layers.size();
    return 0;
}

void Viewport::ask_engine_export(bool into_scene) {
    if (engine_export_job) {
        say(engine_export_job->into_scene
                ? "A game-ready copy is still being made -- Esc cancels it"
                : "An export is still running -- Esc cancels it");
        return;
    }
    if (cursor < 0 || cursor >= object_count() ||
        scene.objects[static_cast<std::size_t>(cursor)].type !=
            dcc::PreviewObjectType::mesh) {
        say(into_scene ? "Game-Ready Copy: select the mesh to copy first"
                       : "Export for Engine: select the mesh to export first");
        return;
    }
    engine_into_scene = into_scene;
    engine_refresh_target = into_scene ? game_copy_of(cursor) : -1;
    ask_unwrap_seeds(true);
}

void Viewport::start_engine_export(UnwrapSeeds seeds) {
    if (engine_export_job || cursor < 0 || cursor >= object_count())
        return;
    // The sculpt as it stands, paint published, before anything is read.
    if (sculpt_on)
        static_cast<void>(commit_sculpt_to_scene());
    if (models_dirty)
        rebuild_models();
    const int object = cursor;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    const bool into_scene = engine_into_scene;
    std::filesystem::path chosen;
    if (!into_scene) {
        auto suggested =
            paint_project_path.parent_path() / (node.name + ".glb");
        chosen = ask_for_save_gltf_file(suggested);
        if (chosen.empty()) {
            say("Export cancelled");
            return;
        }
    }
    auto high = std::make_shared<Gathered>();
    gather(*this, object, *high);
    high->point_material = voxel_paint_sampler(object);
    high->point_normal = relief_sampler(object);
    if (high->indices.empty()) {
        say(std::string(into_scene ? "Game-Ready Copy: "
                                   : "Export for Engine: ") +
            node.name + " has no triangles");
        return;
    }
    auto job = std::make_shared<EngineExportJob>();
    job->name = node.name;
    job->path = chosen;
    job->into_scene = into_scene;
    job->refresh = into_scene ? game_copy_of(object) : -1;
    if (job->refresh >= 0) {
        job->refresh_name =
            scene.objects[static_cast<std::size_t>(job->refresh)].name;
        job->copy_paint = read_copy_paint(job->refresh);
    }
    job->triangles = engine_triangles();
    job->texture = engine_texture();
    job->density = engine_density();
    job->source = object;
    {
        const auto i = static_cast<std::size_t>(object);
        job->model = i < object_model.size() ? object_model[i] : Mat4{};
        job->inverse_model = inverse_affine(job->model);
        job->source_rest = scene.objects[i].rest;
        job->source_xform = object_xform[i];
        job->source_center = object_frames[i].center;
    }
    job->started = std::chrono::steady_clock::now();
    const float cage = bake_panel.cage_percent / 100.F;
    const float unit_scale = scene.unit_scale;
    const dcc::Vec3 unit_origin = scene.unit_origin;
    auto *state = job.get();
    job->worker = std::jthread([state, high, seeds, cage, unit_scale,
                                unit_origin] {
        try {
            const auto report = [state](float f) {
                state->permille.store(static_cast<int>(f * 1000.F));
                return !state->cancel.load();
            };
            // 1. Decimate, in world space as the bake gathers it.
            dcc::Mesh full{dcc::MeshId{1}, state->name};
            full.vertices.reserve(high->positions.size());
            for (std::size_t i = 0; i < high->positions.size(); ++i)
                full.vertices.push_back(
                    {high->positions[i], high->normals[i]});
            full.indices = high->indices;
            dcc::Mesh low;
            dcc::DecimateStats decimated;
            if (full.indices.size() / 3 > state->triangles) {
                dcc::DecimateOptions options;
                options.target_triangles = state->triangles;
                options.progress = report;
                low = dcc::decimate_mesh(full, options, &decimated);
                if (decimated.cancelled)
                    throw dcc::BakeCancelled();
            } else {
                low = full;
            }
            // A density: the low mesh's area, in square file units (read as
            // metres), sizes the texture. Before the unwrap only an estimate
            // is possible -- islands typically fill about 60% of the atlas
            // -- which sets the unwrap's padding; the real coverage below
            // sets the size the bake uses.
            const auto area_of = [&](const auto &vertices,
                                     const std::vector<std::uint32_t> &tris,
                                     auto &&position) {
                double sum = 0.0;
                for (std::size_t t = 0; t + 2 < tris.size(); t += 3) {
                    const auto a = position(vertices[tris[t]]);
                    const auto b = position(vertices[tris[t + 1]]);
                    const auto c = position(vertices[tris[t + 2]]);
                    const dcc::Vec3 e{b.x - a.x, b.y - a.y, b.z - a.z};
                    const dcc::Vec3 f{c.x - a.x, c.y - a.y, c.z - a.z};
                    const double x = double{e.y} * f.z - double{e.z} * f.y;
                    const double y = double{e.z} * f.x - double{e.x} * f.z;
                    const double z = double{e.x} * f.y - double{e.y} * f.x;
                    sum += 0.5 * std::sqrt(x * x + y * y + z * z);
                }
                return sum;
            };
            const double surface_area =
                state->density > 0.F
                    ? area_of(low.vertices, low.indices,
                              [](const auto &v) { return v.position; }) *
                          double{unit_scale} * double{unit_scale}
                    : 0.0;
            constexpr std::uint32_t kDensityMin = 256, kDensityMax = 4096;
            if (state->density > 0.F)
                state->texture = dcc::texture_size_for_density(
                    state->density, surface_area, 0.6, kDensityMin,
                    kDensityMax);
            // 2. Unwrap.
            state->stage.store(1);
            state->permille.store(0);
            std::vector<dcc::SeamVertex> seam;
            seam.reserve(low.vertices.size());
            for (const auto &v : low.vertices)
                seam.push_back({v.position, 0.F, 0.F});
            std::string kept;
            auto unwrap = run_merged_unwrap(
                seam, low.indices, {}, state->texture, seeds, report, kept);
            if (state->cancel.load())
                throw dcc::BakeCancelled();
            if (unwrap.charts == 0 ||
                unwrap.indices.size() != low.indices.size()) {
                // The merged unwrap refused: xatlas's charts still give a
                // bakeable atlas, only with more islands.
                unwrap = dcc::unwrap_xatlas(seam, low.indices, {},
                                            state->texture, report);
                kept = " (Fewer-Islands Unwrap failed; xatlas charts)";
                if (unwrap.charts == 0)
                    throw std::runtime_error(
                        "the mesh could not be unwrapped");
            }
            std::string density_note;
            if (state->density > 0.F) {
                double uv_area = 0.0;
                const auto &uv = unwrap.vertices;
                for (std::size_t t = 0; t + 2 < unwrap.indices.size();
                     t += 3) {
                    const auto &a = uv[unwrap.indices[t]];
                    const auto &b = uv[unwrap.indices[t + 1]];
                    const auto &c = uv[unwrap.indices[t + 2]];
                    uv_area +=
                        0.5 *
                        std::abs((double{b.u} - a.u) * (double{c.v} - a.v) -
                                 (double{c.u} - a.u) * (double{b.v} - a.v));
                }
                state->texture = dcc::texture_size_for_density(
                    state->density, surface_area, uv_area, kDensityMin,
                    kDensityMax);
                // What the chosen size gives, which the clamp may move off
                // the target.
                const double got =
                    surface_area > 0.0
                        ? state->texture * std::sqrt(uv_area / surface_area)
                        : 0.0;
                char note[96];
                const bool capped = got + 0.5 < state->density;
                std::snprintf(note, sizeof note,
                              " for %.0f px/m (%s%.0f px/m)",
                              static_cast<double>(state->density),
                              capped ? "capped: " : "", got);
                density_note = note;
            }
            // 3. Bake the full object onto the unwrapped low one.
            state->stage.store(2);
            state->permille.store(0);
            std::vector<dcc::Vec3> positions, normals;
            std::vector<std::array<float, 2>> uvs;
            positions.reserve(unwrap.vertices.size());
            for (std::size_t i = 0; i < unwrap.vertices.size(); ++i) {
                positions.push_back(unwrap.vertices[i].position);
                normals.push_back(low.vertices[unwrap.source[i]].normal);
                uvs.push_back({unwrap.vertices[i].u, unwrap.vertices[i].v});
            }
            dcc::BakeSurface low_surface{positions, normals, uvs,
                                         unwrap.indices};
            const auto high_surface = high->surface();
            dcc::UvBakeOptions options;
            options.size = state->texture;
            options.cage = cage;
            options.maps = {"base_color", "roughness", "metallic", "normal",
                            "emission"};
            // A file for an engine also carries AO (glTF's occlusion) and
            // height (beside it: glTF has no slot). A copy in the scene has
            // no use for either -- its paint masks bake from the sculpt --
            // and AO's rays are most of the bake's time.
            if (!state->into_scene) {
                options.maps.emplace_back("ambient_occlusion");
                options.maps.emplace_back("height");
            }
            options.dilation = std::max<std::uint32_t>(4, options.size / 256);
            options.cancel = &state->cancel;
            options.progress = &state->bake_texels;
            auto maps = dcc::bake_uv_maps(low_surface, &high_surface, options);
            // 4. One object, one material, its maps, in the file's units.
            state->stage.store(3);
            dcc::PreviewScene out;
            out.unit_scale = unit_scale;
            out.unit_origin = unit_origin;
            out.vertices.reserve(unwrap.vertices.size());
            for (std::size_t i = 0; i < unwrap.vertices.size(); ++i)
                out.vertices.push_back({positions[i], normals[i],
                                        unwrap.vertices[i].u,
                                        unwrap.vertices[i].v});
            out.indices = unwrap.indices;
            // Factors of 1: the maps carry the values.
            bool glows = false;
            dcc::PreviewDraw draw{
                0,
                static_cast<std::uint32_t>(out.indices.size()),
                {1.F, 1.F, 1.F},
                1.F,
                1.F};
            for (const auto &[name, channel] :
                 {std::pair{"base_color", kChBase},
                  {"roughness", kChRoughness},
                  {"metallic", kChMetallic},
                  {"normal", kChNormal},
                  {"emission", kChEmissive}}) {
                const auto found = maps.find(name);
                if (found == maps.end())
                    continue;
                // Emission only where something glows: a sculpt with none
                // gets no black map to carry and export.
                if (channel == kChEmissive) {
                    auto &px = found->second.pixels;
                    // The bake is colour times strength. An 8-bit map holds
                    // 0..1, so past 1 it is divided by its brightest
                    // component and that peak becomes the material's
                    // strength: the hue survives (an orange at 6 no longer
                    // clips toward yellow), and the renderers and glTF's
                    // emissive strength multiply it back.
                    float peak = 0.F;
                    for (std::size_t k = 0; k + 3 < px.size(); k += 4)
                        peak = std::max({peak, px[k], px[k + 1], px[k + 2]});
                    if (!(peak > 1.F / 512.F))
                        continue;
                    if (peak > 1.F) {
                        for (std::size_t k = 0; k + 3 < px.size(); k += 4)
                            for (std::size_t c = 0; c < 3; ++c)
                                px[k + c] /= peak;
                        draw.bsdf.emission_strength = peak;
                    }
                    glows = true;
                }
                out.textures.push_back(to_texture(found->second));
                draw.textures[channel] =
                    static_cast<std::int32_t>(out.textures.size() - 1);
            }
            if (const auto ao = maps.find("ambient_occlusion");
                ao != maps.end()) {
                out.textures.push_back(to_texture(ao->second));
                draw.occlusion_texture =
                    static_cast<std::int32_t>(out.textures.size() - 1);
            }
            out.draws.push_back(draw);
            dcc::PreviewObject baked_object;
            baked_object.name = state->name;
            baked_object.first_draw = 0;
            baked_object.draw_count = 1;
            out.objects.push_back(baked_object);
            std::string height_file;
            if (!state->into_scene) {
                dcc::GltfExportOptions gltf;
                if (const auto height = maps.find("height");
                    height != maps.end()) {
                    // 16 bits (8 would step across a 2K atlas), rows top
                    // first as the glTF's own images are. 0.5 is the low
                    // surface; 0 and 1 are the cage's reach either side, in
                    // the file's units.
                    const auto &image = height->second;
                    auto texels = dcc::graph_image_rgba16(image);
                    const std::size_t row = std::size_t{image.width} * 4;
                    for (std::size_t y = 0; y < image.height / 2; ++y)
                        std::swap_ranges(
                            texels.begin() +
                                static_cast<std::ptrdiff_t>(y * row),
                            texels.begin() +
                                static_cast<std::ptrdiff_t>((y + 1) * row),
                            texels.begin() +
                                static_cast<std::ptrdiff_t>(
                                    (image.height - 1 - y) * row));
                    const auto png = dcc::encode_png_rgba16(
                        image.width, image.height, texels);
                    height_file = state->path.stem().string() + "_height.png";
                    std::ofstream file(state->path.parent_path() / height_file,
                                       std::ios::binary);
                    file.write(reinterpret_cast<const char *>(png.data()),
                               static_cast<std::streamsize>(png.size()));
                    if (!file)
                        throw std::runtime_error("could not write " +
                                                 height_file);
                    const float reach =
                        cage * dcc::bake_scale(low_surface) * unit_scale;
                    std::string uri;
                    for (const char c : height_file) {
                        if (c == '"' || c == '\\')
                            uri += '\\';
                        uri += c;
                    }
                    char extras[512];
                    std::snprintf(
                        extras, sizeof extras,
                        "{\"formwright\":{\"height\":{\"uri\":\"%s\","
                        "\"midlevel\":0.5,\"range\":%.6g}}}",
                        uri.c_str(), static_cast<double>(reach));
                    gltf.extras = extras;
                }
                // The object's transform, kept: the baked mesh goes back to
                // the scene's stored frame (the viewport's move undone, as a
                // Game-Ready Copy does), and the node carries the object's
                // rest matrix with that move on top -- so the file's mesh
                // is in its own local space under a node posed as in the
                // scene, not world-space vertices under an identity node.
                const auto to_scene = normal_matrix_of(state->inverse_model);
                for (auto &v : out.vertices) {
                    v.position = mat4_point(state->inverse_model, v.position);
                    const auto n = v.normal;
                    v.normal =
                        normalize({to_scene[0] * n.x + to_scene[3] * n.y +
                                       to_scene[6] * n.z,
                                   to_scene[1] * n.x + to_scene[4] * n.y +
                                       to_scene[7] * n.z,
                                   to_scene[2] * n.x + to_scene[5] * n.y +
                                       to_scene[8] * n.z});
                }
                out.objects.front().rest = state->source_rest;
                gltf.object_models = {state->model.m};
                dcc::export_gltf(state->path, out, gltf);
            }
            double covered = 0, missed = 0;
            if (const auto miss = maps.find("miss"); miss != maps.end()) {
                const auto &coverage = maps.at("coverage").pixels;
                for (std::size_t t = 0; t < coverage.size(); ++t)
                    if (coverage[t] > 0.F) {
                        ++covered;
                        missed += miss->second.pixels[t] > 0.F ? 1U : 0U;
                    }
            }
            char line[200];
            std::snprintf(line, sizeof line,
                          "%zu triangles (from %zu), %zu islands, %u px maps",
                          out.indices.size() / 3, full.indices.size() / 3,
                          unwrap.charts, state->texture);
            state->report = line + density_note + kept;
            if (draw.occlusion_texture >= 0)
                state->report += ", AO";
            if (!height_file.empty())
                state->report += ", height in " + height_file;
            if (glows) {
                state->report += ", emission baked";
                if (const float s = draw.bsdf.emission_strength; s > 1.F) {
                    std::snprintf(line, sizeof line, " (strength %.1f)", s);
                    state->report += line;
                }
            }
            if (covered > 0 && missed / covered > 0.005) {
                std::snprintf(line, sizeof line,
                              "; %.1f%% of texels missed the sculpt",
                              100.0 * missed / covered);
                state->report += line;
            }
            // A refresh carries the copy's paint here, off the main thread:
            // the new copy as install_game_copy will place it (the sculpt's
            // raw frame), Base merged with the seed its maps give.
            if (state->into_scene && state->copy_paint) {
                const auto to_raw = normal_matrix_of(state->inverse_model);
                std::vector<dcc::Vec3> raw_p, raw_n;
                raw_p.reserve(positions.size());
                raw_n.reserve(normals.size());
                for (std::size_t i = 0; i < positions.size(); ++i) {
                    raw_p.push_back(
                        mat4_point(state->inverse_model, positions[i]));
                    const auto n = normals[i];
                    raw_n.push_back(normalize(
                        {to_raw[0] * n.x + to_raw[3] * n.y + to_raw[6] * n.z,
                         to_raw[1] * n.x + to_raw[4] * n.y + to_raw[7] * n.z,
                         to_raw[2] * n.x + to_raw[5] * n.y +
                             to_raw[8] * n.z}));
                }
                const dcc::BakeSurface to{raw_p, raw_n, uvs, unwrap.indices};
                state->carried = carry_copy_paint(
                    *state->copy_paint, to,
                    seed_channels(out.draws.front(), out.textures),
                    &state->cancel);
                state->carried_composite =
                    dcc::composite_painted_set(*state->carried);
            }
            if (state->into_scene)
                state->result = std::move(out);
        } catch (const dcc::BakeCancelled &) {
            state->error = "cancelled";
        } catch (const std::exception &error) {
            state->error = error.what();
        }
        state->done.store(true);
    });
    engine_export_job = std::move(job);
    say(std::string(into_scene ? "Game-Ready Copy: " : "Export for Engine: ") +
        engine_export_job->name + "...   Esc cancels");
}

void Viewport::cancel_engine_export() {
    if (!engine_export_job)
        return;
    const bool into_scene = engine_export_job->into_scene;
    engine_export_job->cancel.store(true);
    engine_export_job.reset(); // joins the worker at its next report
    say(into_scene ? "Game-ready copy cancelled" : "Export cancelled");
}

// The finished low-poly as a new object beside its source: the same pose
// and parent, its raw positions in the source's own space, one draw whose
// maps are the bake's. It is an ordinary textured mesh from here, so Paint
// seeds its Base layer from those maps. One undo step removes it.
bool Viewport::install_game_copy(EngineExportJob &job) {
    const int source = job.source;
    if (source < 0 || source >= object_count() ||
        object_deleted[static_cast<std::size_t>(source)] != 0) {
        say_error("Game-Ready Copy: " + job.name +
                  " was removed while the copy was made");
        return false;
    }
    auto &result = job.result;
    if (result.indices.empty() || result.draws.empty()) {
        say_error("Game-Ready Copy: the bake produced no mesh");
        return false;
    }
    // World space back into the source's raw space.
    const auto normals = normal_matrix_of(job.inverse_model);
    dcc::EditableMesh mesh;
    mesh.vertices.reserve(result.vertices.size());
    dcc::Vec3 low{}, high{};
    for (std::size_t i = 0; i < result.vertices.size(); ++i) {
        auto vertex = result.vertices[i];
        vertex.position = mat4_point(job.inverse_model, vertex.position);
        const auto n = vertex.normal;
        vertex.normal = normalize(
            {normals[0] * n.x + normals[3] * n.y + normals[6] * n.z,
             normals[1] * n.x + normals[4] * n.y + normals[7] * n.z,
             normals[2] * n.x + normals[5] * n.y + normals[8] * n.z});
        const auto p = vertex.position;
        if (i == 0) {
            low = high = p;
        } else {
            low = {std::min(low.x, p.x), std::min(low.y, p.y),
                   std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y),
                    std::max(high.z, p.z)};
        }
        mesh.vertices.push_back(vertex);
    }
    mesh.indices = result.indices;
    mesh.face_draw.assign(mesh.indices.size() / 3, 0);
    mesh.face_source.resize(mesh.indices.size() / 3);
    std::iota(mesh.face_source.begin(), mesh.face_source.end(), 0U);
    // The source's pose, moved for the copy's own pivot, as a retopo is.
    const auto original = local_matrix(job.source_xform, job.source_center);
    auto pose = job.source_xform;
    const auto local = local_matrix(pose, scale(add(low, high), 0.5F));
    pose.translation = add(pose.translation, {original.m[12] - local.m[12],
                                              original.m[13] - local.m[13],
                                              original.m[14] - local.m[14]});
    // The maps join the scene's textures; the draw points at them there.
    const auto base = static_cast<std::int32_t>(scene.textures.size());
    for (auto &texture : result.textures)
        scene.textures.push_back(std::move(texture));
    auto look = result.draws.front();
    for (auto &slot : look.textures)
        if (slot >= 0)
            slot += base;
    look.material = -1;
    // A refresh: the same object, its mesh and maps replaced in one undo
    // step, back on the source as a new copy would be. Its paint layers
    // were laid on the old UVs, so they go with them -- the session on it,
    // and the stack the project kept under its name.
    const int refreshed = job.refresh;
    if (refreshed >= 0 && refreshed < object_count() &&
        object_deleted[static_cast<std::size_t>(refreshed)] == 0 &&
        scene.objects[static_cast<std::size_t>(refreshed)].name ==
            job.refresh_name) {
        const auto at = static_cast<std::size_t>(refreshed);
        // The copy's paint, carried onto the new UVs by the worker -- unless
        // the copy was painted on since the job read it, when it is carried
        // again here, before the session and the old geometry go.
        const bool session_now = paint.active() && paint.object == refreshed;
        const bool unchanged =
            !session_now || (job.copy_paint && job.copy_paint->from_session &&
                             paint_mark() == job.copy_paint->mark);
        std::optional<dcc::PaintedTextureSet> carried;
        std::optional<dcc::PaintedComposite> composite;
        if (unchanged) {
            carried = std::move(job.carried);
            composite = std::move(job.carried_composite);
        } else if (const auto now = read_copy_paint(refreshed)) {
            std::vector<dcc::Vec3> p, n;
            std::vector<std::array<float, 2>> uv;
            for (const auto &v : mesh.vertices) {
                p.push_back(v.position);
                n.push_back(v.normal);
                uv.push_back({v.u, v.v});
            }
            carried = carry_copy_paint(*now, {p, n, uv, mesh.indices},
                                       seed_channels(look, scene.textures));
        }
        // A session open on the copy closes: its layers were on the old
        // UVs; P opens the carried stack. (Freeing it here used to crash
        // the NVIDIA driver; destroy_paint_session now runs it serially.)
        if (paint.active() && paint.object == refreshed) {
            destroy_paint_session(paint);
            paint_history.clear(paint_tiles);
        }
        if (opened_project)
            std::erase_if(opened_project->painted,
                          [&](const dcc::PaintedTextureSet &set) {
                              return set.object == job.refresh_name;
                          });
        if (carried) {
            if (!opened_project)
                opened_project = dcc::Project{};
            opened_project->painted.push_back(std::move(*carried));
        }
        const auto saved_draws = std::move(mesh_edit_draws);
        mesh_edit_draws = {look};
        begin_undo_group();
        if (pose != object_xform[at]) {
            const auto id = bridge.id_at(at);
            dcc::Transaction change;
            change.commands.emplace_back(dcc::SetObjectTransform{id, pose});
            if (id && bridge.commit(change)) {
                note_scene_edit();
                object_xform[at] = pose;
            }
        }
        install_edited_mesh(refreshed, mesh, true);
        end_undo_group();
        mesh_edit_draws = saved_draws;
        // The carried stack shows on the new maps as published paint does:
        // the worker's composite, or one made here when the carry was.
        if (opened_project)
            for (const auto &set : opened_project->painted)
                if (set.object == job.refresh_name) {
                    const auto written =
                        composite
                            ? dcc::apply_painted_composite(scene, set,
                                                           *composite)
                            : dcc::apply_painted_materials(
                                  scene,
                                  std::span<const dcc::PaintedTextureSet>(&set,
                                                                          1));
                    if (written > 0)
                        painted_textures_bound = false;
                }
        refresh_preview_textures();
        models_dirty = true;
        paint_unsaved = true;
        refresh_window_title();
        cursor = refreshed;
        selected_objects = {refreshed};
        return true;
    }
    std::string name;
    for (int extra = 0; extra < 1000; ++extra) {
        name = job.name + "_game";
        if (extra > 0) {
            char suffix[8];
            std::snprintf(suffix, sizeof suffix, ".%03d", extra);
            name += suffix;
        }
        bool taken = false;
        for (const auto &object : scene.objects)
            taken = taken || object.name == name;
        if (!taken)
            break;
    }
    auto node = scene.objects[static_cast<std::size_t>(source)];
    node.name = name;
    node.first_draw = 0;
    node.draw_count = 0;
    node.persistent_id = 0;
    scene.objects.push_back(std::move(node));
    const auto slot = scene.objects.size() - 1;
    if (object_xform.size() < scene.objects.size())
        object_xform.resize(scene.objects.size());
    object_xform[slot] = pose;
    const auto saved_draws = std::move(mesh_edit_draws);
    mesh_edit_draws = {look};
    begin_undo_group();
    const int created = register_new_object(name, &pose, false, true);
    install_edited_mesh(created, mesh, false);
    end_undo_group();
    mesh_edit_draws = saved_draws;
    refresh_preview_textures();
    models_dirty = true;
    paint_unsaved = true;
    refresh_window_title();
    cursor = created;
    selected_objects = {created};
    return true;
}

void Viewport::poll_engine_export() {
    if (!engine_export_job)
        return;
    auto &job = *engine_export_job;
    if (!job.done.load()) {
        const int stage = job.stage.load();
        int percent = job.permille.load() / 10;
        if (stage == 2)
            percent =
                static_cast<int>(job.bake_texels.load() * 100 /
                                 (std::uint64_t{job.texture} * job.texture));
        if (stage != job.shown_stage || percent != job.shown_percent) {
            job.shown_stage = stage;
            job.shown_percent = percent;
            say(std::string(job.into_scene ? "Game-Ready Copy: "
                                           : "Export for Engine: ") +
                job.name + ", " +
                (job.into_scene ? kCopyStages
                                : kEngineStages)[std::clamp(stage, 0, 3)] +
                "... " + std::to_string(std::clamp(percent, 0, 100)) +
                "%   Esc cancels");
        }
        return;
    }
    // A new object cannot join the scene under a session that holds an
    // object's geometry; it waits, finished, until that mode is left.
    if (job.into_scene && job.error.empty() &&
        (sculpt_on || paint.painting() || retopo.on || mesh_edit)) {
        if (!std::exchange(job.said_waiting, true))
            say("Game-ready copy of " + job.name +
                " is ready -- leave Sculpt, Paint, Retopo or Edit to add "
                "it   Esc discards it");
        return;
    }
    const auto owner = std::move(engine_export_job);
    if (job.error == "cancelled") {
        say(job.into_scene ? "Game-ready copy cancelled" : "Export cancelled");
        return;
    }
    if (!job.error.empty()) {
        say_error(std::string(job.into_scene ? "Game-Ready Copy failed: "
                                             : "Export for Engine failed: ") +
                  job.error);
        return;
    }
    char took[32];
    std::snprintf(took, sizeof took, "%.1f",
                  std::chrono::duration<double>(
                      std::chrono::steady_clock::now() - job.started)
                      .count());
    if (job.into_scene) {
        const auto count_before = object_count();
        if (!install_game_copy(job))
            return;
        if (object_count() == count_before)
            say("Refreshed " + job.refresh_name + " in " + took +
                " s: " + job.report + ". Ctrl+Z restores the previous copy");
        else
            say("Added " +
                scene.objects[static_cast<std::size_t>(count_before)].name +
                " in " + took + " s: " + job.report +
                ". P paints it; Ctrl+Z removes it");
        return;
    }
    say("Exported " + job.path.filename().string() + " in " + took +
        " s: " + job.report);
}

} // namespace formwright_viewport
