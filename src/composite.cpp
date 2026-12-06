#include "dcc/composite.hpp"
#include "composite_io.hpp"
#include "dcc/render_output.hpp"

#include "json_value.hpp"
#include "parallel_for.hpp"
#include "world_graph_node.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace dcc::composite {

namespace {

enum class Kind : std::uint8_t {
    render_layers,
    composite,
    rgb,
    exposure,
    brightness_contrast,
    gamma,
    hue_saturation_value,
    color_balance,
    curves,
    invert,
    map_range,
    mix,
    alpha_over,
    blur,
    sharpen,
    glare,
    lens_distortion,
    vignette,
    defocus,
    film_grain,
    id_mask,
    image,
    viewer,
    file_output,
    transform,
    crop,
    scale,
    math,
    z_combine,
    denoise,
    cryptomatte
};

// What a parameter accepts: a number, an RGB triple, a word, a list of
// [x, y] points, a true/false, an image (a "node" or "node.output" name), or
// an image or a constant standing in for one.
enum class Accepts : std::uint8_t {
    number,
    color,
    word,
    points,
    flag,
    image,
    image_or_value,
    path
};

struct Param {
    const char *name;
    Accepts accepts;
    const char *help;
};

struct Spec {
    const char *name;
    Kind kind;
    std::vector<Param> params;
    const char *help;
};

// The Render Layers node's outputs; every other node has one, "image". From
// "emission" on they are the passes a render makes only when a graph reads
// them (reads_passes).
constexpr std::array<const char *, 16> kLayerOutputs{"image",
                                                     "alpha",
                                                     "albedo",
                                                     "normal",
                                                     "depth",
                                                     "emission",
                                                     "diffuse_direct",
                                                     "diffuse_indirect",
                                                     "diffuse_color",
                                                     "glossy_direct",
                                                     "glossy_indirect",
                                                     "glossy_color",
                                                     "ao",
                                                     "mist",
                                                     "object_index",
                                                     "material_index"};
constexpr std::size_t kFirstAovOutput = 5;

std::string layer_output_list() {
    std::string out;
    for (const char *name : kLayerOutputs)
        out += (out.empty() ? "" : ", ") + std::string(name);
    return out;
}

// A table, not logic: one entry per node type.
// NOLINTNEXTLINE(readability-function-size)
const std::vector<Spec> &specs() {
    static const std::vector<Spec> table{
        {"render_layers",
         Kind::render_layers,
         {},
         "the render: outputs image, alpha, albedo, normal, depth and "
         "Blender's passes (emission, diffuse and glossy direct, indirect "
         "and colour, ao, mist, object_index, material_index)"},
        {"composite",
         Kind::composite,
         {{"input", Accepts::image, "the finished image"}},
         "the graph's result; exactly one"},
        {"rgb",
         Kind::rgb,
         {{"color", Accepts::color, "linear RGB"},
          {"alpha", Accepts::number, "default 1"}},
         "a constant colour over the whole frame"},
        {"image",
         Kind::image,
         {{"path", Accepts::path, "PNG, JPEG, HDR or EXR; relative to graph"},
          {"layer", Accepts::word, "EXR layer prefix; empty selects Combined"},
          {"color_space", Accepts::word, "auto, srgb, linear, data or ocio"},
          {"alpha_mode", Accepts::word,
           "auto, straight, premultiplied or ignore"},
          {"fit", Accepts::word, "stretch, contain or cover"},
          {"ocio_config", Accepts::path, "OCIO config for image decoding"},
          {"input_space", Accepts::word, "OCIO input color space"},
          {"working_space", Accepts::word, "OCIO destination; scene_linear"}},
         "an external image, decoded to scene-linear associated RGBA"},
        {"viewer",
         Kind::viewer,
         {{"input", Accepts::image, "image to inspect in the render view"}},
         "a selectable image preview, independent of Composite"},
        {"file_output",
         Kind::file_output,
         {{"input", Accepts::image, "image to write"},
          {"path", Accepts::path, "destination relative to graph; output.exr"},
          {"format", Accepts::word, "png8, png16, exr_half or exr_float"}},
         "writes only with the explicit File Outputs action"},
        {"cryptomatte",
         Kind::cryptomatte,
         {{"path", Accepts::path, "optional EXR; empty reads live render"},
          {"layer", Accepts::word, "object or material; default object"},
          {"selection", Accepts::word, "exact names separated by newlines"}},
         "extract coverage by names from Cryptomatte rank channels"},
        {"transform",
         Kind::transform,
         {{"input", Accepts::image, "image"},
          {"x", Accepts::number, "horizontal offset in pixels"},
          {"y", Accepts::number, "downward offset in pixels"},
          {"angle", Accepts::number, "clockwise degrees"},
          {"scale", Accepts::number, "uniform scale; default 1"}},
         "translate, rotate and scale about the image center"},
        {"scale",
         Kind::scale,
         {{"input", Accepts::image, "image"},
          {"x", Accepts::number, "horizontal scale; default 1"},
          {"y", Accepts::number, "vertical scale; default 1"}},
         "scale about the center on the render canvas; transparent outside"},
        {"crop",
         Kind::crop,
         {{"input", Accepts::image, "image"},
          {"min_x", Accepts::number, "left fraction; default 0"},
          {"min_y", Accepts::number, "top fraction; default 0"},
          {"max_x", Accepts::number, "right fraction; default 1"},
          {"max_y", Accepts::number, "bottom fraction; default 1"}},
         "mask outside a normalized rectangle; canvas dimensions stay fixed"},
        {"math",
         Kind::math,
         {{"a", Accepts::image_or_value, "first value or grayscale image"},
          {"b", Accepts::image_or_value, "second value; default 0"},
          {"operation", Accepts::word,
           "add, subtract, multiply, divide, power, minimum, maximum, "
           "less_than, greater_than, sine, cosine, absolute, sqrt"},
          {"clamp", Accepts::flag, "clamp result to 0..1; default false"}},
         "scalar math on straight red channels; opaque grayscale output"},
        {"z_combine",
         Kind::z_combine,
         {{"a", Accepts::image, "first image"},
          {"b", Accepts::image, "second image"},
          {"depth_a", Accepts::image_or_value, "first camera distance"},
          {"depth_b", Accepts::image_or_value, "second camera distance"}},
         "nearer image over farther image; image and depth outputs"},
        {"denoise",
         Kind::denoise,
         {{"input", Accepts::image, "noisy scene-linear image"},
          {"albedo", Accepts::image, "optional albedo guide"},
          {"normal", Accepts::image, "optional normal guide"}},
         "OpenImageDenoise with optional guides; reports unavailable runtime"},
        {"exposure",
         Kind::exposure,
         {{"input", Accepts::image, ""},
          {"stops", Accepts::number, "default 0"}},
         "multiplies by 2^stops"},
        {"brightness_contrast",
         Kind::brightness_contrast,
         {{"input", Accepts::image, ""},
          {"bright", Accepts::number, "added, default 0"},
          {"contrast", Accepts::number,
           "-1..1, a power curve about mid grey (0.18), default 0"}},
         "Blender's Bright/Contrast"},
        {"gamma",
         Kind::gamma,
         {{"input", Accepts::image, ""},
          {"gamma", Accepts::number, "power, default 1"}},
         "raises each channel to a power"},
        {"hue_saturation_value",
         Kind::hue_saturation_value,
         {{"input", Accepts::image, ""},
          {"hue", Accepts::number, "shift in degrees, default 0"},
          {"saturation", Accepts::number, "scale, default 1"},
          {"value", Accepts::number, "scale, default 1"},
          {"fac", Accepts::number, "0..1 blend with the input, default 1"}},
         "shifts hue, scales saturation and value"},
        {"color_balance",
         Kind::color_balance,
         {{"input", Accepts::image, ""},
          {"lift", Accepts::color, "raises the shadows, default [0,0,0]"},
          {"gamma", Accepts::color, "bends the midtones, default [1,1,1]"},
          {"gain", Accepts::color, "scales the highlights, default [1,1,1]"},
          {"fac", Accepts::number, "default 1"}},
         "lift / gamma / gain grading"},
        {"curves",
         Kind::curves,
         {{"input", Accepts::image, ""},
          {"points", Accepts::points,
           "[[x,y],...] for all channels, applied first"},
          {"r", Accepts::points, "red only"},
          {"g", Accepts::points, "green only"},
          {"b", Accepts::points, "blue only"},
          {"fac", Accepts::number, "default 1"}},
         "RGB curves, smooth through the points as Blender's are"},
        {"invert",
         Kind::invert,
         {{"input", Accepts::image, ""},
          {"fac", Accepts::number, "default 1"}},
         "1 - colour"},
        {"map_range",
         Kind::map_range,
         {{"input", Accepts::image, ""},
          {"from_min", Accepts::number, "default 0"},
          {"from_max", Accepts::number, "default 1"},
          {"to_min", Accepts::number, "default 0"},
          {"to_max", Accepts::number, "default 1"},
          {"clamp", Accepts::flag, "default true"}},
         "remaps values, e.g. depth into a 0..1 mask"},
        {"mix",
         Kind::mix,
         {{"a", Accepts::image_or_value, "the base"},
          {"b", Accepts::image_or_value, "laid over it"},
          {"fac", Accepts::image_or_value, "0..1, default 1"},
          {"blend", Accepts::word,
           "mix, add, subtract, multiply, screen, overlay, soft_light, "
           "difference, darken, lighten, divide; default mix"},
          {"clamp", Accepts::flag, "clamp to 0..1, default false"}},
         "blends b over a"},
        {"alpha_over",
         Kind::alpha_over,
         {{"input", Accepts::image, "the foreground"},
          {"background", Accepts::image_or_value, "image or colour"}},
         "puts the foreground over the background by its alpha"},
        {"blur",
         Kind::blur,
         {{"input", Accepts::image, ""},
          {"radius", Accepts::number,
           "Gaussian sigma, a fraction of the image height, default 0.01"}},
         "Gaussian blur"},
        {"sharpen",
         Kind::sharpen,
         {{"input", Accepts::image, ""},
          {"amount", Accepts::number, "default 0.5"},
          {"radius", Accepts::number,
           "a fraction of the image height, default 0.002"}},
         "unsharp mask"},
        {"glare",
         Kind::glare,
         {{"input", Accepts::image, ""},
          {"mode", Accepts::word, "bloom, fog_glow or streaks; default bloom"},
          {"threshold", Accepts::number,
           "brightness the glow starts from, default 1"},
          {"size", Accepts::number,
           "spread, a fraction of the image height, default 0.05"},
          {"strength", Accepts::number, "default 0.5"},
          {"streaks", Accepts::number, "streaks mode: how many, default 4"},
          {"angle", Accepts::number, "streaks mode: degrees, default 45"}},
         "glow around highlights"},
        {"lens_distortion",
         Kind::lens_distortion,
         {{"input", Accepts::image, ""},
          {"distortion", Accepts::number,
           "-0.5..0.5, positive is barrel, default 0"},
          {"dispersion", Accepts::number,
           "chromatic aberration, 0..0.1, default 0"}},
         "barrel or pincushion distortion and colour fringing"},
        {"vignette",
         Kind::vignette,
         {{"input", Accepts::image, ""},
          {"amount", Accepts::number, "how dark the edges get, default 0.3"},
          {"radius", Accepts::number,
           "where darkening starts, 0..1.5 from the centre, default 0.75"},
          {"softness", Accepts::number, "default 0.5"},
          {"roundness", Accepts::number,
           "1 a circle, 0 the frame's own shape; default 1"}},
         "darkens toward the edges"},
        {"defocus",
         Kind::defocus,
         {{"input", Accepts::image, ""},
          {"depth", Accepts::image, "default: the render's depth"},
          {"focus", Accepts::number,
           "distance in focus, default the depth at the centre"},
          {"range", Accepts::number,
           "distance from focus to full blur, default 1"},
          {"max_blur", Accepts::number,
           "a fraction of the image height, default 0.01"}},
         "depth of field from the depth pass"},
        {"film_grain",
         Kind::film_grain,
         {{"input", Accepts::image, ""},
          {"amount", Accepts::number, "default 0.02"},
          {"seed", Accepts::number, "default 0"}},
         "monochrome noise"},
        {"id_mask",
         Kind::id_mask,
         {{"input", Accepts::image, "an index pass"},
          {"index", Accepts::number, "the index to keep, default 0"},
          {"anti_aliasing", Accepts::flag, "soften the edges, default false"}},
         "Blender's ID Mask: 1 where the index pass is `index`, 0 elsewhere"},
    };
    return table;
}

const Spec *find_spec(std::string_view name) {
    for (const auto &spec : specs())
        if (name == spec.name)
            return &spec;
    return nullptr;
}

// The mix node's blend modes, each on one channel of a (the base) and b.
using BlendFn = float (*)(float, float);
struct BlendMode {
    const char *name;
    BlendFn fn;
};
constexpr std::array<BlendMode, 11> kBlendModes{{
    {"mix", [](float, float b) { return b; }},
    {"add", [](float a, float b) { return a + b; }},
    {"subtract", [](float a, float b) { return a - b; }},
    {"multiply", [](float a, float b) { return a * b; }},
    {"screen", [](float a, float b) { return 1.F - (1.F - a) * (1.F - b); }},
    {"overlay",
     [](float a, float b) {
         return a < 0.5F ? 2.F * a * b : 1.F - 2.F * (1.F - a) * (1.F - b);
     }},
    {"soft_light",
     [](float a, float b) { return (1.F - 2.F * b) * a * a + 2.F * b * a; }},
    {"difference", [](float a, float b) { return std::abs(a - b); }},
    {"darken", [](float a, float b) { return std::min(a, b); }},
    {"lighten", [](float a, float b) { return std::max(a, b); }},
    {"divide", [](float a, float b) { return b != 0.F ? a / b : 0.F; }},
}};

BlendFn blend_of(std::string_view name) {
    for (const auto &mode : kBlendModes)
        if (name == mode.name)
            return mode.fn;
    return nullptr;
}

} // namespace

