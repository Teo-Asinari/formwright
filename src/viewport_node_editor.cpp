// The node editor panel (F4), one for the world, the compositor and a
// material's surface: a graph drawn the way Blender's node editor draws a
// tree, on a canvas under the view -- each node a box with a header coloured
// by what it is, its output socket at the top right, its inputs down the left
// with a field for each one not linked, and curved links between them --
// applied live behind Rendered shading. A field only changes the shader's
// values, so dragging one moves the sky at once; linking or adding a node
// builds a new shader. Changes save to <project>.world.json a moment after the
// last one, the nodes' places under "layout", and the lighting panorama is
// baked again then.
#include "dcc/composite.hpp"
#include "json_value.hpp"
#include "viewport_app.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <sstream>

namespace formwright_viewport {

struct NodeItem {
    enum class Is : std::uint8_t {
        body,
        output,
        input,
        number,
        swatch,
        choice,
        ramp,
        ramp_add,
        ramp_remove,
        curve,
        curve_tab,
        curve_delete,
        text
    };
    Is is{};
    std::size_t node{};
    std::string key, label;
    std::string from; // the node a linked input reads
    std::string out;  // which of its outputs, as the link names it; or an
                      // output row's own name
    int stop = -1;    // a colour ramp's stop, or -1
    int axis = -1;    // a vector's component, X Y Z, or -1
    int channel = -1; // a curve's: RGB Curves' C R G B, else 0
    float x{}, y{}, w{}, h{};
    std::uint8_t socket{}; // a Socket
    [[nodiscard]] float cy() const { return y + h * 0.5F; }
    [[nodiscard]] bool has(float px, float py) const {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
};

namespace {

constexpr float kBar = 28.F; // the editor's header strip
constexpr float kBarAddX = 8.F, kBarAddW = 52.F;
constexpr float kBarTabsX = 66.F, kBarTabW = 104.F;
constexpr float kBarMenuX = 384.F, kBarMenuW = 170.F;
constexpr float kBarGrip = 6.F;  // how far either side of its top edge drags
constexpr float kTitle = 24.F;   // a node's header
constexpr float kRow = 22.F;     // a row in a node
constexpr float kSocket = 5.F;   // a socket's radius
constexpr float kColumn = 270.F; // between the columns of a fresh layout
constexpr float kMenuRow = 22.F;
constexpr float kMenuWidth = 170.F;
constexpr float kPickerW = 240.F, kPickerH = 262.F;
constexpr float kWheelTop = 42.F, kWheelRadius = 62.F;
constexpr float kPickerRows = 186.F;
constexpr std::size_t kUndoDepth = 200;

using Item = NodeItem;
using Is = NodeItem::Is;
using EdDrag = Viewport::NodeEditor::Drag;
using Menu = Viewport::NodeEditor::Menu;
using Editor = Viewport::NodeEditor;

using dcc::json::Kind;
using dcc::json::Value;
using dcc::world::ParamKind;
using dcc::world::Socket;
using Color = std::array<float, 3>;

// A number's slider: its range, the value the renderer assumes when the key
// is absent, and whether it moves in octaves (log) or whole steps.
struct Range {
    float lo, hi, fallback;
    bool log = false, whole = false;
};

// Which graph the one panel is showing: everything that differs by kind is
// read through these, set when the editor opens.
NodeEditorKind g_kind = NodeEditorKind::world;
bool editing_compositor() { return g_kind == NodeEditorKind::compositor; }
bool editing_surface() { return g_kind == NodeEditorKind::surface; }

// The compositor's sliders; the fallbacks are composite.cpp's defaults.
// NOLINTNEXTLINE(readability-function-size)
Range compositor_range_of(std::string_view type, std::string_view key) {
    struct Entry {
        const char *type, *key;
        Range range;
    };
    static const Entry kTable[] = {
        {"transform", "x", {-1024.F, 1024.F, 0.F}},
        {"transform", "y", {-1024.F, 1024.F, 0.F}},
        {"transform", "angle", {-180.F, 180.F, 0.F}},
        {"transform", "scale", {0.01F, 4.F, 1.F}},
        {"scale", "x", {0.01F, 4.F, 1.F}},
        {"scale", "y", {0.01F, 4.F, 1.F}},
        {"crop", "min_x", {0.F, 1.F, 0.F}},
        {"crop", "min_y", {0.F, 1.F, 0.F}},
        {"crop", "max_x", {0.F, 1.F, 1.F}},
        {"crop", "max_y", {0.F, 1.F, 1.F}},
        {"math", "a", {-10.F, 10.F, 0.F}},
        {"math", "b", {-10.F, 10.F, 0.F}},
        {"rgb", "alpha", {0.F, 1.F, 1.F}},
        {"exposure", "stops", {-10.F, 10.F, 0.F}},
        {"brightness_contrast", "bright", {-1.F, 1.F, 0.F}},
        {"brightness_contrast", "contrast", {-1.F, 1.F, 0.F}},
        {"gamma", "gamma", {0.1F, 5.F, 1.F, true}},
        {"hue_saturation_value", "hue", {-180.F, 180.F, 0.F}},
        {"hue_saturation_value", "saturation", {0.F, 2.F, 1.F}},
        {"hue_saturation_value", "value", {0.F, 2.F, 1.F}},
        {"map_range", "from_min", {-10.F, 10.F, 0.F}},
        {"map_range", "from_max", {-10.F, 10.F, 1.F}},
        {"map_range", "to_min", {-10.F, 10.F, 0.F}},
        {"map_range", "to_max", {-10.F, 10.F, 1.F}},
        {"blur", "radius", {0.F, 0.1F, 0.01F}},
        {"sharpen", "amount", {0.F, 2.F, 0.5F}},
        {"sharpen", "radius", {0.F, 0.02F, 0.002F}},
        {"glare", "threshold", {0.F, 10.F, 1.F}},
        {"glare", "size", {0.F, 0.3F, 0.05F}},
        {"glare", "strength", {0.F, 2.F, 0.5F}},
        {"glare", "streaks", {1.F, 16.F, 4.F, false, true}},
        {"glare", "angle", {-180.F, 180.F, 45.F}},
        {"lens_distortion", "distortion", {-0.5F, 0.5F, 0.F}},
        {"lens_distortion", "dispersion", {0.F, 0.1F, 0.F}},
        {"vignette", "amount", {0.F, 1.F, 0.3F}},
        {"vignette", "radius", {0.F, 1.5F, 0.75F}},
        {"vignette", "softness", {0.F, 1.F, 0.5F}},
        {"vignette", "roundness", {0.F, 1.F, 1.F}},
        {"defocus", "focus", {0.F, 100.F, 1.F, true}},
        {"defocus", "range", {0.01F, 100.F, 1.F, true}},
        {"defocus", "max_blur", {0.F, 0.1F, 0.01F}},
        {"film_grain", "amount", {0.F, 0.2F, 0.02F}},
        {"film_grain", "seed", {0.F, 99.F, 0.F, false, true}},
        {"id_mask", "index", {0.F, 32.F, 0.F, false, true}},
    };
    for (const auto &e : kTable)
        if (type == e.type && key == e.key)
            return e.range;
    // Every node's factor is 0..1 and whole by default.
    return {0.F, 1.F, 1.F};
}

// By type and key, then by key alone. The fallbacks are the renderer's
// (world_graph.cpp); a range is where a slider is useful, not a limit the
// file must keep to.
// NOLINTNEXTLINE(readability-function-size)
Range range_of(std::string_view type, std::string_view key) {
    if (editing_surface()) {
        const auto r = dcc::surface::number_range(type, key);
        return {r.lo, r.hi, r.fallback};
    }
    if (editing_compositor())
        return compositor_range_of(type, key);
    struct Entry {
        const char *type, *key;
        Range range;
    };
    static const Entry kTable[] = {
        {"sky", "sun_elevation", {-10.F, 90.F, 30.F}},
        {"sky", "sun_azimuth", {-180.F, 180.F, 45.F}},
        {"sky", "sun_size", {0.1F, 10.F, 0.53F}},
        {"sky", "sun_intensity", {0.F, 100.F, 20.F}},
        {"sky", "air", {0.F, 5.F, 1.F}},
        {"sky", "dust", {0.F, 10.F, 1.F}},
        {"sky", "altitude", {0.F, 10000.F, 200.F}},
        {"gradient", "sharpness", {0.01F, 4.F, 0.55F}},
        {"image", "rotation", {-180.F, 180.F, 0.F}},
        {"noise", "scale", {0.1F, 50.F, 4.F}},
        {"noise", "detail", {1.F, 12.F, 5.F, false, true}},
        {"noise", "roughness", {0.F, 1.F, 0.5F}},
        {"noise", "distortion", {0.F, 5.F, 0.F}},
        {"voronoi", "scale", {0.1F, 50.F, 8.F}},
        {"stars", "density", {1e-4F, 0.05F, 0.004F, true}},
        {"stars", "brightness", {0.1F, 200.F, 20.F, true}},
        {"stars", "size", {0.1F, 5.F, 1.F}},
        {"clouds", "coverage", {0.F, 1.F, 0.5F}},
        {"clouds", "softness", {0.001F, 1.F, 0.2F}},
        {"clouds", "scale", {0.05F, 10.F, 1.F}},
        {"clouds", "detail", {1.F, 12.F, 6.F, false, true}},
        {"clouds", "brightness", {0.01F, 10.F, 1.5F, true}},
        {"clouds", "billow", {0.F, 1.F, 0.F}},
        {"clouds", "warp", {0.F, 3.F, 0.F}},
        {"clouds", "opacity", {0.F, 1.F, 1.F}},
        {"clouds", "rim", {0.F, 5.F, 1.F}},
        {"clouds", "swirl", {-2.F, 2.F, 0.F}},
        {"clouds", "swirl_radius", {1.F, 180.F, 60.F}},
        {"clouds", "height", {0.1F, 5.F, 1.F}},
        {"clouds", "dome", {0.F, 1.F, 0.F, false, true}},
        {"cloud_volume", "coverage", {0.F, 1.F, 0.5F}},
        {"cloud_volume", "contrast", {0.F, 6.F, 1.F}},
        {"cloud_volume", "density", {1e-4F, 0.3F, 0.02F, true}},
        {"cloud_volume", "base", {0.F, 10000.F, 1500.F}},
        {"cloud_volume", "top", {100.F, 15000.F, 4000.F}},
        {"cloud_volume", "scale", {100.F, 20000.F, 3000.F, true}},
        {"cloud_volume", "detail", {1.F, 8.F, 5.F, false, true}},
        {"cloud_volume", "billow", {0.F, 1.F, 0.5F}},
        {"cloud_volume", "warp", {0.F, 3.F, 0.F}},
        {"cloud_volume", "swirl", {-3.F, 3.F, 0.F}},
        {"cloud_volume", "swirl_radius", {100.F, 50000.F, 8000.F, true}},
        {"cloud_volume", "absorb", {0.F, 3.F, 0.5F}},
        {"cloud_volume", "forward", {-0.95F, 0.95F, 0.6F}},
        {"cloud_volume", "distance", {1000.F, 200000.F, 50000.F, true}},
        {"cloud_volume", "steps", {4.F, 256.F, 48.F, false, true}},
        {"cloud_volume", "brightness", {0.01F, 10.F, 1.F, true}},
        {"moon", "elevation", {-10.F, 90.F, 25.F}},
        {"moon", "azimuth", {-180.F, 180.F, 0.F}},
        {"moon", "size", {0.5F, 60.F, 12.F}},
        {"moon", "intensity", {0.01F, 50.F, 6.F, true}},
        {"moon", "texture", {0.F, 1.F, 0.6F}},
        {"moon", "glow", {0.F, 5.F, 0.4F}},
        {"moon", "halo_size", {0.1F, 120.F, 30.F}},
        {"moon", "seed", {0.F, 99.F, 3.F, false, true}},
        {"haze", "amount", {0.F, 1.F, 0.6F}},
        {"haze", "height", {0.001F, 1.F, 0.15F, true}},
        {"haze", "glow", {0.F, 10.F, 0.F}},
        {"haze", "light_elevation", {-10.F, 90.F, 10.F}},
        {"lightning", "count", {0.F, 12.F, 2.F, false, true}},
        {"lightning", "brightness", {0.1F, 200.F, 40.F, true}},
        {"lightning", "top", {0.F, 90.F, 35.F}},
        {"lightning", "spread", {0.F, 360.F, 360.F}},
        {"lightning", "seed", {0.F, 99.F, 1.F, false, true}},
        {"sun", "elevation", {-10.F, 90.F, 30.F}},
        {"sun", "azimuth", {-180.F, 180.F, 45.F}},
        {"sun", "size", {0.1F, 20.F, 0.53F}},
        {"sun", "intensity", {1.F, 100000.F, 50000.F, true}},
        {"sun", "glow", {0.F, 20.F, 0.5F}},
        {"output", "strength", {0.01F, 20.F, 1.F, true}},
        {"output", "rotation", {-180.F, 180.F, 0.F}},
        {"noise", "billow", {0.F, 1.F, 0.F}},
        {"value", "value", {-2.F, 2.F, 0.F}},
        {"smoothstep", "from", {-1.F, 2.F, 0.F}},
        {"smoothstep", "to", {-1.F, 2.F, 1.F}},
        {"clamp", "min", {-1.F, 2.F, 0.F}},
        {"clamp", "max", {-1.F, 2.F, 1.F}},
        {"hsv", "hue", {-0.5F, 0.5F, 0.F}},
        {"hsv", "saturation", {0.F, 3.F, 1.F}},
        {"hsv", "value", {0.01F, 20.F, 1.F, true}},
        {"angle", "elevation", {-90.F, 90.F, 90.F}},
        {"angle", "azimuth", {-180.F, 180.F, 0.F}},
        {"transform", "turn", {-180.F, 180.F, 0.F}},
        {"transform", "tilt", {-90.F, 90.F, 0.F}},
        {"transform", "scale", {0.01F, 100.F, 1.F, true}},
        {"plane", "height", {0.1F, 10.F, 1.F}},
        {"swirl", "elevation", {-90.F, 90.F, 90.F}},
        {"swirl", "amount", {-3.F, 3.F, 0.F}},
        {"swirl", "radius", {1.F, 180.F, 60.F}},
        {"warp", "amount", {0.F, 3.F, 0.3F}},
        {"warp", "scale", {0.1F, 20.F, 2.F, true}},
        {"wave", "scale", {0.1F, 50.F, 5.F, true}},
        {"wave", "distortion", {0.F, 20.F, 0.F}},
        {"wave", "detail", {1.F, 12.F, 2.F, false, true}},
        {"wave", "detail_scale", {0.F, 10.F, 1.F}},
        {"wave", "detail_roughness", {0.F, 1.F, 0.5F}},
        {"wave", "phase", {-6.2832F, 6.2832F, 0.F}},
        {"magic", "depth", {0.F, 10.F, 2.F, false, true}},
        {"magic", "scale", {0.1F, 50.F, 5.F, true}},
        {"magic", "distortion", {0.F, 10.F, 1.F}},
        {"checker", "scale", {0.1F, 50.F, 5.F, true}},
        {"brick", "scale", {0.1F, 50.F, 5.F, true}},
        {"brick", "mortar_size", {0.F, 0.125F, 0.02F}},
        {"brick", "mortar_smooth", {0.F, 1.F, 0.1F}},
        {"brick", "bias", {-1.F, 1.F, 0.F}},
        {"brick", "brick_width", {0.01F, 2.F, 0.5F}},
        {"brick", "row_height", {0.01F, 2.F, 0.25F}},
        {"brick", "offset", {0.F, 1.F, 0.5F}},
        {"brick", "offset_frequency", {1.F, 10.F, 2.F, false, true}},
        {"brick", "squash", {0.F, 2.F, 1.F}},
        {"brick", "squash_frequency", {1.F, 10.F, 2.F, false, true}},
        {"invert", "fac", {0.F, 1.F, 1.F}},
        {"gamma", "gamma", {0.01F, 10.F, 1.F, true}},
        {"bright_contrast", "bright", {-1.F, 1.F, 0.F}},
        {"bright_contrast", "contrast", {-1.F, 1.F, 0.F}},
        {"blackbody", "temperature", {1000.F, 20000.F, 1500.F, true}},
        {"wavelength", "wavelength", {380.F, 780.F, 500.F}},
        {"map_range", "steps", {1.F, 32.F, 4.F, false, true}},
        {"map_range", "clamp", {0.F, 1.F, 1.F, false, true}},
        {"vector_rotate", "angle", {-180.F, 180.F, 0.F}},
        {"background", "strength", {0.F, 20.F, 1.F}},
        {"emission", "strength", {0.F, 20.F, 1.F}},
        {"mix_shader", "fac", {0.F, 1.F, 0.5F}},
        {"vector_rotate", "center", {-10.F, 10.F, 0.F}},
        {"vector_rotate", "axis", {-1.F, 1.F, 0.F}},
        {"transform", "offset", {-10.F, 10.F, 0.F}},
        {"clouds", "wind", {-1.F, 1.F, 0.F}},
        {"vector_math", "a", {-10.F, 10.F, 0.F}},
        {"vector_math", "b", {-10.F, 10.F, 0.F}},
        {"vector_rotate", "invert", {0.F, 1.F, 0.F, false, true}},
        {"rgb_curves", "fac", {0.F, 1.F, 1.F}},
        {"float_curve", "fac", {0.F, 1.F, 1.F}},
        {"float_curve", "input", {0.F, 1.F, 1.F}},
    };
    for (const auto &e : kTable)
        if (type == e.type && key == e.key)
            return e.range;
    if (key.ends_with("elevation"))
        return {-10.F, 90.F, key.starts_with("swirl") ? 90.F : 30.F};
    if (key.ends_with("azimuth"))
        return {-180.F, 180.F, key.starts_with("swirl") ? 0.F : 45.F};
    if (key == "seed")
        return {0.F, 99.F, 0.F, false, true};
    if (key == "strength")
        return {0.01F, 20.F, 1.F, true};
    if (key.starts_with("from_") || key.starts_with("to_"))
        return {-2.F, 2.F, key.ends_with("max") ? 1.F : 0.F};
    return {0.F, 1.F, 0.F};
}

// The renderer's colour for an absent key.
Color color_fallback(std::string_view type, std::string_view key) {
    if (editing_surface())
        return dcc::surface::color_default(type, key);
    struct Entry {
        const char *type, *key;
        Color color;
    };
    static const Entry kTable[] = {
        {"sky", "ground", {0.12F, 0.11F, 0.1F}},
        {"gradient", "zenith", {0.11F, 0.18F, 0.34F}},
        {"gradient", "horizon", {0.62F, 0.66F, 0.74F}},
        {"gradient", "ground", {0.15F, 0.14F, 0.13F}},
        {"clouds", "color", {1.F, 0.98F, 0.95F}},
        {"clouds", "rim_color", {1.F, 0.98F, 0.95F}},
        {"clouds", "shadow", {0.45F, 0.5F, 0.6F}},
        {"cloud_volume", "sun_color", {1.F, 0.95F, 0.9F}},
        {"cloud_volume", "ambient", {0.2F, 0.22F, 0.27F}},
        {"moon", "color", {1.F, 0.96F, 0.88F}},
        {"moon", "halo_color", {1.F, 0.96F, 0.88F}},
        {"haze", "color", {0.5F, 0.45F, 0.4F}},
        {"lightning", "color", {0.8F, 0.85F, 1.F}},
        {"sun", "color", {1.F, 0.95F, 0.86F}},
        {"mix", "fac", {1.F, 1.F, 1.F}},
        {"checker", "color1", {0.8F, 0.8F, 0.8F}},
        {"checker", "color2", {0.2F, 0.2F, 0.2F}},
        {"brick", "color1", {0.8F, 0.8F, 0.8F}},
        {"brick", "color2", {0.2F, 0.2F, 0.2F}},
        {"vector_rotate", "axis", {0.F, 1.F, 0.F}},
        {"background", "color", {0.05F, 0.05F, 0.05F}},
        {"emission", "color", {1.F, 1.F, 1.F}},
        {"rgb_curves", "input", {1.F, 1.F, 1.F}},
    };
    for (const auto &e : kTable)
        if (type == e.type && key == e.key)
            return e.color;
    return {0.F, 0.F, 0.F};
}

// Hue 0..1, saturation 0..1, value: the largest channel, unbounded.
Color picker_hsv(Editor &ed, Color c) {
    ed.picker_color.sync({c[0], c[1], c[2]});
    const auto hsv = ed.picker_color.hsv();
    return {hsv.h / 360.F, hsv.s, hsv.v};
}
Color from_hsv(Color hsv) {
    const float h = (hsv[0] - std::floor(hsv[0])) * 6.F;
    const float v = hsv[2], s = hsv[1];
    const float f = h - std::floor(h);
    const float p = v * (1.F - s), q = v * (1.F - s * f),
                t = v * (1.F - s * (1.F - f));
    switch (static_cast<int>(h) % 6) {
    case 0:
        return {v, t, p};
    case 1:
        return {q, v, p};
    case 2:
        return {p, v, t};
    case 3:
        return {p, q, v};
    case 4:
        return {t, p, v};
    default:
        return {v, p, q};
    }
}

// Where a log slider sits for a value, and back; 0 sits at the far left.
float log_t(float v, float lo, float hi) {
    if (v <= lo)
        return 0.F;
    return std::clamp(std::log(v / lo) / std::log(hi / lo), 0.F, 1.F);
}
float log_v(float t, float lo, float hi) {
    return t <= 0.F ? 0.F : lo * std::pow(hi / lo, t);
}

Value *member(Value &object, std::string_view key) {
    for (auto &[k, v] : object.members)
        if (k == key)
            return &v;
    return nullptr;
}
void put(Value &object, const std::string &key, Value value) {
    if (Value *at = member(object, key))
        *at = std::move(value);
    else
        object.set(key, std::move(value));
}
void erase(Value &object, std::string_view key) {
    std::erase_if(object.members,
                  [&](const auto &m) { return m.first == key; });
}
std::string type_of(const Value &node) {
    const Value *t = node.get("type");
    return t != nullptr ? t->text : std::string();
}
// A node's "mute" or "hide", as Blender's M and H set them.
bool flagged(const Value &node, std::string_view flag) {
    const Value *v = node.get(flag);
    return v != nullptr && v->kind == Kind::boolean && v->boolean;
}
float number_in(const Value &node, std::string_view key, float fallback) {
    const Value *v = node.get(key);
    return v != nullptr && v->kind == Kind::number
               ? static_cast<float>(v->number)
               : fallback;
}
std::optional<Color> color_in(const Value &v) {
    if (v.kind == Kind::number) {
        const auto f = static_cast<float>(v.number);
        return Color{f, f, f};
    }
    if (v.kind != Kind::array || v.items.size() != 3)
        return std::nullopt;
    return Color{static_cast<float>(v.items[0].number),
                 static_cast<float>(v.items[1].number),
                 static_cast<float>(v.items[2].number)};
}
Value color_value(Color c) {
    auto a = Value::array();
    for (const float k : c)
        a.items.push_back(Value::of(
            static_cast<double>(std::round(k * 100000.F) / 100000.F)));
    return a;
}

std::vector<std::filesystem::path> world_presets() {
    std::vector<std::filesystem::path> found;
    for (const auto &root :
         {executable_directory() / "worlds",
          std::filesystem::path(FORMWRIGHT_RESOURCE_DIR) / "worlds",
          std::filesystem::path("resources") / "worlds"}) {
        std::error_code error;
        if (!std::filesystem::is_directory(root, error))
            continue;
        for (const auto &entry :
             std::filesystem::directory_iterator(root, error))
            if (entry.path().string().ends_with(".world.json"))
                found.push_back(entry.path());
        if (!found.empty())
            break;
    }
    std::ranges::sort(found);
    return found;
}

// A small sky to start from when the project has none.
constexpr auto kStarterWorld = R"({
  "format": "formwright-world",
  "version": 1,
  "nodes": {
    "air": {"type": "gradient", "zenith": [0.02, 0.025, 0.04],
            "horizon": [0.12, 0.1, 0.09], "ground": [0.01, 0.01, 0.01]},
    "clouds": {"type": "cloud_volume", "input": "air", "coverage": 0.45,
               "contrast": 2.5, "billow": 0, "density": 0.06},
    "out": {"type": "output", "input": "clouds"}
  }
})";

constexpr auto kStarterSurface = R"({
  "format": "formwright-surface",
  "version": 1,
  "nodes": {
    "Principled BSDF": {"type": "principled_bsdf"},
    "Material Output": {"type": "material_output",
                        "surface": "Principled BSDF"}
  }
})";

constexpr auto kStarterCompositor = R"({
  "format": "formwright-compositor",
  "version": 1,
  "nodes": {
    "Render Layers": {"type": "render_layers"},
    "Composite": {"type": "composite", "input": "Render Layers:image"}
  }
})";

// --- how a node looks ------------------------------------------------------

// Blender colours a node's header by what the node is, and a socket by what
// flows through it: grey a number, purple a direction, yellow a colour.
enum class Category : std::uint8_t {
    input,
    texture,
    color,
    converter,
    vector,
    group,
    shader,
    layout,
    output // and the group input and output: never in the Add menu
};
constexpr const char *kCategories[] = {"Input",     "Texture", "Color",
                                       "Converter", "Vector",  "Group",
                                       "Shader",    "Layout"};

// A node's title and colour; its sockets are the world graph's
// (node_params, node_outputs).
struct Look {
    const char *type, *title;
    Category category;
};
constexpr Look kLooks[] = {
    {"value", "Value", Category::input},
    {"rgb", "RGB", Category::input},
    {"direction", "Direction", Category::input},
    {"angle", "Direction from Angles", Category::input},
    {"elevation", "Elevation", Category::input},
    {"light_path", "Light Path", Category::input},
    {"reroute", "Reroute", Category::layout},
    {"sky", "Sky Texture", Category::texture},
    {"gradient", "Gradient Sky", Category::texture},
    {"image", "Environment Texture", Category::texture},
    {"skybox", "Skybox Texture", Category::texture},
    {"noise", "Noise Texture", Category::texture},
    {"voronoi", "Voronoi Texture", Category::texture},
    {"stars", "Stars", Category::texture},
    {"clouds", "Clouds", Category::texture},
    {"cloud_volume", "Volume Clouds", Category::texture},
    {"sun", "Sun", Category::texture},
    {"moon", "Moon", Category::texture},
    {"haze", "Haze", Category::texture},
    {"lightning", "Lightning", Category::texture},
    {"mix", "Mix", Category::color},
    {"hsv", "Hue/Saturation/Value", Category::color},
    {"color_ramp", "Color Ramp", Category::converter},
    {"map_range", "Map Range", Category::converter},
    {"math", "Math", Category::converter},
    {"smoothstep", "Smooth Step", Category::converter},
    {"clamp", "Clamp", Category::converter},
    {"separate", "Separate Color", Category::converter},
    {"combine", "Combine Color", Category::converter},
    {"vector_math", "Vector Math", Category::vector},
    {"transform", "Mapping", Category::vector},
    {"plane", "Plane Projection", Category::vector},
    {"swirl", "Swirl", Category::vector},
    {"warp", "Warp", Category::vector},
    {"group", "Group", Category::group},
    {"background", "Background", Category::shader},
    {"emission", "Emission", Category::shader},
    {"add_shader", "Add Shader", Category::shader},
    {"mix_shader", "Mix Shader", Category::shader},
    {"group_input", "Group Input", Category::output},
    {"group_output", "Group Output", Category::output},
    {"vector_rotate", "Vector Rotate", Category::vector},
    {"gradient_texture", "Gradient Texture", Category::texture},
    {"wave", "Wave Texture", Category::texture},
    {"magic", "Magic Texture", Category::texture},
    {"checker", "Checker Texture", Category::texture},
    {"brick", "Brick Texture", Category::texture},
    {"white_noise", "White Noise Texture", Category::texture},
    {"invert", "Invert Color", Category::color},
    {"gamma", "Gamma", Category::color},
    {"bright_contrast", "Brightness/Contrast", Category::color},
    {"rgb_to_bw", "RGB to BW", Category::converter},
    {"blackbody", "Blackbody", Category::converter},
    {"wavelength", "Wavelength", Category::converter},
    {"rgb_curves", "RGB Curves", Category::color},
    {"float_curve", "Float Curve", Category::converter},
    {"output", "World Output", Category::output},
};

// The compositor's nodes, filed as Blender's compositor files them: Filter
// under the texture colour, Distort under the vector one.
constexpr Look kCompositorLooks[] = {
    {"render_layers", "Render Layers", Category::input},
    {"image", "Image", Category::input},
    {"transform", "Transform", Category::vector},
    {"scale", "Scale", Category::vector},
    {"crop", "Crop", Category::vector},
    {"math", "Math", Category::converter},
    {"z_combine", "Z Combine", Category::color},
    {"denoise", "Denoise", Category::texture},
    {"cryptomatte", "Cryptomatte", Category::converter},
    {"rgb", "RGB", Category::input},
    {"exposure", "Exposure", Category::color},
    {"brightness_contrast", "Brightness/Contrast", Category::color},
    {"gamma", "Gamma", Category::color},
    {"hue_saturation_value", "Hue/Saturation/Value", Category::color},
    {"color_balance", "Color Balance", Category::color},
    {"curves", "RGB Curves", Category::color},
    {"invert", "Invert Color", Category::color},
    {"mix", "Mix", Category::color},
    {"alpha_over", "Alpha Over", Category::color},
    {"blur", "Blur", Category::texture},
    {"sharpen", "Sharpen", Category::texture},
    {"glare", "Glare", Category::texture},
    {"defocus", "Defocus", Category::texture},
    {"vignette", "Vignette", Category::texture},
    {"film_grain", "Film Grain", Category::texture},
    {"map_range", "Map Range", Category::converter},
    {"id_mask", "ID Mask", Category::converter},
    {"lens_distortion", "Lens Distortion", Category::vector},
    {"reroute", "Reroute", Category::layout},
    {"composite", "Composite", Category::output},
    {"viewer", "Viewer", Category::output},
    {"file_output", "File Output", Category::output},
};

