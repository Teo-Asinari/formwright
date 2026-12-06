// Every setting an agent can read and set by name
// (docs/AGENT_DRIVEN_WORKFLOW.md).
//
// Each property sets its field the way the panel that shows it does: the
// Render Settings rows step through adjust_render_setting, exactly as the
// arrow keys do, so their side effects (a world recapture, a restarted live
// trace) are the menu's own; paint layer edits record undo as the layer keys
// do; lookdev rows are written to theme.json as the lookdev panel writes
// them. Adding a setting is one line in the group it belongs to.
#include "viewport_agent.hpp"

#include "dcc/color_picker.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace formwright_viewport {
namespace {

using dcc::rec::Value;
using Props = std::vector<AgentProp>;

// "Clay Strips" -> "clay_strips", "Layer / Plateau" -> "layer_plateau".
std::string slug(std::string_view text) {
    std::string out;
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (std::isalnum(c) != 0)
            out += static_cast<char>(std::tolower(c));
        else if (!out.empty() && out.back() != '_')
            out += '_';
    }
    while (!out.empty() && out.back() == '_')
        out.pop_back();
    return out;
}

// --- kinds of property ---------------------------------------------------

AgentProp number(std::string name, float lo, float hi,
                 std::function<float()> get,
                 std::function<std::string(float)> set) {
    return {std::move(name),
            "number " + dcc::rec::number(lo) + " .. " + dcc::rec::number(hi),
            [get] { return dcc::rec::number(get()); },
            [lo, hi, set](const Value &v) -> std::string {
                if (v.kind != Value::Kind::number)
                    return "wants a number";
                return set(std::clamp(static_cast<float>(v.number), lo, hi));
            }};
}

AgentProp field(std::string name, float &f, float lo, float hi) {
    return number(
        std::move(name), lo, hi, [&f] { return f; },
        [&f](float x) {
            f = x;
            return std::string();
        });
}

AgentProp toggle(std::string name, std::function<bool()> get,
                 std::function<std::string(bool)> set) {
    return {std::move(name), "true or false",
            [get] { return get() ? "true" : "false"; },
            [set](const Value &v) -> std::string {
                if (v.kind != Value::Kind::boolean)
                    return "wants true or false";
                return set(v.flag);
            }};
}

AgentProp flag(std::string name, bool &b) {
    return toggle(
        std::move(name), [&b] { return b; },
        [&b](bool x) {
            b = x;
            return std::string();
        });
}

// One of `names`, read and written as its slug ("clay_strips"); an index
// is taken too.
AgentProp choice(std::string name, std::vector<std::string> names,
                 std::function<int()> get,
                 std::function<std::string(int)> set) {
    std::string about = "one of";
    for (const auto &n : names)
        about += (about.size() > 6 ? ", " : " ") + slug(n);
    return {
        std::move(name), about,
        [names, get] {
            const auto i = static_cast<std::size_t>(get());
            return dcc::rec::quote(i < names.size() ? slug(names[i]) : "");
        },
        [names, set, about](const Value &v) -> std::string {
            const auto n = static_cast<int>(names.size());
            if (v.kind == Value::Kind::number && v.number >= 0 && v.number < n)
                return set(static_cast<int>(v.number));
            for (int i = 0; i < n; ++i)
                if (slug(names[static_cast<std::size_t>(i)]) == slug(v.str()))
                    return set(i);
            return "wants " + about;
        }};
}

template <class Enum, std::size_t N>
AgentProp enum_field(std::string name, const char *const (&names)[N],
                     Enum &e) {
    return choice(
        std::move(name), {std::begin(names), std::end(names)},
        [&e] { return static_cast<int>(e); },
        [&e](int i) {
            e = static_cast<Enum>(i);
            return std::string();
        });
}

AgentProp vec3(std::string name, dcc::Vec3 &f) {
    return {std::move(name), "[x, y, z]",
            [&f] {
                return "[" + dcc::rec::number(f.x) + "," +
                       dcc::rec::number(f.y) + "," + dcc::rec::number(f.z) +
                       "]";
            },
            [&f](const Value &v) -> std::string {
                if (v.size() != 3)
                    return "wants [x, y, z]";
                f = {static_cast<float>(v[0].num()),
                     static_cast<float>(v[1].num()),
                     static_cast<float>(v[2].num())};
                return {};
            }};
}

// --- Render Settings rows ------------------------------------------------

// The value part of a row's label: "World:  Auto  (Sky and sun)" -> "Auto".
std::string row_value(const Viewport &v, int row) {
    auto label = v.render_setting_label(row);
    if (const auto at = label.find(":  "); at != std::string::npos)
        label = label.substr(at + 3);
    if (const auto at = label.find("  ("); at != std::string::npos)
        label = label.substr(0, at);
    return label;
}

// Steps the row as the arrow keys do until it shows `want`; puts it back
// when no step does.
std::string step_row_to(Viewport &v, int row, const std::string &want) {
    const auto before = row_value(v, row);
    for (const int direction : {1, -1}) {
        for (int i = 0; i < 64; ++i) {
            const auto now = row_value(v, row);
            if (slug(now) == slug(want))
                return {};
            v.adjust_render_setting(row, direction);
            if (row_value(v, row) == now)
                break; // the end of a list that does not wrap
        }
    }
    for (int i = 0; i < 64 && row_value(v, row) != before; ++i)
        v.adjust_render_setting(row, 1);
    return "no such value (it reads \"" + before + "\")";
}

AgentProp menu_row(Viewport &v, std::string name, int row, std::string about) {
    return {std::move(name), std::move(about),
            [&v, row] { return dcc::rec::quote(row_value(v, row)); },
            [&v, row](const Value &value) {
                return step_row_to(v, row,
                                   value.kind == Value::Kind::number
                                       ? dcc::rec::number(value.number)
                                       : value.str());
            }};
}