struct Ref {
    std::size_t node{};
    std::size_t output{};
};

using Constant = std::array<float, 4>;

struct Graph::Node {
    std::string name;
    Kind kind{};
    std::map<std::string, json::Value, std::less<>> values;
    std::map<std::string, Ref, std::less<>> images;
    std::map<std::string, Constant, std::less<>> constants;
    std::shared_ptr<const Image> loaded;
    std::shared_ptr<const CryptoImage> crypto;
};

Graph::Graph() = default;
Graph::Graph(const Graph &) = default;
Graph::Graph(Graph &&) noexcept = default;
Graph &Graph::operator=(const Graph &) = default;
Graph &Graph::operator=(Graph &&) noexcept = default;
Graph::~Graph() = default;

namespace {

[[noreturn]] void fail(const std::string &node, const std::string &message) {
    throw std::invalid_argument("compositor node \"" + node +
                                "\": " + message);
}

std::optional<Constant> constant_of(const json::Value &v) {
    if (v.kind == json::Kind::number) {
        const auto f = static_cast<float>(v.number);
        return Constant{f, f, f, 1.F};
    }
    if (v.kind == json::Kind::array &&
        (v.items.size() == 3 || v.items.size() == 4) &&
        std::all_of(v.items.begin(), v.items.end(), [](const auto &item) {
            return item.kind == json::Kind::number;
        })) {
        Constant c{0.F, 0.F, 0.F, 1.F};
        for (std::size_t i = 0; i < v.items.size(); ++i)
            c[i] = static_cast<float>(v.items[i].number);
        return c;
    }
    return std::nullopt;
}

bool points_ok(const json::Value &v) {
    return v.kind == json::Kind::array && v.items.size() >= 2 &&
           std::all_of(v.items.begin(), v.items.end(), [](const auto &p) {
               return p.kind == json::Kind::array && p.items.size() == 2 &&
                      p.items[0].kind == json::Kind::number &&
                      p.items[1].kind == json::Kind::number;
           });
}

// The graph as read so far: each node's name, spec and body, by position.
struct Reading {
    struct Entry {
        std::string name;
        const Spec *spec;
        const json::Value *body;
    };
    std::vector<Entry> entries;
    std::map<std::string, std::size_t, std::less<>> index;
    std::optional<std::size_t> layers;
};

Reading read_entries(const json::Value &nodes) {
    Reading r;
    for (const auto &[name, body] : nodes.members) {
        if (body.kind != json::Kind::object)
            fail(name, "must be an object with a \"type\"");
        const auto *type = body.get("type");
        if (type == nullptr || type->kind != json::Kind::string)
            fail(name, "has no \"type\"");
        const auto *spec = find_spec(type->text);
        if (spec == nullptr)
            fail(name, "unknown type \"" + type->text +
                           "\"; the types are:\n" + describe_nodes());
        if (!r.index.emplace(name, r.entries.size()).second)
            fail(name, "is named twice");
        if (spec->kind == Kind::render_layers && !r.layers)
            r.layers = r.entries.size();
        r.entries.push_back({name, spec, &body});
    }
    return r;
}

// Where a link's node name ends: at its last ':' (as the World editor
// writes links), or else at a '.' -- unless the whole text names a node, as
// an editor's "Glare.001" does.
std::size_t link_split(const Reading &r, const std::string &text) {
    if (const auto colon = text.rfind(':'); colon != std::string::npos)
        return colon;
    if (r.index.contains(text))
        return std::string::npos;
    return text.rfind('.');
}

// "node", "node:output" or "node.output" to a node's position and output.
Ref resolve(const Reading &r, const std::string &node,
            const std::string &text) {
    const auto dot = link_split(r, text);
    const std::string target = text.substr(0, dot);
    const auto at = r.index.find(target);
    if (at == r.index.end())
        fail(node, "input \"" + text + "\" names no node");
    Ref ref{at->second, 0};
    if (dot == std::string::npos)
        return ref;
    const std::string output = text.substr(dot + 1);
    if ((r.entries[at->second].spec->kind == Kind::image &&
         output == "alpha") ||
        (r.entries[at->second].spec->kind == Kind::z_combine &&
         output == "depth")) {
        ref.output = 1;
        return ref;
    }
    if (r.entries[at->second].spec->kind != Kind::render_layers) {
        if (output != "image")
            fail(node, "\"" + target + "\" has only the output \"image\"");
        return ref;
    }
    const auto found =
        std::find(kLayerOutputs.begin(), kLayerOutputs.end(), output);
    if (found == kLayerOutputs.end())
        fail(node, "\"" + target + "\" has no output \"" + output + "\" (" +
                       layer_output_list() + ")");
    ref.output = static_cast<std::size_t>(found - kLayerOutputs.begin());
    return ref;
}

const Param &param_of(const std::string &node, const Spec &spec,
                      const std::string &key) {
    const auto param =
        std::find_if(spec.params.begin(), spec.params.end(),
                     [&](const Param &p) { return key == p.name; });
    if (param != spec.params.end())
        return *param;
    std::string known;
    for (const auto &p : spec.params)
        known += (known.empty() ? "" : ", ") + std::string(p.name);
    fail(node, "unknown parameter \"" + key + "\" for " + spec.name +
                   " (it takes: " + (known.empty() ? "nothing" : known) + ")");
}

json::Kind scalar_kind(Accepts accepts) {
    return accepts == Accepts::number ? json::Kind::number
           : accepts == Accepts::flag ? json::Kind::boolean
                                      : json::Kind::string;
}
const char *scalar_name(Accepts accepts) {
    return accepts == Accepts::number ? "a number"
           : accepts == Accepts::flag ? "true or false"
                                      : "a word";
}

// Checks one parameter's value against what it accepts and files it.
void read_param(const Reading &r, Graph::Node &node, const Param &param,
                const std::string &key, const json::Value &value) {
    const auto wrong = [&](const char *what) {
        fail(node.name, "\"" + key + "\" must be " + what);
    };
    const auto kind = value.kind;
    const auto finite_numbers = [&](const auto &self,
                                    const json::Value &v) -> bool {
        if (v.kind == json::Kind::number)
            return std::isfinite(v.number) &&
                   std::abs(v.number) <= std::numeric_limits<float>::max();
        return std::all_of(v.items.begin(), v.items.end(),
                           [&](const auto &item) { return self(self, item); });
    };
    if (!finite_numbers(finite_numbers, value))
        wrong("finite numbers within the float range");
    switch (param.accepts) {
    case Accepts::number:
    case Accepts::flag:
    case Accepts::word:
    case Accepts::path:
        // An editor writes a flag as the word it shows.
        if (param.accepts == Accepts::flag && kind == json::Kind::string &&
            (value.text == "true" || value.text == "false")) {
            node.values.emplace(key, json::Value::of(value.text == "true"));
            return;
        }
        if (kind != scalar_kind(param.accepts))
            wrong(scalar_name(param.accepts));
        node.values.emplace(key, value);
        return;
    case Accepts::points:
        if (!points_ok(value))
            wrong("a list of at least two [x, y] points");
        node.values.emplace(key, value);
        return;
    case Accepts::color: {
        const auto c = constant_of(value);
        if (kind != json::Kind::array || !c)
            wrong("[r, g, b]");
        else
            node.constants.emplace(key, *c);
        return;
    }
    case Accepts::image:
        if (kind != json::Kind::string)
            wrong("the name of a node, as \"node\" or \"node.output\"");
        node.images.emplace(key, resolve(r, node.name, value.text));
        return;
    case Accepts::image_or_value:
        if (kind == json::Kind::string)
            node.images.emplace(key, resolve(r, node.name, value.text));
        else if (const auto c = constant_of(value))
            node.constants.emplace(key, *c);
        else
            wrong("a node name, a number or [r, g, b]");
        return;
    }
}

bool one_of(const std::string &word, std::initializer_list<const char *> ok) {
    return std::any_of(ok.begin(), ok.end(),
                       [&](const char *w) { return word == w; });
}

// What a node needs beyond well-formed parameters: its inputs, and a word
// from its list.
void check_node(const Reading &r, Graph::Node &node) {
    const auto check = [&](const char *key,
                           std::initializer_list<const char *> choices) {
        const auto i = node.values.find(key);
        if (i != node.values.end() && !one_of(i->second.text, choices))
            fail(node.name,
                 std::string("unknown ") + key + ": " + i->second.text);
    };
    if (node.kind == Kind::cryptomatte)
        check("layer", {"object", "material"});
    if (node.kind == Kind::image) {
        check("color_space", {"auto", "srgb", "linear", "data", "ocio"});
        check("alpha_mode", {"auto", "straight", "premultiplied", "ignore"});
        check("fit", {"stretch", "contain", "cover"});
    }
    if (node.kind == Kind::math)
        check("operation", {"add", "subtract", "multiply", "divide", "power",
                            "minimum", "maximum", "less_than", "greater_than",
                            "sine", "cosine", "absolute", "sqrt"});
    if (node.kind == Kind::file_output)
        check("format", {"png8", "png16", "exr_half", "exr_float"});
    const auto has = [&](const char *key) {
        return node.images.contains(key) || node.constants.contains(key);
    };
    // As in Blender, an image input left unlinked is transparent black, so
    // a node stands alone while it is being wired up in the editor.
    if (node.kind == Kind::mix) {
        if (!has("a"))
            node.constants.emplace("a", Constant{0.F, 0.F, 0.F, 0.F});
        if (!has("b"))
            node.constants.emplace("b", Constant{0.F, 0.F, 0.F, 0.F});
    }
    if (node.kind == Kind::defocus && !node.images.contains("depth")) {
        if (!r.layers)
            fail(node.name, "needs a \"depth\", or a render_layers node");
        node.images.emplace("depth", Ref{*r.layers, 4});
    }
    const auto word =
        node.values.find(node.kind == Kind::mix ? "blend" : "mode");
    if (word == node.values.end())
        return;
    if (node.kind == Kind::mix && blend_of(word->second.text) == nullptr)
        fail(node.name, "unknown blend \"" + word->second.text + "\"");
    if (node.kind == Kind::glare &&
        !one_of(word->second.text, {"bloom", "fog_glow", "streaks"}))
        fail(node.name, "unknown glare mode \"" + word->second.text +
                            "\" (bloom, fog_glow, streaks)");
}

Graph::Node read_node(const Reading &r, const Reading::Entry &entry) {
    Graph::Node node;
    node.name = entry.name;
    node.kind = entry.spec->kind;
    // "hide" is the editor's: a node drawn collapsed.
    for (const auto &[key, value] : entry.body->members)
        if (key != "type" && key != "hide")
            read_param(r, node, param_of(entry.name, *entry.spec, key), key,
                       value);
    check_node(r, node);
    return node;
}

void load_image_node(Graph::Node &node, const std::filesystem::path &folder) {
    if (node.kind != Kind::image && node.kind != Kind::cryptomatte)
        return;
    const auto word = [&](const char *key, const char *fallback) {
        const auto i = node.values.find(key);
        return i == node.values.end() ? std::string(fallback) : i->second.text;
    };
    const auto path = word("path", "");
    if (path.empty())
        return;
    io::ImageSource source;
    source.path = std::filesystem::path(path);
    if (source.path.is_relative())
        source.path = folder / source.path;
    if (node.kind == Kind::cryptomatte) {
        try {
            node.crypto = std::make_shared<const CryptoImage>(
                read_crypto_exr(source.path));
        } catch (const std::exception &e) {
            fail(node.name, e.what());
        }
        return;
    }
    source.layer = word("layer", "");
    source.color_space = word("color_space", "auto");
    source.alpha_mode = word("alpha_mode", "auto");
    source.color.config = word("ocio_config", "");
    if (!source.color.config.empty() &&
        std::filesystem::path(source.color.config).is_relative())
        source.color.config = (folder / source.color.config).string();
    source.color.input_space = word("input_space", "scene_linear");
    source.working_space = word("working_space", "scene_linear");
    try {
        node.loaded = std::make_shared<const Image>(io::load_image(source));
    } catch (const std::exception &e) {
        fail(node.name, e.what());
    }
}

// The nodes reordered so each follows its inputs, the references
// renumbered to match; a node met again while its inputs are being placed
// is on a cycle.
Graph order(std::vector<Graph::Node> nodes, std::size_t output) {
    std::vector<std::size_t> placed;
    std::vector<int> state(nodes.size(), 0); // 0 new, 1 visiting, 2 placed
    const auto visit = [&](auto &&self, std::size_t n) -> void {
        if (state[n] == 2)
            return;
        if (state[n] == 1)
            fail(nodes[n].name, "is part of a cycle");
        state[n] = 1;
        for (const auto &[key, ref] : nodes[n].images)
            self(self, ref.node);
        state[n] = 2;
        placed.push_back(n);
    };
    for (std::size_t n = 0; n < nodes.size(); ++n)
        visit(visit, n);
    std::vector<std::size_t> position(nodes.size());
    for (std::size_t i = 0; i < placed.size(); ++i)
        position[placed[i]] = i;
    Graph graph;
    graph.nodes.reserve(placed.size());
    for (const auto n : placed) {
        auto node = std::move(nodes[n]);
        for (auto &[key, ref] : node.images)
            ref.node = position[ref.node];
        graph.nodes.push_back(std::move(node));
    }
    graph.output = position[output];
    return graph;
}

} // namespace