// The Shader Editor's nodes, filed as Blender's Add menu files them.
constexpr Look kSurfaceLooks[] = {
    {"texture_coordinate", "Texture Coordinate", Category::input},
    {"uv_map", "UV Map", Category::input},
    {"geometry", "Geometry", Category::input},
    {"rgb", "RGB", Category::input},
    {"value", "Value", Category::input},
    {"principled_bsdf", "Principled BSDF", Category::shader},
    {"diffuse_bsdf", "Diffuse BSDF", Category::shader},
    {"glossy_bsdf", "Glossy BSDF", Category::shader},
    {"glass_bsdf", "Glass BSDF", Category::shader},
    {"emission", "Emission", Category::shader},
    {"transparent_bsdf", "Transparent BSDF", Category::shader},
    {"mix_shader", "Mix Shader", Category::shader},
    {"add_shader", "Add Shader", Category::shader},
    {"principled_volume", "Principled Volume", Category::shader},
    {"volume_scatter", "Volume Scatter", Category::shader},
    {"volume_absorption", "Volume Absorption", Category::shader},
    {"image_texture", "Image Texture", Category::texture},
    {"noise_texture", "Noise Texture", Category::texture},
    {"voronoi_texture", "Voronoi Texture", Category::texture},
    {"checker_texture", "Checker Texture", Category::texture},
    {"gradient_texture", "Gradient Texture", Category::texture},
    {"wave_texture", "Wave Texture", Category::texture},
    {"mix", "Mix Color", Category::color},
    {"invert", "Invert Color", Category::color},
    {"gamma", "Gamma", Category::color},
    {"bright_contrast", "Brightness/Contrast", Category::color},
    {"hsv", "Hue/Saturation/Value", Category::color},
    {"rgb_curves", "RGB Curves", Category::color},
    {"color_ramp", "Color Ramp", Category::converter},
    {"math", "Math", Category::converter},
    {"map_range", "Map Range", Category::converter},
    {"clamp", "Clamp", Category::converter},
    {"rgb_to_bw", "RGB to BW", Category::converter},
    {"separate", "Separate XYZ", Category::converter},
    {"combine", "Combine XYZ", Category::converter},
    {"mapping", "Mapping", Category::vector},
    {"vector_math", "Vector Math", Category::vector},
    {"bump", "Bump", Category::vector},
    {"normal_map", "Normal Map", Category::vector},
    {"reroute", "Reroute", Category::layout},
    {"material_output", "Material Output", Category::output},
};

// The node a graph ends at: the World Output, or the Composite node.
bool is_graph_output(std::string_view type) {
    if (editing_surface())
        return type == "material_output";
    return type == (editing_compositor() ? "composite" : "output");
}

std::span<const Look> looks() {
    if (editing_surface())
        return kSurfaceLooks;
    if (editing_compositor())
        return kCompositorLooks;
    return kLooks;
}

// The Add menu's categories, in its order, and what each is called.
const std::vector<Category> &menu_categories() {
    static const std::vector<Category> world{
        Category::input,     Category::texture, Category::color,
        Category::converter, Category::vector,  Category::group,
        Category::shader,    Category::layout};
    static const std::vector<Category> compositor{
        Category::input,     Category::color,  Category::texture,
        Category::converter, Category::vector, Category::layout};
    static const std::vector<Category> surface{
        Category::input, Category::shader,    Category::texture,
        Category::color, Category::converter, Category::vector,
        Category::layout};
    if (editing_surface())
        return surface;
    return editing_compositor() ? compositor : world;
}
std::string category_label(Category category) {
    if (editing_compositor() && category == Category::texture)
        return "Filter";
    if (editing_compositor() && category == Category::vector)
        return "Distort";
    const auto index = static_cast<std::size_t>(category);
    return index < std::size(kCategories) ? kCategories[index] : "Output";
}

// The node catalogue the editor reads: the world graph's or the
// compositor's.
std::vector<dcc::world::ParamInfo> type_params(std::string_view type) {
    if (editing_surface())
        return dcc::surface::node_params(type);
    return editing_compositor() ? dcc::composite::node_params(type)
                                : dcc::world::node_params(type);
}
std::vector<dcc::world::OutputInfo> type_outputs(std::string_view type) {
    if (editing_surface())
        return dcc::surface::node_outputs(type);
    return editing_compositor() ? dcc::composite::node_outputs(type)
                                : dcc::world::node_outputs(type);
}
std::string type_doc(std::string_view type) {
    if (editing_surface())
        return dcc::surface::node_doc(type);
    return editing_compositor() ? dcc::composite::node_doc(type)
                                : dcc::world::node_doc(type);
}
std::vector<std::string> type_words(std::string_view type,
                                    std::string_view key) {
    if (editing_surface())
        return dcc::surface::word_choices(type, key);
    return editing_compositor() ? dcc::composite::word_choices(type, key)
                                : dcc::world::word_choices(type, key);
}

const Look &look_of(std::string_view type) {
    for (const auto &look : looks())
        if (type == look.type)
            return look;
    static constexpr Look kUnknown{"", "Node", Category::converter};
    return kUnknown;
}

Rgb header_color(Category category) {
    switch (category) {
    case Category::input:
        return rgb8(131, 49, 74);
    case Category::texture:
        return rgb8(121, 70, 29);
    case Category::color:
        return rgb8(108, 105, 46);
    case Category::converter:
        return rgb8(36, 98, 131);
    case Category::vector:
        return rgb8(59, 59, 131);
    case Category::group:
        return rgb8(33, 99, 72);
    case Category::shader:
        return rgb8(43, 101, 43);
    case Category::layout:
        return rgb8(70, 70, 70);
    case Category::output:
        return rgb8(77, 0, 23);
    }
    return kMuted;
}

Rgb socket_color(std::uint8_t socket) {
    switch (static_cast<Socket>(socket)) {
    case Socket::value:
        return rgb8(161, 161, 161);
    case Socket::vector:
        return rgb8(99, 99, 199);
    case Socket::color:
        return rgb8(199, 199, 41);
    case Socket::shader:
        return rgb8(99, 199, 99);
    }
    return kMuted;
}

std::string title_case(std::string_view key) {
    std::string out(key);
    bool start = true;
    for (char &c : out) {
        if (c == '_') {
            c = ' ';
            start = true;
        } else if (start) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            start = false;
        }
    }
    return out;
}

// What Blender would call the socket: a layer's input is what it is drawn
// over.
std::string input_label(std::string_view type, std::string_view key) {
    if (key == "fac")
        return "Factor";
    if ((type == "add_shader" || type == "mix_shader") &&
        (key == "a" || key == "b"))
        return "Shader";
    if (key != "input")
        return title_case(key);
    if (editing_surface())
        return type == "color_ramp"                     ? "Fac"
               : type == "map_range" || type == "clamp" ? "Value"
               : type == "separate"                     ? "Vector"
                                                        : "Color";
    if (editing_compositor())
        return "Image";
    if (type == "output")
        return "Surface";
    if (type == "color_ramp")
        return "Fac";
    if (type == "map_range" || type == "smoothstep" || type == "clamp" ||
        type == "float_curve")
        return "Value";
    if (type == "hsv" || type == "separate" || type == "rgb_curves" ||
        type == "invert" || type == "gamma" || type == "bright_contrast" ||
        type == "rgb_to_bw")
        return "Color";
    return "Background";
}

float node_width(std::string_view type) {
    if (type == "color_ramp" || type == "rgb_curves" ||
        type == "float_curve" || type == "principled_bsdf" ||
        type == "image_texture")
        return 240.F;
    switch (look_of(type).category) {
    case Category::input:
        return 150.F;
    case Category::texture:
        return 200.F;
    default:
        return 165.F;
    }
}

// Linear light as a swatch shows it, the way Blender's do.
Rgb display(Color c) {
    const auto encode = [](float v) {
        return std::pow(std::clamp(v, 0.F, 1.F), 1.F / 2.2F);
    };
    return {encode(c[0]), encode(c[1]), encode(c[2])};
}

// --- reading and writing a parameter ---------------------------------------

std::optional<std::size_t> index_of(const Value &nodes,
                                    std::string_view name) {
    for (std::size_t n = 0; n < nodes.members.size(); ++n)
        if (nodes.members[n].first == name)
            return n;
    return std::nullopt;
}

Value *node_at(Editor &ed, std::size_t n) {
    Value *nodes = ed.nodes();
    return nodes != nullptr && n < nodes->members.size()
               ? &nodes->members[n].second
               : nullptr;
}

bool linkable(ParamKind kind) {
    return kind == ParamKind::number || kind == ParamKind::color ||
           kind == ParamKind::field || kind == ParamKind::field_or_value;
}

// --- groups
// ------------------------------------------------------------------

// The editor whose document group nodes are read against, set when it
// opens: a group node's sockets are its group's, which the world graph's
// tables cannot know.
const Editor *g_editor = nullptr;

// A link as written. A compositor's may name its output after a '.'
// ("render.depth") where the world graph uses ':', unless the whole text
// names a node, as "Glare.001" does.
dcc::world::LinkRef link_of(std::string_view text) {
    auto link = dcc::world::parse_link(text);
    if (!editing_compositor() || !link.output.empty() || g_editor == nullptr)
        return link;
    const auto *nodes = const_cast<Editor *>(g_editor)->nodes();
    if (nodes == nullptr || index_of(*nodes, text))
        return link;
    if (const auto dot = text.rfind('.'); dot != std::string_view::npos)
        return {std::string(text.substr(0, dot)),
                std::string(text.substr(dot + 1))};
    return link;
}

const Value *group_def(std::string_view name) {
    if (g_editor == nullptr)
        return nullptr;
    const Value *groups = g_editor->doc.get("groups");
    const Value *g = groups != nullptr ? groups->get(name) : nullptr;
    return g != nullptr && g->kind == Kind::object ? g : nullptr;
}

// One of a group's inputs or outputs.
struct GroupSocket {
    std::string name, doc;
    Socket socket = Socket::color;
    Value fallback;
};

std::vector<GroupSocket> group_sockets(const Value *group, const char *which) {
    std::vector<GroupSocket> out;
    const Value *list = group != nullptr ? group->get(which) : nullptr;
    if (list == nullptr || list->kind != Kind::array)
        return out;
    for (const auto &item : list->items) {
        const Value *name = item.get("name");
        if (name == nullptr || name->kind != Kind::string)
            continue;
        GroupSocket s;
        s.name = name->text;
        if (const Value *doc = item.get("description");
            doc != nullptr && doc->kind == Kind::string)
            s.doc = doc->text;
        const Value *socket = item.get("socket");
        const std::string kind = socket != nullptr ? socket->text : "color";
        s.socket = kind == "value"    ? Socket::value
                   : kind == "vector" ? Socket::vector
                   : kind == "shader" ? Socket::shader
                                      : Socket::color;
        const Value *fallback = item.get("default");
        s.fallback = fallback != nullptr ? *fallback : Value::of(0.0);
        out.push_back(std::move(s));
    }
    return out;
}

// The group whose sockets a node shows: a group node's own; for a group
// input or output, the group being edited.
const Value *group_of(const Value &node) {
    const auto type = type_of(node);
    if (type == "group") {
        const Value *g = node.get("group");
        return g != nullptr && g->kind == Kind::string ? group_def(g->text)
                                                       : nullptr;
    }
    if ((type == "group_input" || type == "group_output") &&
        g_editor != nullptr && !g_editor->path.empty())
        return group_def(g_editor->path.back());
    return nullptr;
}

// What a node takes: a group node, its group's inputs; a group output, the
// group's outputs and, as in Blender, an empty socket that adds one when a
// link is dropped on it.
std::vector<dcc::world::ParamInfo> params_of(const Value &node) {
    const auto type = type_of(node);
    if (type == "group_input")
        return {};
    if (type != "group" && type != "group_output")
        return type_params(type);
    std::vector<dcc::world::ParamInfo> out;
    const bool instance = type == "group";
    for (auto &s :
         group_sockets(group_of(node), instance ? "inputs" : "outputs")) {
        const ParamKind kind = !instance                   ? ParamKind::field
                               : s.socket == Socket::value ? ParamKind::number
                                                           : ParamKind::color;
        out.push_back({std::move(s.name), kind, std::move(s.doc), s.socket});
    }
    if (!instance)
        out.push_back({"", ParamKind::field, "", Socket::value});
    return out;
}

// What a node gives: a group node, its group's outputs; a group input, the
// group's inputs and the empty socket that adds one.
std::vector<dcc::world::OutputInfo> outputs_of(const Value &node) {
    const auto type = type_of(node);
    if (type == "group_output")
        return {};
    if (type != "group" && type != "group_input")
        return type_outputs(type);
    std::vector<dcc::world::OutputInfo> out;
    const bool instance = type == "group";
    for (auto &s :
         group_sockets(group_of(node), instance ? "outputs" : "inputs"))
        out.push_back(
            {s.name, title_case(s.name), s.socket, std::move(s.doc)});
    if (!instance)
        out.push_back({"", "", Socket::value, ""});
    return out;
}

// A group node's input's default, as its group gives it.
const GroupSocket *group_input_of(const Value &node, std::string_view key) {
    static thread_local std::vector<GroupSocket> sockets;
    if (type_of(node) != "group")
        return nullptr;
    sockets = group_sockets(group_of(node), "inputs");
    for (const auto &s : sockets)
        if (s.name == key)
            return &s;
    return nullptr;
}

// A number's slider; a group node's runs round its input's default.
Range range_for(const Value &node, std::string_view key) {
    if (const GroupSocket *s = group_input_of(node, key)) {
        const float d = s->fallback.kind == Kind::number
                            ? static_cast<float>(s->fallback.number)
                            : 0.F;
        return {std::min(0.F, d), std::max(1.F, d * 2.F), d};
    }
    return range_of(type_of(node), key);
}

Color color_for(const Value &node, std::string_view key) {
    if (const GroupSocket *s = group_input_of(node, key))
        if (const auto c = color_in(s->fallback))
            return *c;
    return color_fallback(type_of(node), key);
}

// The parameters of a node that read another node, and which.
std::vector<std::pair<std::string, dcc::world::LinkRef>>
links_of(const Value &node) {
    std::vector<std::pair<std::string, dcc::world::LinkRef>> out;
    for (const auto &p : params_of(node)) {
        const Value *v = node.get(p.name);
        if (linkable(p.kind) && v != nullptr && v->kind == Kind::string)
            out.emplace_back(p.name, link_of(v->text));
    }
    return out;
}

// Which output of `from` a link reads, as the world graph decides it: the
// one named, else the first -- or a separate node's chosen channel.
std::size_t output_index(const Value &from, std::string_view output) {
    const auto type = type_of(from);
    const auto outs = outputs_of(from);
    for (std::size_t o = 0; o < outs.size(); ++o)
        if (outs[o].name == output)
            return o;
    if (type == "separate" && output.empty()) {
        const Value *channel = from.get("channel");
        if (channel != nullptr && channel->kind == Kind::string)
            return channel->text == "y" ? 1 : channel->text == "z" ? 2 : 0;
    }
    return 0;
}

// A link to node `name`'s `output`, as written: the bare name for the
// first output, as files from before nodes had several have it -- but not
// for a separate node, whose bare name reads its chosen channel.
std::string link_text(const Value &nodes, const std::string &name,
                      std::string_view output) {
    const Value *from = nodes.get(name);
    const auto type = from != nullptr ? type_of(*from) : std::string();
    const auto outs = from != nullptr ? outputs_of(*from)
                                      : std::vector<dcc::world::OutputInfo>{};
    if (outs.empty() || (outs.front().name == output && type != "separate"))
        return name;
    return name + ":" + std::string(output);
}

// --- curves
// -----------------------------------------------------------------

using dcc::world::CurvePoints;

bool is_curve(std::string_view key) {
    return key == "curve" || key == "curves";
}

// A curve's points as the renderer reads them: a float curve's "curve", or
// one channel of an RGB Curves' "curves"; the straight line when left out.
CurvePoints curve_points(const Value &node, std::string_view key,
                         int channel) {
    const Value *v = node.get(key);
    if (v != nullptr && v->kind == Kind::object)
        v = v->get(dcc::world::kCurveChannels[static_cast<std::size_t>(
            std::clamp(channel, 0, 3))]);
    CurvePoints out;
    if (v != nullptr && v->kind == Kind::array)
        for (const auto &p : v->items)
            if (p.kind == Kind::array && p.items.size() == 2)
                out.push_back(
                    {std::clamp(static_cast<float>(p.items[0].number), 0.F,
                                1.F),
                     std::clamp(static_cast<float>(p.items[1].number), 0.F,
                                1.F)});
    if (out.size() < 2)
        return {{0.F, 0.F}, {1.F, 1.F}};
    std::ranges::stable_sort(out, {}, [](const auto &p) { return p[0]; });
    return out;
}

void set_curve_points(Value &node, const std::string &key, int channel,
                      const CurvePoints &points) {
    auto list = Value::array();
    for (const auto &p : points) {
        auto point = Value::array();
        for (const float k : p)
            point.items.push_back(Value::of(
                static_cast<double>(std::round(k * 100000.F) / 100000.F)));
        list.items.push_back(point);
    }
    if (type_of(node) != "rgb_curves") {
        put(node, key, list);
        return;
    }
    Value *all = member(node, key);
    if (all == nullptr || all->kind != Kind::object) {
        put(node, key, Value::object());
        all = member(node, key);
    }
    put(*all,
        dcc::world::kCurveChannels[static_cast<std::size_t>(
            std::clamp(channel, 0, 3))],
        list);
}

// Point `index` moved to `p`, the points kept in order of x as Blender
// keeps them: a point dragged past another goes before it. Returns where
// it went.
int move_curve_point(Value &node, const std::string &key, int channel,
                     int index, std::array<float, 2> p) {
    auto points = curve_points(node, key, channel);
    if (index < 0 || static_cast<std::size_t>(index) >= points.size())
        return index;
    points.erase(points.begin() + index);
    p = {std::clamp(p[0], 0.F, 1.F), std::clamp(p[1], 0.F, 1.F)};
    const auto at = std::ranges::find_if(
        points, [&](const auto &q) { return q[0] > p[0]; });
    const auto placed = static_cast<int>(at - points.begin());
    points.insert(at, p);
    set_curve_points(node, key, channel, points);
    return placed;
}

Color param_color(const Value &node, std::string_view key, int stop);
void set_param_color(Value &node, const std::string &key, int stop, Color c);

// A number field's place along its range, 0..1, and its text: a number
// parameter, a ramp stop's place, a curve point's x or y, or one component
// of a vector.
float field_t(const Value &node, std::string_view key, int stop, int axis,
              std::string &shown, int channel = 0) {
    float v = 0.F;
    Range r{0.F, 1.F, 0.F};
    if (is_curve(key) && stop >= 0) {
        const auto points = curve_points(node, key, channel);
        v = points[std::min(static_cast<std::size_t>(stop), points.size() - 1)]
                  [axis == 1 ? 1 : 0];
    } else if (axis >= 0) {
        r = range_for(node, key);
        v = param_color(node, key, -1)[static_cast<std::size_t>(axis)];
    } else if (stop >= 0) {
        const Value *stops = node.get("stops");
        if (stops != nullptr &&
            static_cast<std::size_t>(stop) < stops->items.size())
            v = static_cast<float>(
                stops->items[static_cast<std::size_t>(stop)].items[0].number);
    } else {
        r = range_for(node, key);
        v = number_in(node, key, r.fallback);
    }
    char text[48];
    std::snprintf(text, sizeof text,
                  r.whole                           ? "%.0f"
                  : std::abs(v) >= 100.F            ? "%.0f"
                  : std::abs(v) < 0.01F && v != 0.F ? "%.4f"
                                                    : "%.3f",
                  static_cast<double>(v));
    shown = text;
    return r.log ? log_t(v, r.lo, r.hi)
                 : std::clamp((v - r.lo) / (r.hi - r.lo), 0.F, 1.F);
}

// A number typed in, as it is: a range is where dragging is useful, not a
// limit. Returns the stop, or the curve point, the field shows now: a
// point given a new x can pass another.
int set_field_value(Value &node, const std::string &key, int stop, int axis,
                    float v, int channel = 0) {
    if (is_curve(key) && stop >= 0) {
        const auto points = curve_points(node, key, channel);
        auto p = points[std::min(static_cast<std::size_t>(stop),
                                 points.size() - 1)];
        p[axis == 1 ? 1 : 0] = v;
        return move_curve_point(node, key, channel, stop, p);
    }
    if (axis >= 0) {
        Color c = param_color(node, key, stop);
        c[static_cast<std::size_t>(axis)] = v;
        set_param_color(node, key, stop, c);
        return stop;
    }
    if (stop >= 0) {
        Value *stops = member(node, "stops");
        if (stops != nullptr &&
            static_cast<std::size_t>(stop) < stops->items.size())
            stops->items[static_cast<std::size_t>(stop)].items[0] =
                Value::of(static_cast<double>(std::clamp(v, 0.F, 1.F)));
        return stop;
    }
    const auto r = range_for(node, key);
    v = r.whole ? std::round(v) : std::round(v * 100000.F) / 100000.F;
    put(node, key, Value::of(static_cast<double>(v)));
    return stop;
}

int set_field_t(Value &node, const std::string &key, int stop, int axis,
                float t, int channel = 0) {
    t = std::clamp(t, 0.F, 1.F);
    if (stop >= 0)
        return set_field_value(node, key, stop, axis, t, channel);
    const auto r = range_for(node, key);
    return set_field_value(
        node, key, stop, axis,
        r.log ? log_v(t, r.lo, r.hi) : r.lo + t * (r.hi - r.lo), channel);
}

// A colour parameter, a ramp stop's colour, or a mix's constant.
Color param_color(const Value &node, std::string_view key, int stop) {
    const Value *v = nullptr;
    if (stop >= 0) {
        const Value *stops = node.get("stops");
        if (stops != nullptr &&
            static_cast<std::size_t>(stop) < stops->items.size() &&
            stops->items[static_cast<std::size_t>(stop)].items.size() == 2)
            v = &stops->items[static_cast<std::size_t>(stop)].items[1];
    } else {
        v = node.get(key);
    }
    if (v != nullptr)
        if (const auto c = color_in(*v))
            return *c;
    // A rim colour, and a moon's halo, default to the node's colour.
    if (key == "rim_color" || key == "halo_color")
        if (const Value *base = node.get("color"))
            if (const auto c = color_in(*base))
                return *c;
    return color_for(node, key);
}

void set_param_color(Value &node, const std::string &key, int stop, Color c) {
    if (stop < 0) {
        put(node, key, color_value(c));
        return;
    }
    Value *stops = member(node, "stops");
    if (stops != nullptr &&
        static_cast<std::size_t>(stop) < stops->items.size())
        stops->items[static_cast<std::size_t>(stop)].items[1] = color_value(c);
}

std::string word_of(const Value &node, std::string_view key) {
    const Value *v = node.get(key);
    if (v != nullptr && v->kind == Kind::string)
        return v->text;
    const auto words = type_words(type_of(node), key);
    return words.empty() ? std::string("-") : words.front();
}

std::string text_of(const Value &node, std::string_view key) {
    const Value *v = node.get(key);
    if (v == nullptr)
        return "-";
    if (v->kind == Kind::string)
        return std::filesystem::path(v->text).filename().string();
    return key == "faces" ? "six images" : "(set in the file)";
}

// A ramp's stops by place: where, what colour, and which in the file.
struct Stop {
    float at;
    Color color;
    int index;
};
std::vector<Stop> stops_of(const Value &node) {
    std::vector<Stop> out;
    const Value *stops = node.get("stops");
    if (stops == nullptr)
        return out;
    for (std::size_t s = 0; s < stops->items.size(); ++s) {
        const auto &stop = stops->items[s];
        const auto c =
            stop.items.size() == 2 ? color_in(stop.items[1]) : std::nullopt;
        if (c && !stop.items.empty())
            out.push_back({static_cast<float>(stop.items[0].number), *c,
                           static_cast<int>(s)});
    }
    std::ranges::sort(out, {}, &Stop::at);
    return out;
}

Color ramp_at(const std::vector<Stop> &stops, float t) {
    if (stops.empty())
        return {};
    if (t <= stops.front().at)
        return stops.front().color;
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (t > stops[i].at)
            continue;
        const auto &a = stops[i - 1];
        const auto &b = stops[i];
        const float f = b.at > a.at ? (t - a.at) / (b.at - a.at) : 0.F;
        return {a.color[0] + (b.color[0] - a.color[0]) * f,
                a.color[1] + (b.color[1] - a.color[1]) * f,
                a.color[2] + (b.color[2] - a.color[2]) * f};
    }
    return stops.back().color;
}

// --- a node's rows
// -----------------------------------------------------------

// A node laid out at the origin, in canvas units: Blender's order, the
// output first, then the node's own settings, then its inputs.
struct Shape {
    std::vector<Item> items;
    float w{}, h{};
};

Item row_item(Is is, std::size_t n, std::string key, std::string label,
              std::array<float, 4> box) {
    Item item;
    item.is = is;
    item.node = n;
    item.key = std::move(key);
    item.label = std::move(label);
    item.x = box[0];
    item.y = box[1];
    item.w = box[2];
    item.h = box[3];
    return item;
}

// A row for an input; an unlinked vector takes three, X Y and Z, under
// its name, as Blender lays one out. Returns where the next row goes.
float add_input(Shape &shape, const Value &node, std::size_t n,
                const dcc::world::ParamInfo &p, float y) {
    const auto type = type_of(node);
    const Value *v = node.get(p.name);
    const bool linked = v != nullptr && v->kind == Kind::string;
    auto in = row_item(Is::input, n, p.name, input_label(type, p.name),
                       {0.F, y, 0.F, kRow});
    in.socket = static_cast<std::uint8_t>(p.socket);
    if (linked) {
        auto link = link_of(v->text);
        in.from = std::move(link.node);
        in.out = std::move(link.output);
    }
    const bool vector =
        !linked && p.kind == ParamKind::color && p.socket == Socket::vector;
    const bool number = !linked && p.kind == ParamKind::number;
    const bool swatch =
        !linked && !vector &&
        (p.kind == ParamKind::color || p.kind == ParamKind::field_or_value);
    if (vector) {
        for (int axis = 0; axis < 3; ++axis) {
            auto field =
                row_item(Is::number, n, p.name,
                         axis == 0   ? "X"
                         : axis == 1 ? "Y"
                                     : "Z",
                         {8.F, y + kRow * static_cast<float>(axis + 1) + 2.F,
                          shape.w - 16.F, kRow - 4.F});
            field.axis = axis;
            shape.items.push_back(field);
        }
        shape.items.push_back(in);
        return y + kRow * 4.F;
    }
    if (number) {
        shape.items.push_back(
            row_item(Is::number, n, p.name, in.label,
                     {8.F, y + 2.F, shape.w - 16.F, kRow - 4.F}));
        in.label.clear(); // the field names it
    } else if (swatch) {
        shape.items.push_back(row_item(
            Is::swatch, n, p.name, "",
            {shape.w * 0.5F, y + 2.F, shape.w * 0.5F - 8.F, kRow - 4.F}));
    }
    shape.items.push_back(in);
    return y + kRow;
}

// Blender's colour ramp: add and remove buttons, the ramp with a marker per
// stop, and the active stop's place and colour.
float add_ramp(Shape &shape, const Value &node, std::size_t n, int active,
               float y) {
    const Value *stops = node.get("stops");
    const int count =
        stops != nullptr ? static_cast<int>(stops->items.size()) : 0;
    const float w = shape.w;
    shape.items.push_back(row_item(Is::ramp_add, n, "stops", "+",
                                   {8.F, y + 2.F, 26.F, kRow - 4.F}));
    shape.items.push_back(row_item(Is::ramp_remove, n, "stops", "-",
                                   {38.F, y + 2.F, 26.F, kRow - 4.F}));
    y += kRow;
    shape.items.push_back(row_item(Is::ramp, n, "stops", "",
                                   {8.F, y + 2.F, w - 16.F, kRow + 4.F}));
    y += kRow + 8.F;
    if (count == 0)
        return y;
    const int stop = std::clamp(active, 0, count - 1);
    auto pos = row_item(Is::number, n, "stops", "Pos",
                        {8.F, y + 2.F, w * 0.5F - 12.F, kRow - 4.F});
    auto color = row_item(Is::swatch, n, "stops", "",
                          {w * 0.5F, y + 2.F, w * 0.5F - 8.F, kRow - 4.F});
    pos.stop = color.stop = stop;
    shape.items.push_back(pos);
    shape.items.push_back(color);
    return y + kRow;
}

// Which ramp stop, curve channel and curve point the editor has active:
// the fields under a ramp or a curve show them.
struct Active {
    int stop = 0, channel = 0, point = 0;
};

Active active_of(const Editor &ed) {
    return {ed.ramp_stop, ed.curve_channel, ed.curve_point};
}

// Blender's curve widget: RGB Curves' C R G B tabs, a button deleting the
// active point, the curve in a square, and the active point's X and Y.
float add_curve(Shape &shape, const Value &node, std::size_t n,
                const std::string &key, const Active &active, float y) {
    const bool rgb = type_of(node) == "rgb_curves";
    const float w = shape.w;
    const int channel = rgb ? std::clamp(active.channel, 0, 3) : 0;
    if (rgb)
        for (int c = 0; c < 4; ++c) {
            auto tab = row_item(Is::curve_tab, n, key, "",
                                {8.F + static_cast<float>(c) * 28.F, y + 2.F,
                                 26.F, kRow - 4.F});
            tab.label = std::string(1, "CRGB"[c]);
            tab.channel = c;
            shape.items.push_back(tab);
        }
    auto remove = row_item(Is::curve_delete, n, key, "X",
                           {w - 34.F, y + 2.F, 26.F, kRow - 4.F});
    remove.channel = channel;
    shape.items.push_back(remove);
    y += kRow;
    auto box =
        row_item(Is::curve, n, key, "", {8.F, y + 2.F, w - 16.F, w - 16.F});
    box.channel = channel;
    shape.items.push_back(box);
    y += w - 16.F + 6.F;
    const auto points = curve_points(node, key, channel);
    const int point =
        std::clamp(active.point, 0, static_cast<int>(points.size()) - 1);
    for (int axis = 0; axis < 2; ++axis) {
        auto field = row_item(Is::number, n, key, axis == 0 ? "X" : "Y",
                              {axis == 0 ? 8.F : w * 0.5F, y + 2.F,
                               axis == 0 ? w * 0.5F - 12.F : w * 0.5F - 8.F,
                               kRow - 4.F});
        field.stop = point;
        field.axis = axis;
        field.channel = channel;
        shape.items.push_back(field);
    }
    return y + kRow;
}