AgentProp render_color_property(Viewport &v, std::string name,
                                std::string dcc::ColorSettings::*member) {
    return {std::move(name),
            "OpenColorIO setting; config is a .ocio file path",
            [&v, member] {
                return dcc::rec::quote(v.render_preferences.color.*member);
            },
            [&v, member](const Value &value) -> std::string {
                if (value.kind != Value::Kind::string)
                    return "wants text";
                auto next = v.render_preferences;
                if (member == &dcc::ColorSettings::config)
                    next.color = {};
                next.color.*member = value.str();
                return v.apply_render_preferences(next, true);
            }};
}

void render_props(Viewport &v, Props &out) {
    // Cycles' Light Tree switch, and whether emissive meshes are sampled as
    // lights at all (off leaves them to the BSDF's rays).
    out.push_back(toggle(
        "render.light_tree",
        [&v] { return v.render_preferences.light_paths.light_tree; },
        [&v](bool enabled) {
            auto next = v.render_preferences;
            next.light_paths.light_tree = enabled;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(toggle(
        "render.emission_sampling",
        [&v] { return v.render_preferences.light_paths.emission_sampling; },
        [&v](bool enabled) {
            auto next = v.render_preferences;
            next.light_paths.emission_sampling = enabled;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(toggle(
        "render.adaptive_sampling",
        [&v] { return v.render_preferences.light_paths.adaptive_sampling; },
        [&v](bool enabled) {
            auto next = v.render_preferences;
            next.light_paths.adaptive_sampling = enabled;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(number(
        "render.noise_threshold", 0.0001F, 1.F,
        [&v] { return v.render_preferences.light_paths.noise_threshold; },
        [&v](float threshold) {
            auto next = v.render_preferences;
            next.light_paths.noise_threshold = threshold;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(number(
        "render.min_samples", 16.F, 4096.F,
        [&v] {
            return static_cast<float>(
                v.render_preferences.light_paths.adaptive_min_samples);
        },
        [&v](float minimum) {
            if (std::floor(minimum) != minimum)
                return std::string("minimum samples must be an integer");
            auto next = v.render_preferences;
            next.light_paths.adaptive_min_samples =
                static_cast<std::uint32_t>(minimum);
            return v.apply_render_preferences(next, true);
        }));
    for (const auto &limit : dcc::kTraceLimits)
        out.push_back(
            {std::string("render.bounces.") + limit.key,
             "integer bounce limit; zero disables continuation",
             [&v, limit] {
                 return std::to_string(v.render_preferences.light_paths.*
                                       limit.member);
             },
             [&v, limit](const Value &value) -> std::string {
                 if (value.kind != Value::Kind::number ||
                     !std::isfinite(value.number) || value.number < 0 ||
                     value.number > limit.maximum ||
                     value.number != static_cast<std::uint32_t>(value.number))
                     return "bounce limit is out of range or not an integer";
                 auto next = v.render_preferences;
                 next.light_paths.*limit.member =
                     static_cast<std::uint32_t>(value.number);
                 return v.apply_render_preferences(next, true);
             }});
    if (v.cursor >= 0 && v.cursor < v.object_count()) {
        const char *names[]{"camera", "diffuse", "glossy", "transmission",
                            "shadow"};
        for (unsigned i = 0; i < 5; ++i) {
            const auto bit = 1U << i;
            out.push_back(toggle(
                std::string("object.ray_") + names[i],
                [&v, bit] {
                    return (v.scene.objects[static_cast<std::size_t>(v.cursor)]
                                .ray_visibility &
                            bit) != 0;
                },
                [&v, bit](bool on) {
                    if (v.cursor < 0 || v.cursor >= v.object_count())
                        return std::string("Select an object");
                    auto before = v.outliner_places();
                    auto &mask =
                        v.scene.objects[static_cast<std::size_t>(v.cursor)]
                            .ray_visibility;
                    mask = on ? mask | bit : mask & ~bit;
                    if (v.outliner_commit(std::move(before)))
                        v.outliner_tree_changed();
                    return std::string();
                }));
        }
    }
    if (v.cursor >= 0 && v.cursor < v.object_count())
        out.push_back(toggle(
            "object.shadow_catcher",
            [&v] {
                return v.scene.objects[static_cast<std::size_t>(v.cursor)]
                    .shadow_catcher;
            },
            [&v](bool on) {
                if (v.cursor < 0 || v.cursor >= v.object_count())
                    return std::string("Select an object");
                auto before = v.outliner_places();
                v.scene.objects[static_cast<std::size_t>(v.cursor)]
                    .shadow_catcher = on;
                if (v.outliner_commit(std::move(before)))
                    v.outliner_tree_changed();
                return std::string();
            }));
    if (v.cursor >= 0 && v.cursor < v.object_count())
        out.push_back(toggle(
            "object.flat_shading",
            [&v] {
                return v.scene.objects[static_cast<std::size_t>(v.cursor)]
                    .flat_shading;
            },
            [&v](bool on) {
                if (v.cursor < 0 || v.cursor >= v.object_count())
                    return std::string("Select an object");
                v.set_flat_shading(on);
                return std::string();
            }));
    out.push_back(toggle(
        "render.passes", [&v] { return v.render_preferences.passes; },
        [&v](bool on) {
            auto next = v.render_preferences;
            next.passes = on;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(toggle(
        "render.cryptomatte",
        [&v] { return v.render_preferences.cryptomatte; },
        [&v](bool on) {
            auto next = v.render_preferences;
            next.cryptomatte = on;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(menu_row(
        v, "render.file_format", 18,
        "PNG 8-bit, PNG 16-bit, OpenEXR Half/Float, Multilayer Half/Float"));
    out.push_back(toggle(
        "render.png_transparent",
        [&v] { return v.render_preferences.transparent; },
        [&v](bool on) {
            auto next = v.render_preferences;
            next.transparent = on;
            return v.apply_render_preferences(next, true);
        }));
    out.push_back(render_color_property(v, "render.ocio_config",
                                        &dcc::ColorSettings::config));
    out.push_back(render_color_property(v, "render.ocio_input",
                                        &dcc::ColorSettings::input_space));
    out.push_back(render_color_property(v, "render.ocio_display",
                                        &dcc::ColorSettings::display));
    out.push_back(render_color_property(v, "render.ocio_view",
                                        &dcc::ColorSettings::view));
    out.push_back(render_color_property(v, "render.ocio_look",
                                        &dcc::ColorSettings::look));
    out.push_back(menu_row(v, "render.tone_map", 0, "standard, filmic, agx"));
    out.push_back(number(
        "render.exposure", -6.F, 6.F, [&v] { return v.trace_exposure; },
        [&v](float value) {
            v.trace_exposure = value;
            return v.persist_viewport_preferences();
        }));
    out.push_back(menu_row(v, "render.viewport_denoise", 2,
                           "as the menu reads: off, edge-aware, OIDN"));
    out.push_back(menu_row(v, "render.render_denoise", 3,
                           "as the menu reads: off, edge-aware, OIDN"));
    out.push_back(number(
        "render.denoise_strength", .25F, 4.F,
        [&v] { return v.denoise_strength; },
        [&v](float value) {
            v.denoise_strength = value;
            return v.persist_viewport_preferences();
        }));
    out.push_back(
        menu_row(v, "render.samples", 17, "F12 sample limit: 1 to 65536"));
    out.push_back(menu_row(v, "render.viewport_samples", 5,
                           "the menu's steps: 1, 2, 4, 8, 10, 16, ..."));
    out.push_back(menu_row(v, "render.viewport_resolution", 6,
                           "Auto, 1/1, 1/2, 1/3, 1/4, 1080p"));
    out.push_back(
        field("render.subsurface_scale", v.subsurface_scale, 0.01F, 100.F));
    out.push_back(menu_row(v, "render.camera", 13,
                           "Auto, View, or a camera object's name"));
    out.push_back(menu_row(v, "render.resolution", 14,
                           "Window or WxH, as the menu lists them"));
    out.push_back(menu_row(v, "render.percent", 15,
                           "25%, 50%, 75%, 100%, 150%, 200%, 400%"));
    out.push_back(toggle(
        "render.gpu", [&v] { return v.gpu_tracing; },
        [&v](bool on) {
            if (on != v.gpu_tracing)
                v.adjust_render_setting(16, 1);
            return std::string();
        }));
}

// A world value: the live key holds the world revision, so a change
// recaptures the scene, as the menu's rows do.
AgentProp world_number(Viewport &v, std::string name, float &f, float lo,
                       float hi) {
    return number(
        std::move(name), lo, hi, [&f] { return f; },
        [&v, &f](float x) {
            f = x;
            ++v.world_revision;
            return std::string();
        });
}

void world_props(Viewport &v, Props &out) {
    out.push_back(menu_row(v, "world.source", 7,
                           "Auto, Sky and sun, HDRI, Scene colour, Off"));
    out.push_back(
        world_number(v, "world.strength", v.world_strength, 0.01F, 100.F));
    out.push_back(
        world_number(v, "world.rotation", v.world_rotation, 0.F, 360.F));
    out.push_back(flag("world.background", v.world_background));
    out.push_back(field("world.exposure", v.env_exposure, 0.F, 100.F));
    out.push_back({"world.hdri", "an image path; \"\" clears it",
                   [&v] { return dcc::rec::quote(v.world_hdri.string()); },
                   [&v](const Value &value) -> std::string {
                       if (value.str().empty()) {
                           v.world_image.reset();
                           v.world_hdri.clear();
                           ++v.world_revision;
                           return {};
                       }
                       if (!v.load_world_hdri(value.str()))
                           return "cannot load " + value.str();
                       v.world_source = Viewport::WorldSource::hdri;
                       return {};
                   }});
}

// --- view and panels -------------------------------------------------------

void view_props(Viewport &v, Props &out) {
    static constexpr const char *kShades[]{"wireframe", "solid", "material",
                                           "rendered", "path traced"};
    out.push_back(choice(
        "uv.visualization",
        {"islands", "density", "stretch", "islands_density"},
        [&v] { return static_cast<int>(v.uv_visualization); },
        [&v](int mode) {
            v.set_uv_visualization(static_cast<dcc::UvVisualization>(mode));
            return std::string();
        }));
    out.push_back(field("uv.density_target", v.uv_density_target, 0.F, 1e9F));
    out.push_back(
        field("uv.checker_squares", v.uv_checker_squares, 1.F, 512.F));
    out.push_back(flag("sculpt.voxel_size_overlay", v.show_voxel_size));
    out.push_back(vec3("camera.target", v.target));
    out.push_back(field("camera.yaw", v.yaw, -1000.F, 1000.F));
    out.push_back(field("camera.pitch", v.pitch, -1.57F, 1.57F));
    out.push_back(field("camera.distance", v.distance, Viewport::kMinDistance,
                        Viewport::kMaxDistance));
    out.push_back(flag("camera.ortho", v.ortho));
    out.push_back(field("camera.view_half", v.view_half, 0.05F, 1.5F));
    out.push_back(enum_field("shading", kShades, v.shade));
    out.push_back(field("exposure", v.exposure, -10.F, 10.F));
    out.push_back(flag("panel.outliner", v.outliner_open));
    out.push_back(flag("panel.memory", v.show_memory));
    out.push_back(flag("panel.tools", v.workspace_tools));
    out.push_back(flag("panel.properties", v.workspace_properties));
    out.push_back(flag("panel.tool_readout", v.workspace_details));
    out.push_back(choice(
        "panel.properties_tab",
        {"object", "tool", "material", "world", "render", "data", "bake",
         "layers"},
        [&v] { return v.workspace_tab; },
        [&v](int tab) {
            v.workspace_properties = true;
            v.workspace_tab = tab;
            v.workspace_property_scroll = 0;
            return std::string();
        }));
    out.push_back(toggle(
        "panel.flat_ui", [] { return kFlatUi; },
        [&v](bool on) {
            if (on != kFlatUi)
                v.toggle_flat_ui();
            return std::string();
        }));
    out.push_back(toggle(
        "panel.lookdev", [&v] { return v.lookdev_open; },
        [&v](bool on) {
            if (on != v.lookdev_open)
                v.toggle_lookdev();
            return std::string();
        }));
    out.push_back(toggle(
        "panel.world_editor", [&v] { return v.node_editor.open; },
        [&v](bool on) {
            if (on != v.node_editor.open)
                v.toggle_node_editor();
            return std::string();
        }));
}

// --- brushes ---------------------------------------------------------------

void surface_brush_props(Viewport &v, Props &out) {
    static constexpr const char *kFalloffs[]{"linear", "smoothstep",
                                             "constant"};
    // Named on the shown, Z-up, axes: stored Y is shown Z.
    static constexpr const char *kAxes[]{"x", "z", "y"};
    auto &b = v.surface_brush;
    const auto [lo, hi] = v.surface_radius_limits();
    out.push_back(
        enum_field("surface_brush.mode", dcc::kSurfaceBrushNames, b.mode));
    out.push_back(field("surface_brush.radius", b.radius, lo, hi));
    out.push_back(field("surface_brush.strength", b.strength, 0.F, 1.F));
    out.push_back(field("surface_brush.spacing", b.spacing, 0.02F,
                        dcc::kSculptMaxSpacing));
    out.push_back(enum_field("surface_brush.falloff", kFalloffs, b.falloff));
    out.push_back(flag("surface_brush.symmetry_x", b.symmetry_x));
    // Stored Z (shown Y) before stored Y (shown Z): the panel lists them.
    out.push_back(flag("surface_brush.symmetry_z", b.symmetry_z));
    out.push_back(flag("surface_brush.symmetry_y", b.symmetry_y));
    out.push_back(number(
        "surface_brush.radial_count", 1.F,
        static_cast<float>(dcc::kSurfaceRadialMax),
        [&b] { return static_cast<float>(b.radial_count); },
        [&b](float x) {
            b.radial_count = static_cast<std::uint8_t>(x);
            return std::string();
        }));
    out.push_back(
        enum_field("surface_brush.radial_axis", kAxes, b.radial_axis));
    out.push_back(
        flag("surface_brush.auto_mask_topology", b.auto_mask_topology));
    out.push_back(flag("surface_brush.auto_mask_cavity", b.auto_mask_cavity));
    out.push_back(flag("surface_brush.auto_mask_cavity_invert",
                       b.auto_mask_cavity_invert));
    out.push_back(
        flag("surface_brush.auto_mask_boundary", b.auto_mask_boundary));
    out.push_back(
        flag("surface_brush.auto_mask_front_faces", b.auto_mask_front_faces));
    out.push_back(
        flag("surface_brush.auto_mask_occlusion", b.auto_mask_occlusion));
    out.push_back(
        flag("surface_brush.auto_mask_face_set", b.auto_mask_face_set));
    out.push_back(
        field("surface_brush.pressure_gamma", b.pressure_gamma, 0.1F, 5.F));
    out.push_back(flag("surface_brush.pressure_size", b.pressure_size));
    out.push_back(field("surface_brush.jitter", b.jitter, 0.F, 1.F));
    out.push_back(
        field("surface_brush.random_rotation", b.random_rotation, 0.F, 1.F));
    out.push_back(field("surface_brush.noise", b.noise, 0.F, 1.F));
    out.push_back(
        field("surface_brush.noise_scale", b.noise_scale, 0.05F, 10.F));
}

void voxel_brush_props(Viewport &v, Props &out) {
    static constexpr const char *kFalloffs[]{"linear", "smoothstep",
                                             "constant"};
    out.push_back(number(
        "sculpt.remesh_voxel_size", 1e-9F, 1e9F,
        [&v] { return v.active_remesh_voxel(); },
        [&v](float value) {
            v.set_sculpt_remesh_voxel(value);
            v.show_remesh_guide = true;
            return std::string();
        }));
    auto &b = v.sculpt_brush;
    const auto [lo, hi] = v.sculpt_radius_limits();
    out.push_back(
        enum_field("voxel_brush.mode", Viewport::kSculptBrushNames, b.mode));
    out.push_back(field("voxel_brush.radius", b.radius, lo, hi));
    out.push_back(field("voxel_brush.strength", b.strength, 0.F, 1.F));
    out.push_back(field("voxel_brush.spacing", b.spacing, 0.02F,
                        dcc::kSculptMaxSpacing));
    out.push_back(enum_field("voxel_brush.falloff", kFalloffs, b.falloff));
    out.push_back(flag("voxel_brush.symmetry_x", b.symmetry_x));
    out.push_back(flag("voxel_brush.symmetry_z", b.symmetry_z));
    out.push_back(flag("voxel_brush.symmetry_y", b.symmetry_y));
    out.push_back(
        field("voxel_brush.pressure_gamma", b.pressure_gamma, 0.1F, 5.F));
    out.push_back(flag("voxel_brush.pressure_size", b.pressure_size));
    out.push_back(
        enum_field("sculpt.tool", Viewport::kSculptToolNames, v.sculpt_tool));
    out.push_back(enum_field("sculpt.stroke", Viewport::kSculptStrokeNames,
                             v.sculpt_stroke_mode));
    auto primitive = enum_field("sculpt.stamp_shape",
                                Viewport::kStampShapeNames, v.stamp_shape);
    primitive.set = [&v, set = primitive.set](const Value &value) {
        auto error = set(value);
        if (error.empty())
            v.saved_stamp_index = -1;
        return error;
    };
    out.push_back(std::move(primitive));
    out.push_back(flag("sculpt.stamp_subtract", v.stamp_subtract));
    out.push_back(flag("sculpt.stamp_grid", v.stamp_grid));
    out.push_back(flag("sculpt.stamp_live_edit", v.stamp_live_edit));
    out.push_back(flag("sculpt.stamp_trail", v.stamp_trail));
    out.push_back(number(
        "sculpt.stamp_trail_spacing", 0.1F, 3.F,
        [&v] { return v.stamp_trail_spacing; },
        [&v](float x) {
            v.stamp_trail_spacing = x;
            return std::string();
        }));
    out.push_back(number(
        "sculpt.stamp_blend", 0.F, 1.F, [&v] { return v.stamp_blend; },
        [&v](float x) {
            v.set_stamp_blend(x);
            return std::string();
        }));
    v.ensure_saved_stamps();
    std::vector<std::string> stamps{"Primitive"};
    for (const auto &stamp : v.saved_stamps)
        stamps.push_back(stamp.name);
    out.push_back(choice(
        "sculpt.stamp_asset", stamps, [&v] { return v.saved_stamp_index + 1; },
        [&v](int i) {
            v.saved_stamp_index = i - 1;
            return std::string();
        }));
    out.push_back({"sculpt.import_stamp", "path: a glTF, OBJ or .blend file",
                   [] { return std::string("\"\""); },
                   [&v](const Value &value) -> std::string {
                       if (value.kind != Value::Kind::string)
                           return "wants a file path";
                       const auto before = v.saved_stamps.size();
                       v.import_stamp_file(std::filesystem::path(value.text));
                       return v.saved_stamps.size() > before
                                  ? std::string()
                                  : "could not import " + value.text;
                   }});
    out.push_back(toggle(
        "sculpt.save_stamp", [] { return false; },
        [&v](bool on) {
            if (on)
                v.save_sculpt_stamp();
            return std::string();
        }));
    out.push_back(field("snap.step_m", v.snap_step_m, 0.F, 1000.F));
    out.push_back(flag("snap.increments", v.snap_increments));
    out.push_back(flag("snap.surface", v.snap_surface));
    out.push_back(flag("view.transform_handles", v.show_xf_handles));
    out.push_back(flag("view.mirror_plane", v.show_symmetry_plane));
    out.push_back(flag("snap.align_normal", v.snap_align_normal));
    out.push_back(flag("sculpt.tube_subtract", v.tube_subtract));
    out.push_back(flag("sculpt.invert", v.sculpt_invert));
    out.push_back(
        field("sculpt.tube_smoothing", v.tube_follow.response, 0.02F, 1.F));
    // Volumetric paint: roughness and metallic are the texture brush's.
    out.push_back(field("voxel_paint.roughness",
                        v.channel_scalar[kChRoughness], 0.F, 1.F));
    out.push_back(field("voxel_paint.metallic", v.channel_scalar[kChMetallic],
                        0.F, 1.F));
    out.push_back(field("voxel_paint.depth", v.voxel_paint_depth, 0.F, 3.F));
    out.push_back(flag("voxel_paint.surface_only", v.voxel_paint_surface));
    out.push_back(flag("voxel_paint.relief_erase", v.voxel_relief_erase));
    {
        std::vector<std::string> names{"None"};
        for (const auto &path : v.material_library())
            names.push_back(path.stem().string());
        for (const auto &path : v.texture_set_library())
            names.push_back(path.filename().string());
        out.push_back(choice(
            "voxel_paint.pattern", names, [&v] { return v.voxel_pattern; },
            [&v](int i) {
                v.voxel_pattern = i;
                return std::string();
            }));
    }
    out.push_back(
        field("voxel_paint.pattern_size", v.voxel_pattern_size, 0.01F, 4.F));
    out.push_back(field("voxel_paint.pattern_relief", v.voxel_pattern_relief,
                        0.F, 10.F));
    out.push_back(flag("voxel_paint.pattern_height", v.voxel_pattern_height));
    out.push_back(flag("voxel_paint.clay", v.voxel_paint_clay));
    // Surface detail: leave it, smooth it away, or lay a pattern.
    {
        std::vector<std::string> details{"Leave as is", "Smooth away"};
        for (std::uint8_t p = 1; p <= dcc::kDetailPatterns; ++p)
            details.emplace_back(dcc::detail_pattern_name(p));
        out.push_back(choice(
            "voxel_paint.detail", details, [&v] { return v.voxel_detail; },
            [&v](int i) {
                v.voxel_detail = i;
                return std::string();
            }));
    }
    out.push_back(
        field("voxel_paint.detail_depth", v.voxel_detail_depth, 0.F, 1.F));
    out.push_back(
        field("voxel_paint.detail_size", v.voxel_detail_size, 0.F, 1.F));
    out.push_back(flag("sculpt.voxel_default", v.voxel_sculpt_default));
    // Brush materials, by name; and a switch that saves the current values
    // as a new one.
    v.ensure_brush_materials();
    std::vector<std::string> materials;
    for (const auto &m : v.brush_materials)
        materials.push_back(m.name);
    out.push_back(choice(
        "paint.material", materials,
        [&v] { return std::max(v.brush_material_index, 0); },
        [&v](int i) {
            v.apply_brush_material(static_cast<std::size_t>(i));
            return std::string();
        }));
    out.push_back(toggle(
        "paint.save_material", [] { return false; },
        [&v](bool on) {
            if (on)
                v.save_brush_material();
            return std::string();
        }));
}

// --- painting --------------------------------------------------------------

void paint_props(Viewport &v, Props &out) {
    out.push_back(field("paint.radius", v.brush_radius, 1.F, 2000.F));
    out.push_back(field("paint.hardness", v.brush_hardness, 0.F, 1.F));
    out.push_back(field("paint.opacity", v.brush_opacity, 0.F, 1.F));
    out.push_back(field("paint.spacing", v.brush_spacing, 0.01F, 2.F));
    // Brush dynamics and presets.
    auto &d = v.paint_dynamics;
    out.push_back(field("paint.scatter", v.paint_scatter, 0.F, 2.F));
    out.push_back(field("paint.size_jitter", v.paint_size_jitter, 0.F, 1.F));
    out.push_back(flag("paint.random_turn", v.paint_random_turn));
    out.push_back(flag("paint.pressure_opacity", d.pressure_opacity));
    out.push_back(flag("paint.pressure_size", d.pressure_size));
    out.push_back(field("paint.min_size", d.min_size, 0.F, 1.F));
    out.push_back(field("paint.pressure_gamma", d.pressure_gamma, 0.1F, 5.F));
    out.push_back(field("paint.opacity_jitter", d.opacity_jitter, 0.F, 1.F));
    out.push_back(field("paint.angle_jitter", d.angle_jitter, 0.F, 1.F));
    out.push_back(field("paint.hue_jitter", d.hue_jitter, 0.F, 1.F));
    out.push_back(
        field("paint.saturation_jitter", d.saturation_jitter, 0.F, 1.F));
    out.push_back(field("paint.value_jitter", d.value_jitter, 0.F, 1.F));
    out.push_back(number(
        "paint.cluster", 1.F, static_cast<float>(dcc::kMaxBrushCluster),
        [&d] { return static_cast<float>(d.cluster); },
        [&d](float x) {
            d.cluster = std::clamp(static_cast<int>(std::lround(x)), 1,
                                   dcc::kMaxBrushCluster);
            return std::string();
        }));
    {
        v.ensure_brush_presets();
        std::vector<std::string> names;
        for (const auto &p : v.brush_presets)
            names.push_back(p.name);
        out.push_back(choice(
            "paint.brush_preset", names,
            [&v] { return std::max(v.brush_preset_index, 0); },
            [&v](int i) {
                v.apply_brush_preset(static_cast<std::size_t>(i));
                return std::string();
            }));
    }
    out.push_back(toggle(
        "paint.save_brush", [] { return false; },
        [&v](bool on) {
            if (on)
                v.save_brush_preset();
            return std::string();
        }));
    out.push_back(choice(
        "paint.channel", {std::begin(kChannelNames), std::end(kChannelNames)},
        [&v] { return static_cast<int>(v.paint_channel); },
        [&v](int i) {
            v.paint_channel = static_cast<std::size_t>(i);
            return std::string();
        }));
    out.push_back(
        {"paint.color", "[r, g, b] 0 .. 1, the channel's colour",
         [&v] {
             const auto c = dcc::hsv_to_rgb(v.channel_hsv[v.paint_channel]);
             return "[" + dcc::rec::number(c.r) + "," + dcc::rec::number(c.g) +
                    "," + dcc::rec::number(c.b) + "]";
         },
         [&v](const Value &c) -> std::string {
             if (c.size() != 3)
                 return "wants [r, g, b]";
             v.channel_hsv[v.paint_channel] = dcc::rgb_to_hsv(
                 {std::clamp(static_cast<float>(c[0].num()), 0.F, 1.F),
                  std::clamp(static_cast<float>(c[1].num()), 0.F, 1.F),
                  std::clamp(static_cast<float>(c[2].num()), 0.F, 1.F)});
             return {};
         }});
    // Export for Engine and Game-Ready Copy: the triangle budget and the
    // texture size their dialog offers.
    out.push_back(choice(
        "game_copy.triangles", {"5k", "20k", "50k", "100k"},
        [&v] { return static_cast<int>(v.engine_triangles_choice); },
        [&v](int i) {
            v.engine_triangles_choice = static_cast<std::size_t>(i);
            return std::string();
        }));
    out.push_back(choice(
        "game_copy.texture", {"1K", "2K", "4K", "256/m", "512/m", "1024/m"},
        [&v] { return static_cast<int>(v.engine_texture_choice); },
        [&v](int i) {
            v.engine_texture_choice = static_cast<std::size_t>(i);
            return std::string();
        }));
    // The colour picker panel (K in Paint, the colour swatch in voxel Paint).
    out.push_back(flag("paint.picker_open", v.picker_open));
    // The picker's H, S and V rows: hue in degrees, saturation and value in
    // percent, as the painter reads and types them.
    out.push_back(number(
        "paint.color_hue", 0.F, 360.F,
        [&v] { return v.channel_hsv[v.paint_channel].h; },
        [&v](float x) {
            v.channel_hsv[v.paint_channel].h = std::fmod(x, 360.F);
            return std::string();
        }));
    out.push_back(number(
        "paint.color_saturation", 0.F, 100.F,
        [&v] { return v.channel_hsv[v.paint_channel].s * 100.F; },
        [&v](float x) {
            v.channel_hsv[v.paint_channel].s = x / 100.F;
            return std::string();
        }));
    out.push_back(number(
        "paint.color_value", 0.F, 100.F,
        [&v] { return v.channel_hsv[v.paint_channel].v * 100.F; },
        [&v](float x) {
            v.channel_hsv[v.paint_channel].v = x / 100.F;
            return std::string();
        }));
    out.push_back(number(
        "paint.value", 0.F, 1.F,
        [&v] { return v.channel_scalar[v.paint_channel]; },
        [&v](float x) {
            v.channel_scalar[v.paint_channel] = x;
            return std::string();
        }));
    out.push_back(toggle(
        "paint.armed", [&v] { return v.channel_armed[v.paint_channel]; },
        [&v](bool on) {
            v.channel_armed[v.paint_channel] = on;
            return std::string();
        }));
    out.push_back(flag("paint.image_enabled", v.paint_image_enabled));
    out.push_back(choice(
        "paint.image_projection", {"Brush Footprint", "View Stencil"},
        [&v] { return v.paint_profile_stencil ? 1 : 0; },
        [&v](int i) {
            v.paint_profile_stencil = i == 1;
            return std::string();
        }));
    out.push_back(choice(
        "paint.image_usage",
        {"Coverage", "Normal Relief", "Height Profile", "Normal and Height",
         "Normal Map"},
        [&v] { return static_cast<int>(v.paint_image_usage); },
        [&v](int i) {
            v.paint_image_usage = static_cast<dcc::BrushImageUsage>(i);
            if (i == 1 || i == 3 || i == 4)
                v.channel_armed[kChNormal] = true;
            if (i == 2 || i == 3)
                v.channel_armed[kChHeight] = true;
            return std::string();
        }));
    out.push_back(choice(
        "paint.image_channel", {"Grayscale", "Alpha Channel"},
        [&v] { return static_cast<int>(v.paint_image_channel); },
        [&v](int i) {
            v.paint_image_channel = static_cast<dcc::BrushImageChannel>(i);
            v.apply_image_levels();
            return std::string();
        }));
    out.push_back(choice(
        "paint.resolution", {"1K", "2K", "4K"},
        [&v] { return v.paint_resolution_choice; },
        [&v](int i) {
            v.paint_resolution_choice = std::clamp(i, 0, 2);
            const int px = kPaintResolutions[static_cast<std::size_t>(
                v.paint_resolution_choice)];
            v.say("New paint sessions start at " + std::to_string(px) + " px" +
                  (v.paint.active()
                       ? "; this mesh keeps " +
                             std::to_string(v.paint.resolution) + " px"
                       : std::string()));
            return std::string();
        }));
    // A smart material laid over the voxel sculpt, by name or file stem;
    // whether one is still being laid; and Re-apply.
    out.push_back({"sculpt.smart_material", "smart material name",
                   [&v] {
                       return dcc::rec::quote(
                           v.remembered_smart_material().stem().string());
                   },
                   [&v](const Value &value) -> std::string {
                       if (value.kind != Value::Kind::string)
                           return "wants a smart material's name";
                       v.ensure_brush_materials();
                       const auto wanted = ascii_lower(value.text);
                       for (const auto &entry : v.smart_entries)
                           if (ascii_lower(entry.name) == wanted ||
                               ascii_lower(entry.path.stem().string()) ==
                                   wanted) {
                               v.apply_voxel_smart_material(entry.path);
                               return {};
                           }
                       return "no smart material named " + value.text;
                   }});
    out.push_back(toggle(
        "sculpt.smart_material_busy",
        [&v] { return v.voxel_smart_job.has_value(); },
        [](bool) { return std::string("read only"); }));
    out.push_back(toggle(
        "sculpt.reapply_smart_material", [] { return false; },
        [&v](bool on) {
            if (on)
                v.reapply_voxel_smart_material();
            return std::string();
        }));
    out.push_back({"paint.import_texture_set", "folder path",
                   [] { return dcc::rec::quote(""); },
                   [&v](const Value &value) -> std::string {
                       if (value.kind != Value::Kind::string)
                           return "wants a folder path";
                       v.import_texture_folder(
                           std::filesystem::path(value.text));
                       return {};
                   }});
    out.push_back(toggle(
        "paint.material_library", [&v] { return v.material_library_open; },
        [&v](bool open) {
            v.open_material_library(open);
            return std::string();
        }));
    out.push_back({"paint.material_library_search", "text",
                   [&v] { return dcc::rec::quote(v.material_library_search); },
                   [&v](const Value &value) -> std::string {
                       if (value.kind != Value::Kind::string)
                           return "expects a string";
                       v.material_library_search = value.text;
                       v.material_library_scroll = 0.F;
                       return {};
                   }});
    out.push_back(toggle(
        "paint.alpha_library", [&v] { return v.alpha_browser_open; },
        [&v](bool open) {
            v.open_alpha_browser(open, v.paint_profile_stencil);
            return std::string();
        }));
    out.push_back({"paint.alpha_library_add", "folder path",
                   [] { return dcc::rec::quote(""); },
                   [&v](const Value &value) -> std::string {
                       if (value.kind != Value::Kind::string)
                           return "wants a folder path";
                       v.add_alpha_root(value.str());
                       return {};
                   }});
    out.push_back(toggle(
        "paint.image_normalize", [&v] { return v.paint_image_normalize; },
        [&v](bool on) {
            v.paint_image_normalize = on;
            v.apply_image_levels();
            return std::string();
        }));
    out.push_back(
        field("paint.image_opacity", v.paint_image_opacity, 0.F, 1.F));
    out.push_back(flag("paint.image_coverage", v.paint_image_coverage));
    out.push_back(field("paint.image_preview_opacity",
                        v.paint_image_preview_opacity, 0.F, 1.F));
    out.push_back(
        field("paint.profile_strength", v.paint_profile_strength, 0.F, 10.F));
    out.push_back(flag("paint.profile_invert", v.paint_profile_invert));
    out.push_back(number(
        "paint.image_scale_x", 0.05F, 4.F,
        [&v] {
            return v.paint_profile_stencil ? v.sculpt_stencil.scale
                                           : v.sculpt_brush.alpha.scale;
        },
        [&v](float x) {
            if (v.paint_profile_stencil)
                v.sculpt_stencil.scale = x;
            else {
                v.sculpt_brush.alpha.scale = x;
                v.surface_brush.alpha.scale = x;
            }
            return std::string();
        }));
    out.push_back(number(
        "paint.image_scale_y", 0.05F, 4.F,
        [&v] {
            return v.paint_profile_stencil ? (v.paint_stencil_height > 0.F
                                                  ? v.paint_stencil_height
                                                  : v.sculpt_stencil.scale)
                                           : v.paint_alpha_scale_y;
        },
        [&v](float y) {
            if (v.paint_profile_stencil)
                v.paint_stencil_height = y;
            else
                v.paint_alpha_scale_y = y;
            return std::string();
        }));
    out.push_back(number(
        "paint.image_rotation", -360.F, 360.F,
        [&v] {
            return (v.paint_profile_stencil ? v.sculpt_stencil.rotation
                                            : v.sculpt_brush.alpha.rotation) *
                   57.2957795F;
        },
        [&v](float angle) {
            const float r = angle * 0.01745329252F;
            if (v.paint_profile_stencil)
                v.sculpt_stencil.rotation = r;
            else {
                v.sculpt_brush.alpha.rotation = r;
                v.surface_brush.alpha.rotation = r;
            }
            return std::string();
        }));
    out.push_back(
        field("paint.image_position_x", v.sculpt_stencil.center_x, 0.F, 1.F));
    out.push_back(
        field("paint.image_position_y", v.sculpt_stencil.center_y, 0.F, 1.F));
    for (const bool stencil : {false, true}) {
        out.push_back({stencil ? "paint.stencil_file" : "paint.alpha_file",
                       "image file path",
                       [&v, stencil] {
                           return dcc::rec::quote(stencil
                                                      ? v.paint_stencil_path
                                                      : v.paint_alpha_path);
                       },
                       [&v, stencil](const Value &value) -> std::string {
                           if (value.kind != Value::Kind::string)
                               return "wants an image path";
                           try {
                               v.load_brush_image_file(value.str(), stencil);
                               return {};
                           } catch (const std::exception &e) {
                               return e.what();
                           }
                       }});
    }
}

// An edit to the active paint layer, as the layer keys make one: one undo
// step, the composite redone.
std::string layer_edit(Viewport &v, const char *label,
                       const std::function<void(PaintLayer &)> &edit) {
    auto *layer = v.paint.layer();
    if (layer == nullptr)
        return "no paint layer: enter Paint mode on an object";
    const auto before = layer_procedural_state(*layer);
    edit(*layer);
    v.paint.composite_dirty = true;
    v.paint_unsaved = true;
    v.record_layer_edit(label, before);
    return {};
}

float layer_number(Viewport &v, float PaintLayer::*member) {
    const auto *layer = v.paint.layer();
    return layer == nullptr ? 0.F : layer->*member;
}

void layer_props(Viewport &v, Props &out) {
    std::vector<std::string> names;
    for (const auto &layer : v.paint.layers)
        names.push_back(layer.name);
    std::vector<std::string> blends;
    for (int i = 0; i < static_cast<int>(dcc::LayerBlend::count); ++i)
        blends.emplace_back(
            dcc::layer_blend_name(static_cast<dcc::LayerBlend>(i)));
    out.push_back(choice(
        "layer.active", names,
        [&v] { return static_cast<int>(v.paint.active_layer); },
        [&v](int i) {
            v.paint.active_layer = static_cast<std::size_t>(i);
            return std::string();
        }));
    out.push_back(number(
        "layer.opacity", 0.F, 1.F,
        [&v] { return layer_number(v, &PaintLayer::opacity); },
        [&v](float x) {
            return layer_edit(v, "Layer opacity",
                              [x](PaintLayer &l) { l.opacity = x; });
        }));
    out.push_back(toggle(
        "layer.visible",
        [&v] {
            return v.paint.layer() != nullptr && v.paint.layer()->visible;
        },
        [&v](bool on) {
            return layer_edit(v, on ? "Show layer" : "Hide layer",
                              [on](PaintLayer &l) { l.visible = on; });
        }));
    out.push_back(choice(
        "layer.blend", blends,
        [&v] {
            const auto *layer = v.paint.layer();
            return layer == nullptr ? 0 : static_cast<int>(layer->blend);
        },
        [&v](int i) {
            return layer_edit(v, "Layer blend", [i](PaintLayer &l) {
                l.blend = static_cast<dcc::LayerBlend>(i);
            });
        }));
}

// --- lookdev ---------------------------------------------------------------

// Every lookdev row but the logo's, as lookdev.<element>.<row>.
void lookdev_props(Viewport &v, Props &out) {
    std::set<std::string> taken;
    const auto count = static_cast<int>(LookdevElement::count);
    for (int e = 0; e < count; ++e) {
        const auto element = static_cast<LookdevElement>(e);
        if (element == LookdevElement::logo)
            continue;
        for (auto &p : theme_params(v.theme, element)) {
            auto name = "lookdev." + slug(lookdev_element_name(element)) +
                        "." + slug(p.label);
            for (int n = 2; taken.contains(name); ++n)
                name += "_" + std::to_string(n);
            taken.insert(name);
            out.push_back(
                number(std::move(name), p.lo, p.hi, p.get,
                       [&v, set = p.set, toggle = p.toggle](float x) {
                           set(toggle ? (x >= 0.5F ? 1.F : 0.F) : x);
                           v.lookdev_changed();
                           v.flush_lookdev();
                           return std::string();
                       }));
            if (!p.help.empty())
                out.back().about += "; " + p.help;
        }
    }
}

} // namespace

std::vector<AgentProp> agent_props(Viewport &v) {
    Props out;
    view_props(v, out);
    render_props(v, out);
    world_props(v, out);
    surface_brush_props(v, out);
    voxel_brush_props(v, out);
    paint_props(v, out);
    layer_props(v, out);
    lookdev_props(v, out);
    return out;
}

const std::vector<AgentProp> &frame_props(Viewport &v) {
    if (!v.frame_props_cache || v.frame_props_frame != v.frame_ms_at) {
        v.frame_props_cache =
            std::make_shared<const std::vector<AgentProp>>(agent_props(v));
        v.frame_props_frame = v.frame_ms_at;
    }
    return *v.frame_props_cache;
}

} // namespace formwright_viewport