namespace {

bool is_link_param(const Spec &spec, const std::string &key) {
    return std::any_of(
        spec.params.begin(), spec.params.end(), [&](const Param &p) {
            return key == p.name && (p.accepts == Accepts::image ||
                                     p.accepts == Accepts::image_or_value);
        });
}

// The nodes with every muted node and reroute taken out, as the World
// editor's are: what read one reads its first linked input, or, when it has
// none, is left unlinked. Empty when there is nothing to take out.
// NOLINTNEXTLINE(readability-function-size)
std::optional<json::Value> bypass(const json::Value *nodes) {
    if (nodes == nullptr || nodes->kind != json::Kind::object)
        return std::nullopt;
    std::map<std::string, std::optional<std::string>, std::less<>> through;
    for (const auto &[name, body] : nodes->members) {
        if (body.kind != json::Kind::object)
            continue;
        const auto *type = body.get("type");
        const auto *mute = body.get("mute");
        const bool reroute = type != nullptr &&
                             type->kind == json::Kind::string &&
                             type->text == "reroute";
        const bool muted = mute != nullptr &&
                           mute->kind == json::Kind::boolean && mute->boolean;
        if (!reroute && !muted)
            continue;
        const auto *spec =
            type != nullptr && !reroute ? find_spec(type->text) : nullptr;
        std::optional<std::string> first;
        for (const auto &[key, value] : body.members)
            if (value.kind == json::Kind::string &&
                (reroute ? key == "input"
                         : spec != nullptr && is_link_param(*spec, key))) {
                first = value.text;
                break;
            }
        through.emplace(name, first);
    }
    if (through.empty())
        return std::nullopt;
    // A link's node, without its output.
    const auto target = [&](const std::string &link) {
        if (through.contains(link) || nodes->get(link) != nullptr)
            return link;
        const auto at = link.find_last_of(":.");
        return at == std::string::npos ? link : link.substr(0, at);
    };
    const auto follow = [&](std::string link) -> std::optional<std::string> {
        for (std::size_t hops = 0; hops <= through.size(); ++hops) {
            const auto found = through.find(target(link));
            if (found == through.end())
                return link;
            if (!found->second)
                return std::nullopt;
            link = *found->second;
        }
        return std::nullopt; // reroutes in a ring
    };
    auto out = json::Value::object();
    for (const auto &[name, body] : nodes->members) {
        if (through.contains(name))
            continue;
        json::Value copy = body;
        copy.members.clear();
        const auto *type = body.get("type");
        const auto *spec = type != nullptr && type->kind == json::Kind::string
                               ? find_spec(type->text)
                               : nullptr;
        for (const auto &[key, value] : body.members) {
            if (key == "mute")
                continue;
            if (value.kind == json::Kind::string && spec != nullptr &&
                is_link_param(*spec, key)) {
                if (const auto link = follow(value.text))
                    copy.members.emplace_back(key, json::Value::of(*link));
                continue;
            }
            copy.members.push_back({key, value});
        }
        out.members.push_back({name, std::move(copy)});
    }
    return out;
}

} // namespace

Graph parse_graph(std::string_view text, const std::filesystem::path &folder) {
    auto doc = json::parse(text, "compositor graph");
    if (doc.kind != json::Kind::object)
        throw std::invalid_argument("compositor graph: not a JSON object");
    // "layout" and "frames" are where the editor draws the nodes.
    for (const auto &[key, value] : doc.members)
        if (!one_of(key, {"nodes", "format", "version", "notes", "layout",
                          "frames", "groups"}))
            throw std::invalid_argument("compositor graph: unknown key \"" +
                                        key + "\"");
    for (auto &[doc_key, groups] : doc.members) {
        if (doc_key != "groups")
            continue;
        if (groups.kind != json::Kind::object)
            throw std::invalid_argument("compositor groups must be an object");
        for (auto &[name, group] : groups.members)
            for (auto &[part, group_nodes] : group.members)
                if (part == "nodes")
                    if (const auto cleaned = bypass(&group_nodes))
                        group_nodes = *cleaned;
    }
    doc = world::flatten_groups(doc, node_params, true);
    const auto bypassed = bypass(doc.get("nodes"));
    const auto *nodes = bypassed ? &*bypassed : doc.get("nodes");
    if (nodes == nullptr || nodes->kind != json::Kind::object ||
        nodes->members.empty())
        throw std::invalid_argument(
            "compositor graph: \"nodes\" must be an object of named nodes");
    // Names first, so an input may name a node declared after it.
    const Reading r = read_entries(*nodes);
    if (r.entries.size() > 4096)
        throw std::length_error("compositor graph exceeds 4096 nodes");
    const auto base = folder.empty() ? std::filesystem::current_path()
                                     : std::filesystem::absolute(folder);
    std::vector<Graph::Node> parsed;
    parsed.reserve(r.entries.size());
    std::size_t outputs = 0, output = 0;
    for (std::size_t i = 0; i < r.entries.size(); ++i) {
        parsed.push_back(read_node(r, r.entries[i]));
        load_image_node(parsed.back(), base);
        if (parsed.back().kind == Kind::composite) {
            if (++outputs > 1)
                fail(parsed.back().name,
                     "is a second Composite node; a graph has one");
            output = i;
        }
    }
    if (outputs == 0)
        throw std::invalid_argument(
            "compositor graph: no node of type \"composite\"");
    auto graph = order(std::move(parsed), output);
    graph.folder = base;
    return graph;
}

namespace {

world::ParamKind param_kind(Accepts accepts) {
    switch (accepts) {
    case Accepts::number:
        return world::ParamKind::number;
    case Accepts::color:
        return world::ParamKind::color;
    case Accepts::points:
        return world::ParamKind::curve;
    case Accepts::image:
        return world::ParamKind::field;
    case Accepts::image_or_value:
        return world::ParamKind::field_or_value;
    case Accepts::path:
        return world::ParamKind::path;
    default:
        return world::ParamKind::word;
    }
}

} // namespace

std::vector<std::string> node_types() {
    std::vector<std::string> out;
    for (const auto &spec : specs())
        out.emplace_back(spec.name);
    return out;
}