constexpr float kReroute = 14.F; // a reroute's dot

// A reroute, as Blender draws one: a dot its link passes through.
Shape reroute_shape(const Value &node, std::size_t n) {
    Shape shape;
    shape.w = shape.h = kReroute;
    shape.items.push_back(
        row_item(Is::body, n, "", "", {0.F, 0.F, kReroute, kReroute}));
    auto in = row_item(Is::input, n, "input", "",
                       {kReroute * 0.5F, 0.F, 0.F, kReroute});
    if (const Value *v = node.get("input");
        v != nullptr && v->kind == Kind::string) {
        auto link = link_of(v->text);
        in.from = std::move(link.node);
        in.out = std::move(link.output);
    }
    in.socket = static_cast<std::uint8_t>(Socket::color);
    auto out =
        row_item(Is::output, n, "", "", {0.F, 0.F, kReroute * 0.5F, kReroute});
    out.out = "output";
    out.socket = in.socket;
    // The output last, so it is hit first: a drag from the dot pulls a link
    // out of it, and one dropped on it goes into its input.
    shape.items.push_back(in);
    shape.items.push_back(out);
    return shape;
}

// A collapsed node (H), as Blender draws one: its header alone, its
// outputs at the right end and its linked inputs at the left.
Shape collapsed_shape(const Value &node, std::size_t n) {
    Shape shape;
    const auto type = type_of(node);
    shape.w = std::min(node_width(type), 140.F);
    shape.h = kTitle;
    const Value *group = type == "group" ? node.get("group") : nullptr;
    shape.items.push_back(
        row_item(Is::body, n, "",
                 group != nullptr && group->kind == Kind::string
                     ? group->text
                     : std::string(look_of(type).title),
                 {0.F, 0.F, shape.w, kTitle}));
    for (const auto &o : outputs_of(node)) {
        auto out =
            row_item(Is::output, n, "", "", {0.F, 0.F, shape.w, kTitle});
        out.out = o.name;
        out.socket = static_cast<std::uint8_t>(o.socket);
        shape.items.push_back(out);
    }
    for (const auto &p : params_of(node)) {
        const Value *v = node.get(p.name);
        if (!linkable(p.kind) || v == nullptr || v->kind != Kind::string)
            continue;
        auto in = row_item(Is::input, n, p.name, "", {0.F, 0.F, 0.F, kTitle});
        auto link = link_of(v->text);
        in.from = std::move(link.node);
        in.out = std::move(link.output);
        in.socket = static_cast<std::uint8_t>(p.socket);
        shape.items.push_back(in);
    }
    return shape;
}

Shape shape_of(const Value &node, std::size_t n, const Active &active) {
    const auto type = type_of(node);
    if (type == "reroute")
        return reroute_shape(node, n);
    if (flagged(node, "hide"))
        return collapsed_shape(node, n);
    Shape shape;
    const Look &look = look_of(type);
    shape.w = node_width(type);
    const Value *group = type == "group" ? node.get("group") : nullptr;
    shape.items.push_back(
        row_item(Is::body, n, "",
                 group != nullptr && group->kind == Kind::string
                     ? group->text
                     : std::string(look.title),
                 {}));
    float y = kTitle + 4.F;
    for (const auto &o : outputs_of(node)) {
        auto out =
            row_item(Is::output, n, "", o.label, {0.F, y, shape.w, kRow});
        out.out = o.name;
        out.socket = static_cast<std::uint8_t>(o.socket);
        shape.items.push_back(out);
        y += kRow;
    }
    const auto params = params_of(node);
    for (const auto &p : params) {
        // A separate node's channel is what an older file's bare link
        // reads; its X, Y and Z outputs say it now.
        if (p.kind == ParamKind::word &&
            !(type == "separate" && p.name == "channel")) {
            shape.items.push_back(
                row_item(Is::choice, n, p.name, title_case(p.name),
                         {8.F, y + 2.F, shape.w - 16.F, kRow - 4.F}));
            y += kRow;
        } else if (p.kind == ParamKind::stops) {
            y = add_ramp(shape, node, n, active.stop, y);
        } else if (p.kind == ParamKind::curve) {
            y = add_curve(shape, node, n, p.name, active, y);
        }
    }
    for (const auto &p : params) {
        if (p.kind == ParamKind::path || p.kind == ParamKind::faces) {
            shape.items.push_back(
                row_item(Is::text, n, p.name, title_case(p.name),
                         {8.F, y + 2.F, shape.w - 16.F, kRow - 4.F}));
            y += kRow;
        } else if (linkable(p.kind)) {
            y = add_input(shape, node, n, p, y);
        }
    }
    shape.h = y + 6.F;
    shape.items.front().w = shape.w;
    shape.items.front().h = shape.h;
    return shape;
}

// --- where the nodes are
// ------------------------------------------------------

std::optional<std::array<float, 2>> place_of(const Value &doc,
                                             std::string_view name) {
    const Value *layout = doc.get("layout");
    const Value *at = layout != nullptr ? layout->get(name) : nullptr;
    if (at == nullptr || at->kind != Kind::array || at->items.size() != 2)
        return std::nullopt;
    return std::array<float, 2>{static_cast<float>(at->items[0].number),
                                static_cast<float>(at->items[1].number)};
}

// The name by value: callers pass a node's own key, which adding "layout"
// to the document could move.
void set_place(Value &doc, std::string name, std::array<float, 2> p) {
    Value *layout = member(doc, "layout");
    if (layout == nullptr || layout->kind != Kind::object) {
        put(doc, "layout", Value::object());
        layout = member(doc, "layout");
    }
    auto at = Value::array();
    at.items.push_back(Value::of(static_cast<double>(std::round(p[0]))));
    at.items.push_back(Value::of(static_cast<double>(std::round(p[1]))));
    put(*layout, name, at);
}

// How many links each node is from the output, along its longest path;
// a node that feeds nothing goes one column past the furthest.
std::vector<int> depths_of(const Value &nodes) {
    const std::size_t count = nodes.members.size();
    std::vector<int> depth(count, -1);
    for (std::size_t n = 0; n < count; ++n)
        if (is_graph_output(type_of(nodes.members[n].second)) ||
            type_of(nodes.members[n].second) == "group_output")
            depth[n] = 0;
    for (std::size_t round = 0; round < count; ++round)
        for (std::size_t n = 0; n < count; ++n) {
            if (depth[n] < 0)
                continue;
            for (const auto &link : links_of(nodes.members[n].second))
                if (const auto from = index_of(nodes, link.second.node))
                    depth[*from] = std::max(depth[*from], depth[n] + 1);
        }
    const int deepest = count == 0 ? 0 : *std::ranges::max_element(depth);
    for (auto &d : depth)
        if (d < 0)
            d = deepest + 1;
    return depth;
}

// Places for the nodes that have none, as Blender lays out a fresh tree:
// the output on the right, each node a column left of what it feeds.
void place_missing(Value &doc) {
    // set_place adds "layout" to the document, and adding a member can move
    // the others: made first, it cannot leave `nodes` pointing at freed
    // memory. A world file with no layout yet crashed F4 here.
    if (member(doc, "layout") == nullptr)
        put(doc, "layout", Value::object());
    Value *nodes = member(doc, "nodes");
    if (nodes == nullptr)
        return;
    const auto depth = depths_of(*nodes);
    std::map<int, std::vector<std::size_t>> columns;
    for (std::size_t n = 0; n < nodes->members.size(); ++n)
        if (!place_of(doc, nodes->members[n].first))
            columns[depth[n]].push_back(n);
    for (const auto &[d, column] : columns) {
        float total = 0.F;
        for (const auto n : column)
            total += shape_of(nodes->members[n].second, n, {}).h + 30.F;
        float y = -total * 0.5F;
        for (const auto n : column) {
            const auto shape = shape_of(nodes->members[n].second, n, {});
            set_place(doc, nodes->members[n].first,
                      {-static_cast<float>(d) * kColumn - shape.w * 0.5F, y});
            y += shape.h + 30.F;
        }
    }
}

// --- the canvas -------------------------------------------------------------

// The editor's part of the window, below its header strip, and the canvas
// mapped onto it: (0, 0) at the middle when not panned.
struct View {
    float y0, w, h, cx, cy, zoom, pan_x, pan_y;
    [[nodiscard]] float sx(float x) const { return cx + (x + pan_x) * zoom; }
    [[nodiscard]] float sy(float y) const { return cy + (y + pan_y) * zoom; }
    [[nodiscard]] float at_x(float s) const { return (s - cx) / zoom - pan_x; }
    [[nodiscard]] float at_y(float s) const { return (s - cy) / zoom - pan_y; }
};

View view_of(const Editor &ed) {
    const auto w = static_cast<float>(ed.width);
    const auto h = static_cast<float>(ed.height);
    const float top = ed.maximized ? 0.F : std::round(h * (1.F - ed.share));
    const float y0 = top + kBar;
    return {y0,      w,        h - y0,  w * 0.5F, y0 + (h - y0) * 0.5F,
            ed.zoom, ed.pan_x, ed.pan_y};
}

// Every node's items on screen, the selected node's last: it is drawn over
// the others and hit first.
std::vector<Item> canvas_of(Editor &ed, const View &view) {
    std::vector<Item> items;
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return items;
    const std::size_t count = nodes->members.size();
    std::vector<std::size_t> order;
    for (std::size_t n = 0; n < count; ++n)
        if (static_cast<int>(n) != ed.selected)
            order.push_back(n);
    if (ed.selected >= 0 && static_cast<std::size_t>(ed.selected) < count)
        order.push_back(static_cast<std::size_t>(ed.selected));
    for (const auto n : order) {
        const auto &[name, node] = nodes->members[n];
        const auto at =
            place_of(*ed.scope(), name).value_or(std::array<float, 2>{});
        for (auto item : shape_of(node, n, active_of(ed)).items) {
            item.x = view.sx(at[0] + item.x);
            item.y = view.sy(at[1] + item.y);
            item.w *= view.zoom;
            item.h *= view.zoom;
            items.push_back(std::move(item));
        }
    }
    return items;
}

float socket_x(const Item &item) {
    return item.is == Is::output ? item.x + item.w : item.x;
}

const Item *hit(const std::vector<Item> &items, float x, float y, float zoom) {
    const float reach = std::max(8.F, (kSocket + 4.F) * zoom);
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        if (it->is == Is::input || it->is == Is::output) {
            if (std::hypot(x - socket_x(*it), y - it->cy()) <= reach)
                return &*it;
            continue;
        }
        if (it->has(x, y))
            return &*it;
    }
    return nullptr;
}

// Where a node's output socket is on screen.
std::array<float, 2> output_socket(Editor &ed, const View &view, std::size_t n,
                                   std::size_t output) {
    Value *nodes = ed.nodes();
    const auto &[name, node] = nodes->members[n];
    const auto at =
        place_of(*ed.scope(), name).value_or(std::array<float, 2>{});
    const auto shape = shape_of(node, n, active_of(ed));
    std::size_t o = 0;
    for (const auto &item : shape.items)
        if (item.is == Is::output && o++ == output)
            return {view.sx(at[0] + item.x + item.w),
                    view.sy(at[1] + item.y + item.h * 0.5F)};
    return {view.sx(at[0] + shape.w), view.sy(at[1] + kTitle)};
}

void frame_all(Editor &ed) {
    Value *nodes = ed.nodes();
    if (nodes == nullptr || nodes->members.empty() || ed.width <= 0)
        return;
    float x0 = 1e9F, y0 = 1e9F, x1 = -1e9F, y1 = -1e9F;
    for (std::size_t n = 0; n < nodes->members.size(); ++n) {
        const auto &[name, node] = nodes->members[n];
        const auto at =
            place_of(*ed.scope(), name).value_or(std::array<float, 2>{});
        const auto shape = shape_of(node, n, active_of(ed));
        x0 = std::min(x0, at[0]);
        // Room for a compositor node's preview above it (a 16:9 render).
        y0 = std::min(y0, ed.kind == NodeEditorKind::compositor
                              ? at[1] - shape.w * 0.5625F - 8.F
                              : at[1]);
        x1 = std::max(x1, at[0] + shape.w);
        y1 = std::max(y1, at[1] + shape.h);
    }
    const auto view = view_of(ed);
    ed.zoom = std::clamp(
        std::min({view.w / (x1 - x0 + 80.F), view.h / (y1 - y0 + 80.F), 1.F}),
        0.2F, 3.F);
    ed.pan_x = -(x0 + x1) * 0.5F;
    ed.pan_y = -(y0 + y1) * 0.5F;
}

// A link's curve on screen, from an output at `a` to an input at `b`, as
// draw_curve draws it.
std::vector<std::array<float, 2>>
link_points(std::array<float, 2> a, std::array<float, 2> b, float zoom) {
    const float reach = std::max(std::abs(b[0] - a[0]) * 0.5F, 40.F * zoom);
    constexpr int kSteps = 32;
    std::vector<std::array<float, 2>> points{a};
    for (int i = 1; i <= kSteps; ++i) {
        const float t = static_cast<float>(i) / kSteps, u = 1.F - t;
        points.push_back({u * u * u * a[0] + 3.F * u * u * t * (a[0] + reach) +
                              3.F * u * t * t * (b[0] - reach) +
                              t * t * t * b[0],
                          (u * u * u + 3.F * u * u * t) * a[1] +
                              (3.F * u * t * t + t * t * t) * b[1]});
    }
    return points;
}

// The links on the canvas: which input of which node each feeds, and its
// curve on screen.
struct LinkPath {
    std::size_t into{};
    std::string key, text; // the input, and the link as written in it
    std::vector<std::array<float, 2>> points;
};

std::vector<LinkPath> canvas_links(const std::vector<Item> &items, Editor &ed,
                                   float zoom) {
    std::vector<LinkPath> out;
    Value *nodes = ed.nodes();
    std::map<std::size_t, std::vector<const Item *>> outputs;
    for (const auto &item : items)
        if (item.is == Is::output)
            outputs[item.node].push_back(&item);
    for (const auto &item : items) {
        if (item.is != Is::input || item.from.empty())
            continue;
        const auto from = index_of(*nodes, item.from);
        const auto row = from ? outputs.find(*from) : outputs.end();
        if (row == outputs.end())
            continue;
        const std::size_t o =
            output_index(nodes->members[*from].second, item.out);
        if (o >= row->second.size())
            continue;
        const Item &src = *row->second[o];
        const Value *v = nodes->members[item.node].second.get(item.key);
        out.push_back({item.node, item.key,
                       v != nullptr ? v->text : std::string(),
                       link_points({src.x + src.w, src.cy()},
                                   {item.x, item.cy()}, zoom)});
    }
    return out;
}

// Where segment p0-p1 crosses q0-q1, if it does.
std::optional<std::array<float, 2>> crossing(std::array<float, 2> p0,
                                             std::array<float, 2> p1,
                                             std::array<float, 2> q0,
                                             std::array<float, 2> q1) {
    const float rx = p1[0] - p0[0], ry = p1[1] - p0[1];
    const float sx = q1[0] - q0[0], sy = q1[1] - q0[1];
    const float d = rx * sy - ry * sx;
    if (std::abs(d) < 1e-9F)
        return std::nullopt;
    const float qx = q0[0] - p0[0], qy = q0[1] - p0[1];
    const float t = (qx * sy - qy * sx) / d, u = (qx * ry - qy * rx) / d;
    if (t < 0.F || t > 1.F || u < 0.F || u > 1.F)
        return std::nullopt;
    return std::array<float, 2>{p0[0] + rx * t, p0[1] + ry * t};
}

// Where a drawn path first crosses a link, if it does.
std::optional<std::array<float, 2>>
crosses(const std::vector<std::array<float, 2>> &path, const LinkPath &link) {
    for (std::size_t i = 1; i < path.size(); ++i)
        for (std::size_t k = 1; k < link.points.size(); ++k)
            if (const auto at = crossing(path[i - 1], path[i],
                                         link.points[k - 1], link.points[k]))
                return at;
    return std::nullopt;
}

// --- frames
// ------------------------------------------------------------------

// A frame (Ctrl+J), as Blender draws one shrunk round its nodes: its box on
// the canvas, in canvas units.
struct FrameBox {
    std::string name, label;
    float x0, y0, x1, y1;
    [[nodiscard]] bool has(float x, float y) const {
        return x >= x0 && x <= x1 && y >= y0 && y <= y1;
    }
};
constexpr float kFramePad = 18.F, kFrameHead = 26.F;

std::vector<std::string> frame_nodes(const Value &frame) {
    std::vector<std::string> out;
    if (const Value *list = frame.get("nodes"))
        for (const auto &v : list->items)
            if (v.kind == Kind::string)
                out.push_back(v.text);
    return out;
}

std::vector<FrameBox> frames_of(Editor &ed) {
    std::vector<FrameBox> out;
    Value *scope = ed.scope();
    const Value *frames = scope->get("frames");
    const Value *nodes = ed.nodes();
    if (frames == nullptr || nodes == nullptr)
        return out;
    for (const auto &[name, frame] : frames->members) {
        FrameBox box{name, name, 1e9F, 1e9F, -1e9F, -1e9F};
        if (const Value *label = frame.get("label");
            label != nullptr && label->kind == Kind::string)
            box.label = label->text;
        for (const auto &member : frame_nodes(frame)) {
            const auto n = index_of(*nodes, member);
            if (!n)
                continue;
            const auto at =
                place_of(*scope, member).value_or(std::array<float, 2>{});
            const auto shape = shape_of(nodes->members[*n].second, *n, {});
            box.x0 = std::min(box.x0, at[0]);
            box.y0 = std::min(box.y0, at[1]);
            box.x1 = std::max(box.x1, at[0] + shape.w);
            box.y1 = std::max(box.y1, at[1] + shape.h);
        }
        if (box.x1 < box.x0)
            continue; // no nodes left in it
        box.x0 -= kFramePad;
        box.x1 += kFramePad;
        box.y0 -= kFramePad + kFrameHead;
        box.y1 += kFramePad;
        out.push_back(std::move(box));
    }
    return out;
}

// The frames without `names`, and without any left empty.
void unframe(Value &scope, const std::vector<std::string> &names) {
    Value *frames = member(scope, "frames");
    if (frames == nullptr)
        return;
    for (auto &[name, frame] : frames->members)
        if (Value *list = member(frame, "nodes"))
            std::erase_if(list->items, [&](const Value &v) {
                return std::ranges::find(names, v.text) != names.end();
            });
    std::erase_if(frames->members, [](const auto &m) {
        const Value *list = m.second.get("nodes");
        return list == nullptr || list->items.empty();
    });
}

// --- popups -----------------------------------------------------------------

struct Box {
    float x, y, w, h;
    [[nodiscard]] bool has(float px, float py) const {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
};

// What the Add menu lists under a category: node types, or under Group
// the document's groups, as "group:<name>".
// `row` is the Add menu's row, a menu_categories() entry.
std::vector<std::string> types_in(int row) {
    std::vector<std::string> out;
    const auto &rows = menu_categories();
    if (row < 0 || static_cast<std::size_t>(row) >= rows.size())
        return out;
    const int category = static_cast<int>(rows[static_cast<std::size_t>(row)]);
    if (category == static_cast<int>(Category::group)) {
        const Value *groups =
            g_editor != nullptr ? g_editor->doc.get("groups") : nullptr;
        if (groups != nullptr)
            for (const auto &[name, group] : groups->members)
                out.push_back("group:" + name);
        return out;
    }
    for (const auto &look : looks())
        if (static_cast<int>(look.category) == category)
            out.emplace_back(look.type);
    return out;
}

std::string menu_title(std::string_view type) {
    if (type.starts_with("group:"))
        return std::string(type.substr(6));
    return look_of(type).title;
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// What the Add menu's search finds, as Blender's does: every node type and
// group whose name holds what was typed, those starting with it first.
constexpr std::size_t kSearchRows = 14;
std::vector<std::string> search_results(const std::string &typed) {
    const auto want = lower(typed);
    std::vector<std::string> first, rest;
    for (int c = 0; c < static_cast<int>(menu_categories().size()); ++c)
        for (auto &type : types_in(c)) {
            const auto title = lower(menu_title(type));
            const auto at = title.find(want);
            if (at == std::string::npos &&
                lower(type).find(want) == std::string::npos)
                continue;
            (at == 0 ? first : rest).push_back(std::move(type));
        }
    first.insert(first.end(), rest.begin(), rest.end());
    if (first.size() > kSearchRows)
        first.resize(kSearchRows);
    return first;
}

// The search's box: the field, then a row a result.
Box search_box(const Editor &ed, std::size_t results) {
    const float w = kMenuWidth + 70.F;
    const float h = static_cast<float>(results + 1) * kMenuRow + 8.F;
    return {std::min(ed.menu_x, static_cast<float>(ed.width) - w),
            std::clamp(ed.menu_y, 0.F, static_cast<float>(ed.height) - h), w,
            h};
}

std::string preset_name(const std::filesystem::path &path) {
    auto name = path.filename().string();
    if (name.ends_with(".world.json"))
        name.resize(name.size() - std::string_view(".world.json").size());
    return name;
}

std::vector<std::string> menu_items(Editor &ed) {
    switch (ed.menu) {
    case Menu::choice: {
        const Value *node = node_at(ed, ed.node);
        return node != nullptr ? type_words(type_of(*node), ed.key)
                               : std::vector<std::string>{};
    }
    case Menu::add: {
        std::vector<std::string> out;
        for (const auto category : menu_categories())
            out.push_back(category_label(category));
        return out;
    }
    case Menu::preset: {
        std::vector<std::string> out;
        for (const auto &path : ed.presets)
            out.push_back(preset_name(path));
        return out;
    }
    case Menu::none:
        break;
    }
    return {};
}

Box menu_box(const Editor &ed, std::size_t count) {
    const float h = static_cast<float>(count) * kMenuRow + 8.F;
    return {std::min(ed.menu_x, static_cast<float>(ed.width) - kMenuWidth),
            std::clamp(ed.menu_y, 0.F, static_cast<float>(ed.height) - h),
            kMenuWidth, h};
}

// Beside its category's row, moved up as far as it must be to stay in the
// window: the Texture list is taller than the space below most rows.
Box submenu_box(const Editor &ed, const Box &menu, int category,
                std::size_t count) {
    const float h = static_cast<float>(count) * kMenuRow + 8.F;
    const float y = menu.y + static_cast<float>(category) * kMenuRow;
    return {menu.x + menu.w - 2.F,
            std::max(0.F, std::min(y, static_cast<float>(ed.height) - h)),
            kMenuWidth + 30.F, h};
}

int row_at(const Box &box, float y) {
    return static_cast<int>(std::floor((y - box.y - 4.F) / kMenuRow));
}

Box picker_box(const Editor &ed) {
    const float x =
        std::min(ed.picker_x, static_cast<float>(ed.width) - kPickerW - 4.F);
    const float y = std::max(
        std::min(ed.picker_y, static_cast<float>(ed.height) - kPickerH - 4.F),
        4.F);
    return {x, y, kPickerW, kPickerH};
}

// The picker's parts: 0 the hue and saturation wheel, 2 the value strip, and
// 3, 4 and 5 the H, S and V bars.
Box channel_bar(const Box &picker, int channel) {
    if (channel == 0)
        return {picker.x + 12.F, picker.y + kWheelTop, kWheelRadius * 2.F,
                kWheelRadius * 2.F};
    if (channel == 2)
        return {picker.x + 12.F + kWheelRadius * 2.F + 22.F,
                picker.y + kWheelTop, 18.F, kWheelRadius * 2.F};
    return {picker.x + 30.F,
            picker.y + kPickerRows + static_cast<float>(channel - 3) * 24.F,
            picker.w - 96.F, 16.F};
}

// The value strip reads as it looks: even steps of brightness on screen.
float value_of_strip(float t) {
    return std::max(std::pow(std::clamp(t, 0.F, 1.F), 2.2F), 1e-4F);
}
float strip_of_value(float v) {
    return std::pow(std::clamp(v, 0.F, 1.F), 1.F / 2.2F);
}

// --- drawing ----------------------------------------------------------------

void draw_grid(std::vector<UiVertex> &ui, const View &v) {
    ui_rect(ui, 0.F, v.y0, v.w, v.h, 0.114F, 0.114F, 0.114F, 1.F);
    float step = 25.F * v.zoom;
    while (step < 12.F)
        step *= 5.F;
    const float ox = v.sx(0.F), oy = v.sy(0.F);
    for (auto i = static_cast<long>(std::floor(-ox / step));
         ox + static_cast<float>(i) * step <= v.w; ++i)
        ui_rect(ui, ox + static_cast<float>(i) * step, v.y0, 1.F, v.h, 1.F,
                1.F, 1.F, i % 5 == 0 ? 0.06F : 0.03F);
    for (auto i = static_cast<long>(std::floor((v.y0 - oy) / step));
         oy + static_cast<float>(i) * step <= v.y0 + v.h; ++i)
        ui_rect(ui, 0.F, oy + static_cast<float>(i) * step, v.w, 1.F, 1.F, 1.F,
                1.F, i % 5 == 0 ? 0.06F : 0.03F);
}

// A link, shading from the colour of the socket it leaves to that of the
// one it enters: a link that converts, a colour into a Value, shows it.
void draw_curve(std::vector<UiVertex> &ui, std::array<float, 2> a,
                std::array<float, 2> b, Rgb tint, Rgb end, float alpha,
                float zoom) {
    const float width = std::max(1.5F, 2.4F * zoom);
    std::array<float, 2> last = a;
    auto points = link_points(a, b, zoom);
    points.erase(points.begin());
    std::vector<Rgb> tints;
    for (std::size_t i = 1; i <= points.size(); ++i) {
        const float t =
            static_cast<float>(i) / static_cast<float>(points.size());
        tints.push_back({tint.r + (end.r - tint.r) * t,
                         tint.g + (end.g - tint.g) * t,
                         tint.b + (end.b - tint.b) * t});
    }
    // A dark edge under the wire, as Blender draws it.
    for (const float edge : {width + 2.F, width}) {
        last = a;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto &p = points[i];
            const Rgb &c = tints[i];
            if (edge > width)
                ui_line(ui, last[0], last[1], p[0], p[1], edge, 0.F, 0.F, 0.F,
                        0.45F * alpha);
            else
                ui_line(ui, last[0], last[1], p[0], p[1], edge, c.r, c.g, c.b,
                        alpha);
            last = p;
        }
    }
}

void draw_links(std::vector<UiVertex> &ui, const std::vector<Item> &items,
                Editor &ed, const View &view) {
    Value *nodes = ed.nodes();
    // Each node's outputs, in order.
    std::map<std::size_t, std::vector<const Item *>> outputs;
    for (const auto &item : items)
        if (item.is == Is::output)
            outputs[item.node].push_back(&item);
    for (const auto &item : items) {
        if (item.is != Is::input || item.from.empty())
            continue;
        const auto from = index_of(*nodes, item.from);
        const auto row = from ? outputs.find(*from) : outputs.end();
        if (row == outputs.end())
            continue;
        const std::size_t o =
            output_index(nodes->members[*from].second, item.out);
        if (o >= row->second.size())
            continue;
        const Item &out = *row->second[o];
        const bool lit = static_cast<int>(item.node) == ed.selected ||
                         static_cast<int>(*from) == ed.selected;
        // A shader into anything else is ignored, and drawn red, as
        // Blender draws a link it ignores.
        const bool ignored =
            static_cast<Socket>(out.socket) == Socket::shader &&
            static_cast<Socket>(item.socket) != Socket::shader;
        const Rgb red = rgb8(230, 60, 60);
        draw_curve(ui, {socket_x(out), out.cy()}, {item.x, item.cy()},
                   ignored ? red : socket_color(out.socket),
                   ignored ? red : socket_color(item.socket), lit ? 1.F : 0.7F,
                   view.zoom);
    }
    if (ed.drag != EdDrag::link)
        return;
    const std::array<float, 2> mouse{ed.mouse_x, ed.mouse_y};
    if (ed.reverse)
        draw_curve(ui, mouse, ed.start, kFg, kFg, 0.9F, view.zoom);
    else
        draw_curve(ui, ed.start, mouse, kFg, kFg, 0.9F, view.zoom);
}

// A muted node's pass-through, from its first linked input to its first
// output, red over the node as Blender draws it.
void draw_mutes(std::vector<UiVertex> &ui, const std::vector<Item> &items,
                Editor &ed, const View &view) {
    Value *nodes = ed.nodes();
    for (const auto &item : items) {
        if (item.is != Is::body ||
            !flagged(nodes->members[item.node].second, "mute"))
            continue;
        const Item *in = nullptr, *out = nullptr;
        for (const auto &row : items) {
            if (row.node != item.node)
                continue;
            if (in == nullptr && row.is == Is::input && !row.from.empty())
                in = &row;
            if (out == nullptr && row.is == Is::output)
                out = &row;
        }
        if (in != nullptr && out != nullptr)
            draw_curve(ui, {in->x, in->cy()}, {socket_x(*out), out->cy()},
                       rgb8(200, 70, 70), rgb8(200, 70, 70), 0.8F, view.zoom);
    }
}

void draw_label(std::vector<UiVertex> &ui, float x, float centre,
                const std::string &text, float scale, Rgb tint,
                float alpha = 1.F) {
    ui_text(ui, x, text_top_centred(centre, scale), text, tint.r, tint.g,
            tint.b, alpha, scale);
}

// selected: 2 the active node, outlined white; 1 another selected one,
// orange, as Blender outlines them.
void draw_body(std::vector<UiVertex> &ui, const Item &body, const Value &node,
               int selected, float z) {
    const auto type = type_of(node);
    if (type == "reroute") {
        const float r = body.w * 0.5F;
        if (selected > 0) {
            const Rgb edge = selected == 2 ? kFg : kAccent;
            ui_round_rect(ui, body.x - 2.F, body.y - 2.F, body.w + 4.F,
                          body.h + 4.F, r + 2.F, edge.r, edge.g, edge.b, 1.F);
        }
        ui_round_rect(ui, body.x, body.y, body.w, body.h, r, 0.12F, 0.12F,
                      0.12F, 1.F);
        return;
    }
    // A muted node's header greys, as Blender's does.
    const bool muted = flagged(node, "mute");
    Rgb head = header_color(look_of(type).category);
    if (muted)
        head = {0.25F + head.r * 0.2F, 0.25F + head.g * 0.2F,
                0.25F + head.b * 0.2F};
    const bool collapsed = flagged(node, "hide");
    const float r = 5.F * z, title = kTitle * z;
    ui_round_rect(ui, body.x + 2.F * z, body.y + 4.F * z, body.w, body.h, r,
                  0.F, 0.F, 0.F, 0.35F);
    if (selected > 0) {
        const Rgb edge = selected == 2 ? kFg : kAccent;
        ui_round_rect(ui, body.x - 1.5F, body.y - 1.5F, body.w + 3.F,
                      body.h + 3.F, r + 1.5F, edge.r, edge.g, edge.b, 1.F);
    }
    ui_round_rect(ui, body.x, body.y, body.w, body.h, r, 0.19F, 0.19F, 0.19F,
                  1.F);
    ui_round_rect(ui, body.x, body.y, body.w, title, r, head.r, head.g, head.b,
                  1.F);
    ui_rect(ui, body.x, body.y + title - r, body.w, r, head.r, head.g, head.b,
            1.F);
    const float cy = body.y + title * 0.5F;
    if (collapsed) // pointing right, as Blender's collapsed header
        ui_triangle(ui, body.x + 9.F * z, cy - 4.F * z, body.x + 9.F * z,
                    cy + 4.F * z, body.x + 15.F * z, cy, kFg, 0.8F);
    else
        ui_triangle(ui, body.x + 8.F * z, cy - 2.F * z, body.x + 16.F * z,
                    cy - 2.F * z, body.x + 12.F * z, cy + 3.F * z, kFg, 0.8F);
    const float s = 0.8F * z;
    draw_label(ui, body.x + 22.F * z, cy,
               clip_text(body.label, body.w - 30.F * z, s), s, kFg,
               muted ? 0.55F : 1.F);
}

void draw_socket_row(std::vector<UiVertex> &ui, const Item &item, float z) {
    const float s = 0.74F * z;
    if (item.is == Is::output)
        draw_label(ui, item.x + item.w - 12.F * z - text_width(item.label, s),
                   item.cy(), item.label, s, kFg);
    else if (!item.label.empty())
        draw_label(ui, item.x + 12.F * z, item.cy(), item.label, s, kFg,
                   item.from.empty() ? 0.85F : 1.F);
    const float r = kSocket * std::max(z, 0.6F);
    const float x = socket_x(item), y = item.cy();
    const Rgb c = socket_color(item.socket);
    ui_round_rect(ui, x - r - 1.F, y - r - 1.F, 2.F * r + 2.F, 2.F * r + 2.F,
                  r + 1.F, 0.F, 0.F, 0.F, 0.9F);
    ui_round_rect(ui, x - r, y - r, 2.F * r, 2.F * r, r, c.r, c.g, c.b, 1.F);
}

// A number as Blender shows one: a rounded field, the name on the left,
// the value on the right, filled as far along its range as it is.
void draw_number(std::vector<UiVertex> &ui, const Item &f, const Value &node,
                 const Editor &ed, float z) {
    const float r = 4.F * z, s = 0.72F * z;
    const bool typing = ed.typing && ed.node == f.node && ed.key == f.key &&
                        ed.stop == f.stop && ed.axis == f.axis;
    const bool hover = f.has(ed.mouse_x, ed.mouse_y);
    const float base = typing ? 0.11F : hover ? 0.40F : 0.33F;
    ui_round_rect(ui, f.x, f.y, f.w, f.h, r, base, base, base, 1.F);
    if (typing) {
        draw_label(ui, f.x + 6.F * z, f.cy(), ed.entry + "|", s, kFg);
        return;
    }
    std::string shown;
    const float t = field_t(node, f.key, f.stop, f.axis, shown, f.channel);
    const float fill = f.w * t;
    const Rgb blue = kAccent;
    if (fill > 2.F * r) {
        ui_round_rect(ui, f.x, f.y, fill, f.h, r, blue.r, blue.g, blue.b, 1.F);
        if (fill < f.w - r)
            ui_rect(ui, f.x + fill - r, f.y, r, f.h, blue.r, blue.g, blue.b,
                    1.F);
    } else if (fill > 1.F) {
        ui_rect(ui, f.x + 1.F, f.y + r, fill - 1.F, f.h - 2.F * r, blue.r,
                blue.g, blue.b, 1.F);
    }
    const float vw = text_width(shown, s);
    draw_label(ui, f.x + 6.F * z, f.cy(),
               clip_text(f.label, f.w - vw - 18.F * z, s), s, kFg);
    draw_label(ui, f.x + f.w - 6.F * z - vw, f.cy(), shown, s, kFg);
}

void draw_swatch(std::vector<UiVertex> &ui, const Item &f, const Value &node,
                 float z) {
    const Rgb d = display(param_color(node, f.key, f.stop));
    ui_round_rect(ui, f.x, f.y, f.w, f.h, 4.F * z, 0.08F, 0.08F, 0.08F, 1.F);
    ui_round_rect(ui, f.x + 1.F, f.y + 1.F, f.w - 2.F, f.h - 2.F, 3.5F * z,
                  d.r, d.g, d.b, 1.F);
}

void draw_choice(std::vector<UiVertex> &ui, const Item &f, const Value &node,
                 const Editor &ed, float z) {
    const float shade = f.has(ed.mouse_x, ed.mouse_y) ? 0.22F : 0.16F;
    const float s = 0.72F * z;
    ui_round_rect(ui, f.x, f.y, f.w, f.h, 4.F * z, shade, shade, shade, 1.F);
    draw_label(ui, f.x + 6.F * z, f.cy(),
               clip_text(ed.typing && ed.typing_text && ed.node == f.node &&
                                 ed.key == f.key
                             ? ed.entry + "|"
                             : title_case(word_of(node, f.key)),
                         f.w - 24.F * z, s),
               s, kFg);
    if (z > 0.5F)
        ui_chevron(ui, f.x + f.w - 11.F * z, f.cy(), true, kFgSecondary);
}

// A button, or a file the node reads, shown but set in the file.
void draw_button(std::vector<UiVertex> &ui, const Item &f, const Value &node,
                 const Editor &ed, float z) {
    const float s = 0.72F * z;
    const bool text = f.is == Is::text;
    const float shade = text                            ? 0.16F
                        : f.has(ed.mouse_x, ed.mouse_y) ? 0.42F
                                                        : 0.33F;
    ui_round_rect(ui, f.x, f.y, f.w, f.h, 4.F * z, shade, shade, shade, 1.F);
    const std::string label =
        text ? f.label + ": " +
                   (ed.typing && ed.typing_text && ed.node == f.node &&
                            ed.key == f.key
                        ? ed.entry + "|"
                        : text_of(node, f.key))
             : f.label;
    const float x =
        text ? f.x + 6.F * z : f.x + (f.w - text_width(label, s)) * 0.5F;
    draw_label(ui, x, f.cy(), clip_text(label, f.w - 10.F * z, s), s,
               text ? kFgSecondary : kFg);
}

void draw_ramp(std::vector<UiVertex> &ui, const Item &f, const Value &node,
               int active, float z) {
    const auto stops = stops_of(node);
    const float bar = f.h - 8.F * z;
    ui_rect(ui, f.x - 1.F, f.y - 1.F, f.w + 2.F, bar + 2.F, 0.F, 0.F, 0.F,
            1.F);
    if (stops.empty())
        return;
    const auto x_of = [&](float at) {
        return f.x + f.w * std::clamp(at, 0.F, 1.F);
    };
    const Rgb first = display(stops.front().color);
    const Rgb last = display(stops.back().color);
    ui_rect(ui, f.x, f.y, x_of(stops.front().at) - f.x, bar, first.r, first.g,
            first.b, 1.F);
    for (std::size_t i = 1; i < stops.size(); ++i) {
        const Rgb a = display(stops[i - 1].color), b = display(stops[i].color);
        const float x0 = x_of(stops[i - 1].at), x1 = x_of(stops[i].at);
        ui_grad_quad(ui, x0, f.y, x1 - x0, bar, a, b, b, a);
    }
    const float end = x_of(stops.back().at);
    ui_rect(ui, end, f.y, f.x + f.w - end, bar, last.r, last.g, last.b, 1.F);
    const int pick = std::clamp(active, 0, static_cast<int>(stops.size()) - 1);
    for (const auto &stop : stops) {
        const float x = x_of(stop.at);
        const Rgb tint = stop.index == pick ? kFg : rgb8(30, 30, 30);
        ui_rect(ui, x - 1.F, f.y, 2.F, bar, tint.r, tint.g, tint.b, 0.9F);
        ui_triangle(ui, x, f.y + bar, x - 5.F * z, f.y + f.h, x + 5.F * z,
                    f.y + f.h, tint, 1.F);
    }
}

// A curve channel's colour, as Blender draws its curve and tab.
Rgb curve_tint(const Value &node, int channel) {
    if (type_of(node) != "rgb_curves" || channel <= 0)
        return {0.9F, 0.9F, 0.9F};
    return channel == 1   ? rgb8(230, 80, 80)
           : channel == 2 ? rgb8(90, 205, 90)
                          : rgb8(100, 135, 245);
}

// The curve over a grid in quarters, its points dotted, the active one
// white.
void draw_curve_box(std::vector<UiVertex> &ui, const Item &f,
                    const Value &node, int active, float z) {
    ui_rect(ui, f.x - 1.F, f.y - 1.F, f.w + 2.F, f.h + 2.F, 0.F, 0.F, 0.F,
            1.F);
    ui_rect(ui, f.x, f.y, f.w, f.h, 0.16F, 0.16F, 0.16F, 1.F);
    for (int i = 1; i < 4; ++i) {
        const float k = static_cast<float>(i) * 0.25F;
        ui_rect(ui, f.x + f.w * k, f.y, 1.F, f.h, 1.F, 1.F, 1.F, 0.08F);
        ui_rect(ui, f.x, f.y + f.h * k, f.w, 1.F, 1.F, 1.F, 1.F, 0.08F);
    }
    const auto points = curve_points(node, f.key, f.channel);
    const auto at = [&](float x, float y) {
        return std::array<float, 2>{
            f.x + f.w * x, f.y + f.h * (1.F - std::clamp(y, -0.02F, 1.02F))};
    };
    const Rgb tint = curve_tint(node, f.channel);
    constexpr int kSteps = 96;
    auto last = at(0.F, dcc::world::curve_at(points, 0.F));
    for (int i = 1; i <= kSteps; ++i) {
        const float x = static_cast<float>(i) / kSteps;
        const auto p = at(x, dcc::world::curve_at(points, x));
        ui_line(ui, last[0], last[1], p[0], p[1], std::max(1.5F, 2.F * z),
                tint.r, tint.g, tint.b, 1.F);
        last = p;
    }
    const int pick =
        std::clamp(active, 0, static_cast<int>(points.size()) - 1);
    const float r = std::max(2.5F, 3.5F * z);
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto p = at(points[i][0], points[i][1]);
        const float shade = static_cast<int>(i) == pick ? 1.F : 0.1F;
        ui_round_rect(ui, p[0] - r - 1.F, p[1] - r - 1.F, 2.F * r + 2.F,
                      2.F * r + 2.F, r + 1.F, 0.6F, 0.6F, 0.6F, 1.F);
        ui_round_rect(ui, p[0] - r, p[1] - r, 2.F * r, 2.F * r, r, shade,
                      shade, shade, 1.F);
    }
}