std::vector<world::ParamInfo> node_params(std::string_view type) {
    std::vector<world::ParamInfo> out;
    if (type == "reroute") {
        out.push_back(
            {"input", world::ParamKind::field, "", world::Socket::color});
        return out;
    }
    if (const auto *spec = find_spec(std::string(type)))
        for (const auto &p : spec->params)
            out.push_back({p.name, param_kind(p.accepts), p.help,
                           p.accepts == Accepts::image ||
                                   p.accepts == Accepts::image_or_value ||
                                   p.accepts == Accepts::color
                               ? world::Socket::color
                               : world::Socket::value});
    return out;
}

std::vector<world::OutputInfo> node_outputs(std::string_view type) {
    using world::Socket;
    if (type == "composite")
        return {};
    if (type == "viewer" || type == "file_output")
        return {};
    if (type == "z_combine")
        return {{"image", "Image", Socket::color, "depth-composited image"},
                {"depth", "Depth", Socket::value, "nearest visible distance"}};
    if (type == "image")
        return {{"image", "Image", Socket::color, "scene-linear image"},
                {"alpha", "Alpha", Socket::value, "coverage"}};
    if (type == "render_layers")
        return {{"image", "Image", Socket::color, "the combined render"},
                {"alpha", "Alpha", Socket::value, "coverage"},
                {"albedo", "Albedo", Socket::color,
                 "surface colour without lighting"},
                {"normal", "Normal", Socket::vector, "-1..1"},
                {"depth", "Depth", Socket::value, "distance from the camera"},
                {"emission", "Emit", Socket::color, "light the surfaces give"},
                {"diffuse_direct", "Diffuse Direct", Socket::color,
                 "light from the lights, over the diffuse colour"},
                {"diffuse_indirect", "Diffuse Indirect", Socket::color,
                 "bounced light, over the diffuse colour"},
                {"diffuse_color", "Diffuse Color", Socket::color, ""},
                {"glossy_direct", "Glossy Direct", Socket::color,
                 "reflected lights, over the glossy colour"},
                {"glossy_indirect", "Glossy Indirect", Socket::color,
                 "reflected surroundings, over the glossy colour"},
                {"glossy_color", "Glossy Color", Socket::color, ""},
                {"ao", "AO", Socket::color, "ambient occlusion, 1 open"},
                {"mist", "Mist", Socket::value, "0 near, 1 far"},
                {"object_index", "IndexOB", Socket::value,
                 "the object's number, from 1"},
                {"material_index", "IndexMA", Socket::value,
                 "the material's number, from 1"}};
    if (type == "reroute" || find_spec(std::string(type)) != nullptr)
        return {{"image", "Image", Socket::color, ""}};
    return {};
}

std::string node_doc(std::string_view type) {
    if (type == "reroute")
        return "passes its input on: a bend in a link";
    const auto *spec = find_spec(std::string(type));
    return spec != nullptr ? spec->help : "";
}

std::vector<std::string> word_choices(std::string_view type,
                                      std::string_view key) {
    const auto *spec = find_spec(std::string(type));
    if (spec == nullptr)
        return {};
    for (const auto &p : spec->params)
        if (key == p.name) {
            if (p.accepts == Accepts::flag)
                return {"true", "false"};
            if (type == "cryptomatte" && key == "layer")
                return {"object", "material"};
            if (type == "math" && key == "operation")
                return {"add",          "subtract", "multiply", "divide",
                        "power",        "minimum",  "maximum",  "less_than",
                        "greater_than", "sine",     "cosine",   "absolute",
                        "sqrt"};
            if (key == "blend")
                return {"mix",    "add",     "subtract",   "multiply",
                        "screen", "overlay", "soft_light", "difference",
                        "darken", "lighten", "divide"};
            if (key == "mode")
                return {"bloom", "fog_glow", "streaks"};
            if (type == "image" && key == "color_space")
                return {"auto", "srgb", "linear", "data", "ocio"};
            if (type == "image" && key == "alpha_mode")
                return {"auto", "straight", "premultiplied", "ignore"};
            if (type == "image" && key == "fit")
                return {"stretch", "contain", "cover"};
            if (type == "file_output" && key == "format")
                return {"png8", "png16", "exr_half", "exr_float"};
        }
    return {};
}

std::string describe_nodes() {
    std::string out;
    for (const auto &spec : specs()) {
        out += "  ";
        out += spec.name;
        out += " -- ";
        out += spec.help;
        out += '\n';
        for (const auto &p : spec.params) {
            out += "      ";
            out += p.name;
            if (*p.help != '\0') {
                out += ": ";
                out += p.help;
            }
            out += '\n';
        }
    }
    return out;
}

// --- running ------------------------------------------------------------

namespace {

struct Frame {
    std::uint32_t width{}, height{};
    [[nodiscard]] std::size_t pixels() const {
        return static_cast<std::size_t>(width) * height;
    }
    // Pixel i's centre in pixels, x then y.
    [[nodiscard]] std::array<float, 2> centre(std::size_t i) const {
        const std::size_t row = i / width;
        const std::size_t column = i - row * width;
        return {static_cast<float>(column) + 0.5F,
                static_cast<float>(row) + 0.5F};
    }
};

Image blank(const Frame &f) {
    return {f.width, f.height, std::vector<float>(f.pixels() * 4, 0.F)};
}

// Runs body(pixel index) over every pixel, in parallel blocks of rows.
template <class Body> void each_pixel(const Frame &f, Body &&body) {
    detail::parallel_for(f.height, 8, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin * f.width; i < end * f.width; ++i)
            body(i);
    });
}

// Pixel i's colour unpremultiplied, with its alpha; and the way back.
struct Pixel {
    float r{}, g{}, b{}, a{};
};
Pixel straight(const Image &img, std::size_t i) {
    const float *p = &img.rgba[i * 4];
    const float a = p[3];
    if (!(a > 1e-6F))
        return {p[0], p[1], p[2], a};
    const float inv = 1.F / a;
    return {p[0] * inv, p[1] * inv, p[2] * inv, a};
}
void store(Image &img, std::size_t i, Pixel p) {
    float *q = &img.rgba[i * 4];
    const float a = p.a > 1e-6F ? p.a : 1.F;
    q[0] = p.r * a;
    q[1] = p.g * a;
    q[2] = p.b * a;
    q[3] = p.a;
}

// A per-pixel colour operation on unpremultiplied colour, blended with the
// input by `fac`.
template <class Op>
Image color_op(const Image &in, const Frame &f, float fac, Op &&op) {
    Image out = blank(f);
    each_pixel(f, [&](std::size_t i) {
        const Pixel p = straight(in, i);
        Pixel q = op(p);
        q.r = p.r + (q.r - p.r) * fac;
        q.g = p.g + (q.g - p.g) * fac;
        q.b = p.b + (q.b - p.b) * fac;
        q.a = p.a;
        store(out, i, q);
    });
    return out;
}

// The same function on R, G and B.
template <class Fn> Pixel each_channel(Pixel p, Fn &&fn) {
    return {fn(p.r), fn(p.g), fn(p.b), p.a};
}

// Three box blurs approximate a Gaussian of `sigma` pixels (Kovesi 2010);
// each runs as a sliding sum, so the cost does not grow with the radius.
std::array<int, 3> box_radii(float sigma) {
    const float ideal = std::sqrt(12.F * sigma * sigma / 3.F + 1.F);
    int lower = static_cast<int>(std::floor(ideal));
    if (lower % 2 == 0)
        --lower;
    const int upper = lower + 2;
    const auto wl = static_cast<float>(lower);
    const float m = (12.F * sigma * sigma - 3.F * wl * wl - 12.F * wl - 9.F) /
                    (-4.F * wl - 4.F);
    const int below = static_cast<int>(std::lround(m));
    std::array<int, 3> radii{};
    for (int i = 0; i < 3; ++i)
        radii[static_cast<std::size_t>(i)] =
            ((i < below ? lower : upper) - 1) / 2;
    return radii;
}

// One line of a box pass: a row when `horizontal`, else a column.
struct BoxLine {
    const std::vector<float> &src;
    std::vector<float> &dst;
    const Frame &f;
    int radius;
    bool horizontal;
    void run(std::size_t line) const {
        const auto length = static_cast<int>(horizontal ? f.width : f.height);
        const auto at = [&](int k) {
            const auto u =
                static_cast<std::size_t>(std::clamp(k, 0, length - 1));
            return (horizontal ? line * f.width + u : u * f.width + line) * 4;
        };
        const float inv = 1.F / static_cast<float>(2 * radius + 1);
        std::array<float, 4> sum{};
        for (int k = -radius; k <= radius; ++k)
            add(sum, at(k), 1.F);
        for (int k = 0; k < length; ++k) {
            const auto out = at(k);
            for (std::size_t c = 0; c < 4; ++c)
                dst[out + c] = sum[c] * inv;
            add(sum, at(k + radius + 1), 1.F);
            add(sum, at(k - radius), -1.F);
        }
    }
    void add(std::array<float, 4> &sum, std::size_t at, float sign) const {
        for (std::size_t c = 0; c < 4; ++c)
            sum[c] += sign * src[at + c];
    }
};

Image gaussian(const Image &in, const Frame &f, float sigma) {
    if (!(sigma > 0.25F))
        return in;
    Image out = in;
    std::vector<float> scratch(in.rgba.size());
    for (const int r : box_radii(sigma)) {
        if (r <= 0)
            continue;
        for (const bool horizontal : {true, false}) {
            const auto &src = horizontal ? out.rgba : scratch;
            auto &dst = horizontal ? scratch : out.rgba;
            const BoxLine pass{src, dst, f, r, horizontal};
            detail::parallel_for(horizontal ? f.height : f.width, 4,
                                 [&](std::size_t begin, std::size_t end) {
                                     for (auto l = begin; l < end; ++l)
                                         pass.run(l);
                                 });
        }
    }
    return out;
}

// Bilinear sample of premultiplied RGBA at a point in pixels, clamped.
std::array<float, 4> sample(const Image &img, const Frame &f,
                            std::array<float, 2> at) {
    const float x =
        std::clamp(at[0] - 0.5F, 0.F, static_cast<float>(f.width - 1));
    const float y =
        std::clamp(at[1] - 0.5F, 0.F, static_cast<float>(f.height - 1));
    const auto x0 = static_cast<std::size_t>(x);
    const auto y0 = static_cast<std::size_t>(y);
    const auto x1 = std::min<std::size_t>(x0 + 1, f.width - 1);
    const auto y1 = std::min<std::size_t>(y0 + 1, f.height - 1);
    const float tx = x - static_cast<float>(x0);
    const float ty = y - static_cast<float>(y0);
    const auto px = [&](std::size_t xx, std::size_t yy, std::size_t c) {
        return img.rgba[(yy * f.width + xx) * 4 + c];
    };
    std::array<float, 4> out{};
    for (std::size_t c = 0; c < 4; ++c) {
        const float top = px(x0, y0, c) + (px(x1, y0, c) - px(x0, y0, c)) * tx;
        const float bottom =
            px(x0, y1, c) + (px(x1, y1, c) - px(x0, y1, c)) * tx;
        out[c] = top + (bottom - top) * ty;
    }
    return out;
}

// Straight lines between the points, flat beyond the ends.
using Curve = std::vector<std::array<float, 2>>;
Curve curve_of(const json::Value &points) {
    Curve p;
    p.reserve(points.items.size());
    for (const auto &item : points.items)
        p.push_back({static_cast<float>(item.items[0].number),
                     static_cast<float>(item.items[1].number)});
    std::sort(p.begin(), p.end());
    return p;
}
// Blender's curves: smooth through the points (auto handles), flat past
// the ends -- the World graph's RGB Curves, so both editors' widgets agree.
float curve_at(const Curve &p, float x) { return world::curve_at(p, x); }

// Hue 0..1, saturation, value.
std::array<float, 3> to_hsv(std::array<float, 3> rgb) {
    const auto [r, g, b] = rgb;
    const float hi = std::max({r, g, b});
    const float d = hi - std::min({r, g, b});
    const float s = hi > 0.F ? d / hi : 0.F;
    if (!(d > 0.F))
        return {0.F, s, hi};
    float h = hi == r   ? std::fmod((g - b) / d, 6.F)
              : hi == g ? (b - r) / d + 2.F
                        : (r - g) / d + 4.F;
    h /= 6.F;
    return {h < 0.F ? h + 1.F : h, s, hi};
}
std::array<float, 3> to_rgb(std::array<float, 3> hsv) {
    const float h = (hsv[0] - std::floor(hsv[0])) * 6.F;
    const float c = hsv[2] * hsv[1];
    const float x = c * (1.F - std::abs(std::fmod(h, 2.F) - 1.F));
    const float m = hsv[2] - c;
    const std::array<std::array<float, 3>, 6> sectors{{{c, x, 0.F},
                                                       {x, c, 0.F},
                                                       {0.F, c, x},
                                                       {0.F, x, c},
                                                       {x, 0.F, c},
                                                       {c, 0.F, x}}};
    const auto &k =
        sectors[static_cast<std::size_t>(std::min(static_cast<int>(h), 5))];
    return {k[0] + m, k[1] + m, k[2] + m};
}

// A hash of a pixel and seed to -1..1, the same on every run.
float noise(std::size_t pixel, std::uint32_t seed) {
    auto h =
        static_cast<std::uint32_t>(pixel * 2654435761U) ^ (seed * 2246822519U);
    h = (h ^ (h >> 13U)) * 1274126177U;
    h ^= h >> 16U;
    return static_cast<float>(h & 0xFFFFFFU) / static_cast<float>(0x7FFFFF) -
           1.F;
}

// What is brighter than `threshold`, with a soft knee so the glow does not
// switch on at an edge; alpha zero, as glow covers nothing.
Image highlights(const Image &in, const Frame &f, float threshold) {
    Image bright = blank(f);
    const float knee = threshold * 0.5F;
    each_pixel(f, [&](std::size_t i) {
        const Pixel p = straight(in, i);
        const float lum = 0.2126F * p.r + 0.7152F * p.g + 0.0722F * p.b;
        const float over = std::clamp(lum - threshold + knee, 0.F, 2.F * knee);
        const float soft = over * over / (4.F * knee + 1e-5F);
        const float weight = std::clamp(
            std::max(soft, lum - threshold) / std::max(lum, 1e-5F), 0.F, 1.F);
        for (std::size_t c = 0; c < 3; ++c)
            bright.rgba[i * 4 + c] = in.rgba[i * 4 + c] * weight;
    });
    return bright;
}

// Bloom: the highlights spread at four radii up to `size`, the near ones
// strongest; fog glow reaches twice as far and favours the far ones.
Image bloom(const Image &bright, const Frame &f, float size, bool fog) {
    Image glow = blank(f);
    const std::array<float, 4> scales{0.125F, 0.25F, 0.5F, 1.F};
    const std::array<float, 4> weights =
        fog ? std::array<float, 4>{0.15F, 0.2F, 0.3F, 0.35F}
            : std::array<float, 4>{0.4F, 0.3F, 0.2F, 0.1F};
    for (std::size_t k = 0; k < scales.size(); ++k) {
        const Image spread =
            gaussian(bright, f, size * scales[k] * (fog ? 2.F : 1.F));
        for (std::size_t i = 0; i < glow.rgba.size(); ++i)
            glow.rgba[i] += spread.rgba[i] * weights[k];
    }
    return glow;
}

// Streaks: the highlights smeared along `count` evenly spaced directions,
// fading over four times `size`.
Image streaks(const Image &bright, const Frame &f, float size, int count,
              float angle) {
    constexpr int taps = 48;
    Image glow = blank(f);
    for (int s = 0; s < count; ++s) {
        const float a = angle + 6.2831853F * static_cast<float>(s) /
                                    static_cast<float>(count);
        const std::array<float, 2> step{std::cos(a), std::sin(a)};
        each_pixel(f, [&](std::size_t i) {
            const auto at = f.centre(i);
            std::array<float, 3> sum{};
            float total = 0.F;
            for (int t = 0; t < taps; ++t) {
                const float u = static_cast<float>(t) / taps;
                const float along = size * 4.F * u;
                const float w = std::exp(-3.F * u);
                const auto v =
                    sample(bright, f,
                           {at[0] - step[0] * along, at[1] - step[1] * along});
                for (std::size_t c = 0; c < 3; ++c)
                    sum[c] += v[c] * w;
                total += w;
            }
            for (std::size_t c = 0; c < 3; ++c)
                glow.rgba[i * 4 + c] +=
                    sum[c] / total / static_cast<float>(count);
        });
    }
    return glow;
}

class Runner {
  public:
    Runner(const Graph &graph, const Inputs &inputs)
        : graph_(graph), inputs_(inputs),
          frame_{inputs.combined.width, inputs.combined.height},
          results_(graph.nodes.size()), last_use_(graph.nodes.size(), 0),
          retained_(graph.nodes.size(), false),
          needed_(graph.nodes.size(), false) {
        // Each image is freed after the last node that reads it.
        for (std::size_t n = 0; n < graph.nodes.size(); ++n)
            for (const auto &[key, ref] : graph.nodes[n].images)
                last_use_[ref.node] = std::max(last_use_[ref.node], n);
    }

    Image run(std::size_t output, std::size_t which = 0) {
        retained_[output] = true;
        need(output);
        evaluate_all();
        return std::move(results_[output].at(which));
    }

    // Every node, each output kept: what node previews show.
    std::vector<std::vector<Image>> run_all() {
        for (std::size_t n = 0; n < graph_.nodes.size(); ++n) {
            retained_[n] = true;
            need(n);
        }
        evaluate_all();
        return std::move(results_);
    }

    std::vector<Image> run_many(std::span<const std::size_t> outputs) {
        for (const auto n : outputs) {
            retained_[n] = true;
            need(n);
        }
        evaluate_all();
        std::vector<Image> images;
        for (const auto n : outputs)
            images.push_back(std::move(results_[n].at(0)));
        return images;
    }

  private:
    void need(std::size_t n) {
        if (needed_[n])
            return;
        needed_[n] = true;
        for (const auto &[key, ref] : graph_.nodes[n].images)
            need(ref.node);
    }
    void evaluate_all() {
        for (std::size_t n = 0; n < graph_.nodes.size(); ++n) {
            if (!needed_[n])
                continue;
            results_[n] = evaluate(graph_.nodes[n]);
            for (const auto &[key, ref] : graph_.nodes[n].images)
                if (last_use_[ref.node] == n && !retained_[ref.node])
                    results_[ref.node].clear();
        }
    }

    const Graph &graph_;
    const Inputs &inputs_;
    Frame frame_;
    std::vector<std::vector<Image>> results_;
    std::vector<std::size_t> last_use_;
    std::vector<bool> retained_, needed_;
    // What an unlinked image input reads: transparent black.
    mutable Image unlinked_;