// A curve channel's tab: lit while it is the one shown.
void draw_curve_tab(std::vector<UiVertex> &ui, const Item &f,
                    const Value &node, bool lit, float z) {
    const Rgb blue = kAccent;
    if (lit)
        ui_round_rect(ui, f.x, f.y, f.w, f.h, 4.F * z, blue.r, blue.g, blue.b,
                      1.F);
    else
        ui_round_rect(ui, f.x, f.y, f.w, f.h, 4.F * z, 0.33F, 0.33F, 0.33F,
                      1.F);
    const float s = 0.72F * z;
    const Rgb tint = lit ? kFg : curve_tint(node, f.channel);
    draw_label(ui, f.x + (f.w - text_width(f.label, s)) * 0.5F, f.cy(),
               f.label, s, tint);
}

void draw_item(std::vector<UiVertex> &ui, const Item &item, const Value &node,
               const Editor &ed, float z) {
    switch (item.is) {
    case Is::body:
        draw_body(ui, item, node,
                  static_cast<int>(item.node) == ed.selected ? 2
                  : std::ranges::find(ed.picked, item.node) != ed.picked.end()
                      ? 1
                      : 0,
                  z);
        return;
    case Is::output:
    case Is::input:
        draw_socket_row(ui, item, z);
        return;
    case Is::number:
        draw_number(ui, item, node, ed, z);
        return;
    case Is::swatch:
        draw_swatch(ui, item, node, z);
        return;
    case Is::choice:
        draw_choice(ui, item, node, ed, z);
        return;
    case Is::ramp:
        draw_ramp(ui, item, node, ed.ramp_stop, z);
        return;
    case Is::curve:
        draw_curve_box(ui, item, node, ed.curve_point, z);
        return;
    case Is::curve_tab:
        draw_curve_tab(ui, item, node,
                       item.channel == std::clamp(ed.curve_channel, 0, 3), z);
        return;
    case Is::curve_delete:
    case Is::ramp_add:
    case Is::ramp_remove:
    case Is::text:
        draw_button(ui, item, node, ed, z);
        return;
    }
}

// Frames behind the nodes, each labelled at its top; the one picked
// outlined.
void draw_frames(std::vector<UiVertex> &ui, Editor &ed, const View &view) {
    for (const auto &f : frames_of(ed)) {
        const float x = view.sx(f.x0), y = view.sy(f.y0);
        const float w = (f.x1 - f.x0) * view.zoom,
                    h = (f.y1 - f.y0) * view.zoom;
        if (f.name == ed.frame_pick)
            ui_round_rect(ui, x - 1.5F, y - 1.5F, w + 3.F, h + 3.F, 5.F, 0.93F,
                          0.93F, 0.93F, 1.F);
        ui_round_rect(ui, x, y, w, h, 4.F, 0.27F, 0.27F, 0.27F, 1.F);
        const float s = 0.8F * view.zoom;
        draw_label(ui, x + 8.F * view.zoom, y + kFrameHead * 0.5F * view.zoom,
                   clip_text(f.label, w - 16.F * view.zoom, s), s, kFg, 0.8F);
    }
}

// A box select's box, and a cut's or a reroute's path, dashed.
void draw_gesture(std::vector<UiVertex> &ui, const Editor &ed) {
    if (ed.drag == EdDrag::box) {
        const float x0 = std::min(ed.press_x, ed.mouse_x);
        const float y0 = std::min(ed.press_y, ed.mouse_y);
        const float w = std::abs(ed.mouse_x - ed.press_x);
        const float h = std::abs(ed.mouse_y - ed.press_y);
        ui_rect(ui, x0, y0, w, h, 1.F, 1.F, 1.F, 0.06F);
        for (const auto &[ax, ay, bx, by] :
             {std::array<float, 4>{x0, y0, x0 + w, y0},
              std::array<float, 4>{x0, y0 + h, x0 + w, y0 + h},
              std::array<float, 4>{x0, y0, x0, y0 + h},
              std::array<float, 4>{x0 + w, y0, x0 + w, y0 + h}})
            ui_line(ui, ax, ay, bx, by, 1.F, 1.F, 1.F, 1.F, 0.8F);
        return;
    }
    if (ed.drag != EdDrag::cut && ed.drag != EdDrag::reroute)
        return;
    const Rgb tint = ed.drag == EdDrag::cut ? rgb8(230, 70, 70) : kFg;
    float run = 0.F;
    for (std::size_t i = 1; i < ed.trail.size(); ++i) {
        const auto &a = ed.trail[i - 1], &b = ed.trail[i];
        const float len = std::hypot(b[0] - a[0], b[1] - a[1]);
        // Dashes of 6 pixels, measured along the whole path.
        if (std::fmod(run, 12.F) < 6.F)
            ui_line(ui, a[0], a[1], b[0], b[1], 1.5F, tint.r, tint.g, tint.b,
                    0.9F);
        run += len;
    }
}

void draw_menu_rows(std::vector<UiVertex> &ui, const Box &box,
                    const std::vector<std::string> &rows, const Editor &ed,
                    int lit) {
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 5.F, 0.09F, 0.09F, 0.09F,
                  1.F);
    const Rgb blue = kAccent;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const float y = box.y + 4.F + static_cast<float>(i) * kMenuRow;
        const bool hover = ed.mouse_x >= box.x &&
                           ed.mouse_x <= box.x + box.w && ed.mouse_y >= y &&
                           ed.mouse_y < y + kMenuRow;
        if (hover || static_cast<int>(i) == lit)
            ui_rect(ui, box.x + 2.F, y, box.w - 4.F, kMenuRow, blue.r, blue.g,
                    blue.b, hover ? 1.F : 0.5F);
        draw_label(ui, box.x + 12.F, y + kMenuRow * 0.5F,
                   clip_text(rows[i], box.w - 30.F, 0.78F), 0.78F, kFg);
    }
}

// The Add menu searching: what was typed, then what it finds, the one
// Enter adds lit.
void draw_search(std::vector<UiVertex> &ui, const Editor &ed) {
    const auto found = search_results(ed.search);
    std::vector<std::string> rows{"Search: " + ed.search + "|"};
    for (const auto &type : found)
        rows.push_back(menu_title(type) + "   " +
                       (type.starts_with("group:")
                            ? "Group"
                            : category_label(look_of(type).category)));
    if (found.empty())
        rows.emplace_back("No node is called that");
    const Box box = search_box(ed, rows.size() - 1);
    draw_menu_rows(ui, box, rows, ed,
                   found.empty()
                       ? -1
                       : std::clamp(ed.search_pick, 0,
                                    static_cast<int>(found.size()) - 1) +
                             1);
}

void draw_menu(std::vector<UiVertex> &ui, Editor &ed) {
    if (ed.menu == Menu::add && !ed.search.empty()) {
        draw_search(ui, ed);
        return;
    }
    auto rows = menu_items(ed);
    const Box box = menu_box(ed, rows.size());
    if (ed.menu == Menu::choice)
        for (auto &row : rows)
            row = title_case(row);
    if (ed.menu != Menu::add) {
        draw_menu_rows(ui, box, rows, ed, -1);
        return;
    }
    // Blender's Add menu: a category opens its list beside it on hover.
    if (box.has(ed.mouse_x, ed.mouse_y)) {
        const int row = row_at(box, ed.mouse_y);
        if (row >= 0 && row < static_cast<int>(rows.size()))
            ed.category = row;
    }
    draw_menu_rows(ui, box, rows, ed, ed.category);
    for (std::size_t i = 0; i < rows.size(); ++i)
        ui_chevron(ui, box.x + box.w - 14.F,
                   box.y + 4.F + (static_cast<float>(i) + 0.5F) * kMenuRow,
                   false, kFgSecondary);
    if (ed.category < 0)
        return;
    std::vector<std::string> titles;
    for (const auto &type : types_in(ed.category))
        titles.push_back(menu_title(type));
    draw_menu_rows(ui, submenu_box(ed, box, ed.category, titles.size()),
                   titles, ed, -1);
}

void draw_picker(std::vector<UiVertex> &ui, Editor &ed) {
    const Value *node = node_at(ed, ed.node);
    if (node == nullptr)
        return;
    const Box box = picker_box(ed);
    const Color c = param_color(*node, ed.key, ed.stop);
    const auto hsv = picker_hsv(ed, c);
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 6.F, 0.16F, 0.16F, 0.16F,
                  1.F);
    const Rgb d = display(c);
    ui_round_rect(ui, box.x + 10.F, box.y + 10.F, box.w - 20.F, 22.F, 4.F, d.r,
                  d.g, d.b, 1.F);
    // The wheel: hue round it, saturation out from the middle, at the value.
    const Box wheel = channel_bar(box, 0);
    const float cx = wheel.x + kWheelRadius, cy = wheel.y + kWheelRadius;
    const float shade = strip_of_value(hsv[2]);
    const auto ink = [&](float hue, float sat) {
        const Rgb k = display(from_hsv({hue, sat, 1.F}));
        return Rgb{k.r * shade, k.g * shade, k.b * shade};
    };
    constexpr int kSegments = 72, kRings = 8;
    const float px = 0.5F / static_cast<float>(kUiAtlasSize);
    for (int s = 0; s < kSegments; ++s)
        for (int r = 0; r < kRings; ++r) {
            const float h0 = static_cast<float>(s) / kSegments;
            const float h1 = static_cast<float>(s + 1) / kSegments;
            const float r0 = static_cast<float>(r) / kRings;
            const float r1 = static_cast<float>(r + 1) / kRings;
            const auto corner = [&](float h, float k) {
                const float a = h * 6.2831853F;
                const Rgb q = ink(h, k);
                return UiVertex{cx + std::cos(a) * k * kWheelRadius,
                                cy + std::sin(a) * k * kWheelRadius,
                                px,
                                px,
                                q.r,
                                q.g,
                                q.b,
                                1.F,
                                0.F};
            };
            const UiVertex q[6] = {corner(h0, r0), corner(h1, r0),
                                   corner(h1, r1), corner(h0, r0),
                                   corner(h1, r1), corner(h0, r1)};
            ui.insert(ui.end(), q, q + 6);
        }
    const float angle = hsv[0] * 6.2831853F;
    const float mx =
        cx + std::cos(angle) * std::min(hsv[1], 1.F) * kWheelRadius;
    const float my =
        cy + std::sin(angle) * std::min(hsv[1], 1.F) * kWheelRadius;
    ui_round_rect(ui, mx - 5.F, my - 5.F, 10.F, 10.F, 5.F, 0.F, 0.F, 0.F, 1.F);
    ui_round_rect(ui, mx - 4.F, my - 4.F, 8.F, 8.F, 4.F, 1.F, 1.F, 1.F, 1.F);
    // The value strip, with the number under it.
    const Box strip = channel_bar(box, 2);
    const Rgb top = display(from_hsv({hsv[0], hsv[1], 1.F}));
    const Rgb black{0.F, 0.F, 0.F};
    ui_grad_quad(ui, strip.x, strip.y, strip.w, strip.h, top, top, black,
                 black);
    const float vy = strip.y + strip.h * (1.F - strip_of_value(hsv[2]));
    ui_rect(ui, strip.x - 2.F, vy - 2.F, strip.w + 4.F, 4.F, 0.F, 0.F, 0.F,
            1.F);
    ui_rect(ui, strip.x - 1.F, vy - 1.F, strip.w + 2.F, 2.F, 1.F, 1.F, 1.F,
            1.F);
    char text[24];
    std::snprintf(text, sizeof text, "%.3f", static_cast<double>(hsv[2]));
    draw_label(ui, strip.x + strip.w + 6.F, strip.y + 8.F, "V", 0.74F,
               kFgSecondary);
    draw_label(ui, strip.x - 6.F, strip.y + strip.h + 10.F, text, 0.7F, kFg);
    // HSV numeric entry: hue in degrees, saturation 0..1, HDR value.
    const char *primaries[] = {"H", "S", "V"};
    for (int ch = 0; ch < 3; ++ch) {
        const auto at = static_cast<std::size_t>(ch);
        const Box bar = channel_bar(box, ch + 3);
        // Split the hue ramp at each primary; interpolating just its ends
        // would draw red across the entire bar.
        const int segments = ch == 0 ? 6 : 1;
        for (int part = 0; part < segments; ++part) {
            const float left =
                static_cast<float>(part) / static_cast<float>(segments);
            const float right =
                static_cast<float>(part + 1) / static_cast<float>(segments);
            Color from = hsv, to = hsv;
            from[at] = left;
            to[at] = right;
            if (ch == 0) {
                from[1] = to[1] = 1.F;
                from[2] = to[2] = 1.F;
            }
            const Rgb a = display(from_hsv(from));
            const Rgb b = display(from_hsv(to));
            ui_grad_quad(ui, bar.x + bar.w * left, bar.y,
                         bar.w * (right - left), bar.h, a, b, b, a);
        }
        const float fraction = ch == 2 ? strip_of_value(hsv[2]) : hsv[at];
        const float x = bar.x + bar.w * std::clamp(fraction, 0.F, 1.F);
        ui_rect(ui, x - 2.F, bar.y - 2.F, 4.F, bar.h + 4.F, 0.F, 0.F, 0.F,
                1.F);
        ui_rect(ui, x - 1.F, bar.y - 1.F, 2.F, bar.h + 2.F, 1.F, 1.F, 1.F,
                1.F);
        draw_label(ui, box.x + 12.F, bar.y + bar.h * 0.5F, primaries[ch],
                   0.78F, kFgSecondary);
        std::snprintf(text, sizeof text, "%.3f",
                      static_cast<double>(ch == 0 ? hsv[0] * 360.F : hsv[at]));
        const bool typing = ed.typing && ed.axis == ch;
        draw_label(ui, bar.x + bar.w + 10.F, bar.y + bar.h * 0.5F,
                   typing ? ed.entry + "_" : std::string(text), 0.74F,
                   typing ? kAccent : kFg);
    }
}

// --- tooltips ---------------------------------------------------------------

// What Blender's node editor never says: what a socket carries, what a
// node and each of its settings are for, and where a value comes from --
// shown once the mouse has rested on it a moment.
constexpr std::uint32_t kTipDelay = 500; // ms
constexpr float kTipWidth = 320.F;

struct Tip {
    std::string title, type, about;
    std::optional<Rgb> dot; // the socket's colour, before the type
    std::vector<std::string> notes;
};

Tip make_tip(std::string title, std::string type, std::string about) {
    Tip tip;
    tip.title = std::move(title);
    tip.type = std::move(type);
    tip.about = std::move(about);
    return tip;
}

const char *socket_name(Socket socket) {
    switch (socket) {
    case Socket::value:
        return "Value";
    case Socket::vector:
        return "Vector";
    case Socket::color:
        return "Color";
    case Socket::shader:
        return "Shader";
    }
    return "";
}

const char *socket_meaning(Socket socket) {
    switch (socket) {
    case Socket::value:
        return "one number";
    case Socket::vector:
        return "a direction or coordinates, x y z";
    case Socket::color:
        return "linear RGB";
    case Socket::shader:
        return "light, for the World Output";
    }
    return "";
}

std::string number_text(float v) {
    char text[32];
    std::snprintf(text, sizeof text, "%.4g", static_cast<double>(v));
    return text;
}

std::string color_text(Color c) {
    return "[" + number_text(c[0]) + ", " + number_text(c[1]) + ", " +
           number_text(c[2]) + "]";
}

std::optional<dcc::world::ParamInfo> param_of(const Value &node,
                                              std::string_view key) {
    for (auto &p : params_of(node))
        if (p.name == key)
            return p;
    return std::nullopt;
}

// A node type, as its header and the Add menu describe it.
Tip type_tip(std::string_view type) {
    if (type.starts_with("group:")) {
        const std::string name(type.substr(6));
        const Value *group = group_def(name);
        const Value *about =
            group != nullptr ? group->get("description") : nullptr;
        Tip tip = make_tip(
            name, "node group",
            about != nullptr && about->kind == Kind::string
                ? about->text
                : "A group of nodes used as one. Tab enters it to edit; "
                  "every group node of it changes with it.");
        for (const auto &s : group_sockets(group, "inputs"))
            tip.notes.push_back("Takes " + s.name + ", a " +
                                socket_name(s.socket) + ".");
        for (const auto &s : group_sockets(group, "outputs"))
            tip.notes.push_back("Outputs " + s.name + ", a " +
                                socket_name(s.socket) + ".");
        return tip;
    }
    if (type == "group_input" || type == "group_output")
        return make_tip(
            look_of(type).title, std::string(type) + " node",
            type == "group_input"
                ? "The group's inputs, as the nodes inside read them. Link "
                  "the empty socket to an input inside to add one."
                : "The group's outputs, as the nodes inside give them. Link "
                  "an output inside to the empty socket to add one.");
    const Look &look = look_of(type);
    Tip tip =
        make_tip(look.title, std::string(type) + " node", type_doc(type));
    for (const auto &o : type_outputs(type))
        tip.notes.push_back("Outputs " + o.label + ", a " +
                            socket_name(o.socket) + ".");
    return tip;
}

// What converting between sockets does, as Blender does it.
std::string conversion(Socket from, Socket to) {
    if (from == Socket::shader && to != Socket::shader)
        return "A Shader can only feed a Shader input: this link is ignored, "
               "as Blender ignores one.";
    if (to == Socket::shader && from != Socket::shader)
        return "The " + std::string(socket_name(from)) +
               " becomes light of that colour.";
    if (to != Socket::value || from == Socket::value)
        return {};
    return from == Socket::color
               ? "The Color becomes one number, its luminance."
               : "The Vector becomes one number, the average of x, y and z.";
}

Tip output_tip(const Value &node, const std::string &node_name,
               std::string_view name) {
    const auto type = type_of(node);
    if (type == "group_input" && name.empty())
        return make_tip("New Input", {},
                        "Link it to an input inside the group to give the "
                        "group an input like it.");
    const auto outs = outputs_of(node);
    const std::size_t o = output_index(node, name);
    if (o >= outs.size())
        return make_tip(look_of(type).title, {}, {});
    const auto &out = outs[o];
    Tip tip = make_tip(out.label,
                       std::string(socket_name(out.socket)) +
                           " output: " + socket_meaning(out.socket),
                       out.doc);
    tip.dot = socket_color(static_cast<std::uint8_t>(out.socket));
    tip.notes.emplace_back("Drag to an input to link it; any input takes "
                           "any output, a Value input converting it.");
    if (outs.size() > 1)
        tip.notes.push_back("Written \"" + node_name + ":" +
                            std::string(name) + "\" in a link.");
    return tip;
}

// What an unlinked parameter holds when the file leaves it out.
std::string default_note(const Value &node, std::string_view key,
                         ParamKind kind) {
    const auto type = type_of(node);
    if (kind == ParamKind::number) {
        const Range r = range_of(type, key);
        std::string note = "Default " + number_text(r.fallback) +
                           "; the slider runs " + number_text(r.lo) + " to " +
                           number_text(r.hi);
        if (r.log)
            note += ", in octaves";
        if (r.whole)
            note += ", whole numbers";
        return note + ". Typed, any value.";
    }
    if (kind == ParamKind::color || kind == ParamKind::field_or_value) {
        if (key == "rim_color" || key == "halo_color")
            return "Default: the node's Color.";
        return "Default " + color_text(color_fallback(type, key)) + ".";
    }
    if (kind == ParamKind::field) {
        if (key == "vector")
            return "Unlinked, it reads the view direction.";
        return "Unlinked, black.";
    }
    return {};
}