    [[nodiscard]] float number(const Graph::Node &node, std::string_view key,
                               float fallback) const {
        const auto at = node.values.find(key);
        return at == node.values.end() ? fallback
                                       : static_cast<float>(at->second.number);
    }
    [[nodiscard]] std::string word(const Graph::Node &node,
                                   std::string_view key,
                                   const char *fallback) const {
        const auto at = node.values.find(key);
        return at == node.values.end() ? std::string(fallback)
                                       : at->second.text;
    }
    [[nodiscard]] bool flag(const Graph::Node &node, std::string_view key,
                            bool fallback) const {
        const auto at = node.values.find(key);
        return at == node.values.end() ? fallback : at->second.boolean;
    }
    [[nodiscard]] Constant color(const Graph::Node &node, std::string_view key,
                                 Constant fallback) const {
        const auto at = node.constants.find(key);
        return at == node.constants.end() ? fallback : at->second;
    }
    [[nodiscard]] const Image &image(const Graph::Node &node,
                                     std::string_view key) const {
        const auto found = node.images.find(key);
        if (found == node.images.end()) {
            if (unlinked_.rgba.empty())
                unlinked_ = blank(frame_);
            return unlinked_;
        }
        return results_[found->second.node].at(found->second.output);
    }
    [[nodiscard]] Image fill(Constant c) const {
        Image out = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            for (std::size_t k = 0; k < 4; ++k)
                out.rgba[i * 4 + k] = k < 3 ? c[k] * c[3] : c[3];
        });
        return out;
    }
    // An image input, or its constant stand-in filling the frame.
    [[nodiscard]] Image image_or_fill(const Graph::Node &node,
                                      std::string_view key,
                                      Constant fallback) const {
        return node.images.contains(key) ? image(node, key)
                                         : fill(color(node, key, fallback));
    }
    // A size given as a fraction of the image height, in pixels.
    [[nodiscard]] float pixels(float fraction) const {
        return fraction * static_cast<float>(frame_.height);
    }

    // One case per node type; each is a member below.
    // NOLINTNEXTLINE(readability-function-size)
    std::vector<Image> evaluate(const Graph::Node &node) {
        switch (node.kind) {
        case Kind::cryptomatte:
            return {cryptomatte(node)};
        case Kind::transform:
        case Kind::scale:
            return {transform(node)};
        case Kind::crop:
            return {crop(node)};
        case Kind::math:
            return {math(node)};
        case Kind::z_combine:
            return z_combine(node);
        case Kind::denoise:
            return {denoise(node)};
        case Kind::render_layers:
            return render_layers();
        case Kind::composite:
        case Kind::viewer:
        case Kind::file_output:
            return {image(node, "input")};
        case Kind::image:
            return external_image(node);
        case Kind::rgb:
            return {rgb(node)};
        case Kind::exposure:
            return {exposure(node)};
        case Kind::brightness_contrast:
            return {brightness_contrast(node)};
        case Kind::gamma:
            return {gamma(node)};
        case Kind::hue_saturation_value:
            return {hue_saturation_value(node)};
        case Kind::color_balance:
            return {color_balance(node)};
        case Kind::curves:
            return {curves(node)};
        case Kind::invert:
            return {invert(node)};
        case Kind::map_range:
            return {map_range(node)};
        case Kind::mix:
            return {mix(node)};
        case Kind::alpha_over:
            return {alpha_over(node)};
        case Kind::blur:
            return {gaussian(image(node, "input"), frame_,
                             pixels(number(node, "radius", 0.01F)))};
        case Kind::sharpen:
            return {sharpen(node)};
        case Kind::glare:
            return {glare(node)};
        case Kind::lens_distortion:
            return {lens_distortion(node)};
        case Kind::vignette:
            return {vignette(node)};
        case Kind::defocus:
            return {defocus(node)};
        case Kind::film_grain:
            return {film_grain(node)};
        case Kind::id_mask:
            return {id_mask(node)};
        }
        return {};
    }

    Image cryptomatte(const Graph::Node &node) const {
        const auto &layers =
            node.crypto ? node.crypto->layers : inputs_.crypto;
        const auto suffix = word(node, "layer", "object") == "object"
                                ? "CryptoObject"
                                : "CryptoMaterial";
        const CryptoLayer *layer = nullptr;
        for (const auto &candidate : layers)
            if (candidate.name.ends_with(suffix))
                layer = &candidate;
        if (!layer)
            throw std::runtime_error("Cryptomatte pass unavailable; enable "
                                     "capture and render again");
        std::vector<float> ids;
        const auto selection = word(node, "selection", "");
        std::size_t begin = 0;
        while (begin <= selection.size()) {
            const auto end = selection.find('\n', begin);
            const auto name = selection.substr(
                begin, end == std::string::npos ? end : end - begin);
            for (const auto &[hash, label] : layer->names)
                if (label == name)
                    ids.push_back(crypto_float(hash));
            if (end == std::string::npos)
                break;
            begin = end + 1;
        }
        const auto w = node.crypto ? node.crypto->width : frame_.width;
        const auto h = node.crypto ? node.crypto->height : frame_.height;
        Image out = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const auto x = i % frame_.width, y = i / frame_.width;
            const auto source =
                (std::min<std::size_t>(h - 1, y * h / frame_.height) * w +
                 std::min<std::size_t>(w - 1, x * w / frame_.width)) *
                4;
            float matte = 0.F;
            for (const auto &plane : layer->ranks)
                for (std::size_t pair = 0; pair < 4; pair += 2)
                    if (std::find(ids.begin(), ids.end(),
                                  plane[source + pair]) != ids.end())
                        matte += plane[source + pair + 1];
            matte = std::isfinite(matte) ? std::clamp(matte, 0.F, 1.F) : 0.F;
            store(out, i, {matte, matte, matte, 1.F});
        });
        return out;
    }

    Image transform(const Graph::Node &node) const {
        const auto &source = image(node, "input");
        Image out = blank(frame_);
        const bool uniform = node.kind == Kind::transform;
        const float sx =
            uniform ? number(node, "scale", 1.F) : number(node, "x", 1.F);
        const float sy = uniform ? sx : number(node, "y", 1.F);
        if (std::abs(sx) < 1e-6F || std::abs(sy) < 1e-6F)
            return out;
        const float angle =
            uniform ? number(node, "angle", 0.F) * 0.01745329252F : 0.F;
        const float cs = std::cos(angle), sn = std::sin(angle);
        const float dx = uniform ? number(node, "x", 0.F) : 0.F;
        const float dy = uniform ? number(node, "y", 0.F) : 0.F;
        const float cx = static_cast<float>(frame_.width) * 0.5F;
        const float cy = static_cast<float>(frame_.height) * 0.5F;
        each_pixel(frame_, [&](std::size_t i) {
            const auto at = frame_.centre(i);
            const float x = at[0] - cx - dx, y = at[1] - cy - dy;
            const std::array<float, 2> from{(cs * x + sn * y) / sx + cx,
                                            (-sn * x + cs * y) / sy + cy};
            if (!std::isfinite(from[0]) || !std::isfinite(from[1]) ||
                from[0] < 0.F || from[1] < 0.F ||
                from[0] >= static_cast<float>(frame_.width) ||
                from[1] >= static_cast<float>(frame_.height))
                return;
            const auto value = sample(source, frame_, from);
            std::copy(value.begin(), value.end(),
                      out.rgba.begin() + static_cast<std::ptrdiff_t>(i * 4));
        });
        return out;
    }

    Image crop(const Graph::Node &node) const {
        Image out = image(node, "input");
        each_pixel(frame_, [&](std::size_t i) {
            const auto at = frame_.centre(i);
            const float x = at[0] / static_cast<float>(frame_.width);
            const float y = at[1] / static_cast<float>(frame_.height);
            if (x < number(node, "min_x", 0.F) ||
                x >= number(node, "max_x", 1.F) ||
                y < number(node, "min_y", 0.F) ||
                y >= number(node, "max_y", 1.F))
                std::fill_n(out.rgba.begin() +
                                static_cast<std::ptrdiff_t>(i * 4),
                            4, 0.F);
        });
        return out;
    }

    Image math(const Graph::Node &node) const {
        const auto a = image_or_fill(node, "a", {0.F, 0.F, 0.F, 1.F});
        const auto b = image_or_fill(node, "b", {0.F, 0.F, 0.F, 1.F});
        const auto op = word(node, "operation", "add");
        Image out = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float x = straight(a, i).r, y = straight(b, i).r;
            float v = x + y;
            if (op == "subtract")
                v = x - y;
            else if (op == "multiply")
                v = x * y;
            else if (op == "divide")
                v = y == 0.F ? 0.F : x / y;
            else if (op == "power")
                v = std::pow(x, y);
            else if (op == "minimum")
                v = std::min(x, y);
            else if (op == "maximum")
                v = std::max(x, y);
            else if (op == "less_than")
                v = x < y ? 1.F : 0.F;
            else if (op == "greater_than")
                v = x > y ? 1.F : 0.F;
            else if (op == "sine")
                v = std::sin(x);
            else if (op == "cosine")
                v = std::cos(x);
            else if (op == "absolute")
                v = std::abs(x);
            else if (op == "sqrt")
                v = std::sqrt(std::max(x, 0.F));
            if (!std::isfinite(v))
                v = 0.F;
            if (flag(node, "clamp", false))
                v = std::clamp(v, 0.F, 1.F);
            store(out, i, {v, v, v, 1.F});
        });
        return out;
    }

    std::vector<Image> z_combine(const Graph::Node &node) const {
        const auto &a = image(node, "a"), &b = image(node, "b");
        const auto da = image_or_fill(node, "depth_a", {0.F, 0.F, 0.F, 1.F});
        const auto db = image_or_fill(node, "depth_b", {0.F, 0.F, 0.F, 1.F});
        Image out = blank(frame_), depth = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float za = straight(da, i).r, zb = straight(db, i).r;
            const bool first = a.rgba[i * 4 + 3] > 0.F &&
                               (b.rgba[i * 4 + 3] <= 0.F || za <= zb);
            const auto &front = first ? a : b;
            const auto &back = first ? b : a;
            const float alpha = std::clamp(front.rgba[i * 4 + 3], 0.F, 1.F);
            for (std::size_t c = 0; c < 4; ++c)
                out.rgba[i * 4 + c] = front.rgba[i * 4 + c] +
                                      back.rgba[i * 4 + c] * (1.F - alpha);
            const float z = first ? za : zb;
            store(depth, i, {z, z, z, 1.F});
        });
        return {std::move(out), std::move(depth)};
    }

    Image denoise(const Graph::Node &node) const {
        const auto &source = image(node, "input");
        const auto &albedo = image(node, "albedo"),
                   &normal = image(node, "normal");
        auto film = make_trace_film(frame_.width, frame_.height);
        film.samples = 1;
        film.rgba = source.rgba;
        each_pixel(frame_, [&](std::size_t i) {
            const auto a = node.images.contains("albedo")
                               ? straight(albedo, i)
                               : Pixel{1.F, 1.F, 1.F, 1.F};
            const auto n = node.images.contains("normal")
                               ? straight(normal, i)
                               : Pixel{0.F, 0.F, 1.F, 1.F};
            float *f = film.features.data() + i * kTraceFeatureCount;
            f[0] = a.r;
            f[1] = a.g;
            f[2] = a.b;
            f[3] = n.r;
            f[4] = n.g;
            f[5] = n.b;
        });
        auto filtered = denoise_trace_film_oidn(film);
        if (!filtered)
            throw std::runtime_error(
                "compositor Denoise requires OpenImageDenoise");
        return {frame_.width, frame_.height, std::move(*filtered)};
    }

    std::vector<Image> external_image(const Graph::Node &node) const {
        Image output = blank(frame_);
        if (node.loaded) {
            const auto &source = *node.loaded;
            const Frame native{source.width, source.height};
            const float sx = static_cast<float>(frame_.width) /
                             static_cast<float>(source.width);
            const float sy = static_cast<float>(frame_.height) /
                             static_cast<float>(source.height);
            const auto fit = word(node, "fit", "stretch");
            const float scale =
                fit == "contain" ? std::min(sx, sy) : std::max(sx, sy);
            each_pixel(frame_, [&](std::size_t i) {
                auto at = frame_.centre(i);
                if (fit == "stretch") {
                    at[0] /= sx;
                    at[1] /= sy;
                } else {
                    at[0] = (at[0] - static_cast<float>(frame_.width) * 0.5F) /
                                scale +
                            static_cast<float>(source.width) * 0.5F;
                    at[1] =
                        (at[1] - static_cast<float>(frame_.height) * 0.5F) /
                            scale +
                        static_cast<float>(source.height) * 0.5F;
                    if (at[0] < 0.F || at[1] < 0.F ||
                        at[0] >= static_cast<float>(source.width) ||
                        at[1] >= static_cast<float>(source.height))
                        return;
                }
                const auto pixel = sample(source, native, at);
                std::copy(pixel.begin(), pixel.end(),
                          output.rgba.begin() +
                              static_cast<std::ptrdiff_t>(i * 4));
            });
        }
        Image alpha = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float a = output.rgba[i * 4 + 3];
            for (std::size_t c = 0; c < 4; ++c)
                alpha.rgba[i * 4 + c] = c < 3 ? a : 1.F;
        });
        return {std::move(output), std::move(alpha)};
    }

    std::vector<Image> render_layers() const {
        Image alpha = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float a = inputs_.combined.rgba[i * 4 + 3];
            for (std::size_t k = 0; k < 4; ++k)
                alpha.rgba[i * 4 + k] = k < 3 ? a : 1.F;
        });
        const auto pass = [&](const Image &img) {
            return img.rgba.size() == frame_.pixels() * 4 ? img
                                                          : blank(frame_);
        };
        return {inputs_.combined,
                std::move(alpha),
                pass(inputs_.albedo),
                pass(inputs_.normal),
                pass(inputs_.depth),
                pass(inputs_.emission),
                pass(inputs_.diffuse_direct),
                pass(inputs_.diffuse_indirect),
                pass(inputs_.diffuse_color),
                pass(inputs_.glossy_direct),
                pass(inputs_.glossy_indirect),
                pass(inputs_.glossy_color),
                pass(inputs_.ao),
                pass(inputs_.mist),
                pass(inputs_.object_index),
                pass(inputs_.material_index)};
    }

    Image rgb(const Graph::Node &node) const {
        Constant k = color(node, "color", {0.F, 0.F, 0.F, 1.F});
        k[3] = number(node, "alpha", 1.F);
        return fill(k);
    }

    Image exposure(const Graph::Node &node) const {
        const float scale = std::exp2(number(node, "stops", 0.F));
        Image img = image(node, "input");
        for (std::size_t i = 0; i < img.rgba.size(); ++i)
            if (i % 4 != 3)
                img.rgba[i] *= scale;
        return img;
    }

    Image brightness_contrast(const Graph::Node &node) const {
        const float bright = number(node, "bright", 0.F);
        const float contrast =
            std::clamp(number(node, "contrast", 0.F), -0.99F, 0.99F);
        // A power curve about scene-linear mid grey (0.18), which keeps the
        // shadows' detail; a straight slope about 0.5, as for display
        // values, crushed everything darker than the middle to black.
        const float power =
            contrast > 0.F ? 1.F / (1.F - contrast) : 1.F + contrast;
        return color_op(image(node, "input"), frame_, 1.F, [&](Pixel p) {
            return each_channel(p, [&](float c) {
                return 0.18F * std::pow(std::max(c, 0.F) / 0.18F, power) +
                       bright;
            });
        });
    }

    Image gamma(const Graph::Node &node) const {
        const float g = std::max(number(node, "gamma", 1.F), 1e-3F);
        return color_op(image(node, "input"), frame_, 1.F, [&](Pixel p) {
            return each_channel(
                p, [&](float c) { return std::pow(std::max(c, 0.F), g); });
        });
    }

    Image hue_saturation_value(const Graph::Node &node) const {
        const float hue = number(node, "hue", 0.F) / 360.F;
        const float sat = number(node, "saturation", 1.F);
        const float val = number(node, "value", 1.F);
        return color_op(image(node, "input"), frame_, number(node, "fac", 1.F),
                        [&](Pixel p) {
                            auto hsv = to_hsv({p.r, p.g, p.b});
                            const auto rgb =
                                to_rgb({hsv[0] + hue,
                                        std::clamp(hsv[1] * sat, 0.F, 1.F),
                                        hsv[2] * val});
                            return Pixel{rgb[0], rgb[1], rgb[2], p.a};
                        });
    }

    Image color_balance(const Graph::Node &node) const {
        const Constant lift = color(node, "lift", {0.F, 0.F, 0.F, 1.F});
        const Constant gam = color(node, "gamma", {1.F, 1.F, 1.F, 1.F});
        const Constant gain = color(node, "gain", {1.F, 1.F, 1.F, 1.F});
        const auto apply = [&](float c, std::size_t k) {
            const float lifted = c + lift[k] * (1.F - c);
            return gain[k] * std::pow(std::max(lifted, 0.F),
                                      1.F / std::max(gam[k], 1e-3F));
        };
        return color_op(image(node, "input"), frame_, number(node, "fac", 1.F),
                        [&](Pixel p) {
                            return Pixel{apply(p.r, 0), apply(p.g, 1),
                                         apply(p.b, 2), p.a};
                        });
    }

    Image curves(const Graph::Node &node) const {
        const auto at = [&](std::string_view key) -> std::optional<Curve> {
            const auto found = node.values.find(key);
            if (found == node.values.end())
                return std::nullopt;
            return curve_of(found->second);
        };
        const auto all = at("points");
        const std::array<std::optional<Curve>, 3> channel{at("r"), at("g"),
                                                          at("b")};
        return color_op(image(node, "input"), frame_, number(node, "fac", 1.F),
                        [&](Pixel p) {
                            // The combined curve first, then each
                            // channel's, as Blender applies them.
                            std::array<float, 3> c{p.r, p.g, p.b};
                            for (std::size_t k = 0; k < 3; ++k) {
                                if (all)
                                    c[k] = curve_at(*all, c[k]);
                                if (channel[k])
                                    c[k] = curve_at(*channel[k], c[k]);
                            }
                            return Pixel{c[0], c[1], c[2], p.a};
                        });
    }

    Image invert(const Graph::Node &node) const {
        return color_op(image(node, "input"), frame_, number(node, "fac", 1.F),
                        [](Pixel p) {
                            return each_channel(
                                p, [](float c) { return 1.F - c; });
                        });
    }

    Image map_range(const Graph::Node &node) const {
        const float a0 = number(node, "from_min", 0.F);
        const float a1 = number(node, "from_max", 1.F);
        const float b0 = number(node, "to_min", 0.F);
        const float b1 = number(node, "to_max", 1.F);
        const bool clamp = flag(node, "clamp", true);
        const float span = a1 != a0 ? a1 - a0 : 1.F;
        return color_op(image(node, "input"), frame_, 1.F, [&](Pixel p) {
            return each_channel(p, [&](float c) {
                const float t = (c - a0) / span;
                return b0 + (b1 - b0) * (clamp ? std::clamp(t, 0.F, 1.F) : t);
            });
        });
    }

    Image mix(const Graph::Node &node) const {
        const Image a = image_or_fill(node, "a", {0.F, 0.F, 0.F, 1.F});
        const Image b = image_or_fill(node, "b", {0.F, 0.F, 0.F, 1.F});
        const Image fac = image_or_fill(node, "fac", {1.F, 1.F, 1.F, 1.F});
        const std::string mode = word(node, "blend", "mix");
        const BlendFn blend = blend_of(mode);
        const bool plain = mode == "mix";
        const bool clamp = flag(node, "clamp", false);
        Image img = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const Pixel pa = straight(a, i), pb = straight(b, i);
            const float t = std::clamp(straight(fac, i).r, 0.F, 1.F);
            const auto apply = [&](float x, float y) {
                const float r = x + (blend(x, y) - x) * t;
                return clamp ? std::clamp(r, 0.F, 1.F) : r;
            };
            // Only a plain mix carries b's coverage over; the other modes
            // change a's colour where a is.
            store(img, i,
                  {apply(pa.r, pb.r), apply(pa.g, pb.g), apply(pa.b, pb.b),
                   plain ? pa.a + (pb.a - pa.a) * t : pa.a});
        });
        return img;
    }

    Image alpha_over(const Graph::Node &node) const {
        const Image &fg = image(node, "input");
        const Image bg =
            image_or_fill(node, "background", {0.F, 0.F, 0.F, 1.F});
        Image img = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float a = fg.rgba[i * 4 + 3];
            for (std::size_t k = 0; k < 4; ++k)
                img.rgba[i * 4 + k] =
                    fg.rgba[i * 4 + k] + bg.rgba[i * 4 + k] * (1.F - a);
        });
        return img;
    }

    Image sharpen(const Graph::Node &node) const {
        const Image &in = image(node, "input");
        const Image soft =
            gaussian(in, frame_, pixels(number(node, "radius", 0.002F)));
        const float amount = number(node, "amount", 0.5F);
        Image img = in;
        for (std::size_t i = 0; i < img.rgba.size(); ++i)
            if (i % 4 != 3)
                img.rgba[i] += amount * (in.rgba[i] - soft.rgba[i]);
        return img;
    }

    Image glare(const Graph::Node &node) const {
        const Image &in = image(node, "input");
        const Image bright =
            highlights(in, frame_, number(node, "threshold", 1.F));
        const float size = pixels(number(node, "size", 0.05F));
        const std::string mode = word(node, "mode", "bloom");
        const Image glow =
            mode == "streaks"
                ? streaks(bright, frame_, size,
                          std::clamp(
                              static_cast<int>(number(node, "streaks", 4.F)),
                              1, 16),
                          number(node, "angle", 45.F) * 0.0174533F)
                : bloom(bright, frame_, size, mode == "fog_glow");
        const float strength = number(node, "strength", 0.5F);
        Image img = in;
        for (std::size_t i = 0; i < img.rgba.size(); ++i)
            if (i % 4 != 3)
                img.rgba[i] += glow.rgba[i] * strength;
        return img;
    }

    Image lens_distortion(const Graph::Node &node) const {
        const Image &in = image(node, "input");
        const float k = number(node, "distortion", 0.F);
        const float spread = number(node, "dispersion", 0.F);
        const float cx = 0.5F * static_cast<float>(frame_.width);
        const float cy = 0.5F * static_cast<float>(frame_.height);
        const float norm2 = cx * cx + cy * cy;
        // Barrel moves samples outward from where they land, so the middle
        // swells; each channel bends by its own amount.
        const std::array<float, 3> per{k - spread, k, k + spread};
        Image img = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const auto at = frame_.centre(i);
            const float x = at[0] - cx, y = at[1] - cy;
            const float r2 = (x * x + y * y) / norm2;
            float alpha = 0.F;
            for (std::size_t c = 0; c < 3; ++c) {
                const float s = 1.F / (1.F + per[c] * r2);
                const auto v = sample(in, frame_, {cx + x * s, cy + y * s});
                img.rgba[i * 4 + c] = v[c];
                alpha += v[3] / 3.F;
            }
            img.rgba[i * 4 + 3] = alpha;
        });
        return img;
    }

    Image vignette(const Graph::Node &node) const {
        const float amount = number(node, "amount", 0.3F);
        const float radius = number(node, "radius", 0.75F);
        const float soft = std::max(number(node, "softness", 0.5F), 1e-3F);
        const float round =
            std::clamp(number(node, "roundness", 1.F), 0.F, 1.F);
        const float aspect = static_cast<float>(frame_.width) /
                             static_cast<float>(frame_.height);
        // Round: the horizontal axis measured in vertical units, so equal
        // distances are equal on screen.
        const float stretch = 1.F + (aspect - 1.F) * round;
        Image img = image(node, "input");
        each_pixel(frame_, [&](std::size_t i) {
            const auto at = frame_.centre(i);
            const float x =
                (at[0] / static_cast<float>(frame_.width) * 2.F - 1.F) *
                stretch;
            const float y =
                at[1] / static_cast<float>(frame_.height) * 2.F - 1.F;
            const float d = std::sqrt(x * x + y * y) / stretch;
            const float t = std::clamp((d - radius) / soft, 0.F, 1.F);
            const float keep = 1.F - amount * t * t * (3.F - 2.F * t);
            for (std::size_t c = 0; c < 3; ++c)
                img.rgba[i * 4 + c] *= keep;
        });
        return img;
    }

    // Depth of field: the image blurred at a few radii, each pixel taking
    // the blend of the two around its own circle of confusion.
    Image defocus(const Graph::Node &node) const {
        const Image &in = image(node, "input");
        const Image &depth = image(node, "depth");
        const auto distance = [&](std::size_t i) {
            const float a = depth.rgba[i * 4 + 3];
            return a > 1e-6F ? depth.rgba[i * 4] / a
                             : std::numeric_limits<float>::infinity();
        };
        float focus = number(node, "focus", -1.F);
        if (focus < 0.F) {
            focus = distance(static_cast<std::size_t>(frame_.height / 2) *
                                 frame_.width +
                             frame_.width / 2);
            if (!std::isfinite(focus))
                focus = 1.F;
        }
        const float range = std::max(number(node, "range", 1.F), 1e-4F);
        const float most = pixels(number(node, "max_blur", 0.01F));
        constexpr std::size_t levels = 4;
        std::array<Image, levels> blurred;
        for (std::size_t k = 0; k < levels; ++k)
            blurred[k] = gaussian(in, frame_,
                                  most * static_cast<float>(k) /
                                      static_cast<float>(levels - 1));
        Image img = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float d = distance(i);
            const float coc =
                std::isfinite(d)
                    ? std::clamp(std::abs(d - focus) / range, 0.F, 1.F)
                    : 1.F;
            const float at = coc * static_cast<float>(levels - 1);
            const auto lo = std::min(static_cast<std::size_t>(at), levels - 2);
            const float t = at - static_cast<float>(lo);
            for (std::size_t c = 0; c < 4; ++c)
                img.rgba[i * 4 + c] = blurred[lo].rgba[i * 4 + c] * (1.F - t) +
                                      blurred[lo + 1].rgba[i * 4 + c] * t;
        });
        return img;
    }

    // The mask is the index pass's first channel rounded; anti-aliasing
    // averages it over each pixel's 3x3 neighbourhood.
    Image id_mask(const Graph::Node &node) const {
        const float index = std::round(number(node, "index", 0.F));
        const Image &in = image(node, "input");
        Image mask = blank(frame_);
        each_pixel(frame_, [&](std::size_t i) {
            const float m = std::round(in.rgba[i * 4]) == index ? 1.F : 0.F;
            for (std::size_t c = 0; c < 4; ++c)
                mask.rgba[i * 4 + c] = m;
        });
        if (!flag(node, "anti_aliasing", false))
            return mask;
        Image soft = blank(frame_);
        const auto w = static_cast<std::int64_t>(frame_.width);
        const auto h = static_cast<std::int64_t>(frame_.height);
        each_pixel(frame_, [&](std::size_t i) {
            const auto x = static_cast<std::int64_t>(i) % w;
            const auto y = static_cast<std::int64_t>(i) / w;
            float sum = 0.F;
            int n = 0;
            for (std::int64_t dy = -1; dy <= 1; ++dy)
                for (std::int64_t dx = -1; dx <= 1; ++dx) {
                    const auto sx = x + dx, sy = y + dy;
                    if (sx < 0 || sy < 0 || sx >= w || sy >= h)
                        continue;
                    sum +=
                        mask.rgba[static_cast<std::size_t>(sy * w + sx) * 4];
                    ++n;
                }
            for (std::size_t c = 0; c < 4; ++c)
                soft.rgba[i * 4 + c] = sum / static_cast<float>(n);
        });
        return soft;
    }

    Image film_grain(const Graph::Node &node) const {
        const float amount = number(node, "amount", 0.02F);
        const auto seed =
            static_cast<std::uint32_t>(number(node, "seed", 0.F));
        Image img = image(node, "input");
        each_pixel(frame_, [&](std::size_t i) {
            const float grain = amount * noise(i, seed) * img.rgba[i * 4 + 3];
            for (std::size_t c = 0; c < 3; ++c)
                img.rgba[i * 4 + c] += grain;
        });
        return img;
    }
};

} // namespace