Tip param_tip(const Item &item, const Value &node, const Value &nodes) {
    const auto type = type_of(node);
    if (type == "group_output" && item.key.empty())
        return make_tip("New Output", {},
                        "Link an output inside the group to it to give the "
                        "group an output like it.");
    const auto param = param_of(node, item.key);
    const ParamKind kind = param ? param->kind : ParamKind::number;
    Tip tip = make_tip(input_label(type, item.key) +
                           (item.axis >= 0 ? " " + item.label : std::string()),
                       {}, param ? param->doc : "");
    if (item.stop >= 0 && is_curve(item.key)) {
        tip.title = item.axis == 1 ? "Point Y" : "Point X";
        tip.type = "Number: 0 to 1";
        tip.about = item.axis == 1 ? "The active point's height: what an "
                                     "input at its X becomes."
                                   : "The active point's place along the "
                                     "input, 0 to 1.";
        return tip;
    }
    if (item.stop >= 0) {
        // A colour ramp's active stop.
        tip.title = item.is == Is::number ? "Stop Position" : "Stop Color";
        tip.type = item.is == Is::number ? "Number: 0 to 1" : "Color";
        tip.about = item.is == Is::number
                        ? "Where along the ramp the active stop sits."
                        : "The active stop's colour.";
        return tip;
    }
    if (linkable(kind)) {
        const Socket socket = param ? param->socket : Socket::color;
        tip.dot = socket_color(static_cast<std::uint8_t>(socket));
        tip.type = std::string(socket_name(socket)) +
                   " input: " + socket_meaning(socket);
        const char *takes = kind == ParamKind::number  ? "a number"
                            : kind == ParamKind::field ? nullptr
                            : kind == ParamKind::color
                                ? "[r, g, b]"
                                : "a number or [r, g, b]";
        const std::string sources =
            socket == Socket::shader ? "any node" : "any node but a shader";
        tip.notes.push_back(takes != nullptr
                                ? std::string("Takes ") + takes +
                                      ", or a link from " + sources + "."
                                : "Takes a link from " + sources + ".");
        const Value *v = node.get(item.key);
        if (v != nullptr && v->kind == Kind::string) {
            const auto link = link_of(v->text);
            const Value *from = nodes.get(link.node);
            const auto from_type = from != nullptr ? type_of(*from) : "";
            const auto outs = from != nullptr
                                  ? outputs_of(*from)
                                  : std::vector<dcc::world::OutputInfo>{};
            const std::size_t o =
                from != nullptr ? output_index(*from, link.output) : 0;
            const bool known = o < outs.size();
            tip.notes.push_back("Linked from \"" + link.node + "\" (" +
                                look_of(from_type).title + ")" +
                                (known ? ", its " + outs[o].label + " " +
                                             socket_name(outs[o].socket)
                                       : std::string()) +
                                ".");
            if (known)
                if (auto note = conversion(outs[o].socket, socket);
                    !note.empty())
                    tip.notes.push_back(std::move(note));
        } else if (auto note = default_note(node, item.key, kind);
                   !note.empty()) {
            tip.notes.push_back(std::move(note));
        }
    } else if (kind == ParamKind::word) {
        tip.title = title_case(item.key);
        tip.type = "Choice";
        std::string words;
        for (const auto &w : type_words(type, item.key))
            words += (words.empty() ? "" : ", ") + w;
        if (!words.empty())
            tip.notes.push_back("One of " + words + ".");
    } else if (kind == ParamKind::curve) {
        tip.title = type == "rgb_curves" ? "Curves" : "Curve";
        tip.type = "Points along 0..1";
        tip.notes.emplace_back(
            "Click a point to pick it and drag it; click on the curve, or "
            "Ctrl+click anywhere, to add one. Backspace over the curve "
            "makes it straight again.");
        if (type == "rgb_curves")
            tip.notes.emplace_back("C maps every channel first, then R, G "
                                   "and B each map their own.");
    } else if (kind == ParamKind::stops) {
        tip.title = "Color Stops";
        tip.type = "Colors along 0..1";
        tip.notes.emplace_back("Click a stop to pick it, drag it to move it.");
    } else {
        tip.title = title_case(item.key);
        tip.type = kind == ParamKind::faces ? "Six image files" : "Image file";
        tip.notes.emplace_back(editing_surface() ? "Set in the shading file."
                                                 : "Set in the world file.");
    }
    tip.notes.push_back("\"" + item.key + "\" in the " +
                        (editing_surface() ? "shading" : "world") + " file.");
    return tip;
}

// What the mouse rests on, and a name for it: a tip shows once the name has
// stayed the same a moment.
std::optional<Tip> tip_under_mouse(Editor &ed, const std::vector<Item> &items,
                                   const View &view, std::string &id) {
    if (ed.menu == Menu::add && ed.category >= 0 && ed.search.empty()) {
        const Box box = menu_box(ed, menu_categories().size());
        const auto types = types_in(ed.category);
        const Box sub = submenu_box(ed, box, ed.category, types.size());
        const int row = row_at(sub, ed.mouse_y);
        if (!sub.has(ed.mouse_x, ed.mouse_y) || row < 0 ||
            row >= static_cast<int>(types.size()))
            return std::nullopt;
        id = "add " + types[static_cast<std::size_t>(row)];
        return type_tip(types[static_cast<std::size_t>(row)]);
    }
    if (ed.menu != Menu::none || ed.picking || ed.typing || ed.grabbing ||
        ed.drag != EdDrag::none || ed.mouse_y < view.y0)
        return std::nullopt;
    const Item *item = hit(items, ed.mouse_x, ed.mouse_y, view.zoom);
    if (item == nullptr)
        return std::nullopt;
    if (item->is == Is::body) {
        // A socket's row answers anywhere along it, not only at the socket.
        const Item *body = item;
        for (const auto &row : items)
            if (row.node == body->node &&
                (row.is == Is::input || row.is == Is::output) &&
                ed.mouse_y >= row.y && ed.mouse_y <= row.y + row.h)
                item = &row;
        if (item == body && ed.mouse_y > body->y + kTitle * view.zoom)
            return std::nullopt;
    }
    const Value *nodes = ed.nodes();
    const auto &[name, node] = nodes->members[item->node];
    id = std::to_string(static_cast<int>(item->is)) + " " + name + " " +
         item->key + " " + item->out + " " + std::to_string(item->stop) + " " +
         std::to_string(item->axis) + " " + std::to_string(item->channel);
    switch (item->is) {
    case Is::body: {
        const Value *group = node.get("group");
        Tip tip = type_tip(type_of(node) == "group" && group != nullptr
                               ? "group:" + group->text
                               : type_of(node));
        tip.type = "\"" + name + "\", a " + tip.type;
        return tip;
    }
    case Is::output:
        return output_tip(node, name, item->out);
    case Is::ramp_add:
        return make_tip("Add Stop", {},
                        "Adds a stop halfway to the next one.");
    case Is::ramp_remove:
        return make_tip("Remove Stop", {}, "Removes the active stop.");
    case Is::curve_tab: {
        static constexpr const char *kNames[] = {"Combined", "Red", "Green",
                                                 "Blue"};
        return make_tip(
            std::string(kNames[std::clamp(item->channel, 0, 3)]) + " Curve",
            {},
            item->channel == 0
                ? "Shows the curve every channel goes through first."
                : "Shows the curve this channel goes through after the "
                  "combined one.");
    }
    case Is::curve_delete:
        return make_tip("Delete Point", {},
                        "Deletes the active point; a curve keeps two.");
    default:
        return param_tip(*item, node, *nodes);
    }
}

void draw_tip(std::vector<UiVertex> &ui, const Tip &tip, float mx, float my,
              float width, float height) {
    struct Line {
        std::string text;
        float scale;
        Rgb tint;
        float gap = 0.F; // space above
    };
    std::vector<Line> lines{{tip.title, 0.8F, kFg}};
    if (!tip.type.empty())
        lines.push_back({tip.type, 0.7F, kFgSecondary});
    for (auto &text : wrap_text(tip.about, kTipWidth, 0.72F))
        lines.push_back({std::move(text), 0.72F, kFg});
    bool first = true;
    for (const auto &note : tip.notes)
        for (auto &text : wrap_text(note, kTipWidth, 0.7F)) {
            lines.push_back(
                {std::move(text), 0.7F, kMuted, first ? 4.F : 0.F});
            first = false;
        }
    if (lines.size() > 1)
        lines[1].gap = 2.F;
    if (!tip.type.empty() && lines.size() > 2)
        lines[2].gap = 4.F;
    constexpr float kPad = 8.F, kDot = 10.F;
    const auto line_h = [](const Line &l) {
        return static_cast<float>(kFontLine) * l.scale + 1.F;
    };
    float w = 0.F, h = 2.F * kPad;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const float indent = i == 1 && tip.dot ? kDot + 4.F : 0.F;
        w = std::max(w, indent + text_width(lines[i].text, lines[i].scale));
        h += lines[i].gap + line_h(lines[i]);
    }
    w = std::min(w, kTipWidth + kDot) + 2.F * kPad;
    float x = std::min(mx + 14.F, width - 4.F - w);
    float y = my + 20.F;
    if (y + h > height - 4.F)
        y = my - 10.F - h;
    x = std::max(x, 4.F);
    y = std::max(y, 4.F);
    ui_round_rect(ui, x + 2.F, y + 3.F, w, h, 5.F, 0.F, 0.F, 0.F, 0.35F);
    ui_round_rect(ui, x - 1.F, y - 1.F, w + 2.F, h + 2.F, 6.F, 0.3F, 0.3F,
                  0.3F, 1.F);
    ui_round_rect(ui, x, y, w, h, 5.F, 0.09F, 0.09F, 0.09F, 1.F);
    float at = y + kPad;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto &l = lines[i];
        at += l.gap;
        const float cy = at + line_h(l) * 0.5F;
        float tx = x + kPad;
        if (i == 1 && tip.dot) {
            const float r = kDot * 0.5F;
            ui_round_rect(ui, tx - 1.F, cy - r - 1.F, kDot + 2.F, kDot + 2.F,
                          r + 1.F, 0.F, 0.F, 0.F, 0.9F);
            ui_round_rect(ui, tx, cy - r, kDot, kDot, r, tip.dot->r,
                          tip.dot->g, tip.dot->b, 1.F);
            tx += kDot + 4.F;
        }
        draw_label(ui, tx, cy, clip_text(l.text, x + w - kPad - tx, l.scale),
                   l.scale, l.tint);
        at += line_h(l);
    }
}

constexpr const char *kHint =
    "Shift+A add (type to search)  drag sockets to link  drag or click "
    "fields  Backspace resets  G grab  X delete  Ctrl+X dissolve  Shift+D "
    "duplicate  drag or B box selects  M mute  H collapse  Ctrl+J frame  "
    "Ctrl+right drag cuts  Shift+right drag reroutes  Ctrl+G groups  Tab "
    "in/out  middle drag pans  Home frames all  F4 closes";

} // namespace

namespace {

// The selected nodes: those Shift+click gathered, or the one clicked.
std::vector<std::size_t> chosen_nodes(Editor &ed) {
    const Value *nodes = ed.nodes();
    const std::size_t count = nodes != nullptr ? nodes->members.size() : 0;
    std::vector<std::size_t> out;
    const auto active = static_cast<std::size_t>(ed.selected);
    if (ed.selected >= 0 &&
        std::ranges::find(ed.picked, active) != ed.picked.end())
        out = ed.picked;
    else if (ed.selected >= 0)
        out = {active};
    std::erase_if(out, [&](std::size_t n) { return n >= count; });
    return out;
}

// The selected nodes and where each is, for a grab or a drag to move.
std::vector<std::pair<std::string, std::array<float, 2>>>
grab_of(Editor &ed, const std::vector<std::size_t> &chosen) {
    std::vector<std::pair<std::string, std::array<float, 2>>> out;
    const Value *nodes = ed.nodes();
    for (const auto n : chosen) {
        const auto &name = nodes->members[n].first;
        out.emplace_back(
            name,
            place_of(*ed.scope(), name).value_or(std::array<float, 2>{}));
    }
    return out;
}

// What a node passes on when muted or dissolved, as Blender's internal
// links do: its first linked input, or nothing.
std::string first_link(const Value &node) {
    for (const auto &p : params_of(node))
        if (const Value *v = node.get(p.name);
            linkable(p.kind) && v != nullptr && v->kind == Kind::string)
            return v->text;
    return {};
}

// A click picks a node; with Shift it joins the others, or leaves them if
// it was already the active one, as in Blender.
void pick(Editor &ed, std::size_t n, bool extend) {
    const auto at = std::ranges::find(ed.picked, n);
    if (!extend) {
        ed.picked = {n};
        ed.selected = static_cast<int>(n);
    } else if (at != ed.picked.end() && ed.selected == static_cast<int>(n)) {
        ed.picked.erase(at);
        ed.selected =
            ed.picked.empty() ? -1 : static_cast<int>(ed.picked.back());
    } else {
        if (at == ed.picked.end())
            ed.picked.push_back(n);
        ed.selected = static_cast<int>(n);
    }
}

} // namespace

Value *Viewport::NodeEditor::nodes() { return member(*scope(), "nodes"); }

Value *Viewport::NodeEditor::scope() {
    while (!path.empty()) {
        Value *groups = member(doc, "groups");
        Value *group =
            groups != nullptr ? member(*groups, path.back()) : nullptr;
        if (group != nullptr && group->kind == Kind::object)
            return group;
        path.pop_back(); // undone, or ungrouped
    }
    return &doc;
}

// --- the document
// ------------------------------------------------------------

void Viewport::toggle_node_editor() {
    auto &ed = node_editor;
    if (ed.open) {
        flush_node_editor();
        ed.open = false;
        if (shading_workspace) {
            leave_shading_workspace();
            return;
        }
        say("Node editor closed");
        return;
    }
    ed.open = true;
    ed.drag = EdDrag::none;
    ed.menu = Menu::none;
    ed.picking = ed.typing = ed.grabbing = false;
    ed.selected = -1;
    ed.picked.clear();
    ed.path.clear();
    g_editor = &ed;
    g_kind = ed.kind;
    ed.frame = true;
    if ((ed.kind == NodeEditorKind::surface)) {
        ed.presets.clear();
        ed.material = -1;
        // sync_shading_workspace loads the active material's graph.
        ed.doc = dcc::json::parse(kStarterSurface, "surface graph");
        place_missing(ed.doc);
        ed.good = dcc::json::dump(ed.doc);
        ed.undo.clear();
        ed.redo.clear();
        ed.error.clear();
        ed.dirty_at = 0;
        return;
    }
    ed.presets = (ed.kind == NodeEditorKind::compositor)
                     ? std::vector<std::filesystem::path>{}
                     : world_presets();
    if ((ed.kind != NodeEditorKind::compositor)) {
        // The sky is what is being edited: show it.
        shade = Shade::render;
        world_background = true;
        world_source = WorldSource::automatic;
    }
    const char *starter = (ed.kind == NodeEditorKind::compositor)
                              ? kStarterCompositor
                              : kStarterWorld;
    const char *what = (ed.kind == NodeEditorKind::compositor)
                           ? "compositor graph"
                           : "world graph";
    std::string text;
    if (std::ifstream in(node_editor_path(), std::ios::binary); in) {
        std::ostringstream all;
        all << in.rdbuf();
        text = all.str();
    }
    if (text.empty())
        text = starter;
    try {
        ed.doc = dcc::json::parse(text, what);
    } catch (const std::exception &e) {
        say_error(std::string((ed.kind == NodeEditorKind::compositor)
                                  ? "Compositor: "
                                  : "World: ") +
                  e.what());
        ed.doc = dcc::json::parse(starter, what);
    }
    if (ed.nodes() == nullptr)
        ed.doc = dcc::json::parse(starter, what);
    place_missing(ed.doc);
    ed.good = dcc::json::dump(ed.doc);
    ed.undo.clear();
    ed.redo.clear();
    apply_node_doc();
    ed.graph_changed = false; // the graph is the file's
    say((ed.kind == NodeEditorKind::compositor)
            ? "Compositor editor -- F4 closes, F12 shows the result"
            : "World editor -- F4 closes");
    // A kept render comes back above the compositor, to be edited on.
    if (ed.kind == NodeEditorKind::compositor && path_render &&
        !render_view_open && !render_view_opening)
        reopen_render_view();
}

std::filesystem::path Viewport::node_editor_path() const {
    if ((node_editor.kind == NodeEditorKind::surface))
        return surface_docs_path();
    // With no project there is nowhere beside it to keep a compositor.
    if ((node_editor.kind == NodeEditorKind::compositor))
        return paint_project_path.empty() ? std::filesystem::path{}
                                          : compositor_path();
    return world_graph_path();
}

// The header's World / Compositor switch: the graph edited goes to its
// file, and the other is opened in its place.
void Viewport::switch_node_editor(NodeEditorKind kind) {
    auto &ed = node_editor;
    if (ed.kind == kind && ed.open)
        return;
    if (kind == NodeEditorKind::surface) {
        enter_shading_workspace();
        return;
    }
    leave_shading_workspace();
    if (ed.open) {
        flush_node_editor();
        ed.open = false;
    }
    ed.kind = kind;
    toggle_node_editor();
}

// The document as the live graph; a document the graph refuses (a cycle, a
// missing input) goes back to the last one it took.
bool Viewport::apply_node_doc() {
    auto &ed = node_editor;
    const std::string text = dcc::json::dump(ed.doc);
    try {
        if ((ed.kind == NodeEditorKind::surface)) {
            surface_graph = dcc::surface::parse_graph(
                text, surface_docs_path().parent_path());
            if (ed.material >= 0 &&
                static_cast<std::size_t>(ed.material) < scene.materials.size())
                surface_docs
                    [scene.materials[static_cast<std::size_t>(ed.material)]
                         .name] = text;
            // Baked once a frame while it changes, however many mouse events
            // arrive, and at full size once it settles.
            surface_preview_due = true;
        } else if ((ed.kind == NodeEditorKind::compositor)) {
            // The F12 view shows the edited graph at once, not at the next
            // look at the file.
            adopt_composite_graph(
                std::make_shared<const dcc::composite::Graph>(
                    dcc::composite::parse_graph(
                        text, compositor_path().parent_path())));
        } else {
            world_graph = std::make_shared<const dcc::world::Graph>(
                dcc::world::parse_graph(text,
                                        world_graph_path().parent_path()));
            world_graph_error.clear();
        }
        ed.error.clear();
        ed.good = text;
        ed.dirty_at = formwright_sdl::ticks();
        ed.graph_changed = true;
        return true;
    } catch (const std::exception &e) {
        ed.error = e.what();
        ed.doc = dcc::json::parse(ed.good, "node graph");
        return false;
    }
}

// The nodes' places changed, and nothing the graph reads: saved, but no new
// shader.
void Viewport::store_node_layout() {
    node_editor.good = dcc::json::dump(node_editor.doc);
    if ((node_editor.kind == NodeEditorKind::surface) &&
        node_editor.material >= 0 &&
        static_cast<std::size_t>(node_editor.material) <
            scene.materials.size())
        surface_docs
            [scene.materials[static_cast<std::size_t>(node_editor.material)]
                 .name] = node_editor.good;
    node_editor.dirty_at = formwright_sdl::ticks();
}

// Before a change: what to go back to.
void Viewport::remember_node_doc() {
    node_editor.undo.push_back(node_editor.good);
    if (node_editor.undo.size() > kUndoDepth)
        node_editor.undo.erase(node_editor.undo.begin());
    node_editor.redo.clear();
}

void Viewport::step_node_history(bool back) {
    auto &ed = node_editor;
    auto &from = back ? ed.undo : ed.redo;
    auto &to = back ? ed.redo : ed.undo;
    if (from.empty())
        return;
    to.push_back(ed.good);
    ed.doc = dcc::json::parse(from.back(), "world graph");
    from.pop_back();
    ed.selected = -1;
    ed.picked.clear();
    place_missing(ed.doc);
    place_missing(*ed.scope());
    apply_node_doc();
}

void Viewport::flush_node_editor() {
    auto &ed = node_editor;
    if (ed.dirty_at == 0)
        return;
    ed.dirty_at = 0;
    if ((ed.kind == NodeEditorKind::surface)) {
        write_surface_docs();
        ed.graph_changed = false;
        return;
    }
    const auto path = node_editor_path();
    if (path.empty())
        return;
    std::ofstream(path, std::ios::binary) << ed.good << '\n';
    std::error_code ec;
    if ((ed.kind == NodeEditorKind::compositor)) {
        // Already applied; the file watch need not read it again.
        composite_stamp = std::filesystem::last_write_time(path, ec);
        ed.graph_changed = false;
        return;
    }
    world_graph_stamp = std::filesystem::last_write_time(path, ec);
    // The lighting panorama follows the saved sky.
    if (ed.graph_changed)
        ++world_revision;
    ed.graph_changed = false;
}

// --- nodes ------------------------------------------------------------------

// A new node where the mouse is, following it until a click, as Blender
// adds one. A node that cannot stand alone (a ramp or map range needs an
// input, a mix two) reads the selected node.
void Viewport::add_node(const std::string &type) {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return;
    if (type.starts_with("group:")) {
        // A group node, its inputs at their defaults.
        const std::string group = type.substr(6);
        if (std::ranges::find(ed.path, group) != ed.path.end()) {
            say("A group can't hold itself");
            return;
        }
        auto node = Value::object();
        node.set("type", Value::of(std::string("group")));
        node.set("group", Value::of(group));
        for (const auto &s : group_sockets(group_def(group), "inputs"))
            node.set(s.name, s.fallback);
        place_node("group", std::move(node));
        return;
    }
    std::string feed;
    if (const Value *sel =
            node_at(ed, static_cast<std::size_t>(std::max(ed.selected, 0)));
        ed.selected >= 0 && sel != nullptr && !is_graph_output(type_of(*sel)))
        feed = nodes->members[static_cast<std::size_t>(ed.selected)].first;
    for (const auto &[name, node] : nodes->members)
        if (feed.empty() && !is_graph_output(type_of(node)))
            feed = name;
    // A ramp or map range reads the selected node, as a start; with none
    // it stands unlinked, black, as in Blender.
    const bool needs_input = type == "color_ramp" || type == "map_range";
    auto node = Value::object();
    node.set("type", Value::of(type));
    if (needs_input && !feed.empty())
        node.set("input", Value::of(feed));
    if (type == "color_ramp") {
        auto stops = Value::array();
        for (const float s : {0.F, 1.F}) {
            auto stop = Value::array();
            stop.items.push_back(Value::of(static_cast<double>(s)));
            stop.items.push_back(color_value({s, s, s}));
            stops.items.push_back(stop);
        }
        node.set("stops", stops);
    }
    if (type == "mix") {
        if (!feed.empty())
            node.set("a", Value::of(feed));
        node.set("b", color_value({0.F, 0.F, 0.F}));
    }
    place_node(type, std::move(node));
}

// A new node, named after `base`, under the mouse and following it until a
// click, as Blender adds one.
void Viewport::place_node(const std::string &base, dcc::json::Value node) {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    const auto type = type_of(node);
    std::string name = base;
    for (int i = 2; nodes->get(name) != nullptr; ++i)
        name = base + "_" + std::to_string(i);
    remember_node_doc();
    nodes->members.emplace_back(name, std::move(node));
    const auto view = view_of(ed);
    const std::array<float, 2> at{view.at_x(ed.mouse_x) -
                                      node_width(type) * 0.5F,
                                  view.at_y(ed.mouse_y) - kTitle * 0.5F};
    // set_place can add "layout", moving the nodes: count them after.
    set_place(*ed.scope(), name, at);
    ed.selected = static_cast<int>(ed.nodes()->members.size()) - 1;
    ed.picked = {static_cast<std::size_t>(ed.selected)};
    if (apply_node_doc()) {
        ed.grabbing = true;
        ed.node = static_cast<std::size_t>(ed.selected);
        ed.press_x = ed.mouse_x;
        ed.press_y = ed.mouse_y;
        ed.grab = {{name, at}};
    }
}

// X removes the selected nodes, their links with them; Ctrl+X dissolves
// them, as Blender's Delete with Reconnect: what read one reads what it
// read. With no node selected, X removes the frame picked, its nodes
// staying.
void Viewport::delete_node(bool reconnect) {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return;
    std::vector<std::string> names;
    for (const auto n : chosen_nodes(ed)) {
        if (is_graph_output(type_of(nodes->members[n].second)))
            say("The output stays");
        else
            names.push_back(nodes->members[n].first);
    }
    if (names.empty() && !ed.frame_pick.empty()) {
        Value *frames = member(*ed.scope(), "frames");
        if (frames != nullptr && frames->get(ed.frame_pick) != nullptr) {
            remember_node_doc();
            erase(*frames, ed.frame_pick);
            store_node_layout();
        }
        ed.frame_pick.clear();
        return;
    }
    if (names.empty())
        return;
    remember_node_doc();
    for (const auto &name : names) {
        const auto at = index_of(*nodes, name);
        if (!at)
            continue;
        const std::string instead =
            reconnect ? first_link(nodes->members[*at].second) : "";
        nodes->members.erase(nodes->members.begin() +
                             static_cast<std::ptrdiff_t>(*at));
        for (auto &[n, other] : nodes->members)
            for (const auto &[key, from] : links_of(other))
                if (from.node == name) {
                    if (instead.empty())
                        erase(other, key);
                    else
                        put(other, key, Value::of(instead));
                }
        if (Value *layout = member(*ed.scope(), "layout"))
            erase(*layout, name);
    }
    unframe(*ed.scope(), names);
    ed.selected = -1;
    ed.picked.clear();
    apply_node_doc();
}

// Shift+D: copies of the selected nodes, linked among themselves as they
// were and not to the rest (Blender's default), following the mouse.
void Viewport::duplicate_nodes() {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return;
    std::map<std::string, std::string> copies;
    std::vector<std::string> taken;
    for (const auto &[name, body] : nodes->members)
        taken.push_back(name);
    for (const auto n : chosen_nodes(ed)) {
        const auto &[name, body] = nodes->members[n];
        const auto type = type_of(body);
        if (is_graph_output(type) || type == "group_input" ||
            type == "group_output")
            continue;
        std::string fresh = name;
        for (int i = 2; std::ranges::find(taken, fresh) != taken.end(); ++i)
            fresh = name + "_" + std::to_string(i);
        taken.push_back(fresh);
        copies[name] = fresh;
    }
    if (copies.empty()) {
        say("Select the nodes to duplicate");
        return;
    }
    remember_node_doc();
    std::vector<std::pair<std::string, Value>> made;
    for (const auto &[name, fresh] : copies) {
        Value body = *nodes->get(name);
        for (const auto &[key, from] : links_of(body)) {
            const auto to = copies.find(from.node);
            if (to == copies.end())
                erase(body, key);
            else
                put(body, key,
                    Value::of(from.output.empty()
                                  ? to->second
                                  : to->second + ":" + from.output));
        }
        made.emplace_back(fresh, std::move(body));
    }
    std::vector<std::pair<std::string, std::array<float, 2>>> places;
    for (const auto &[name, fresh] : copies)
        places.emplace_back(
            fresh,
            place_of(*ed.scope(), name).value_or(std::array<float, 2>{}));
    for (auto &m : made)
        nodes->members.push_back(std::move(m));
    for (const auto &[name, at] : places)
        set_place(*ed.scope(), name, at);
    ed.picked.clear();
    for (const auto &[name, at] : places)
        if (const auto n = index_of(*ed.nodes(), name))
            ed.picked.push_back(*n);
    ed.selected = ed.picked.empty() ? -1 : static_cast<int>(ed.picked.back());
    ed.frame_pick.clear();
    if (!apply_node_doc())
        return;
    ed.grab = places;
    ed.grabbing = true;
    ed.press_x = ed.mouse_x;
    ed.press_y = ed.mouse_y;
}

// M mutes the selected nodes, H collapses them -- or, when every one is
// already, turns it off again, as Blender toggles them.
void Viewport::flag_nodes(const char *flag) {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    const bool mute = std::string_view(flag) == "mute";
    std::vector<std::size_t> chosen;
    for (const auto n : chosen_nodes(ed)) {
        const auto type = type_of(nodes->members[n].second);
        if (mute && (is_graph_output(type) || type == "group_input" ||
                     type == "group_output" || type == "reroute"))
            continue;
        chosen.push_back(n);
    }
    if (chosen.empty()) {
        say(mute ? "Select the nodes to mute"
                 : "Select the nodes to collapse");
        return;
    }
    const bool all = std::ranges::all_of(chosen, [&](std::size_t n) {
        return flagged(nodes->members[n].second, flag);
    });
    remember_node_doc();
    for (const auto n : chosen) {
        Value &node = nodes->members[n].second;
        if (all)
            erase(node, flag);
        else
            put(node, flag, Value::of(true));
    }
    // A collapsed node only looks different; a muted one renders so.
    if (mute)
        apply_node_doc();
    else
        store_node_layout();
}

// Ctrl+J: a frame round the selected nodes, as Blender joins them in one;
// they leave any frame they were in.
void Viewport::frame_node_selection() {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    std::vector<std::string> names;
    for (const auto n : chosen_nodes(ed))
        names.push_back(nodes->members[n].first);
    if (names.empty()) {
        say("Select the nodes to frame");
        return;
    }
    remember_node_doc();
    unframe(*ed.scope(), names);
    Value *frames = member(*ed.scope(), "frames");
    if (frames == nullptr || frames->kind != Kind::object) {
        put(*ed.scope(), "frames", Value::object());
        frames = member(*ed.scope(), "frames");
    }
    std::string name = "Frame";
    for (int i = 2; frames->get(name) != nullptr; ++i)
        name = "Frame_" + std::to_string(i);
    auto frame = Value::object();
    frame.set("label", Value::of(name));
    auto list = Value::array();
    for (const auto &n : names)
        list.items.push_back(Value::of(n));
    frame.set("nodes", list);
    frames->set(name, frame);
    ed.frame_pick = name;
    store_node_layout();
    say("Framed as " + name);
}

// A box select let go: the nodes it touches are selected -- added to the
// selection with Shift, taken from it with Ctrl.
void Viewport::finish_node_box(float x, float y) {
    auto &ed = node_editor;
    const auto view = view_of(ed);
    const float x0 = std::min(x, ed.press_x), x1 = std::max(x, ed.press_x);
    const float y0 = std::min(y, ed.press_y), y1 = std::max(y, ed.press_y);
    const auto mods = SDL_GetModState();
    const bool add = (mods & KMOD_SHIFT) != 0, take = (mods & KMOD_CTRL) != 0;
    if (!add && !take)
        ed.picked.clear();
    for (const auto &item : canvas_of(ed, view)) {
        if (item.is != Is::body || item.x > x1 || item.x + item.w < x0 ||
            item.y > y1 || item.y + item.h < y0)
            continue;
        const auto at = std::ranges::find(ed.picked, item.node);
        if (take && at != ed.picked.end())
            ed.picked.erase(at);
        else if (!take && at == ed.picked.end())
            ed.picked.push_back(item.node);
    }
    if (ed.selected < 0 ||
        std::ranges::find(ed.picked, static_cast<std::size_t>(ed.selected)) ==
            ed.picked.end())
        ed.selected =
            ed.picked.empty() ? -1 : static_cast<int>(ed.picked.back());
}

// Ctrl+right drag let go: every link it crossed is cut. Shift+right drag:
// a reroute where it crossed each, one for the links of each output.
void Viewport::finish_node_trail(bool reroute) {
    auto &ed = node_editor;
    const auto view = view_of(ed);
    const auto links = canvas_links(canvas_of(ed, view), ed, view.zoom);
    struct Crossed {
        std::size_t into;
        std::string key, text;
        std::array<float, 2> at;
    };
    std::vector<Crossed> crossed;
    for (const auto &link : links)
        if (const auto at = crosses(ed.trail, link))
            crossed.push_back({link.into, link.key, link.text, *at});
    ed.trail.clear();
    if (crossed.empty())
        return;
    remember_node_doc();
    Value *nodes = ed.nodes();
    if (!reroute) {
        for (const auto &c : crossed)
            erase(nodes->members[c.into].second, c.key);
        apply_node_doc();
        return;
    }
    // Each output's links go through one reroute, where the path first
    // crossed one of them.
    std::map<std::string, std::string> through;
    std::vector<std::pair<std::string, std::array<float, 2>>> placed;
    for (const auto &c : crossed) {
        auto &name = through[c.text];
        if (name.empty()) {
            name = "reroute";
            for (int i = 2; ed.nodes()->get(name) != nullptr; ++i)
                name = "reroute_" + std::to_string(i);
            auto node = Value::object();
            node.set("type", Value::of(std::string("reroute")));
            node.set("input", Value::of(c.text));
            ed.nodes()->members.emplace_back(name, std::move(node));
            placed.emplace_back(
                name,
                std::array<float, 2>{view.at_x(c.at[0]) - kReroute * 0.5F,
                                     view.at_y(c.at[1]) - kReroute * 0.5F});
        }
        put(ed.nodes()->members[c.into].second, c.key, Value::of(name));
    }
    for (const auto &[name, at] : placed)
        set_place(*ed.scope(), name, at);
    apply_node_doc();
}

namespace {

// `base`, or base_2, base_3 ... -- whichever `object` lacks; never a key a
// group node keeps for itself.
std::string unique_key(const Value &object, const std::string &base) {
    std::string name = base.empty() ? std::string("value") : base;
    for (int i = 2;
         object.get(name) != nullptr || name == "type" || name == "group"; ++i)
        name = base + "_" + std::to_string(i);
    return name;
}

const char *socket_word(Socket socket) {
    switch (socket) {
    case Socket::value:
        return "value";
    case Socket::vector:
        return "vector";
    case Socket::shader:
        return "shader";
    case Socket::color:
        break;
    }
    return "color";
}

Value place_value(std::array<float, 2> at) {
    auto a = Value::array();
    a.items.push_back(Value::of(static_cast<double>(std::round(at[0]))));
    a.items.push_back(Value::of(static_cast<double>(std::round(at[1]))));
    return a;
}

// Whether a parameter can hold a constant itself rather than a link.
bool holds(ParamKind kind, const Value &v) {
    const bool number = v.kind == Kind::number;
    if (kind == ParamKind::number)
        return number;
    return (kind == ParamKind::color || kind == ParamKind::field_or_value) &&
           (number || v.kind == Kind::array);
}

// A new input or output on `group`, named after `base` and made unique.
std::string add_group_socket(Value &group, const char *which,
                             const std::string &base, Socket socket,
                             const Value &fallback) {
    Value *list = member(group, which);
    if (list == nullptr || list->kind != Kind::array) {
        put(group, which, Value::array());
        list = member(group, which);
    }
    auto taken = Value::object();
    for (const auto &item : list->items)
        if (const Value *name = item.get("name"))
            taken.set(name->text, Value());
    const std::string name = unique_key(taken, base);
    auto entry = Value::object();
    entry.set("name", Value::of(name));
    entry.set("socket", Value::of(std::string(socket_word(socket))));
    if (fallback.kind != Kind::null)
        entry.set("default", fallback);
    list->items.push_back(entry);
    return name;
}

} // namespace

// Tab: into the selected group node's group, or, with none selected, back
// out of the one being edited; Ctrl+Tab always out, as in Blender.
void Viewport::enter_node_group(bool in) {
    if (node_editor.kind == NodeEditorKind::surface) {
        say("Groups are the World graph's; this editor has none yet");
        return;
    }
    auto &ed = node_editor;
    const Value *node =
        ed.selected >= 0 ? node_at(ed, static_cast<std::size_t>(ed.selected))
                         : nullptr;
    if (in && node != nullptr && type_of(*node) == "group") {
        const Value *group = node->get("group");
        if (group == nullptr || group_def(group->text) == nullptr) {
            say("Its group is missing");
            return;
        }
        ed.path.push_back(group->text);
        place_missing(*ed.scope());
    } else if (!ed.path.empty()) {
        ed.path.pop_back();
    } else {
        say("Select a group node, then Tab enters it");
        return;
    }
    ed.selected = -1;
    ed.picked.clear();
    ed.frame = true;
    say(ed.path.empty() ? std::string("World")
                        : "Group " + ed.path.back() + " -- Tab leaves");
}

// Ctrl+G: the selected nodes become a group, as Blender makes one -- links
// coming in become its inputs, links going out its outputs -- and a group
// node takes their place.
void Viewport::make_node_group() {
    if (node_editor.kind == NodeEditorKind::surface) {
        say("Groups are the World graph's; this editor has none yet");
        return;
    }
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    const auto chosen = chosen_nodes(ed);
    if (nodes == nullptr || chosen.empty()) {
        say("Select the nodes to group: click one, Shift+click more");
        return;
    }
    std::vector<std::string> names;
    for (const auto n : chosen) {
        const auto type = type_of(nodes->members[n].second);
        if (is_graph_output(type) || type == "group_input" ||
            type == "group_output") {
            say(std::string("The ") + look_of(type).title +
                " can't go in a group");
            return;
        }
        names.push_back(nodes->members[n].first);
    }
    const auto inside = [&](const std::string &name) {
        return std::ranges::find(names, name) != names.end();
    };
    const Value *existing = ed.doc.get("groups");
    std::string group_name = "Group";
    for (int i = 2;
         existing != nullptr && existing->get(group_name) != nullptr; ++i)
        group_name = "Group_" + std::to_string(i);
    std::string instance = "group";
    for (int i = 2; nodes->get(instance) != nullptr; ++i)
        instance = "group_" + std::to_string(i);
    remember_node_doc();
    auto bind = Value::object();
    bind.set("type", Value::of(std::string("group")));
    bind.set("group", Value::of(group_name));
    auto inputs = Value::array();
    auto outputs = Value::array();
    auto out_node = Value::object();
    out_node.set("type", Value::of(std::string("group_output")));
    auto inner = Value::object();
    auto in_node = Value::object();
    in_node.set("type", Value::of(std::string("group_input")));
    inner.set("group_input", in_node);
    // The chosen nodes, what they read from outside read through inputs.
    std::map<std::string, std::string> input_for;
    for (const auto &name : names) {
        Value body = *nodes->get(name);
        for (const auto &p : params_of(body)) {
            Value *v = member(body, p.name);
            if (v == nullptr || v->kind != Kind::string || !linkable(p.kind) ||
                inside(link_of(v->text).node))
                continue;
            auto &in = input_for[v->text];
            if (in.empty()) {
                in = unique_key(bind, p.name);
                auto socket = Value::object();
                socket.set("name", Value::of(in));
                socket.set("socket",
                           Value::of(std::string(socket_word(p.socket))));
                socket.set("default", p.socket == Socket::value
                                          ? Value::of(0.0)
                                          : color_value({0.F, 0.F, 0.F}));
                inputs.items.push_back(socket);
                bind.set(in, Value::of(v->text));
            }
            *v = Value::of("group_input:" + in);
        }
        inner.set(name, body);
    }
    // What reads them from outside reads the group node's outputs.
    std::map<std::string, std::string> output_for;
    for (auto &[name, body] : nodes->members) {
        if (inside(name))
            continue;
        for (const auto &p : params_of(body)) {
            Value *v = member(body, p.name);
            if (v == nullptr || v->kind != Kind::string || !linkable(p.kind))
                continue;
            const auto link = link_of(v->text);
            if (!inside(link.node))
                continue;
            auto &out = output_for[v->text];
            if (out.empty()) {
                const Value &from = *nodes->get(link.node);
                const auto outs = outputs_of(from);
                const auto o = output_index(from, link.output);
                const auto socket =
                    o < outs.size() ? outs[o].socket : Socket::color;
                out = unique_key(out_node,
                                 o < outs.size() ? outs[o].name : "result");
                auto entry = Value::object();
                entry.set("name", Value::of(out));
                entry.set("socket",
                          Value::of(std::string(socket_word(socket))));
                outputs.items.push_back(entry);
                out_node.set(out, Value::of(v->text));
            }
            *v = Value::of(instance + ":" + out);
        }
    }
    inner.set("group_output", out_node);
    // They keep their places inside; the group node sits where they were.
    float x0 = 1e9F, y0 = 1e9F, x1 = -1e9F, y1 = -1e9F;
    auto layout = Value::object();
    for (const auto &name : names) {
        const auto at =
            place_of(*ed.scope(), name).value_or(std::array<float, 2>{});
        const auto shape = shape_of(*nodes->get(name), 0, {});
        x0 = std::min(x0, at[0]);
        y0 = std::min(y0, at[1]);
        x1 = std::max(x1, at[0] + shape.w);
        y1 = std::max(y1, at[1] + shape.h);
        layout.set(name, place_value(at));
    }
    const float mid = (y0 + y1) * 0.5F;
    layout.set("group_input", place_value({x0 - 220.F, mid}));
    layout.set("group_output", place_value({x1 + 60.F, mid}));
    auto group = Value::object();
    group.set("inputs", inputs);
    group.set("outputs", outputs);
    group.set("nodes", inner);
    group.set("layout", layout);
    std::erase_if(nodes->members,
                  [&](const auto &m) { return inside(m.first); });
    if (Value *places = member(*ed.scope(), "layout"))
        std::erase_if(places->members,
                      [&](const auto &m) { return inside(m.first); });
    ed.nodes()->members.emplace_back(instance, bind);
    set_place(*ed.scope(), instance, {(x0 + x1) * 0.5F - 80.F, mid - 30.F});
    const auto at = index_of(*ed.nodes(), instance);
    // Last: adding the group moves what the document holds.
    Value *groups = member(ed.doc, "groups");
    if (groups == nullptr || groups->kind != Kind::object) {
        put(ed.doc, "groups", Value::object());
        groups = member(ed.doc, "groups");
    }
    groups->set(group_name, group);
    ed.selected = at ? static_cast<int>(*at) : -1;
    ed.picked.clear();
    if (at)
        ed.picked.push_back(*at);
    if (apply_node_doc())
        say("Grouped as " + group_name +
            " -- Tab enters it, Ctrl+Alt+G "
            "ungroups");
}

// Ctrl+Alt+G: the selected group node gives way to its group's nodes, as
// Blender ungroups; the group stays in the file for any other use of it.
void Viewport::ungroup_node() {
    if (node_editor.kind == NodeEditorKind::surface) {
        say("Groups are the World graph's; this editor has none yet");
        return;
    }
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    const Value *selected =
        ed.selected >= 0 ? node_at(ed, static_cast<std::size_t>(ed.selected))
                         : nullptr;
    if (nodes == nullptr || selected == nullptr ||
        type_of(*selected) != "group") {
        say("Select a group node to ungroup it");
        return;
    }
    const std::string instance =
        nodes->members[static_cast<std::size_t>(ed.selected)].first;
    const Value bind = *selected;
    const Value *def = group_of(bind);
    if (def == nullptr) {
        say("Its group is missing");
        return;
    }
    const Value group = *def; // a copy: the document changes under it
    const Value *inner = group.get("nodes");
    if (inner == nullptr)
        return;
    const auto ins = group_sockets(&group, "inputs");
    const auto outs = group_sockets(&group, "outputs");
    std::vector<std::string> used;
    for (const auto &[name, body] : nodes->members)
        if (name != instance)
            used.push_back(name);
    const auto fresh = [&](const std::string &base) {
        std::string name = base;
        for (int i = 2; std::ranges::find(used, name) != used.end(); ++i)
            name = base + "_" + std::to_string(i);
        used.push_back(name);
        return name;
    };
    std::map<std::string, std::string> renamed;
    const Value *output = nullptr;
    for (const auto &[name, body] : inner->members) {
        const auto type = type_of(body);
        if (type == "group_output")
            output = &body;
        else if (type != "group_input")
            renamed[name] = fresh(name);
    }
    // A link inside, once outside: a renamed node, or what the group node
    // gave the input it reads.
    const auto outside = [&](const std::string &text) -> Value {
        const auto link = link_of(text);
        const Value *from = inner->get(link.node);
        if (from == nullptr)
            from = inner->get(text);
        if (from != nullptr && type_of(*from) == "group_input") {
            const std::string key = link.output.empty() && !ins.empty()
                                        ? ins.front().name
                                        : link.output;
            if (const Value *given = bind.get(key))
                return *given;
            for (const auto &s : ins)
                if (s.name == key)
                    return s.fallback;
            return Value::of(0.0);
        }
        const auto to = renamed.find(link.node);
        if (to == renamed.end())
            return Value::of(text);
        return Value::of(link.output.empty() ? to->second
                                             : to->second + ":" + link.output);
    };
    // A constant where a link was: in the parameter if it holds one, else
    // in a node of its own.
    std::vector<std::pair<std::string, Value>> added;
    const auto set_from = [&](Value &body, const dcc::world::ParamInfo &p,
                              Value v) {
        if (v.kind == Kind::string || holds(p.kind, v)) {
            put(body, p.name, std::move(v));
            return;
        }
        const bool number = v.kind == Kind::number;
        auto constant = Value::object();
        constant.set("type", Value::of(std::string(number ? "value" : "rgb")));
        constant.set(number ? "value" : "color", std::move(v));
        const std::string name = fresh(p.name);
        added.emplace_back(name, std::move(constant));
        put(body, p.name, Value::of(name));
    };
    for (const auto &[name, body] : inner->members) {
        const auto to = renamed.find(name);
        if (to == renamed.end())
            continue;
        Value copy = body;
        for (const auto &p : params_of(copy)) {
            const Value *v = copy.get(p.name);
            if (v != nullptr && v->kind == Kind::string && linkable(p.kind))
                set_from(copy, p, outside(v->text));
        }
        added.emplace_back(to->second, std::move(copy));
    }
    // What read the group node reads what its group gave that output.
    const auto gave = [&](std::string key) -> Value {
        if (key.empty() && !outs.empty())
            key = outs.front().name;
        const Value *v = output != nullptr ? output->get(key) : nullptr;
        if (v == nullptr) {
            for (const auto &s : outs)
                if (s.name == key)
                    return s.fallback;
            return Value::of(0.0);
        }
        return v->kind == Kind::string ? outside(v->text) : *v;
    };
    remember_node_doc();
    for (auto &[name, body] : nodes->members) {
        if (name == instance)
            continue;
        for (const auto &p : params_of(body)) {
            const Value *v = body.get(p.name);
            if (v == nullptr || v->kind != Kind::string || !linkable(p.kind))
                continue;
            const auto link = link_of(v->text);
            if (link.node == instance)
                set_from(body, p, gave(link.output));
        }
    }
    // Their places inside, centred where the group node was.
    const auto at =
        place_of(*ed.scope(), instance).value_or(std::array<float, 2>{});
    float cx = 0.F, cy = 0.F, count = 0.F;
    for (const auto &[name, fresh_name] : renamed)
        if (const auto p = place_of(group, name)) {
            cx += (*p)[0];
            cy += (*p)[1];
            count += 1.F;
        }
    if (count > 0.F) {
        cx /= count;
        cy /= count;
    }
    std::erase_if(nodes->members,
                  [&](const auto &m) { return m.first == instance; });
    if (Value *places = member(*ed.scope(), "layout"))
        erase(*places, instance);
    std::vector<std::pair<std::string, std::array<float, 2>>> places;
    for (const auto &[name, body] : added) {
        std::array<float, 2> p = at;
        for (const auto &[old, now] : renamed)
            if (now == name)
                if (const auto was = place_of(group, old))
                    p = {(*was)[0] - cx + at[0], (*was)[1] - cy + at[1]};
        places.emplace_back(name, p);
    }
    for (auto &node : added)
        nodes->members.push_back(std::move(node));
    for (const auto &[name, p] : places)
        set_place(*ed.scope(), name, p);
    ed.selected = -1;
    ed.picked.clear();
    place_missing(*ed.scope());
    apply_node_doc();
}

// G: the selected nodes -- or the frame picked, with its nodes -- follow
// the mouse until a click.
void Viewport::grab_node() {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return;
    auto chosen = chosen_nodes(ed);
    if (chosen.empty() && !ed.frame_pick.empty())
        if (const Value *frames = ed.scope()->get("frames"))
            if (const Value *frame = frames->get(ed.frame_pick))
                for (const auto &name : frame_nodes(*frame))
                    if (const auto n = index_of(*nodes, name))
                        chosen.push_back(*n);
    if (chosen.empty())
        return;
    remember_node_doc();
    ed.grab = grab_of(ed, chosen);
    ed.grabbing = true;
    ed.press_x = ed.mouse_x;
    ed.press_y = ed.mouse_y;
}

// A grab given up: the nodes back where they were.
void Viewport::restore_node_grab() {
    auto &ed = node_editor;
    for (const auto &[name, at] : ed.grab)
        set_place(*ed.scope(), name, at);
    store_node_layout();
}

void Viewport::load_node_preset(int index) {
    auto &ed = node_editor;
    if (ed.presets.empty()) {
        say("No preset worlds found");
        return;
    }
    const auto n = static_cast<int>(ed.presets.size());
    ed.preset = (index % n + n) % n;
    const auto &path = ed.presets[static_cast<std::size_t>(ed.preset)];
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    try {
        auto doc = dcc::json::parse(text.str(), "world graph");
        place_missing(doc);
        remember_node_doc();
        ed.doc = std::move(doc);
        ed.selected = -1;
        ed.picked.clear();
        ed.path.clear();
        ed.frame = true;
        if (apply_node_doc())
            say("World preset: " + preset_name(path));
    } catch (const std::exception &e) {
        say_error(path.filename().string() + ": " + e.what());
    }
}

// Backspace over a field: back to what the renderer assumes, as Blender's
// Backspace resets a field to its default.
void Viewport::reset_node_field() {
    auto &ed = node_editor;
    const auto view = view_of(ed);
    const auto items = canvas_of(ed, view);
    const Item *item = hit(items, ed.mouse_x, ed.mouse_y, view.zoom);
    if (item != nullptr && item->is == Is::curve) {
        // Blender's Reset Curve: the straight line again.
        if (Value *node = node_at(ed, item->node)) {
            remember_node_doc();
            set_curve_points(*node, item->key, item->channel,
                             {{0.F, 0.F}, {1.F, 1.F}});
            ed.curve_point = 0;
            apply_node_doc();
        }
        return;
    }
    const bool field = item != nullptr && item->stop < 0 &&
                       (item->is == Is::number || item->is == Is::swatch ||
                        item->is == Is::choice);
    Value *node = field ? node_at(ed, item->node) : nullptr;
    if (node == nullptr || node->get(item->key) == nullptr)
        return;
    remember_node_doc();
    erase(*node, item->key);
    apply_node_doc();
}

void Viewport::commit_node_entry() {
    auto &ed = node_editor;
    ed.typing = false;
    if (ed.typing_text) {
        ed.typing_text = false;
        if (Value *node = node_at(ed, ed.node)) {
            remember_node_doc();
            put(*node, ed.key, Value::of(ed.entry));
            apply_node_doc();
        }
        return;
    }
    char *end = nullptr;
    const float v = std::strtof(ed.entry.c_str(), &end);
    Value *node = node_at(ed, ed.node);
    if (node == nullptr || end == ed.entry.c_str() || !std::isfinite(v))
        return;
    remember_node_doc();
    if (ed.picking && ed.axis >= 0 && ed.axis < 3) {
        (void)picker_hsv(ed, param_color(*node, ed.key, ed.stop));
        auto hsv = ed.picker_color.hsv();
        if (ed.axis == 0)
            hsv.h = v;
        else if (ed.axis == 1)
            hsv.s = v;
        else
            hsv.v = v;
        const auto rgb = ed.picker_color.set(hsv);
        set_param_color(*node, ed.key, ed.stop, {rgb.r, rgb.g, rgb.b});
    } else {
        ed.stop = set_field_value(*node, ed.key, ed.stop, ed.axis, v,
                                  ed.curve_channel);
    }
    if (is_curve(ed.key))
        ed.curve_point = ed.stop;
    apply_node_doc();
}

// --- keys -------------------------------------------------------------------

bool Viewport::node_editor_key(int key, bool shift, bool ctrl) {
    auto &ed = node_editor;
    if (ed.typing) {
        node_typing_key(key);
        return true;
    }
    if (ed.menu == Menu::add) {
        node_search_key(key);
        return true;
    }
    if (key == SDLK_ESCAPE &&
        (ed.menu != Menu::none || ed.picking || ed.grabbing || ed.box_armed)) {
        if (ed.grabbing)
            restore_node_grab();
        ed.menu = Menu::none;
        ed.picking = ed.grabbing = ed.box_armed = false;
    } else if (key == SDLK_ESCAPE || key == SDLK_F4) {
        toggle_node_editor();
    } else if (ctrl && key == SDLK_z) {
        step_node_history(!shift);
    } else if (ctrl && key == SDLK_y) {
        step_node_history(false);
    } else if (ctrl && key == SDLK_g) {
        if ((SDL_GetModState() & KMOD_ALT) != 0)
            ungroup_node();
        else
            make_node_group();
    } else if (ctrl && key == SDLK_x) {
        delete_node(true);
    } else if (ctrl && key == SDLK_j) {
        frame_node_selection();
    } else if (shift && !ctrl && key == SDLK_d) {
        duplicate_nodes();
    } else if (ctrl && key == SDLK_TAB) {
        enter_node_group(false);
    } else if (ctrl && key == SDLK_SPACE) {
        ed.maximized = !ed.maximized;
    } else if (shift && key == SDLK_a) {
        open_node_add_menu(ed.mouse_x, ed.mouse_y, true);
    } else if (!ctrl && !shift) {
        node_key(key);
    }
    return true; // the editor owns the keyboard while it is open
}

void Viewport::node_key(int key) {
    switch (key) {
    case SDLK_x:
    case SDLK_DELETE:
        delete_node();
        return;
    case SDLK_g:
        grab_node();
        return;
    case SDLK_b:
        node_editor.box_armed = true;
        say("Box select: drag round the nodes");
        return;
    case SDLK_m:
        flag_nodes("mute");
        return;
    case SDLK_h:
        flag_nodes("hide");
        return;
    case SDLK_TAB:
        enter_node_group(true);
        return;
    case SDLK_HOME:
        frame_all(node_editor);
        return;
    case SDLK_BACKSPACE:
        reset_node_field();
        return;
    case SDLK_LEFTBRACKET:
    case SDLK_RIGHTBRACKET:
        load_node_preset(node_editor.preset +
                         (key == SDLK_LEFTBRACKET ? -1 : 1));
        return;
    default:
        return;
    }
}

// The Add menu, at a point: typing searches it (handle_events adds the
// text), unless it is the A of the Shift+A that opened it.
void Viewport::open_node_add_menu(float x, float y, bool from_key) {
    auto &ed = node_editor;
    ed.menu = Menu::add;
    ed.category = -1;
    ed.menu_x = x;
    ed.menu_y = y;
    ed.search.clear();
    ed.search_pick = 0;
    ed.search_swallow = from_key;
    formwright_sdl::start_text_input();
}

// Keys while the Add menu is open: Esc closes it; while searching,
// Backspace edits the search, Up and Down pick a result, Enter adds it.
void Viewport::node_search_key(int key) {
    auto &ed = node_editor;
    const auto found = search_results(ed.search);
    const int count = ed.search.empty() ? 0 : static_cast<int>(found.size());
    if (key == SDLK_ESCAPE) {
        ed.menu = Menu::none;
        ed.search.clear();
    } else if (key == SDLK_BACKSPACE) {
        if (!ed.search.empty())
            ed.search.pop_back();
        ed.search_pick = 0;
    } else if (key == SDLK_UP && count > 0) {
        ed.search_pick = (ed.search_pick + count - 1) % count;
    } else if (key == SDLK_DOWN && count > 0) {
        ed.search_pick = (ed.search_pick + 1) % count;
    } else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && count > 0) {
        const auto type = found[static_cast<std::size_t>(
            std::clamp(ed.search_pick, 0, count - 1))];
        ed.menu = Menu::none;
        ed.search.clear();
        add_node(type);
    }
}

// A number being typed into a field: digits, a point and a sign; Enter
// sets it, Esc leaves the field as it was.
void Viewport::node_typing_key(int key) {
    auto &ed = node_editor;
    if (ed.typing_text) {
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_TAB)
            commit_node_entry();
        else if (key == SDLK_ESCAPE)
            ed.typing = ed.typing_text = false;
        else if (key == SDLK_BACKSPACE) {
            if (ed.fresh)
                ed.entry.clear();
            ed.fresh = false;
            if (!ed.entry.empty()) {
                auto at = ed.entry.size() - 1;
                while (at > 0 && (static_cast<unsigned char>(ed.entry[at]) &
                                  0xc0) == 0x80)
                    --at;
                ed.entry.resize(at);
            }
        }
        return;
    }
    char typed = 0;
    if (key >= static_cast<int>(SDLK_0) && key <= static_cast<int>(SDLK_9))
        typed = static_cast<char>(key);
    else if (key >= static_cast<int>(SDLK_KP_1) &&
             key <= static_cast<int>(SDLK_KP_9))
        typed = static_cast<char>('1' + (key - static_cast<int>(SDLK_KP_1)));
    else if (key == SDLK_KP_0)
        typed = '0';
    else if (key == SDLK_PERIOD || key == SDLK_KP_PERIOD)
        typed = '.';
    else if (key == SDLK_MINUS || key == SDLK_KP_MINUS)
        typed = '-';
    if (typed != 0 || key == SDLK_BACKSPACE) {
        if (ed.fresh)
            ed.entry.clear();
        ed.fresh = false;
        if (typed != 0 && ed.entry.size() < 16)
            ed.entry.push_back(typed);
        else if (typed == 0 && !ed.entry.empty())
            ed.entry.pop_back();
    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_TAB) {
        commit_node_entry();
    } else if (key == SDLK_ESCAPE) {
        ed.typing = false;
    }
}

// --- the mouse
// ----------------------------------------------------------------

bool Viewport::node_editor_mouse(const SDL_Event &event, int width,
                                 int height) {
    auto &ed = node_editor;
    ed.width = width;
    ed.height = height;
    const auto point = [&](int x, int y) {
        int mx{}, my{};
        scale_mouse(x, y, mx, my);
        return std::array<float, 2>{static_cast<float>(mx),
                                    static_cast<float>(my)};
    };
    const float top = view_of(ed).y0 - kBar;
    const bool busy = ed.drag != EdDrag::none || ed.grabbing;
    if (event.type == SDL_MOUSEMOTION) {
        const auto p = point(formwright_sdl::motion_x(event),
                             formwright_sdl::motion_y(event));
        ed.mouse_x = p[0];
        ed.mouse_y = p[1];
        if (busy)
            node_motion(p[0], p[1]);
        return busy || p[1] >= top || ed.menu != Menu::none || ed.picking;
    }
    if (event.type == SDL_MOUSEBUTTONUP) {
        if (ed.drag == EdDrag::none)
            return false;
        const auto p = point(formwright_sdl::button_x(event),
                             formwright_sdl::button_y(event));
        node_release(p[0], p[1]);
        return true;
    }
    if (event.type == SDL_MOUSEWHEEL) {
        if (ed.mouse_y < top)
            return false;
        const float dy = formwright_sdl::wheel_y(event);
        const auto mods = SDL_GetModState();
        const auto view = view_of(ed);
        if ((mods & KMOD_CTRL) != 0) {
            ed.pan_x += dy * 40.F / ed.zoom;
        } else if ((mods & KMOD_SHIFT) != 0) {
            ed.pan_y += dy * 40.F / ed.zoom;
        } else {
            // Zoom about the point under the mouse.
            const float cx = view.at_x(ed.mouse_x);
            const float cy = view.at_y(ed.mouse_y);
            ed.zoom = std::clamp(ed.zoom * std::pow(1.15F, dy), 0.2F, 3.F);
            ed.pan_x = (ed.mouse_x - view.cx) / ed.zoom - cx;
            ed.pan_y = (ed.mouse_y - view.cy) / ed.zoom - cy;
        }
        return true;
    }
    if (event.type != SDL_MOUSEBUTTONDOWN)
        return false;
    const auto p =
        point(formwright_sdl::button_x(event), formwright_sdl::button_y(event));
    ed.mouse_x = p[0];
    ed.mouse_y = p[1];
    ed.tip_hidden = true; // until the mouse rests on something else
    if (node_popup_press(p[0], p[1]))
        return true;
    if (p[1] < top - kBarGrip && !ed.grabbing)
        return false;
    node_press(p[0], p[1], event.button.button);
    return true;
}