Inputs inputs_from(const TracePasses &passes) {
    const auto image = [&](const std::vector<float> &rgba) {
        return Image{passes.width, passes.height, rgba};
    };
    Inputs in{image(passes.combined), image(passes.albedo),
              image(passes.normal), image(passes.depth)};
    in.emission = image(passes.emission);
    in.diffuse_direct = image(passes.diffuse_direct);
    in.diffuse_indirect = image(passes.diffuse_indirect);
    in.diffuse_color = image(passes.diffuse_color);
    in.glossy_direct = image(passes.glossy_direct);
    in.glossy_indirect = image(passes.glossy_indirect);
    in.glossy_color = image(passes.glossy_color);
    in.ao = image(passes.ao);
    in.mist = image(passes.mist);
    in.object_index = image(passes.object_index);
    in.material_index = image(passes.material_index);
    in.crypto = passes.crypto;
    return in;
}

bool reads_crypto(const Graph &graph) {
    for (const auto &node : graph.nodes)
        if (node.kind == Kind::cryptomatte && !node.crypto)
            return true;
    return false;
}

bool reads_passes(const Graph &graph) {
    for (const auto &node : graph.nodes)
        for (const auto &[key, ref] : node.images)
            if (graph.nodes[ref.node].kind == Kind::render_layers &&
                ref.output >= kFirstAovOutput)
                return true;
    return false;
}