void Viewport::node_press(float x, float y, int button) {
    auto &ed = node_editor;
    if (ed.typing)
        commit_node_entry();
    if (ed.grabbing) {
        ed.grabbing = false;
        if (button != SDL_BUTTON_LEFT)
            restore_node_grab();
        else
            store_node_layout();
        return;
    }
    const auto view = view_of(ed);
    const float top = view.y0 - kBar;
    ed.press_x = x;
    ed.press_y = y;
    ed.moved = ed.detached = false;
    if (!ed.maximized && std::abs(y - top) <= kBarGrip) {
        ed.drag = EdDrag::resize;
        ed.start = {0.F, top - y};
        return;
    }
    if (y < view.y0) {
        node_bar_press(x, top);
        return;
    }
    const auto mods = SDL_GetModState();
    const bool extend = (mods & KMOD_SHIFT) != 0;
    const bool ctrl = (mods & KMOD_CTRL) != 0;
    // Blender's right-drag gestures: Ctrl cuts links, Shift reroutes them.
    if (button == SDL_BUTTON_RIGHT && (ctrl || extend)) {
        ed.drag = ctrl ? EdDrag::cut : EdDrag::reroute;
        ed.trail = {{x, y}};
        return;
    }
    if (button == SDL_BUTTON_LEFT && ed.box_armed) {
        ed.box_armed = false;
        ed.drag = EdDrag::box;
        return;
    }
    const auto items = canvas_of(ed, view);
    const Item *item =
        button == SDL_BUTTON_LEFT ? hit(items, x, y, view.zoom) : nullptr;
    ed.narrow = false;
    // Blender's Ctrl+Shift+click: what this node makes, in the render view.
    if (button == SDL_BUTTON_LEFT && item != nullptr && ctrl && extend &&
        ed.kind == NodeEditorKind::compositor) {
        view_compositor_node(item->node);
        return;
    }
    if (button == SDL_BUTTON_LEFT && item != nullptr) {
        ed.frame_pick.clear();
        const bool already =
            std::ranges::find(ed.picked, item->node) != ed.picked.end();
        if (already && !extend) {
            ed.selected = static_cast<int>(item->node);
            ed.narrow = true;
        } else {
            pick(ed, item->node, extend);
        }
        // Under a render, a compositor node's output row shows that output.
        if (ed.kind == NodeEditorKind::compositor && render_view_open &&
            ed.path.empty() && item->is == Is::body)
            for (const auto &row : items)
                if (row.is == Is::output && row.node == item->node &&
                    row.has(x, y)) {
                    const auto &[name, node] = ed.nodes()->members[item->node];
                    const auto o = output_index(node, row.out);
                    render_preview_seen = name;
                    preview_compositor_node(
                        name, o < outputs_of(node).size() ? o : 0);
                    break;
                }
    } else if (button == SDL_BUTTON_LEFT) {
        // A frame's empty part picks it and drags it, its nodes with it;
        // the canvas itself starts a box select.
        const float cx = view.at_x(x), cy = view.at_y(y);
        const auto frames = frames_of(ed);
        for (auto f = frames.rbegin(); f != frames.rend(); ++f) {
            if (!f->has(cx, cy))
                continue;
            ed.selected = -1;
            ed.picked.clear();
            ed.frame_pick = f->name;
            std::vector<std::size_t> inside;
            if (const Value *frame = ed.scope()->get("frames")->get(f->name))
                for (const auto &name : frame_nodes(*frame))
                    if (const auto n = index_of(*ed.nodes(), name))
                        inside.push_back(*n);
            ed.grab = grab_of(ed, inside);
            ed.drag = EdDrag::frame;
            return;
        }
        if (!extend && !ctrl) {
            ed.selected = -1;
            ed.picked.clear();
            ed.frame_pick.clear();
        }
        ed.drag = EdDrag::box;
        return;
    }
    if (item == nullptr) {
        // Middle drag, or a left drag on empty canvas, pans.
        ed.drag = button == SDL_BUTTON_RIGHT ? EdDrag::none : EdDrag::pan;
        ed.start = {ed.pan_x, ed.pan_y};
        return;
    }
    press_node_item(*item);
}

float Viewport::render_view_bottom(float height) const {
    const auto &ed = node_editor;
    if (!ed.open || ed.maximized)
        return height;
    // As view_of places the editor's header.
    return std::round(height * (1.F - ed.share));
}

void Viewport::view_compositor_node(std::size_t index) {
    auto &ed = node_editor;
    if (!ed.path.empty()) {
        say("Ctrl+Shift+click views nodes at the top level -- Tab leaves the "
            "group");
        return;
    }
    Value *nodes = ed.nodes();
    if (nodes == nullptr || index >= nodes->members.size())
        return;
    const std::string name = nodes->members[index].first;
    const Value &node = nodes->members[index].second;
    const auto type = type_of(node);
    const auto show = [&](const std::string &viewer) {
        render_aov = -1;
        render_viewer = !viewer.empty();
        render_viewer_node = viewer;
        render_composite = viewer.empty();
        sync_render_output();
    };
    if (type == "composite") {
        show({});
        say("Showing Composite");
        return;
    }
    if (type == "viewer") {
        show(name);
        say("Showing " + name);
        return;
    }
    const auto outs = outputs_of(node);
    if (outs.empty() || is_graph_output(type)) {
        say(name + " has no output to view");
        return;
    }
    // One Viewer is moved from node to node, as Blender moves its own.
    std::string viewer;
    for (const auto &[n, v] : nodes->members)
        if (type_of(v) == "viewer") {
            viewer = n;
            break;
        }
    // Clicking the node it already shows steps to its next output.
    std::size_t pick = 0;
    if (const Value *v = viewer.empty() ? nullptr : nodes->get(viewer))
        if (const Value *in = v->get("input");
            in != nullptr && in->kind == Kind::string)
            for (std::size_t o = 0; o < outs.size(); ++o)
                if (in->text == link_text(*nodes, name, outs[o].name))
                    pick = (o + 1) % outs.size();
    const std::string link = link_text(*nodes, name, outs[pick].name);
    remember_node_doc();
    if (viewer.empty()) {
        viewer = "viewer";
        for (int i = 2; nodes->get(viewer) != nullptr; ++i)
            viewer = "viewer_" + std::to_string(i);
        auto made = Value::object();
        made.set("type", Value::of(std::string("viewer")));
        nodes->members.emplace_back(viewer, std::move(made));
        // Beside the node it shows; set_place can move the nodes.
        const auto at = place_of(*ed.scope(), name);
        set_place(*ed.scope(), viewer,
                  at ? std::array<float, 2>{(*at)[0] + node_width(type) + 40.F,
                                            (*at)[1] + 40.F}
                     : std::array<float, 2>{0.F, 0.F});
        nodes = ed.nodes();
    }
    if (Value *v = member(*nodes, viewer))
        put(*v, "input", Value::of(link));
    if (!apply_node_doc())
        return;
    show(viewer);
    say("Viewer: " + name +
        (outs.size() > 1 ? " -- " + outs[pick].label : std::string()));
}

std::vector<std::string>
Viewport::compositor_output_labels(const std::string &node) {
    auto &ed = node_editor;
    if (!ed.open || ed.kind != NodeEditorKind::compositor || !ed.path.empty())
        return {};
    const Value *nodes = ed.nodes();
    const Value *v = nodes == nullptr ? nullptr : nodes->get(node);
    if (v == nullptr)
        return {};
    std::vector<std::string> labels;
    for (const auto &o : outputs_of(*v))
        labels.push_back(o.label);
    return labels;
}

// Under the render, the compositor's selected node is what the render
// shows: Composite or nothing selected, the result; a Viewer, itself.
void Viewport::follow_compositor_selection() {
    auto &ed = node_editor;
    const bool editing = ed.open && ed.kind == NodeEditorKind::compositor;
    std::string want;
    std::string type;
    if (editing && ed.path.empty() && ed.selected >= 0)
        if (const Value *nodes = ed.nodes();
            nodes != nullptr &&
            static_cast<std::size_t>(ed.selected) < nodes->members.size()) {
            const auto &[name, node] =
                nodes->members[static_cast<std::size_t>(ed.selected)];
            want = name;
            type = type_of(node);
        }
    if (!editing && render_preview_node.empty()) {
        render_preview_seen.clear();
        return;
    }
    if (want == render_preview_seen)
        return;
    render_preview_seen = want;
    if (type == "viewer") {
        render_preview_node.clear();
        render_aov = -1;
        render_viewer = true;
        render_viewer_node = want;
        sync_render_output();
        return;
    }
    if (want.empty() || type == "composite" || is_graph_output(type) ||
        outputs_of(*ed.nodes()->get(want)).empty()) {
        render_viewer = false;
        preview_compositor_node({}, 0);
        return;
    }
    // The output last picked for it, which its preview shows.
    const auto kept = compositor_thumb_outputs.find(want);
    preview_compositor_node(
        want, kept != compositor_thumb_outputs.end() ? kept->second : 0);
}

void Viewport::press_node_item(const NodeItem &item) {
    auto &ed = node_editor;
    ed.node = item.node;
    ed.key = item.key;
    ed.stop = item.stop;
    ed.axis = item.axis;
    switch (item.is) {
    case Is::output:
        ed.drag = EdDrag::link;
        ed.reverse = false;
        ed.link_from = item.node;
        ed.link_output = item.out;
        ed.start = {socket_x(item), item.cy()};
        return;
    case Is::input:
        if (!item.from.empty()) {
            detach_node_link(item);
            return;
        }
        ed.drag = EdDrag::link;
        ed.reverse = true;
        ed.start = {item.x, item.cy()};
        return;
    case Is::number: {
        std::string shown;
        ed.drag = EdDrag::field;
        if (item.channel >= 0)
            ed.curve_channel = item.channel;
        ed.start = {field_t(*node_at(ed, item.node), item.key, item.stop,
                            item.axis, shown, item.channel),
                    item.w};
        ed.entry = shown;
        return;
    }
    case Is::swatch:
        ed.picker_color = {};
        ed.picking = true;
        ed.picker_x = item.x;
        ed.picker_y = item.y + item.h + 4.F;
        return;
    case Is::choice:
        if (const auto *node = node_at(ed, item.node);
            node && type_words(type_of(*node), item.key).empty()) {
            ed.entry = word_of(*node, item.key);
            ed.typing = ed.typing_text = ed.fresh = true;
            formwright_sdl::start_text_input();
            return;
        }
        ed.menu = Menu::choice;
        ed.menu_x = item.x;
        ed.menu_y = item.y + item.h;
        return;
    case Is::ramp:
        press_node_ramp(item);
        return;
    case Is::ramp_add:
    case Is::ramp_remove:
        edit_node_ramp(item.node, item.is == Is::ramp_add);
        return;
    case Is::curve:
        press_node_curve(item);
        return;
    case Is::curve_tab:
        ed.curve_channel = item.channel;
        ed.curve_point = 0;
        return;
    case Is::curve_delete:
        delete_node_curve_point(item);
        return;
    case Is::text:
        // Blender's Open on an Image Texture.
        if ((ed.kind == NodeEditorKind::surface) && item.key == "image") {
            const auto chosen = ask_for_image_file();
            if (Value *node = node_at(ed, item.node);
                node != nullptr && !chosen.empty()) {
                remember_node_doc();
                put(*node, item.key, Value::of(chosen.string()));
                apply_node_doc();
            }
        } else if (Value *node = node_at(ed, item.node)) {
            if (ed.kind == NodeEditorKind::compositor &&
                (type_of(*node) == "image" ||
                 type_of(*node) == "cryptomatte") &&
                (item.key == "path" || item.key == "ocio_config")) {
                const auto chosen = item.key == "path"
                                        ? ask_for_image_file()
                                        : ask_for_color_config_file();
                if (!chosen.empty()) {
                    remember_node_doc();
                    put(*node, item.key, Value::of(chosen.string()));
                    apply_node_doc();
                }
            } else {
                ed.entry = text_of(*node, item.key);
                ed.typing = ed.typing_text = ed.fresh = true;
                formwright_sdl::start_text_input();
            }
        }
        return;
    default:
        // Every selected node moves with the one dragged.
        ed.drag = EdDrag::node;
        ed.grab = grab_of(ed, chosen_nodes(ed));
        return;
    }
}

// Taking a linked input's link off, as Blender does: it now hangs from the
// node it came from, and goes wherever it is dropped.
void Viewport::detach_node_link(const NodeItem &item) {
    auto &ed = node_editor;
    Value *node = node_at(ed, item.node);
    const auto from = index_of(*ed.nodes(), item.from);
    if (node == nullptr || !from)
        return;
    erase(*node, item.key);
    ed.detached = true;
    ed.drag = EdDrag::link;
    ed.reverse = false;
    ed.link_from = *from;
    const Value &source = ed.nodes()->members[*from].second;
    const std::size_t o = output_index(source, item.out);
    const auto outs = outputs_of(source);
    ed.link_output = o < outs.size() ? outs[o].name : std::string();
    ed.start = output_socket(ed, view_of(ed), *from, o);
}

// The stop nearest the click becomes the active one, and drags.
void Viewport::press_node_ramp(const NodeItem &bar) {
    auto &ed = node_editor;
    const Value *node = node_at(ed, bar.node);
    if (node == nullptr)
        return;
    float best = 1e9F;
    for (const auto &stop : stops_of(*node)) {
        const float d = std::abs(
            ed.press_x - (bar.x + bar.w * std::clamp(stop.at, 0.F, 1.F)));
        if (d < best) {
            best = d;
            ed.ramp_stop = stop.index;
        }
    }
    ed.stop = ed.ramp_stop;
    ed.axis = -1;
    ed.drag = EdDrag::ramp;
    ed.start = {bar.x, bar.w};
}

void Viewport::edit_node_ramp(std::size_t n, bool add) {
    auto &ed = node_editor;
    Value *node = node_at(ed, n);
    Value *stops = node != nullptr ? member(*node, "stops") : nullptr;
    if (stops == nullptr)
        return;
    const int count = static_cast<int>(stops->items.size());
    const int at = std::clamp(ed.ramp_stop, 0, std::max(count - 1, 0));
    if (!add && count <= 1) {
        say("A color ramp keeps one stop");
        return;
    }
    remember_node_doc();
    if (!add) {
        stops->items.erase(stops->items.begin() + at);
        ed.ramp_stop = std::max(0, at - 1);
        apply_node_doc();
        return;
    }
    // Halfway from the active stop to the next one up (or down, from the
    // last), in the ramp's colour there.
    const auto sorted = stops_of(*node);
    const float from =
        count > 0
            ? static_cast<float>(
                  stops->items[static_cast<std::size_t>(at)].items[0].number)
            : 0.F;
    float to = 1.F;
    for (const auto &s : sorted)
        if (s.at > from) {
            to = s.at;
            break;
        }
    if (to <= from)
        to = sorted.size() > 1 ? sorted[sorted.size() - 2].at : 0.F;
    const float t = (from + to) * 0.5F;
    auto stop = Value::array();
    stop.items.push_back(Value::of(static_cast<double>(t)));
    stop.items.push_back(color_value(ramp_at(sorted, t)));
    stops->items.push_back(stop);
    ed.ramp_stop = count;
    apply_node_doc();
}

// As Blender's curve widget takes a click: on a point, it is picked and
// drags; on the curve, or anywhere with Ctrl, a point is added there and
// drags.
void Viewport::press_node_curve(const NodeItem &box) {
    auto &ed = node_editor;
    Value *node = node_at(ed, box.node);
    if (node == nullptr)
        return;
    ed.curve_channel = box.channel;
    ed.curve_box = {box.x, box.y, box.w, box.h};
    ed.curve_added = false;
    auto points = curve_points(*node, box.key, box.channel);
    const auto screen = [&](std::array<float, 2> p) {
        return std::array<float, 2>{box.x + box.w * p[0],
                                    box.y + box.h * (1.F - p[1])};
    };
    float best = 10.F;
    int found = -1;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto p = screen(points[i]);
        const float d = std::hypot(ed.press_x - p[0], ed.press_y - p[1]);
        if (d < best) {
            best = d;
            found = static_cast<int>(i);
        }
    }
    if (found < 0) {
        const std::array<float, 2> at{
            std::clamp((ed.press_x - box.x) / box.w, 0.F, 1.F),
            std::clamp(1.F - (ed.press_y - box.y) / box.h, 0.F, 1.F)};
        const float on =
            screen({at[0], dcc::world::curve_at(points, at[0])})[1];
        const bool ctrl = (SDL_GetModState() & KMOD_CTRL) != 0;
        if (!ctrl && std::abs(ed.press_y - on) > 8.F)
            return;
        remember_node_doc();
        const auto after = std::ranges::find_if(
            points, [&](const auto &q) { return q[0] > at[0]; });
        found = static_cast<int>(after - points.begin());
        points.insert(after, at);
        set_curve_points(*node, box.key, box.channel, points);
        ed.curve_added = true;
        apply_node_doc();
    }
    ed.curve_point = found;
    ed.drag = EdDrag::curve;
}

void Viewport::drag_node_curve(float x, float y) {
    auto &ed = node_editor;
    Value *node = node_at(ed, ed.node);
    const auto &box = ed.curve_box;
    if (node == nullptr || box[2] <= 0.F || box[3] <= 0.F)
        return;
    ed.curve_point =
        move_curve_point(*node, ed.key, ed.curve_channel, ed.curve_point,
                         {(x - box[0]) / box[2], 1.F - (y - box[1]) / box[3]});
    apply_node_doc();
}

// The active point goes, as Blender's X button deletes the selected; a
// curve keeps two.
void Viewport::delete_node_curve_point(const NodeItem &button) {
    auto &ed = node_editor;
    Value *node = node_at(ed, button.node);
    if (node == nullptr)
        return;
    auto points = curve_points(*node, button.key, button.channel);
    if (points.size() <= 2) {
        say("A curve keeps two points");
        return;
    }
    const auto at = static_cast<std::size_t>(
        std::clamp(ed.curve_point, 0, static_cast<int>(points.size()) - 1));
    remember_node_doc();
    points.erase(points.begin() + static_cast<std::ptrdiff_t>(at));
    set_curve_points(*node, button.key, button.channel, points);
    ed.curve_point = std::max(0, static_cast<int>(at) - 1);
    apply_node_doc();
}

void Viewport::node_motion(float x, float y) {
    auto &ed = node_editor;
    const float dx = x - ed.press_x, dy = y - ed.press_y;
    const auto move_grab = [&] {
        for (const auto &[name, at] : ed.grab)
            set_place(*ed.scope(), name,
                      {at[0] + dx / ed.zoom, at[1] + dy / ed.zoom});
    };
    if (ed.grabbing) {
        move_grab();
        return;
    }
    if (!ed.moved && std::hypot(dx, dy) < 3.F)
        return;
    const bool first = !ed.moved;
    ed.moved = true;
    switch (ed.drag) {
    case EdDrag::pan:
        ed.pan_x = ed.start[0] + dx / ed.zoom;
        ed.pan_y = ed.start[1] + dy / ed.zoom;
        return;
    case EdDrag::node:
    case EdDrag::frame:
        if (first)
            remember_node_doc();
        move_grab();
        return;
    case EdDrag::cut:
    case EdDrag::reroute:
        if (ed.trail.empty() ||
            std::hypot(x - ed.trail.back()[0], y - ed.trail.back()[1]) >= 4.F)
            ed.trail.push_back({x, y});
        return;
    case EdDrag::box:
        return;
    case EdDrag::resize: {
        const float before = ed.share;
        const float h = static_cast<float>(ed.height);
        ed.share = std::clamp(1.F - (y + ed.start[1]) / h, 0.2F,
                              1.F - kWorkspaceHeaderH / h);
        // The scene stays in the middle of what is left of the view.
        if ((ed.kind == NodeEditorKind::surface))
            shift_shading_view(ed.share - before);
        return;
    }
    case EdDrag::field:
    case EdDrag::ramp:
        if (first)
            remember_node_doc();
        drag_node_value(x);
        return;
    case EdDrag::curve:
        if (first && !ed.curve_added)
            remember_node_doc();
        drag_node_curve(x, y);
        return;
    case EdDrag::picker:
        set_node_picker(x, y);
        return;
    case EdDrag::none:
    case EdDrag::link:
        return;
    }
}

// A field dragged sideways moves along its range (Shift for fine steps); a
// ramp's stop follows the mouse.
void Viewport::drag_node_value(float x) {
    auto &ed = node_editor;
    Value *node = node_at(ed, ed.node);
    if (node == nullptr)
        return;
    if (ed.drag == EdDrag::ramp) {
        set_field_value(*node, ed.key, ed.stop, -1,
                        (x - ed.start[0]) / std::max(ed.start[1], 1.F));
    } else {
        const bool fine = (SDL_GetModState() & KMOD_SHIFT) != 0;
        ed.stop = set_field_t(*node, ed.key, ed.stop, ed.axis,
                              ed.start[0] + (x - ed.press_x) /
                                                std::max(ed.start[1], 1.F) *
                                                (fine ? 0.1F : 1.F),
                              ed.curve_channel);
        if (is_curve(ed.key))
            ed.curve_point = ed.stop;
    }
    apply_node_doc();
}

void Viewport::set_node_picker(float x, float y) {
    auto &ed = node_editor;
    Value *node = node_at(ed, ed.node);
    if (node == nullptr)
        return;
    const Box bar = channel_bar(picker_box(ed), ed.channel);
    auto hsv = picker_hsv(ed, param_color(*node, ed.key, ed.stop));
    if (ed.channel >= 3) {
        const auto axis = static_cast<std::size_t>(ed.channel - 3);
        const float fraction = std::clamp((x - bar.x) / bar.w, 0.F, 1.F);
        hsv[axis] = axis == 2 ? value_of_strip(fraction) : fraction;
    } else if (ed.channel == 2) {
        hsv[2] = value_of_strip(1.F - (y - bar.y) / bar.h);
    } else {
        const float dx = x - (bar.x + kWheelRadius);
        const float dy = y - (bar.y + kWheelRadius);
        const float turn = std::atan2(dy, dx) / 6.2831853F;
        hsv[0] = turn < 0.F ? turn + 1.F : turn;
        hsv[1] = std::min(std::hypot(dx, dy) / kWheelRadius, 1.F);
    }
    const auto rgb = ed.picker_color.set({hsv[0] * 360.F, hsv[1], hsv[2]});
    set_param_color(*node, ed.key, ed.stop, {rgb.r, rgb.g, rgb.b});
    apply_node_doc();
}

void Viewport::node_release(float x, float y) {
    auto &ed = node_editor;
    const EdDrag was = ed.drag;
    ed.drag = EdDrag::none;
    if ((was == EdDrag::node || was == EdDrag::frame) && ed.moved) {
        store_node_layout();
    } else if (was == EdDrag::node && ed.narrow) {
        pick(ed, ed.node, false);
    } else if (was == EdDrag::box) {
        if (ed.moved)
            finish_node_box(x, y);
    } else if (was == EdDrag::cut || was == EdDrag::reroute) {
        ed.trail.push_back({x, y});
        finish_node_trail(was == EdDrag::reroute);
    } else if (was == EdDrag::field && !ed.moved) {
        // A click, not a drag: type a number in, as Blender does.
        ed.typing = true;
        ed.typing_text = false;
        ed.fresh = true;
    } else if (was == EdDrag::link && !ed.moved && !ed.reverse &&
               ed.kind == NodeEditorKind::compositor && render_view_open &&
               ed.path.empty() && ed.link_from < ed.nodes()->members.size()) {
        // A click on an output, not a drag from it: the render shows that
        // output, its node selected.
        const auto &[name, node] = ed.nodes()->members[ed.link_from];
        const auto o = output_index(node, ed.link_output);
        pick(ed, ed.link_from, false);
        render_preview_seen = name;
        preview_compositor_node(name, o < outputs_of(node).size() ? o : 0);
    } else if (was == EdDrag::link) {
        finish_node_link(x, y);
    }
}

// A link dropped on an input (or, drawn from an input, on an output)
// connects them; dropped anywhere else, a link taken off stays off.
// Links output `out` of node `from` to input `key` of node `into`. The
// empty socket of a group's input or output gives the group a new one
// first, named and typed after what it was linked to, as in Blender.
bool Viewport::connect_node_sockets(std::size_t from, std::string out,
                                    std::size_t into, std::string key) {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    const Value source = nodes->members[from].second;
    const Value sink = nodes->members[into].second;
    const bool new_input = type_of(source) == "group_input" && out.empty();
    const bool new_output = type_of(sink) == "group_output" && key.empty();
    if (new_input && new_output)
        return false;
    if (new_input) {
        const auto p = param_of(sink, key);
        if (!p || key.empty())
            return false;
        const Value *now = sink.get(key);
        const Value fallback =
            now != nullptr && holds(ParamKind::color, *now)
                ? *now
                : (p->socket == Socket::value ? Value::of(0.0)
                                              : color_value({0.F, 0.F, 0.F}));
        out =
            add_group_socket(*ed.scope(), "inputs", key, p->socket, fallback);
    }
    if (new_output) {
        const auto outs = outputs_of(source);
        const auto o = output_index(source, out);
        key = add_group_socket(
            *ed.scope(), "outputs", o < outs.size() ? outs[o].name : "result",
            o < outs.size() ? outs[o].socket : Socket::color, Value());
    }
    nodes = ed.nodes(); // a new "inputs" or "outputs" moves the group's
    put(nodes->members[into].second, key,
        Value::of(link_text(*nodes, nodes->members[from].first, out)));
    return true;
}

void Viewport::finish_node_link(float x, float y) {
    auto &ed = node_editor;
    const auto view = view_of(ed);
    const auto items = canvas_of(ed, view);
    const Item *to = hit(items, x, y, view.zoom);
    if (to != nullptr && to->is == Is::output && !ed.reverse &&
        type_of(ed.nodes()->members[to->node].second) == "reroute")
        for (const auto &item : items) // a reroute's dot takes the link in
            if (item.node == to->node && item.is == Is::input)
                to = &item;
    bool changed = ed.detached;
    ed.detached = false;
    const bool input =
        to != nullptr && to->stop < 0 &&
        (to->is == Is::input || to->is == Is::number || to->is == Is::swatch);
    // Which output feeds which input, whichever end the drag began at.
    std::optional<std::size_t> from, into;
    std::string out, key;
    if (!ed.reverse && input && to->node != ed.link_from) {
        from = ed.link_from;
        out = ed.link_output;
        into = to->node;
        key = to->key;
    } else if (ed.reverse && to != nullptr && to->is == Is::output &&
               to->node != ed.node) {
        from = to->node;
        out = to->out;
        into = ed.node;
        key = ed.key;
    }
    if (from && into && connect_node_sockets(*from, out, *into, key))
        changed = true;
    if (!changed)
        return;
    remember_node_doc();
    apply_node_doc();
}

// A click while a menu or the colour picker is up goes to it; outside, it
// only closes it.
bool Viewport::node_popup_press(float x, float y) {
    auto &ed = node_editor;
    if (ed.picking) {
        const Box box = picker_box(ed);
        if (!box.has(x, y)) {
            ed.picking = false;
            return true;
        }
        if (ed.typing)
            commit_node_entry();
        for (const int ch : {0, 2, 3, 4, 5}) {
            const Box bar = channel_bar(box, ch);
            if (ch >= 3 && x > bar.x + bar.w + 4.F && y >= bar.y - 3.F &&
                y <= bar.y + bar.h + 3.F) {
                // Its number: type one, as a number field takes one.
                ed.axis = ch - 3;
                ed.typing = true;
                ed.typing_text = false;
                ed.fresh = true;
                ed.entry.clear();
                return true;
            }
            const bool hit =
                ch == 0
                    ? std::hypot(x - (bar.x + kWheelRadius),
                                 y - (bar.y + kWheelRadius)) <=
                          kWheelRadius + 4.F
                    : Box{bar.x - 4.F, bar.y - 4.F, bar.w + 8.F, bar.h + 8.F}
                          .has(x, y);
            if (hit) {
                ed.channel = ch;
                ed.drag = EdDrag::picker;
                remember_node_doc();
                set_node_picker(x, y);
            }
        }
        return true;
    }
    if (ed.menu == Menu::none)
        return false;
    if (ed.menu == Menu::add && !ed.search.empty()) {
        const auto found = search_results(ed.search);
        const Box box = search_box(ed, std::max<std::size_t>(found.size(), 1));
        const int row = row_at(box, y) - 1;
        ed.menu = Menu::none;
        if (box.has(x, y) && row >= 0 && row < static_cast<int>(found.size()))
            add_node(found[static_cast<std::size_t>(row)]);
        ed.search.clear();
        return true;
    }
    const auto items = menu_items(ed);
    const Box box = menu_box(ed, items.size());
    if (ed.menu == Menu::add && ed.category >= 0) {
        const auto types = types_in(ed.category);
        const Box sub = submenu_box(ed, box, ed.category, types.size());
        const int row = row_at(sub, y);
        if (sub.has(x, y) && row >= 0 &&
            row < static_cast<int>(types.size())) {
            ed.menu = Menu::none;
            add_node(types[static_cast<std::size_t>(row)]);
            return true;
        }
    }
    const int row = row_at(box, y);
    if (!box.has(x, y) || row < 0 || row >= static_cast<int>(items.size())) {
        ed.menu = Menu::none;
        return true;
    }
    choose_node_menu(row);
    return true;
}

void Viewport::choose_node_menu(int index) {
    auto &ed = node_editor;
    const auto items = menu_items(ed);
    switch (ed.menu) {
    case Menu::choice:
        if (Value *node = node_at(ed, ed.node)) {
            remember_node_doc();
            put(*node, ed.key,
                Value::of(items[static_cast<std::size_t>(index)]));
            apply_node_doc();
        }
        ed.menu = Menu::none;
        return;
    case Menu::add:
        ed.category = index;
        return;
    case Menu::preset:
        ed.menu = Menu::none;
        load_node_preset(index);
        return;
    case Menu::none:
        return;
    }
}

// The header strip: Blender's Add menu, and the preset worlds.
// The bar, the same for every graph: Add, which graph, what that graph has
// beside it, then room to drag the panel by.
void Viewport::node_bar_press(float x, float top) {
    auto &ed = node_editor;
    if (x >= kBarAddX && x <= kBarAddX + kBarAddW) {
        open_node_add_menu(kBarAddX, top + kBar, false);
        return;
    }
    if (x >= kBarTabsX && x < kBarTabsX + 3.F * kBarTabW) {
        static constexpr NodeEditorKind kKinds[]{NodeEditorKind::world,
                                                 NodeEditorKind::compositor,
                                                 NodeEditorKind::surface};
        switch_node_editor(
            kKinds[static_cast<int>((x - kBarTabsX) / kBarTabW)]);
        return;
    }
    if (ed.kind == NodeEditorKind::world && x >= kBarMenuX &&
        x <= kBarMenuX + kBarMenuW) {
        ed.menu = Menu::preset;
        ed.menu_x = kBarMenuX;
        ed.menu_y = top + kBar;
        return;
    }
    if (ed.kind == NodeEditorKind::surface && x >= kBarMenuX &&
        x <= kBarMenuX + kBarMenuW) {
        ed.bake_size = ed.bake_size >= 4096 ? 512 : ed.bake_size * 2;
        ed.bake_at = formwright_sdl::ticks();
        return;
    }
    // The bar's empty part moves it, as a window's title bar does.
    if (!ed.maximized) {
        ed.drag = EdDrag::resize;
        ed.start = {0.F, top - ed.mouse_y};
    }
}

// --- drawing
// -----------------------------------------------------------------

void Viewport::draw_node_editor(int width, int height) {
    auto &ed = node_editor;
    ed.width = width;
    ed.height = height;
    if (ed.dirty_at != 0 && ed.drag == EdDrag::none && !ed.grabbing &&
        formwright_sdl::ticks() - ed.dirty_at > 400)
        flush_node_editor();
    if (ed.frame) {
        frame_all(ed);
        ed.frame = false;
    }
    const auto view = view_of(ed);
    std::vector<UiVertex> ui;
    draw_grid(ui, view);
    draw_frames(ui, ed, view);
    const auto items = canvas_of(ed, view);
    draw_links(ui, items, ed, view);
    Value *nodes = ed.nodes();
    // Under the render, each node's output, small, above it.
    GLuint thumbs = 0;
    if (ed.kind == NodeEditorKind::compositor && ed.path.empty() &&
        render_view_open && collect_compositor_thumbs())
        thumbs = compositor_thumb_texture;
    if (thumbs != 0 && compositor_thumb_w > 0 && compositor_thumb_h > 0) {
        const float aspect = static_cast<float>(compositor_thumb_h) /
                             static_cast<float>(compositor_thumb_w);
        const float du = 1.F / static_cast<float>(compositor_thumb_cols);
        const float dv = 1.F / static_cast<float>(compositor_thumb_rows);
        for (const auto &item : items) {
            if (item.is != Is::body)
                continue;
            const auto &name = nodes->members[item.node].first;
            const auto at = std::find(compositor_thumb_names.begin(),
                                      compositor_thumb_names.end(), name);
            if (at == compositor_thumb_names.end())
                continue;
            const auto cell = static_cast<std::uint32_t>(
                at - compositor_thumb_names.begin());
            const float u0 =
                static_cast<float>(cell % compositor_thumb_cols) * du;
            const float v0 =
                static_cast<float>(cell / compositor_thumb_cols) * dv;
            const float tw = item.w;
            const float th = tw * aspect;
            const float tx = item.x;
            const float ty = item.y - th - 6.F * view.zoom;
            const bool chosen = name == render_preview_node ||
                                (render_viewer && name == render_viewer_node);
            const Rgb edge = chosen ? kAccent : kElevated;
            ui_rect(ui, tx - 2.F, ty - 2.F, tw + 4.F, th + 4.F, edge.r, edge.g,
                    edge.b, 1.F);
            const UiVertex q[6] = {
                {tx, ty, u0, v0, 1, 1, 1, 1, 3},
                {tx + tw, ty, u0 + du, v0, 1, 1, 1, 1, 3},
                {tx + tw, ty + th, u0 + du, v0 + dv, 1, 1, 1, 1, 3},
                {tx, ty, u0, v0, 1, 1, 1, 1, 3},
                {tx + tw, ty + th, u0 + du, v0 + dv, 1, 1, 1, 1, 3},
                {tx, ty + th, u0, v0 + dv, 1, 1, 1, 1, 3},
            };
            ui.insert(ui.end(), q, q + 6);
        }
    }
    for (const auto &item : items)
        draw_item(ui, item, nodes->members[item.node].second, ed, view.zoom);
    draw_mutes(ui, items, ed, view);
    draw_gesture(ui, ed);
    ui_text(
        ui, 12.F, static_cast<float>(height) - 22.F,
        clip_text(ed.kind == NodeEditorKind::compositor && render_view_open
                      ? std::string("Click a node to see it in the render, "
                                    "empty space for the result  ") +
                            kHint
                      : std::string(kHint),
                  view.w - 24.F, 0.68F),
        kMuted.r, kMuted.g, kMuted.b, 0.9F, 0.68F);
    // The canvas stays inside the editor's part of the window.
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    const float scale = static_cast<float>(fb_h) / static_cast<float>(height);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glEnable(GL_SCISSOR_TEST);
    glScissor(
        0, 0, fb_w,
        static_cast<GLsizei>((static_cast<float>(height) - view.y0) * scale));
    draw_ui_batch(ui, width, height, thumbs);
    if (scissor == GL_FALSE)
        glDisable(GL_SCISSOR_TEST);
    ui.clear();
    draw_node_bar(ui, view.y0 - kBar, view.w);
    if (ed.menu != Menu::none)
        draw_menu(ui, ed);
    if (ed.picking)
        draw_picker(ui, ed);
    std::string id;
    const auto tip = tip_under_mouse(ed, items, view, id);
    const auto now = formwright_sdl::ticks();
    if (id != ed.tip) {
        ed.tip = id;
        ed.tip_since = now;
        ed.tip_hidden = false;
    }
    if (tip && !ed.tip_hidden && now - ed.tip_since >= kTipDelay)
        draw_tip(ui, *tip, ed.mouse_x, ed.mouse_y, view.w,
                 static_cast<float>(height));
    draw_ui_batch(ui, width, height);
}

void Viewport::draw_node_bar(std::vector<UiVertex> &ui, float top,
                             float width) {
    auto &ed = node_editor;
    // Solid under the glass, whose soft edge would otherwise let through
    // whatever is behind it at the seams.
    ui_rect(ui, 0.F, top - 1.F, width, kBar + 2.F, kSurface.r, kSurface.g,
            kSurface.b, 1.F);
    ui_rect(ui, 0.F, top, width, kBar, kSurface.r, kSurface.g, kSurface.b,
            1.F);
    const bool over_grip =
        !ed.maximized &&
        (ed.drag == EdDrag::resize ||
         (std::abs(ed.mouse_y - top) <= kBarGrip && ed.menu == Menu::none));
    const Rgb edge = over_grip ? kAccent : kBorder;
    ui_rect(ui, 0.F, top - 1.F, width, over_grip ? 2.F : 1.F, edge.r, edge.g,
            edge.b, 1.F);
    if (!ed.maximized) {
        // The handle: a pill on the edge, with arrows for which way it goes.
        const float hx = width * 0.5F;
        const float hy = top + 1.F;
        const Rgb fill = over_grip ? kAccent : Rgb{0.32F, 0.32F, 0.32F};
        ui_round_rect(ui, hx - 26.F, hy - 7.F, 52.F, 14.F, 7.F, fill.r, fill.g,
                      fill.b, 1.F);
        const Rgb ink{0.92F, 0.92F, 0.92F};
        for (int line = 0; line < 2; ++line)
            ui_rect(ui, hx - 7.F, hy - 2.F + static_cast<float>(line) * 3.F,
                    14.F, 1.F, ink.r, ink.g, ink.b, 1.F);
        for (int step = 0; step < 3; ++step) {
            const auto f = static_cast<float>(step);
            for (const float side : {-17.F, 17.F}) {
                ui_rect(ui, hx + side - f - 0.5F, hy - 4.F + f, 1.F + f * 2.F,
                        1.F, ink.r, ink.g, ink.b, 1.F);
                ui_rect(ui, hx + side - f - 0.5F, hy + 3.F - f, 1.F + f * 2.F,
                        1.F, ink.r, ink.g, ink.b, 1.F);
            }
        }
    }
    const float cy = top + kBar * 0.5F;
    const auto button = [&](float x, float w, const std::string &label,
                            bool menu) {
        const bool hover = ed.mouse_x >= x && ed.mouse_x <= x + w &&
                           ed.mouse_y >= top && ed.mouse_y <= top + kBar;
        const float tone = hover ? 0.30F : 0.24F;
        ui_round_rect(ui, x, top + 4.F, w, kBar - 8.F, 4.F, tone, tone, tone,
                      1.F);
        draw_label(ui, x + 8.F, cy,
                   clip_text(label, w - (menu ? 26.F : 12.F), 0.78F), 0.78F,
                   kFg);
        if (menu)
            ui_chevron(ui, x + w - 11.F, cy, true, kFgSecondary);
    };
    button(kBarAddX, kBarAddW, "Add", false);
    static constexpr std::array<std::pair<NodeEditorKind, const char *>, 3>
        kTabs{{{NodeEditorKind::world, "World"},
               {NodeEditorKind::compositor, "Compositor"},
               {NodeEditorKind::surface, "Shader"}}};
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        const float x = kBarTabsX + static_cast<float>(i) * kBarTabW;
        const bool on = ed.kind == kTabs[i].first;
        if (on)
            ui_round_rect(ui, x, top + 4.F, kBarTabW - 2.F, kBar - 8.F, 4.F,
                          kAccent.r * 0.55F, kAccent.g * 0.55F,
                          kAccent.b * 0.55F, 1.F);
        else
            button(x, kBarTabW - 2.F, kTabs[i].second, false);
        if (on)
            draw_label(ui, x + 8.F, cy, kTabs[i].second, 0.78F, kFg);
    }
    const std::string preset =
        ed.preset >= 0 &&
                static_cast<std::size_t>(ed.preset) < ed.presets.size()
            ? preset_name(ed.presets[static_cast<std::size_t>(ed.preset)])
            : "Load preset";
    if (ed.kind == NodeEditorKind::world)
        button(kBarMenuX, kBarMenuW, preset, true);
    else if (ed.kind == NodeEditorKind::surface)
        button(kBarMenuX, kBarMenuW, "Bake: " + std::to_string(ed.bake_size),
               false);
    const std::string material_name =
        ed.material >= 0 &&
                static_cast<std::size_t>(ed.material) < scene.materials.size()
            ? scene.materials[static_cast<std::size_t>(ed.material)].name
            : std::string("No active material");
    draw_label(
        ui, kBarMenuX + kBarMenuW + 12.F, cy,
        clip_text((ed.kind == NodeEditorKind::surface ? material_name + "  "
                                                      : std::string()) +
                      node_editor_path().filename().string() +
                      [&] {
                          std::string at;
                          for (const auto &group : ed.path)
                              at += "  >  " + group;
                          return at;
                      }(),
                  width * 0.3F, 0.78F),
        0.78F, kFgSecondary);
    const std::string other =
        (ed.kind == NodeEditorKind::surface)      ? std::string()
        : (ed.kind == NodeEditorKind::compositor) ? composite_error
                                                  : world_sky.error;
    const std::string note = !ed.error.empty() ? ed.error
                             : !other.empty()  ? other
                             : node_editor_path().empty()
                                 ? "save the project to keep this graph"
                             : ed.dirty_at != 0 ? "unsaved"
                                                : "saved";
    const std::string shown = clip_text(note, width * 0.4F, 0.74F);
    const bool bad = !ed.error.empty() || !other.empty();
    draw_label(ui, width - 12.F - text_width(shown, 0.74F), cy, shown, 0.74F,
               bad ? Rgb{1.F, 0.55F, 0.5F} : kMuted);
}

// The open colour picker: its bars on screen and the colour, for the agent.
std::string Viewport::node_picker_json() {
    auto &ed = node_editor;
    if (!ed.picking)
        return "null";
    const Value *node = node_at(ed, ed.node);
    if (node == nullptr)
        return "null";
    const Box box = picker_box(ed);
    auto one = Value::object();
    auto bars = Value::array();
    for (int ch = 0; ch < 6; ++ch) {
        const Box b = channel_bar(box, ch);
        auto bar = Value::array();
        for (const float v : {b.x, b.y, b.w, b.h})
            bar.items.push_back(Value::of(static_cast<double>(v)));
        bars.items.push_back(bar);
    }
    one.set("bars", bars);
    one.set("model", Value::of("HSV"));
    const auto hsv = picker_hsv(ed, param_color(*node, ed.key, ed.stop));
    auto components = Value::array();
    for (const float v : {hsv[0] * 360.F, hsv[1], hsv[2]})
        components.items.push_back(Value::of(static_cast<double>(v)));
    one.set("hsv", components);
    auto rgb = Value::array();
    for (const float v : param_color(*node, ed.key, ed.stop))
        rgb.items.push_back(Value::of(static_cast<double>(v)));
    one.set("color", rgb);
    return dcc::json::dump(one);
}

std::string Viewport::node_items_json() {
    auto &ed = node_editor;
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return "[]";
    const auto view = view_of(ed);
    std::string out = "[";
    for (const auto &item : canvas_of(ed, view)) {
        if (item.is != Is::input && item.is != Is::output &&
            item.is != Is::number && item.is != Is::swatch)
            continue;
        if (item.node >= nodes->members.size())
            continue;
        auto one = Value::object();
        one.set("node", Value::of(nodes->members[item.node].first));
        one.set("key", Value::of(item.is == Is::output ? item.out : item.key));
        one.set("is",
                Value::of(std::string(item.is == Is::input    ? "input"
                                      : item.is == Is::output ? "output"
                                      : item.is == Is::swatch ? "swatch"
                                                              : "number")));
        auto at = Value::array();
        at.items.push_back(Value::of(
            static_cast<double>(item.is == Is::number || item.is == Is::swatch
                                    ? item.x + item.w * 0.5F
                                    : socket_x(item))));
        at.items.push_back(Value::of(static_cast<double>(item.cy())));
        one.set("at", at);
        out += (out.size() > 1 ? "," : "") + dcc::json::dump(one);
    }
    return out + "]";
}

// --- the Shading workspace
// ----------------------------------------------------

std::filesystem::path Viewport::surface_docs_path() const {
    if (paint_project_path.empty())
        return {};
    auto path = paint_project_path;
    path.replace_filename(path.stem().string() + ".shading.json");
    return path;
}

void Viewport::read_surface_docs() {
    const auto path = surface_docs_path();
    if (path == surface_docs_from)
        return;
    surface_docs_from = path;
    surface_docs.clear();
    surface_baked.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return;
    std::ostringstream all;
    all << in.rdbuf();
    try {
        const auto doc = dcc::json::parse(all.str(), "shading file");
        if (const Value *materials = doc.get("materials"))
            for (const auto &[name, graph] : materials->members)
                surface_docs[name] = dcc::json::dump(graph);
    } catch (const std::exception &e) {
        say_error(std::string("Shading: ") + e.what());
    }
}

void Viewport::write_surface_docs() {
    const auto path = surface_docs_path();
    if (path.empty() || surface_docs.empty())
        return;
    surface_docs_from = path;
    auto materials = Value::object();
    for (const auto &[name, text] : surface_docs)
        materials.set(name, dcc::json::parse(text, "surface graph"));
    auto doc = Value::object();
    doc.set("format", Value::of(std::string("formwright-shading")));
    doc.set("version", Value::of(1.0));
    doc.set("materials", materials);
    std::ofstream(path, std::ios::binary) << dcc::json::dump(doc) << '\n';
}

namespace {
// The Principled BSDF the Material Output reads, through reroutes; nullptr
// for anything else, whose inputs the Material tab has no field for.
Value *surface_principled(Editor &ed) {
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return nullptr;
    const Value *out = nullptr;
    for (const auto &[name, node] : nodes->members)
        if (type_of(node) == "material_output")
            out = &node;
    const Value *link = out != nullptr ? out->get("surface") : nullptr;
    for (int guard = 0;
         guard < 64 && link != nullptr && link->kind == Kind::string;
         ++guard) {
        Value *node = member(*nodes, dcc::world::parse_link(link->text).node);
        if (node == nullptr)
            return nullptr;
        if (type_of(*node) == "principled_bsdf")
            return node;
        if (type_of(*node) != "reroute")
            return nullptr;
        link = node->get("input");
    }
    return nullptr;
}

// The material's volume, into the graph: the Principled Volume on the
// Material Output's Volume takes the Material tab's values (one is made and
// linked when the material has a volume and the graph none), and the Surface
// link comes off with the material's surface and back on to its Principled
// BSDF. A Volume fed by another shader is left as it is.
void take_volume(Editor &ed, const dcc::PreviewMaterial &m) {
    Value *nodes = ed.nodes();
    if (nodes == nullptr)
        return;
    std::string out_name;
    std::string bsdf_name;
    for (const auto &[name, node] : nodes->members) {
        if (type_of(node) == "material_output")
            out_name = name;
        if (type_of(node) == "principled_bsdf" && bsdf_name.empty())
            bsdf_name = name;
    }
    Value *out = out_name.empty() ? nullptr : member(*nodes, out_name);
    if (out == nullptr)
        return;
    const auto &vol = m.volume;
    const Value *surface = out->get("surface");
    if (!vol.surface && surface != nullptr) {
        erase(*out, "surface");
    } else if (vol.surface && surface == nullptr && !bsdf_name.empty()) {
        put(*out, "surface", Value::of(bsdf_name));
    }
    const Value *link = out->get("volume");
    Value *node = nullptr;
    if (link != nullptr && link->kind == Kind::string) {
        node = member(*nodes, dcc::world::parse_link(link->text).node);
        if (node == nullptr || type_of(*node) != "principled_volume")
            return;
    } else if (vol.present()) {
        std::string name = "Principled Volume";
        for (int i = 2; nodes->get(name) != nullptr; ++i)
            name = "Principled Volume_" + std::to_string(i);
        auto made = Value::object();
        made.set("type", Value::of(std::string("principled_volume")));
        nodes->members.emplace_back(name, std::move(made));
        put(*member(*nodes, out_name), "volume", Value::of(name));
        node = member(*nodes, name);
    }
    if (node == nullptr)
        return;
    const auto number = [node](const char *key, float v) {
        const Value *now = node->get(key);
        if (now == nullptr || now->kind != Kind::string)
            put(*node, key, Value::of(static_cast<double>(v)));
    };
    const auto colour = [node](const char *key, dcc::Vec3 c) {
        const Value *now = node->get(key);
        if (now == nullptr || now->kind != Kind::string)
            put(*node, key, color_value({c.x, c.y, c.z}));
    };
    colour("color", vol.color);
    number("density", vol.density);
    number("anisotropy", vol.anisotropy);
    colour("absorption_color", vol.absorption_color);
    number("emission_strength", vol.emission_strength);
    colour("emission_color", vol.emission_color);
}

const char *surface_key_of(std::string_view label) {
    struct Entry {
        const char *label, *key;
    };
    static constexpr Entry kTable[] = {
        {"Base Color", "base_color"},
        {"Roughness", "roughness"},
        {"Metallic", "metallic"},
        {"IOR", "ior"},
        {"Specular Level", "specular"},
        {"Specular Tint", "specular_tint"},
        {"Transmission", "transmission"},
        {"Coat", "coat"},
        {"Coat Roughness", "coat_roughness"},
        {"Sheen", "sheen"},
        {"Sheen Roughness", "sheen_roughness"},
        {"Sheen Tint", "sheen_tint"},
        {"Subsurface", "subsurface"},
        {"SSS Radius", "subsurface_radius"},
        {"Emission", "emission"},
        {"Emission Strength", "emission_strength"},
        {"Alpha", "alpha"},
    };
    for (const auto &e : kTable)
        if (label == e.label)
            return e.key;
    return nullptr;
}
} // namespace

// A Material tab field whose value comes from elsewhere in the graph.
bool Viewport::surface_driven(const std::string &label) {
    auto &ed = node_editor;
    const char *key = surface_key_of(label);
    if (!shading_workspace || !ed.open || ed.material < 0 || key == nullptr)
        return false;
    const int draw = material_slot_draw();
    if (draw < 0 ||
        scene.draws[static_cast<std::size_t>(draw)].material != ed.material)
        return false;
    const Value *top = surface_principled(ed);
    if (top == nullptr)
        return true; // the output reads a mix or another shader
    const Value *v = top->get(key);
    return v != nullptr && v->kind == Kind::string;
}

// The Material tab changed the material: the unlinked inputs follow, or the
// next bake would put the old values back.
void Viewport::surface_take_material() {
    auto &ed = node_editor;
    if (!shading_workspace || !ed.open || ed.material < 0 ||
        static_cast<std::size_t>(ed.material) >= scene.materials.size())
        return;
    remember_node_doc();
    const auto &m = scene.materials[static_cast<std::size_t>(ed.material)];
    take_volume(ed, m);
    Value *top = surface_principled(ed);
    if (top == nullptr) {
        apply_node_doc();
        return;
    }
    const auto &b = m.bsdf;
    const auto number = [top](const char *key, float v) {
        const Value *now = top->get(key);
        if (now == nullptr || now->kind != Kind::string)
            put(*top, key, Value::of(static_cast<double>(v)));
    };
    const auto colour = [top](const char *key, Color c) {
        const Value *now = top->get(key);
        if (now == nullptr || now->kind != Kind::string)
            put(*top, key, color_value(c));
    };
    const auto decode = [](float c) {
        c = std::max(c, 0.F);
        return c <= 0.04045F ? c / 12.92F
                             : std::pow((c + 0.055F) / 1.055F, 2.4F);
    };
    colour("base_color", {decode(m.base_color.x), decode(m.base_color.y),
                          decode(m.base_color.z)});
    number("roughness", m.roughness);
    number("metallic", m.metallic);
    number("ior", b.ior);
    number("alpha", b.alpha);
    number("specular", b.specular_level);
    colour("specular_tint",
           {b.specular_tint.x, b.specular_tint.y, b.specular_tint.z});
    number("transmission", b.transmission);
    number("coat", b.coat);
    number("coat_roughness", b.coat_roughness);
    number("sheen", b.sheen);
    number("sheen_roughness", b.sheen_roughness);
    colour("sheen_tint", {b.sheen_tint.x, b.sheen_tint.y, b.sheen_tint.z});
    number("subsurface", m.subsurface);
    colour("subsurface_radius", {m.subsurface_radius.x, m.subsurface_radius.y,
                                 m.subsurface_radius.z});
    colour("emission",
           {b.emission_color.x, b.emission_color.y, b.emission_color.z});
    number("emission_strength", b.emission_strength);
    apply_node_doc();
}

// Moves the scene up by `share` of the window: half the view's height at the
// target is half the window.
void Viewport::shift_shading_view(float share) {
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const float half = ortho ? ortho_frame_half()
                             : distance * std::tan(std::max(view_half, 0.01F));
    const auto step = scale(up, -half * share);
    shading_view_shift = add(shading_view_shift, step);
    target = add(target, step);
}

void Viewport::enter_shading_workspace() {
    if (shading_workspace)
        return;
    run_palette_command(
        {dcc::ViewportCommandId::object_mode, -1, "Object", ""});
    auto &ed = node_editor;
    if (ed.open) {
        flush_node_editor();
        ed.open = false;
    }
    shading_workspace = true;
    shading_before = static_cast<int>(shade);
    shade = Shade::material;
    // The Shader Editor covers the lower half: what was in the middle of the
    // window goes to the middle of what is left.
    shading_view_shift = {};
    shift_shading_view(ed.share);
    ed.kind = NodeEditorKind::surface;
    ed.maximized = false;
    workspace_properties = true;
    workspace_tab = 2;
    read_surface_docs();
    toggle_node_editor();
    say("Mode: Shading -- Shift+A adds a node");
}

void Viewport::leave_shading_workspace() {
    if (!shading_workspace)
        return;
    auto &ed = node_editor;
    finish_surface_bake();
    shading_workspace = false;
    if (surface_textures_stale) {
        // The maps went up one at a time; nothing is left to send again.
        texture_dependency_hash = dcc::preview_texture_hash(scene);
        surface_textures_stale = false;
    }
    if (ed.open) {
        flush_node_editor();
        ed.open = false;
    }
    ed.kind = NodeEditorKind::world;
    g_kind = ed.kind;
    ed.material = -1;
    shade = static_cast<Shade>(shading_before);
    target = sub(target, shading_view_shift);
}

// Each frame: a mode entered by its key ends the workspace, and the editor
// shows the active object's material, as Blender's does.
void Viewport::sync_shading_workspace() {
    if (!shading_workspace)
        return;
    if (sculpt_on || paint.painting() || edit_mode) {
        leave_shading_workspace();
        return;
    }
    auto &ed = node_editor;
    if (surface_preview_due) {
        surface_preview_due = false;
        if (surface_job.cancel)
            surface_job.cancel->store(true);
        const auto started = formwright_sdl::ticks();
        bake_surface(std::min(surface_preview_size, ed.bake_size));
        // A preview has one frame's time, whatever the graph costs.
        const auto took = formwright_sdl::ticks() - started;
        if (took > 12)
            surface_preview_size = std::max(surface_preview_size / 2, 32U);
        else if (took < 4)
            surface_preview_size = std::min(surface_preview_size * 2, 256U);
        ed.bake_at = formwright_sdl::ticks() + 150;
    }
    poll_surface_bake();
    if (ed.bake_at != 0 && ed.drag == NodeEditor::Drag::none && !ed.grabbing &&
        formwright_sdl::ticks() >= ed.bake_at && !surface_job.result.valid()) {
        ed.bake_at = 0;
        start_surface_bake();
    }
    // Keep the frames coming: the event loop would otherwise wait for input.
    if (ed.bake_at != 0 || surface_job.result.valid())
        frame_event = true;
    const int draw = material_slot_draw();
    if (draw < 0)
        return;
    auto &d = scene.draws[static_cast<std::size_t>(draw)];
    if (d.material < 0 ||
        static_cast<std::size_t>(d.material) >= scene.materials.size())
        d.material =
            dcc::make_draw_material(scene, static_cast<std::size_t>(draw));
    if (d.material != node_editor.material)
        load_surface_doc(d.material);
}

void Viewport::load_surface_doc(int material) {
    auto &ed = node_editor;
    finish_surface_bake();
    flush_node_editor();
    ed.material = material;
    const auto &name =
        scene.materials[static_cast<std::size_t>(material)].name;
    std::string text;
    if (const auto found = surface_docs.find(name);
        found != surface_docs.end())
        text = found->second;
    if (text.empty()) {
        for (const auto &d : scene.draws)
            if (d.material == material) {
                text = dcc::surface::starter_graph(d);
                break;
            }
    }
    ed.error.clear();
    try {
        ed.doc = dcc::json::parse(text, "surface graph");
        surface_graph =
            dcc::surface::parse_graph(text, surface_docs_path().parent_path());
    } catch (const std::exception &e) {
        ed.error = e.what();
        ed.doc = dcc::json::parse(kStarterSurface, "surface graph");
        surface_graph.reset();
    }
    place_missing(ed.doc);
    ed.good = dcc::json::dump(ed.doc);
    ed.undo.clear();
    ed.redo.clear();
    ed.selected = -1;
    ed.picked.clear();
    ed.path.clear();
    ed.frame = true;
    ed.dirty_at = 0;
}

void Viewport::surface_baked_into(const std::vector<std::int32_t> &changed,
                                  std::size_t textures_before) {
    // Only what changed goes to the card; the other maps stay.
    if (textures.size() == textures_before) {
        for (const auto slot : changed) {
            const auto at = static_cast<std::size_t>(slot);
            if (at >= textures.size())
                textures.resize(at + 1, 0);
            else if (textures[at] != 0)
                glDeleteTextures(1, &textures[at]);
            textures[at] = upload_texture(scene.textures[at]);
            texture_hashes.resize(textures.size(), 0);
            texture_hashes[at] = dcc::preview_texture_hash(scene.textures[at]);
        }
        rebuild_channels();
        surface_textures_stale = true;
    } else {
        refresh_preview_textures();
    }
    // The fixture revision says the material changed; hashing the scene for
    // that would read every vertex.
    material_changed();
}

void Viewport::bake_surface(std::uint32_t size) {
    const auto material = node_editor.material;
    if (!surface_graph || material < 0 ||
        static_cast<std::size_t>(material) >= scene.materials.size())
        return;
    try {
        const auto before = scene.textures.size();
        const auto changed = dcc::surface::apply_bake(
            scene,
            dcc::surface::bake_graph(scene, static_cast<std::size_t>(material),
                                     *surface_graph, size,
                                     geometry_revision + 1),
            surface_baked);
        surface_baked_into(changed, before);
    } catch (const std::exception &e) {
        node_editor.error = e.what();
    }
}

void Viewport::start_surface_bake() {
    const auto material = node_editor.material;
    if (!surface_graph || material < 0 ||
        static_cast<std::size_t>(material) >= scene.materials.size())
        return;
    const auto at = static_cast<std::size_t>(material);
    const auto size = node_editor.bake_size;
    const auto stamp = geometry_revision + 1;
    auto source = std::make_shared<const dcc::PreviewScene>(
        dcc::surface::bake_source(scene, at, *surface_graph, size, stamp));
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    surface_job.cancel = cancel;
    surface_job.result =
        std::async(std::launch::async,
                   [source, at, graph = *surface_graph, size, stamp, cancel] {
                       return dcc::surface::bake_graph(
                           *source, at, graph, size, stamp, cancel.get());
                   });
}

void Viewport::poll_surface_bake() {
    auto &job = surface_job;
    if (!job.result.valid() || job.result.wait_for(std::chrono::seconds(0)) !=
                                   std::future_status::ready)
        return;
    try {
        auto bake = job.result.get();
        const bool stale = job.cancel && job.cancel->load();
        job.cancel.reset();
        if (stale || bake.cancelled ||
            static_cast<int>(bake.material) != node_editor.material)
            return;
        const auto before = scene.textures.size();
        const auto changed =
            dcc::surface::apply_bake(scene, std::move(bake), surface_baked);
        surface_baked_into(changed, before);
    } catch (const std::exception &e) {
        node_editor.error = e.what();
    }
}

// Before the material on show changes: its bake lands first.
void Viewport::finish_surface_bake() {
    auto &ed = node_editor;
    if (surface_job.result.valid()) {
        surface_job.result.wait();
        poll_surface_bake();
    }
    if (ed.bake_at != 0 || surface_preview_due) {
        ed.bake_at = 0;
        surface_preview_due = false;
        bake_surface(ed.bake_size);
    }
}

} // namespace formwright_viewport