Image run(const Graph &graph, const Inputs &inputs,
          std::string_view output_node) {
    if (inputs.combined.width == 0 || inputs.combined.height == 0 ||
        inputs.combined.rgba.size() !=
            static_cast<std::size_t>(inputs.combined.width) *
                inputs.combined.height * 4)
        throw std::invalid_argument("compositor: the combined image is empty "
                                    "or the wrong size");
    std::size_t output = graph.output;
    std::size_t which = 0;
    if (!output_node.empty()) {
        // "name:k" is the node's k-th output; a bare name, its first.
        std::string_view name = output_node;
        if (const auto colon = name.rfind(':');
            colon != std::string_view::npos) {
            const auto digits = name.substr(colon + 1);
            if (!digits.empty() &&
                std::all_of(digits.begin(), digits.end(),
                            [](char c) { return c >= '0' && c <= '9'; })) {
                which =
                    static_cast<std::size_t>(std::stoul(std::string(digits)));
                name = name.substr(0, colon);
            }
        }
        const auto i =
            std::find_if(graph.nodes.begin(), graph.nodes.end(),
                         [&](const auto &node) { return node.name == name; });
        if (i == graph.nodes.end())
            throw std::invalid_argument("compositor: no output node " +
                                        std::string(output_node));
        output = static_cast<std::size_t>(i - graph.nodes.begin());
    }
    Runner runner(graph, inputs);
    if (which != 0) {
        auto all = runner.run_all();
        if (which >= all[output].size())
            throw std::invalid_argument("compositor: no such output " +
                                        std::string(output_node));
        return std::move(all[output][which]);
    }
    return runner.run(output);
}

std::vector<std::vector<Image>> run_all(const Graph &graph,
                                        const Inputs &inputs) {
    if (inputs.combined.width == 0 || inputs.combined.height == 0)
        throw std::invalid_argument("compositor: the combined image is empty");
    return Runner(graph, inputs).run_all();
}

std::vector<std::string> node_names(const Graph &graph) {
    std::vector<std::string> names;
    names.reserve(graph.nodes.size());
    for (const auto &node : graph.nodes)
        names.push_back(node.name);
    return names;
}

// A box filter to at most `side` pixels on the longer edge; the crypto
// layers are dropped, so a Cryptomatte node previews black.
Inputs shrink(const Inputs &inputs, std::uint32_t side) {
    const auto w = inputs.combined.width, h = inputs.combined.height;
    const std::uint32_t step =
        std::max<std::uint32_t>(1, (std::max(w, h) + side - 1) / side);
    const std::uint32_t sw = std::max<std::uint32_t>(1, w / step),
                        sh = std::max<std::uint32_t>(1, h / step);
    const auto shrunk = [&](const Image &img) {
        Image out{sw, sh, {}};
        if (img.rgba.size() != static_cast<std::size_t>(w) * h * 4) {
            out.rgba.assign(static_cast<std::size_t>(sw) * sh * 4, 0.F);
            return out;
        }
        out.rgba.resize(static_cast<std::size_t>(sw) * sh * 4);
        const float count = static_cast<float>(step * step);
        for (std::uint32_t y = 0; y < sh; ++y)
            for (std::uint32_t x = 0; x < sw; ++x) {
                float sum[4]{};
                for (std::uint32_t dy = 0; dy < step; ++dy)
                    for (std::uint32_t dx = 0; dx < step; ++dx) {
                        const auto i =
                            (static_cast<std::size_t>(y * step + dy) * w +
                             x * step + dx) *
                            4;
                        for (std::size_t c = 0; c < 4; ++c)
                            sum[c] += img.rgba[i + c];
                    }
                const auto o = (static_cast<std::size_t>(y) * sw + x) * 4;
                for (std::size_t c = 0; c < 4; ++c)
                    out.rgba[o + c] = sum[c] / count;
            }
        return out;
    };
    Inputs out{shrunk(inputs.combined), shrunk(inputs.albedo),
               shrunk(inputs.normal), shrunk(inputs.depth)};
    out.emission = shrunk(inputs.emission);
    out.diffuse_direct = shrunk(inputs.diffuse_direct);
    out.diffuse_indirect = shrunk(inputs.diffuse_indirect);
    out.diffuse_color = shrunk(inputs.diffuse_color);
    out.glossy_direct = shrunk(inputs.glossy_direct);
    out.glossy_indirect = shrunk(inputs.glossy_indirect);
    out.glossy_color = shrunk(inputs.glossy_color);
    out.ao = shrunk(inputs.ao);
    out.mist = shrunk(inputs.mist);
    out.object_index = shrunk(inputs.object_index);
    out.material_index = shrunk(inputs.material_index);
    return out;
}

std::vector<std::string> viewer_names(const Graph &graph) {
    std::vector<std::string> names;
    for (const auto &node : graph.nodes)
        if (node.kind == Kind::viewer)
            names.push_back(node.name);
    return names;
}

namespace {
std::filesystem::path output_path(const Graph &graph,
                                  const Graph::Node &node) {
    const auto i = node.values.find("path");
    std::filesystem::path path =
        i == node.values.end() ? "output.exr" : i->second.text;
    if (path.empty())
        throw std::invalid_argument("File Output path is empty: " + node.name);
    if (path.is_relative())
        path = graph.folder / path;
    return std::filesystem::absolute(path).lexically_normal();
}
RenderFormat output_format(const Graph::Node &node) {
    const auto i = node.values.find("format");
    const auto name = i == node.values.end() ? "exr_half" : i->second.text;
    if (name == "png8")
        return RenderFormat::png8;
    if (name == "png16")
        return RenderFormat::png16;
    if (name == "exr_float")
        return RenderFormat::exr_float;
    return RenderFormat::exr_half;
}
} // namespace

std::vector<std::filesystem::path> file_output_paths(const Graph &graph) {
    std::vector<std::filesystem::path> paths;
    for (const auto &node : graph.nodes)
        if (node.kind == Kind::file_output) {
            auto path = output_path(graph, node);
            if (std::find(paths.begin(), paths.end(), path) != paths.end())
                throw std::invalid_argument("duplicate File Output path: " +
                                            path.string());
            if (path.extension() !=
                render_format_extension(output_format(node)))
                throw std::invalid_argument(
                    "File Output extension must match its format: " +
                    node.name);
            paths.push_back(std::move(path));
        }
    return paths;
}

bool has_file_outputs(const Graph &graph) {
    return std::any_of(
        graph.nodes.begin(), graph.nodes.end(),
        [](const auto &node) { return node.kind == Kind::file_output; });
}

std::vector<std::filesystem::path> write_outputs(const Graph &graph,
                                                 const Inputs &inputs,
                                                 const TraceDisplay &display) {
    const auto paths = file_output_paths(graph);
    if (paths.empty())
        return paths;
    std::vector<std::size_t> outputs;
    for (std::size_t i = 0; i < graph.nodes.size(); ++i)
        if (graph.nodes[i].kind == Kind::file_output)
            outputs.push_back(i);
    // Validate the frame even for an otherwise disconnected output branch.
    if (inputs.combined.width == 0 || inputs.combined.height == 0 ||
        inputs.combined.rgba.size() !=
            static_cast<std::size_t>(inputs.combined.width) *
                inputs.combined.height * 4)
        throw std::invalid_argument("compositor: incomplete render input");
    auto images = Runner(graph, inputs).run_many(outputs);
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        TracePasses passes;
        passes.width = images[i].width;
        passes.height = images[i].height;
        passes.combined = std::move(images[i].rgba);
        save_render_frame(paths[i], passes, TracePass::combined, {}, display,
                          output_format(graph.nodes[outputs[i]]));
    }
    return paths;
}

} // namespace dcc::composite
