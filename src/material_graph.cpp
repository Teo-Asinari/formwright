#include "dcc/material_graph.hpp"

#include "json_value.hpp"
#include "parallel_for.hpp"

#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <numbers>
#include <set>
#include <stdexcept>

namespace dcc {

// --- GraphImage
// --------------------------------------------------------------

GraphImage::GraphImage(std::uint32_t w, std::uint32_t h, std::uint32_t c,
                       float fill)
    : width(w), height(h), channels(c),
      pixels(static_cast<std::size_t>(w) * h * c, fill) {}

float GraphImage::at(std::int64_t x, std::int64_t y,
                     std::uint32_t c) const noexcept {
    if (width == 0 || height == 0)
        return 0.F;
    const auto w = static_cast<std::int64_t>(width);
    const auto h = static_cast<std::int64_t>(height);
    x %= w;
    y %= h;
    if (x < 0)
        x += w;
    if (y < 0)
        y += h;
    const auto texel = static_cast<std::size_t>(y * w + x);
    if (channels == 1)
        return c == 3 ? 1.F : pixels[texel];
    return pixels[texel * 4 + std::min(c, 3U)];
}

float GraphImage::sample(float u, float v, std::uint32_t c) const noexcept {
    const float x = u * static_cast<float>(width) - 0.5F;
    const float y = v * static_cast<float>(height) - 0.5F;
    const float fx = std::floor(x), fy = std::floor(y);
    const float tx = x - fx, ty = y - fy;
    const auto ix = static_cast<std::int64_t>(fx);
    const auto iy = static_cast<std::int64_t>(fy);
    const float a = at(ix, iy, c), b = at(ix + 1, iy, c);
    const float d = at(ix, iy + 1, c), e = at(ix + 1, iy + 1, c);
    return (a + (b - a) * tx) * (1.F - ty) + (d + (e - d) * tx) * ty;
}

std::array<float, 4> GraphImage::rgba(std::int64_t x,
                                      std::int64_t y) const noexcept {
    return {at(x, y, 0), at(x, y, 1), at(x, y, 2), at(x, y, 3)};
}

std::vector<std::uint16_t> graph_image_rgba16(const GraphImage &image) {
    if (image.width == 0 || image.height == 0 ||
        (image.channels != 1 && image.channels != 4) ||
        image.pixels.size() != image.texels() * image.channels)
        throw std::invalid_argument("invalid graph image");
    std::vector<std::uint16_t> out(image.texels() * 4);
    for (std::size_t t = 0; t < image.texels(); ++t) {
        for (std::size_t c = 0; c < 4; ++c) {
            const float v = image.channels == 1
                                ? (c == 3 ? 1.F : image.pixels[t])
                                : image.pixels[t * 4 + c];
            if (!std::isfinite(v))
                throw std::invalid_argument("non-finite graph image texel");
            out[t * 4 + c] = static_cast<std::uint16_t>(
                std::lround(std::clamp(v, 0.F, 1.F) * 65535.F));
        }
    }
    return out;
}

// --- MaterialGraph
// -----------------------------------------------------------

std::string MaterialGraph::add(std::string type,
                               std::map<std::string, GraphValue> params,
                               std::map<std::string, std::string> inputs,
                               std::string id) {
    if (id.empty()) {
        for (std::size_t n = nodes.size() + 1;; ++n) {
            id = type + "_" + std::to_string(n);
            if (find(id) == nullptr)
                break;
        }
    }
    nodes.push_back(
        GraphNode{id, std::move(type), std::move(params), std::move(inputs)});
    return id;
}

void MaterialGraph::output(std::string channel, std::string node) {
    outputs[std::move(channel)] = std::move(node);
}

const GraphNode *MaterialGraph::find(std::string_view id) const noexcept {
    for (const auto &node : nodes)
        if (node.id == id)
            return &node;
    return nullptr;
}

// --- catalog
// -----------------------------------------------------------------

namespace {

using List = std::vector<float>;
const std::vector<std::string> kBlendModes{
    "normal",     "multiply",   "add",         "subtract",   "screen",
    "overlay",    "soft_light", "hard_light",  "darken",     "lighten",
    "difference", "divide",     "color_dodge", "color_burn", "linear_burn"};

std::vector<GraphNodeSpec> build_catalog() {
    using S = GraphNodeSpec;
    using P = GraphParamSpec;
    const P seed{"seed", 0.F, "random seed"};
    return {
        // generators
        S{"uniform",
          "generator",
          {},
          {P{"color", List{0.5F}, "1 value for gray, 3 or 4 for colour"}},
          "a constant"},
        S{"white_noise",
          "generator",
          {},
          {P{"scale", 256.F, "cells across the image"}, seed},
          "an independent random value per cell"},
        S{"perlin_noise",
          "generator",
          {},
          {P{"scale", 4.F, "periods across the image at the first octave"},
           P{"octaves", 5.F, "layers of detail, each twice as fine"},
           P{"persistence", 0.5F, "amplitude kept per octave"}, seed,
           P{"normalize", 1.F, "1 stretches the result to fill 0..1"}},
          "tileable fractal gradient noise (clouds)"},
        S{"cells",
          "generator",
          {},
          {P{"scale", 8.F, "cells across the image"},
           P{"jitter", 1.F, "0 is a regular grid, 1 fully random"}, seed,
           P{"mode",
             std::string{"f1"},
             "what each texel reports",
             {"f1", "f2", "f2_f1", "value", "edges"}},
           P{"edge_width", 0.08F, "edges mode: line width in cell units"}},
          "tileable Worley noise"},
        S{"gradient",
          "generator",
          {},
          {P{"angle", 0.F, "degrees; 0 runs along u"},
           P{"mode",
             std::string{"linear"},
             "shape",
             {"linear", "mirror", "radial"}}},
          "a ramp"},
        S{"tile",
          "generator",
          {},
          {P{"columns", 4.F, "bricks per row"},
           P{"rows", 8.F, "rows; keep even with an offset so it tiles"},
           P{"offset", 0.5F, "shift of every other row, in bricks"},
           P{"gap", 0.01F, "mortar width, fraction of the image"},
           P{"bevel", 0.02F, "edge rounding, fraction of the image"},
           P{"height_variation", 0.3F, "random darkening per brick"}, seed,
           P{"output",
             std::string{"height"},
             "what each texel reports",
             {"height", "random", "mask"}}},
          "a brick or tile pattern"},
        S{"checker",
          "generator",
          {},
          {P{"tiles", 8.F, "squares across the image"}},
          "a checkerboard"},
        S{"shape",
          "generator",
          {},
          {P{"kind",
             std::string{"disc"},
             "the shape",
             {"disc", "square", "paraboloid", "bell"}},
           P{"size", 0.8F, "diameter within its tile"},
           P{"tiles", 1.F, "repeats across the image"}},
          "a repeated primitive shape"},
        S{"input",
          "input",
          {},
          {P{"name", std::string{"curvature"}, "which baked map to read"},
           P{"default", 0.5F, "gray value when the map is not supplied"}},
          "a baked mesh map supplied at render time"},
        // filters
        S{"levels",
          "filter",
          {"input"},
          {P{"in_low", 0.F, ""}, P{"in_high", 1.F, ""}, P{"gamma", 1.F, ""},
           P{"out_low", 0.F, ""}, P{"out_high", 1.F, ""}},
          "remap the value range"},
        S{"invert", "filter", {"input"}, {}, "1 - value"},
        S{"blur",
          "filter",
          {"input"},
          {P{"radius", 0.01F, "fraction of the image"}},
          "a smooth (triple box) blur"},
        S{"sharpen",
          "filter",
          {"input"},
          {P{"radius", 0.004F, "fraction of the image"}, P{"amount", 1.F, ""}},
          "unsharp mask"},
        S{"warp",
          "filter",
          {"input", "gradient"},
          {P{"intensity", 1.F, "offset per unit slope of `gradient`, /100"}},
          "push texels along the slope of a second image"},
        S{"directional_warp",
          "filter",
          {"input", "intensity_map"},
          {P{"angle", 0.F, "degrees"},
           P{"intensity", 0.05F, "offset at map value 1, fraction of image"}},
          "push texels one way, by how bright a second image is"},
        S{"slope_blur",
          "filter",
          {"input", "slope"},
          {P{"intensity", 0.03F, "reach, fraction of the image"},
           P{"samples", 8.F, ""},
           P{"mode",
             std::string{"blur"},
             "how samples combine",
             {"blur", "min", "max"}}},
          "smear along the slope of a second image"},
        S{"edge_detect",
          "filter",
          {"input"},
          {P{"width", 0.003F, "fraction of the image"},
           P{"contrast", 4.F, ""}},
          "bright where the input changes"},
        S{"histogram_scan",
          "filter",
          {"input"},
          {P{"position", 0.5F, "how much comes out white"},
           P{"contrast", 0.5F, "1 is a hard step"}},
          "threshold with a soft edge; the mask-maker"},
        S{"gradient_map",
          "filter",
          {"input"},
          {P{"stops", List{0.F, 0.F, 0.F, 0.F, 1.F, 1.F, 1.F, 1.F},
             "position, r, g, b per stop"}},
          "gray to colour through a ramp"},
        S{"hsl",
          "filter",
          {"input"},
          {P{"hue", 0.F, "turns"}, P{"saturation", 0.F, "-1..1"},
           P{"lightness", 0.F, "-1..1"}},
          "shift hue, saturation and lightness"},
        S{"transform",
          "filter",
          {"input"},
          {P{"tiles", 1.F, "repeats"},
           P{"rotation", 0.F, "degrees; multiples of 90 keep tiling"},
           P{"offset", List{0.F, 0.F}, "u, v"},
           P{"scale", List{1.F, 1.F},
             "extra repeats along u, v; whole numbers keep tiling"}},
          "tile, stretch, turn and move"},
        S{"blend",
          "blend",
          {"foreground", "background", "mask"},
          {P{"mode", std::string{"normal"}, "", kBlendModes},
           P{"opacity", 1.F, ""}},
          "composite foreground over background through an optional mask"},
        S{"grayscale", "filter", {"input"}, {}, "luminance"},
        S{"channel",
          "filter",
          {"input"},
          {P{"channel", 0.F, "0 red .. 3 alpha"}},
          "one channel as gray"},
        S{"merge_rgba",
          "filter",
          {"r", "g", "b", "a"},
          {},
          "four grays into one colour"},
        S{"normal_from_height",
          "filter",
          {"input"},
          {P{"intensity", 0.02F, "depth of height 1, fraction of image"}},
          "tangent-space normal (OpenGL)"},
        S{"curvature",
          "filter",
          {"input"},
          {P{"radius", 0.01F, "band width, fraction of the image"},
           P{"intensity", 4.F, ""}},
          "0.5 flat, brighter on ridges, darker in creases"},
        S{"ambient_occlusion",
          "filter",
          {"input"},
          {P{"radius", 0.03F, "fraction of the image"},
           P{"intensity", 2.F, ""}},
          "darken where higher ground surrounds a texel"},
        S{"threshold",
          "filter",
          {"input"},
          {P{"value", 0.5F, ""}},
          "0 below, 1 at or above"},
        S{"quantize", "filter", {"input"}, {P{"steps", 4.F, ""}}, "posterize"},
        S{"color_match",
          "filter",
          {"input"},
          {P{"colors", List{}, "up to 16 RGB triples, flattened"},
           P{"tolerance", 0.1F, "RGB distance that still matches fully"},
           P{"softness", 0.05F, "distance past the tolerance to fade out"}},
          "1 where the input is near one of the colours (an ID map's "
          "regions), 0 elsewhere"},
        S{"math",
          "filter",
          {"a", "b"},
          {P{"op",
             std::string{"add"},
             "",
             {"add", "subtract", "multiply", "divide", "min", "max", "pow"}},
           P{"value", 0.F, "b, when nothing is connected there"}},
          "per-channel arithmetic"},
    };
}

} // namespace

std::span<const GraphNodeSpec> material_node_catalog() {
    static const std::vector<GraphNodeSpec> catalog = build_catalog();
    return catalog;
}

const GraphNodeSpec *find_material_node_spec(std::string_view type) noexcept {
    for (const auto &spec : material_node_catalog())
        if (spec.type == type)
            return &spec;
    return nullptr;
}

const GraphValue &material_param(const GraphNode &node,
                                 std::string_view name) {
    if (const auto it = node.params.find(std::string(name));
        it != node.params.end())
        return it->second;
    const auto *spec = find_material_node_spec(node.type);
    if (spec != nullptr)
        for (const auto &p : spec->params)
            if (p.name == name)
                return p.fallback;
    throw std::invalid_argument("material node '" + node.id +
                                "' has no parameter '" + std::string(name) +
                                "'");
}

// --- validation
// ---------------------------------------------------------------

namespace {

[[noreturn]] void fail(const GraphNode &node, const std::string &what) {
    throw std::invalid_argument("material node '" + node.id + "' (" +
                                node.type + "): " + what);
}

const GraphParamSpec *param_spec(const GraphNodeSpec &spec,
                                 std::string_view name) {
    for (const auto &p : spec.params)
        if (p.name == name)
            return &p;
    return nullptr;
}

} // namespace

void validate_material_graph(const MaterialGraph &graph) {
    std::map<std::string, const GraphNode *> by_id;
    for (const auto &node : graph.nodes) {
        if (node.id.empty())
            fail(node, "empty id");
        if (!by_id.emplace(node.id, &node).second)
            fail(node, "duplicate id");
    }
    for (const auto &node : graph.nodes) {
        const auto *spec = find_material_node_spec(node.type);
        if (spec == nullptr)
            fail(node, "unknown node type");
        for (const auto &[name, value] : node.params) {
            const auto *p = param_spec(*spec, name);
            if (p == nullptr)
                fail(node, "unknown parameter '" + name + "'");
            if (value.index() != p->fallback.index())
                fail(node, "parameter '" + name + "' has the wrong kind");
            if (!p->choices.empty()) {
                const auto &text = std::get<std::string>(value);
                if (std::ranges::find(p->choices, text) == p->choices.end())
                    fail(node,
                         "parameter '" + name + "' cannot be '" + text + "'");
            }
            if (const auto *number = std::get_if<float>(&value);
                number != nullptr && !std::isfinite(*number))
                fail(node, "parameter '" + name + "' is not finite");
        }
        for (const auto &[port, source] : node.inputs) {
            if (std::ranges::find(spec->inputs, port) == spec->inputs.end())
                fail(node, "unknown input '" + port + "'");
            if (!by_id.contains(source))
                fail(node,
                     "input '" + port + "' names no node '" + source + "'");
        }
    }
    // Cycles: depth-first with three colours.
    std::map<std::string, int> state;
    std::function<void(const GraphNode &)> visit = [&](const GraphNode &n) {
        auto &s = state[n.id];
        if (s == 2)
            return;
        if (s == 1)
            fail(n, "is part of a cycle");
        s = 1;
        for (const auto &[port, source] : n.inputs)
            visit(*by_id.at(source));
        state[n.id] = 2;
    };
    for (const auto &node : graph.nodes)
        visit(node);
    for (const auto &[name, source] : graph.outputs)
        if (!by_id.contains(source))
            throw std::invalid_argument("material output '" + name +
                                        "' names no node '" + source + "'");
}

// --- evaluation
// ----------------------------------------------------------------

namespace {

using Img = GraphImage;
constexpr float kPi = std::numbers::pi_v<float>;

float clamp01(float v) { return std::clamp(v, 0.F, 1.F); }
float luminance(float r, float g, float b) {
    return 0.2126F * r + 0.7152F * g + 0.0722F * b;
}
float smoothstep(float e0, float e1, float x) {
    const float t = clamp01((x - e0) / std::max(e1 - e0, 1e-8F));
    return t * t * (3.F - 2.F * t);
}
float fract(float v) { return v - std::floor(v); }
std::int64_t wrap(std::int64_t v, std::int64_t n) {
    v %= n;
    return v < 0 ? v + n : v;
}

std::uint32_t hash3(std::uint32_t x, std::uint32_t y, std::uint32_t seed) {
    std::uint32_t h = x * 0x8DA6B343U ^ y * 0xD8163841U ^ seed * 0xCB1AB31FU;
    h ^= h >> 16;
    h *= 0x7FEB352DU;
    h ^= h >> 15;
    h *= 0x846CA68BU;
    h ^= h >> 16;
    return h;
}
float hash01(std::uint32_t x, std::uint32_t y, std::uint32_t seed) {
    return static_cast<float>(hash3(x, y, seed) >> 8) * (1.F / 16777216.F);
}

// Runs fn(x, y, u, v, texel) over every texel, rows in parallel.
template <typename Fn> void each_texel(Img &out, Fn &&fn) {
    const std::uint32_t w = out.width, h = out.height;
    detail::parallel_for(h, 4, [&](std::size_t y0, std::size_t y1) {
        for (std::size_t y = y0; y < y1; ++y)
            for (std::uint32_t x = 0; x < w; ++x)
                fn(static_cast<std::int64_t>(x), static_cast<std::int64_t>(y),
                   (static_cast<float>(x) + 0.5F) / static_cast<float>(w),
                   (static_cast<float>(y) + 0.5F) / static_cast<float>(h),
                   y * w + x);
    });
}

Img to_gray(const Img &in) {
    if (in.gray())
        return in;
    Img out(in.width, in.height, 1);
    for (std::size_t t = 0; t < out.texels(); ++t)
        out.pixels[t] = luminance(in.pixels[t * 4], in.pixels[t * 4 + 1],
                                  in.pixels[t * 4 + 2]);
    return out;
}
Img to_color(const Img &in) {
    if (!in.gray())
        return in;
    Img out(in.width, in.height, 4, 1.F);
    for (std::size_t t = 0; t < out.texels(); ++t)
        for (std::size_t c = 0; c < 3; ++c)
            out.pixels[t * 4 + c] = in.pixels[t];
    return out;
}
// Applies fn to every colour value, leaving alpha alone.
template <typename Fn> Img map_values(const Img &in, Fn &&fn) {
    Img out = in;
    const std::size_t stride = in.channels;
    detail::parallel_for(
        in.texels(), 4096, [&](std::size_t t0, std::size_t t1) {
            for (std::size_t t = t0; t < t1; ++t)
                for (std::size_t c = 0; c < std::min<std::size_t>(stride, 3);
                     ++c)
                    out.pixels[t * stride + c] = fn(in.pixels[t * stride + c]);
        });
    return out;
}

// Parameter access with catalog fallbacks; validation already checked kinds.
struct Params {
    const GraphNode &node;
    const GraphNodeSpec &spec;
    [[nodiscard]] const GraphValue &value(std::string_view name) const {
        if (const auto it = node.params.find(std::string(name));
            it != node.params.end())
            return it->second;
        return param_spec(spec, name)->fallback;
    }
    [[nodiscard]] float number(std::string_view name) const {
        return std::get<float>(value(name));
    }
    [[nodiscard]] const std::string &text(std::string_view name) const {
        return std::get<std::string>(value(name));
    }
    [[nodiscard]] const List &list(std::string_view name) const {
        return std::get<List>(value(name));
    }
    [[nodiscard]] std::uint32_t seed() const {
        return static_cast<std::uint32_t>(
            static_cast<std::int64_t>(number("seed")));
    }
};

std::uint32_t whole(float v, std::uint32_t lo = 1) {
    return std::max(lo, static_cast<std::uint32_t>(
                            std::lround(std::clamp(v, 0.F, 65536.F))));
}

// Tileable gradient noise with `period` lattice cells per wrap.
std::array<std::array<float, 2>, 256> make_gradients() {
    std::array<std::array<float, 2>, 256> table{};
    for (std::size_t i = 0; i < table.size(); ++i) {
        const float a = 2.F * kPi * static_cast<float>(i) / 256.F;
        table[i] = {std::cos(a), std::sin(a)};
    }
    return table;
}
float perlin(float x, float y, std::uint32_t period, std::uint32_t seed) {
    static const auto gradients = make_gradients();
    const float fx = std::floor(x), fy = std::floor(y);
    const auto ix = static_cast<std::int64_t>(fx);
    const auto iy = static_cast<std::int64_t>(fy);
    const float tx = x - fx, ty = y - fy;
    const auto p = static_cast<std::int64_t>(period);
    const auto corner = [&](std::int64_t cx, std::int64_t cy, float dx,
                            float dy) {
        const auto &g =
            gradients[hash3(static_cast<std::uint32_t>(wrap(cx, p)),
                            static_cast<std::uint32_t>(wrap(cy, p)), seed) &
                      255U];
        return g[0] * dx + g[1] * dy;
    };
    const float n00 = corner(ix, iy, tx, ty);
    const float n10 = corner(ix + 1, iy, tx - 1.F, ty);
    const float n01 = corner(ix, iy + 1, tx, ty - 1.F);
    const float n11 = corner(ix + 1, iy + 1, tx - 1.F, ty - 1.F);
    const float sx = tx * tx * tx * (tx * (tx * 6.F - 15.F) + 10.F);
    const float sy = ty * ty * ty * (ty * (ty * 6.F - 15.F) + 10.F);
    const float a = n00 + (n10 - n00) * sx;
    const float b = n01 + (n11 - n01) * sx;
    return a + (b - a) * sy;
}

void normalize_range(Img &img) {
    if (img.pixels.empty())
        return;
    const auto [lo, hi] = std::ranges::minmax_element(img.pixels);
    const float a = *lo, span = *hi - *lo;
    if (span < 1e-8F)
        return;
    for (auto &v : img.pixels)
        v = (v - a) / span;
}

Img gen_perlin(const Params &p, std::uint32_t n) {
    Img out(n, n, 1);
    const std::uint32_t scale = whole(p.number("scale"));
    const std::uint32_t octaves =
        std::clamp(whole(p.number("octaves")), 1U, 12U);
    const float persistence = p.number("persistence");
    const std::uint32_t seed = p.seed();
    each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
        float sum = 0.F, amp = 1.F, total = 0.F;
        std::uint32_t freq = scale;
        for (std::uint32_t o = 0; o < octaves; ++o) {
            sum += amp * perlin(u * static_cast<float>(freq),
                                v * static_cast<float>(freq), freq, seed + o);
            total += amp;
            amp *= persistence;
            freq *= 2;
        }
        out.pixels[t] = 0.5F + 0.5F * sum / (total * 0.7071F);
    });
    if (p.number("normalize") != 0.F)
        normalize_range(out);
    else
        for (auto &v : out.pixels)
            v = clamp01(v);
    return out;
}

Img gen_cells(const Params &p, std::uint32_t n) {
    Img out(n, n, 1);
    const std::uint32_t scale = whole(p.number("scale"));
    const float jitter = clamp01(p.number("jitter"));
    const std::uint32_t seed = p.seed();
    const std::string &mode = p.text("mode");
    const float edge = std::max(p.number("edge_width"), 1e-4F);
    const auto s = static_cast<std::int64_t>(scale);
    each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
        const float x = u * static_cast<float>(scale);
        const float y = v * static_cast<float>(scale);
        const auto cx = static_cast<std::int64_t>(std::floor(x));
        const auto cy = static_cast<std::int64_t>(std::floor(y));
        float d1 = 1e9F, d2 = 1e9F;
        std::uint32_t nearest_x = 0, nearest_y = 0;
        for (std::int64_t oy = -1; oy <= 1; ++oy)
            for (std::int64_t ox = -1; ox <= 1; ++ox) {
                const auto hx = static_cast<std::uint32_t>(wrap(cx + ox, s));
                const auto hy = static_cast<std::uint32_t>(wrap(cy + oy, s));
                const float px = static_cast<float>(cx + ox) + 0.5F +
                                 jitter * (hash01(hx, hy, seed) - 0.5F);
                const float py =
                    static_cast<float>(cy + oy) + 0.5F +
                    jitter * (hash01(hx, hy, seed + 7919U) - 0.5F);
                const float d = std::hypot(px - x, py - y);
                if (d < d1) {
                    d2 = d1;
                    d1 = d;
                    nearest_x = hx;
                    nearest_y = hy;
                } else if (d < d2) {
                    d2 = d;
                }
            }
        float value = 0.F;
        if (mode == "f1")
            value = d1;
        else if (mode == "f2")
            value = d2 / 1.5F;
        else if (mode == "f2_f1")
            value = d2 - d1;
        else if (mode == "value")
            value = hash01(nearest_x, nearest_y, seed + 104729U);
        else
            value = 1.F - smoothstep(0.F, edge, d2 - d1);
        out.pixels[t] = clamp01(value);
    });
    return out;
}

Img gen_tile(const Params &p, std::uint32_t n) {
    Img out(n, n, 1);
    const std::uint32_t columns = whole(p.number("columns"));
    const std::uint32_t rows = whole(p.number("rows"));
    const float offset = p.number("offset");
    const float gap = std::max(p.number("gap"), 0.F) * 0.5F;
    const float bevel = std::max(p.number("bevel"), 0.F);
    const float variation = clamp01(p.number("height_variation"));
    const std::uint32_t seed = p.seed();
    const std::string &what = p.text("output");
    const auto cols = static_cast<float>(columns);
    const auto rws = static_cast<float>(rows);
    each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
        const float ry = v * rws;
        const auto row = static_cast<std::int64_t>(std::floor(ry));
        const float lv = ry - std::floor(ry);
        const float rx = u * cols + static_cast<float>(row & 1) * offset;
        const auto col = static_cast<std::int64_t>(std::floor(rx));
        const float lu = rx - std::floor(rx);
        const float dx = std::min(lu, 1.F - lu) / cols;
        const float dy = std::min(lv, 1.F - lv) / rws;
        const float d = std::min(dx, dy) - gap;
        const float rnd =
            hash01(static_cast<std::uint32_t>(wrap(col, columns)),
                   static_cast<std::uint32_t>(wrap(row, rows)), seed);
        const float shape = d <= 0.F    ? 0.F
                            : bevel > 0 ? smoothstep(0.F, bevel, d)
                                        : 1.F;
        float value = 0.F;
        if (what == "height")
            value = shape * (1.F - variation * rnd);
        else if (what == "random")
            value = d > 0.F ? rnd : 0.F;
        else
            value = d > 0.F ? 1.F : 0.F;
        out.pixels[t] = value;
    });
    return out;
}

Img gen_shape(const Params &p, std::uint32_t n) {
    Img out(n, n, 1);
    const float tiles = std::max(p.number("tiles"), 1e-3F);
    const float r = std::max(p.number("size"), 1e-4F) * 0.5F;
    const std::string &kind = p.text("kind");
    const float aa = 1.F / (static_cast<float>(n) / tiles);
    each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
        const float x = fract(u * tiles) - 0.5F;
        const float y = fract(v * tiles) - 0.5F;
        const float d = std::hypot(x, y);
        float value = 0.F;
        if (kind == "disc")
            value = 1.F - smoothstep(r - aa, r + aa, d);
        else if (kind == "square")
            value = 1.F - smoothstep(r - aa, r + aa,
                                     std::max(std::abs(x), std::abs(y)));
        else if (kind == "paraboloid")
            value = clamp01(1.F - (d / r) * (d / r));
        else
            value = d < r ? std::exp(-4.F * (d / r) * (d / r)) *
                                (1.F - smoothstep(r * 0.9F, r, d))
                          : 0.F;
        out.pixels[t] = value;
    });
    return out;
}

// Separable box blur with wrap, `radius` texels each side, in place.
void box_pass(Img &img, std::int64_t radius, bool horizontal) {
    const auto w = static_cast<std::int64_t>(img.width);
    const auto h = static_cast<std::int64_t>(img.height);
    const auto c = static_cast<std::int64_t>(img.channels);
    const std::int64_t lines = horizontal ? h : w;
    const std::int64_t len = horizontal ? w : h;
    const float inv = 1.F / static_cast<float>(2 * radius + 1);
    Img src = img;
    detail::parallel_for(
        static_cast<std::size_t>(lines), 8,
        [&](std::size_t l0, std::size_t l1) {
            std::vector<float> sum(static_cast<std::size_t>(c));
            for (auto line = static_cast<std::int64_t>(l0);
                 line < static_cast<std::int64_t>(l1); ++line) {
                const auto index = [&](std::int64_t i) {
                    i = wrap(i, len);
                    return static_cast<std::size_t>(
                        (horizontal ? line * w + i : i * w + line) * c);
                };
                std::ranges::fill(sum, 0.F);
                for (std::int64_t k = -radius; k <= radius; ++k)
                    for (std::int64_t ch = 0; ch < c; ++ch)
                        sum[static_cast<std::size_t>(ch)] +=
                            src.pixels[index(k) +
                                       static_cast<std::size_t>(ch)];
                for (std::int64_t i = 0; i < len; ++i) {
                    for (std::int64_t ch = 0; ch < c; ++ch)
                        img.pixels[index(i) + static_cast<std::size_t>(ch)] =
                            sum[static_cast<std::size_t>(ch)] * inv;
                    for (std::int64_t ch = 0; ch < c; ++ch)
                        sum[static_cast<std::size_t>(ch)] +=
                            src.pixels[index(i + radius + 1) +
                                       static_cast<std::size_t>(ch)] -
                            src.pixels[index(i - radius) +
                                       static_cast<std::size_t>(ch)];
                }
            }
        });
}

Img blur(const Img &in, float radius_fraction) {
    const float px = radius_fraction * static_cast<float>(in.width);
    // Three box passes approximate a Gaussian of this reach.
    const auto r = static_cast<std::int64_t>(std::lround(px / 1.7F));
    if (r < 1)
        return in;
    Img out = in;
    for (int pass = 0; pass < 3; ++pass) {
        box_pass(out, r, true);
        box_pass(out, r, false);
    }
    return out;
}

// Slope of a gray image per UV unit, by central differences over one texel.
std::array<float, 2> slope(const Img &g, std::int64_t x, std::int64_t y) {
    return {(g.at(x + 1, y, 0) - g.at(x - 1, y, 0)) * 0.5F *
                static_cast<float>(g.width),
            (g.at(x, y + 1, 0) - g.at(x, y - 1, 0)) * 0.5F *
                static_cast<float>(g.height)};
}

Img resample(const Img &in, std::uint32_t n) {
    if (in.width == n && in.height == n)
        return in;
    Img out(n, n, in.channels);
    each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
        for (std::uint32_t c = 0; c < in.channels; ++c)
            out.pixels[t * in.channels + c] = in.sample(u, v, c);
    });
    return out;
}

float blend_value(const std::string &mode, float b, float f) {
    constexpr float e = 1e-4F;
    if (mode == "normal")
        return f;
    if (mode == "multiply")
        return b * f;
    if (mode == "add")
        return b + f;
    if (mode == "subtract")
        return b - f;
    if (mode == "screen")
        return 1.F - (1.F - b) * (1.F - f);
    if (mode == "overlay")
        return b < 0.5F ? 2.F * b * f : 1.F - 2.F * (1.F - b) * (1.F - f);
    if (mode == "hard_light")
        return f < 0.5F ? 2.F * b * f : 1.F - 2.F * (1.F - b) * (1.F - f);
    if (mode == "soft_light")
        return (1.F - 2.F * f) * b * b + 2.F * f * b;
    if (mode == "darken")
        return std::min(b, f);
    if (mode == "lighten")
        return std::max(b, f);
    if (mode == "difference")
        return std::abs(b - f);
    if (mode == "divide")
        return b / std::max(f, e);
    if (mode == "color_dodge")
        return b / std::max(1.F - f, e);
    if (mode == "color_burn")
        return 1.F - (1.F - b) / std::max(f, e);
    return b + f - 1.F; // linear_burn
}

std::array<float, 3> rgb_to_hsl(float r, float g, float b) {
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b});
    const float l = (mx + mn) * 0.5F;
    if (mx - mn < 1e-6F)
        return {0.F, 0.F, l};
    const float d = mx - mn;
    const float s = l > 0.5F ? d / (2.F - mx - mn) : d / (mx + mn);
    float h = 0.F;
    if (mx == r)
        h = (g - b) / d + (g < b ? 6.F : 0.F);
    else if (mx == g)
        h = (b - r) / d + 2.F;
    else
        h = (r - g) / d + 4.F;
    return {h / 6.F, s, l};
}
float hue_channel(float p, float q, float t) {
    t = fract(t);
    if (t < 1.F / 6.F)
        return p + (q - p) * 6.F * t;
    if (t < 0.5F)
        return q;
    if (t < 2.F / 3.F)
        return p + (q - p) * (2.F / 3.F - t) * 6.F;
    return p;
}
std::array<float, 3> hsl_to_rgb(float h, float s, float l) {
    if (s <= 0.F)
        return {l, l, l};
    const float q = l < 0.5F ? l * (1.F + s) : l + s - l * s;
    const float p = 2.F * l - q;
    return {hue_channel(p, q, h + 1.F / 3.F), hue_channel(p, q, h),
            hue_channel(p, q, h - 1.F / 3.F)};
}

class Evaluator {
  public:
    Evaluator(const MaterialGraph &graph, std::uint32_t size,
              const GraphInputs &inputs)
        : graph_(graph), size_(size), inputs_(inputs) {}

    // Renders `wanted`, keeping each intermediate only until its last
    // consumer has run.
    std::map<std::string, Img> run(const std::set<std::string> &wanted) {
        std::vector<const GraphNode *> order;
        std::set<std::string> seen;
        std::function<void(const GraphNode &)> visit =
            [&](const GraphNode &n) {
                if (!seen.insert(n.id).second)
                    return;
                for (const auto &[port, source] : n.inputs)
                    visit(*graph_.find(source));
                order.push_back(&n);
            };
        for (const auto &id : wanted)
            visit(*graph_.find(id));
        std::map<std::string, std::size_t> uses;
        for (const auto *n : order)
            for (const auto &[port, source] : n->inputs)
                ++uses[source];
        std::map<std::string, Img> done;
        for (const auto *n : order) {
            done[n->id] = compute(*n, done);
            for (const auto &[port, source] : n->inputs)
                if (--uses[source] == 0 && !wanted.contains(source))
                    done.erase(source);
        }
        std::map<std::string, Img> result;
        for (const auto &id : wanted)
            result[id] = std::move(done.at(id));
        return result;
    }

  private:
    const Img *port(const GraphNode &n, const std::map<std::string, Img> &done,
                    const std::string &name) const {
        const auto it = n.inputs.find(name);
        return it == n.inputs.end() ? nullptr : &done.at(it->second);
    }
    const Img &need(const GraphNode &n, const std::map<std::string, Img> &done,
                    const std::string &name) const {
        const Img *img = port(n, done, name);
        if (img == nullptr)
            fail(n, "input '" + name + "' is not connected");
        return *img;
    }

    Img compute(const GraphNode &n, const std::map<std::string, Img> &done) {
        const Params p{n, *find_material_node_spec(n.type)};
        const std::uint32_t s = size_;
        const std::string &type = n.type;
        if (type == "uniform") {
            const List &color = p.list("color");
            if (color.size() == 1)
                return Img(s, s, 1, color[0]);
            if (color.size() != 3 && color.size() != 4)
                fail(n, "color needs 1, 3 or 4 values");
            Img out(s, s, 4, 1.F);
            for (std::size_t t = 0; t < out.texels(); ++t)
                for (std::size_t c = 0; c < color.size(); ++c)
                    out.pixels[t * 4 + c] = color[c];
            return out;
        }
        if (type == "white_noise") {
            Img out(s, s, 1);
            const std::uint32_t scale = whole(p.number("scale"));
            const std::uint32_t seed = p.seed();
            each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
                out.pixels[t] = hash01(
                    static_cast<std::uint32_t>(u * static_cast<float>(scale)),
                    static_cast<std::uint32_t>(v * static_cast<float>(scale)),
                    seed);
            });
            return out;
        }
        if (type == "perlin_noise")
            return gen_perlin(p, s);
        if (type == "cells")
            return gen_cells(p, s);
        if (type == "gradient") {
            Img out(s, s, 1);
            const float a = p.number("angle") * kPi / 180.F;
            const float dx = std::cos(a), dy = std::sin(a);
            const std::string &mode = p.text("mode");
            each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
                const float x = u - 0.5F, y = v - 0.5F;
                const float along = clamp01(
                    (x * dx + y * dy) /
                        (std::abs(dx) * 0.5F + std::abs(dy) * 0.5F) * 0.5F +
                    0.5F);
                if (mode == "linear")
                    out.pixels[t] = along;
                else if (mode == "mirror")
                    out.pixels[t] = 1.F - std::abs(2.F * along - 1.F);
                else
                    out.pixels[t] = clamp01(std::hypot(x, y) * 2.F);
            });
            return out;
        }
        if (type == "tile")
            return gen_tile(p, s);
        if (type == "checker") {
            Img out(s, s, 1);
            const float tiles = static_cast<float>(whole(p.number("tiles")));
            each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
                const auto cx = static_cast<std::int64_t>(u * tiles);
                const auto cy = static_cast<std::int64_t>(v * tiles);
                out.pixels[t] = ((cx + cy) & 1) != 0 ? 1.F : 0.F;
            });
            return out;
        }
        if (type == "shape")
            return gen_shape(p, s);
        if (type == "input") {
            const auto it = inputs_.find(p.text("name"));
            if (it == inputs_.end() || it->second.pixels.empty())
                return Img(s, s, 1, p.number("default"));
            return resample(it->second, s);
        }
        if (type == "levels") {
            const float il = p.number("in_low"), ih = p.number("in_high");
            const float g = std::max(p.number("gamma"), 1e-3F);
            const float ol = p.number("out_low"), oh = p.number("out_high");
            const float span = std::abs(ih - il) < 1e-6F ? 1e-6F : ih - il;
            return map_values(need(n, done, "input"), [&](float x) {
                const float t = std::pow(clamp01((x - il) / span), 1.F / g);
                return ol + t * (oh - ol);
            });
        }
        if (type == "invert")
            return map_values(need(n, done, "input"),
                              [](float x) { return 1.F - x; });
        if (type == "blur")
            return blur(need(n, done, "input"), p.number("radius"));
        if (type == "sharpen") {
            const Img &in = need(n, done, "input");
            const Img soft = blur(in, p.number("radius"));
            const float amount = p.number("amount");
            Img out = in;
            for (std::size_t i = 0; i < out.pixels.size(); ++i)
                out.pixels[i] += amount * (in.pixels[i] - soft.pixels[i]);
            return out;
        }
        if (type == "warp") {
            const Img &in = need(n, done, "input");
            const Img g = to_gray(need(n, done, "gradient"));
            const Img gs = resample(g, in.width);
            const float k = p.number("intensity") * 0.01F;
            return displace(in, [&](std::int64_t x, std::int64_t y) {
                const auto d = slope(gs, x, y);
                return std::array<float, 2>{d[0] * k, d[1] * k};
            });
        }
        if (type == "directional_warp") {
            const Img &in = need(n, done, "input");
            const Img *m = port(n, done, "intensity_map");
            const Img g = m != nullptr ? to_gray(*m) : Img(s, s, 1, 1.F);
            const float a = p.number("angle") * kPi / 180.F;
            const float k = p.number("intensity");
            return displace(in, [&](std::int64_t x, std::int64_t y) {
                const float amount = g.at(x, y, 0) * k;
                return std::array<float, 2>{std::cos(a) * amount,
                                            std::sin(a) * amount};
            });
        }
        if (type == "slope_blur") {
            const Img &in = need(n, done, "input");
            const Img g = to_gray(need(n, done, "slope"));
            const float reach = p.number("intensity");
            const std::uint32_t samples =
                std::clamp(whole(p.number("samples")), 1U, 64U);
            const std::string &mode = p.text("mode");
            Img out(in.width, in.height, in.channels);
            each_texel(out, [&](std::int64_t x, std::int64_t y, float u,
                                float v, std::size_t t) {
                auto d = slope(g, x, y);
                const float len = std::hypot(d[0], d[1]);
                if (len > 1e-6F) {
                    d[0] /= len;
                    d[1] /= len;
                }
                for (std::uint32_t c = 0; c < in.channels; ++c) {
                    float acc = mode == "min"   ? 1e9F
                                : mode == "max" ? -1e9F
                                                : 0.F;
                    for (std::uint32_t k = 0; k < samples; ++k) {
                        const float step = reach * static_cast<float>(k) /
                                           static_cast<float>(samples);
                        const float value =
                            in.sample(u + d[0] * step, v + d[1] * step, c);
                        acc = mode == "min"   ? std::min(acc, value)
                              : mode == "max" ? std::max(acc, value)
                                              : acc + value;
                    }
                    if (mode == "blur")
                        acc /= static_cast<float>(samples);
                    out.pixels[t * in.channels + c] = acc;
                }
            });
            return out;
        }
        if (type == "edge_detect") {
            const Img g = to_gray(need(n, done, "input"));
            const float w = std::max(p.number("width"),
                                     0.5F / static_cast<float>(g.width));
            const float k = p.number("contrast");
            Img out(g.width, g.height, 1);
            each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
                const float dx = g.sample(u + w, v, 0) - g.sample(u - w, v, 0);
                const float dy = g.sample(u, v + w, 0) - g.sample(u, v - w, 0);
                out.pixels[t] = clamp01(std::hypot(dx, dy) * k);
            });
            return out;
        }
        if (type == "histogram_scan") {
            // The ramp slides from wholly above 1 (position 0: all black) to
            // wholly below 0 (position 1: all white).
            const float width =
                std::max(1.F - clamp01(p.number("contrast")), 1e-4F);
            const float low =
                (1.F - clamp01(p.number("position"))) * (1.F + width) - width;
            Img g = to_gray(need(n, done, "input"));
            for (auto &x : g.pixels)
                x = clamp01((x - low) / width);
            return g;
        }
        if (type == "gradient_map") {
            const List &stops = p.list("stops");
            if (stops.size() < 4 || stops.size() % 4 != 0)
                fail(n, "stops need position, r, g, b per stop");
            std::vector<std::array<float, 4>> sorted;
            for (std::size_t i = 0; i < stops.size(); i += 4)
                sorted.push_back(
                    {stops[i], stops[i + 1], stops[i + 2], stops[i + 3]});
            std::ranges::stable_sort(sorted, {},
                                     [](const auto &stop) { return stop[0]; });
            const Img g = to_gray(need(n, done, "input"));
            Img out(g.width, g.height, 4, 1.F);
            for (std::size_t t = 0; t < g.texels(); ++t) {
                const float x = g.pixels[t];
                std::array<float, 3> c{sorted.front()[1], sorted.front()[2],
                                       sorted.front()[3]};
                if (x >= sorted.back()[0]) {
                    c = {sorted.back()[1], sorted.back()[2], sorted.back()[3]};
                } else {
                    for (std::size_t i = 0; i + 1 < sorted.size(); ++i)
                        if (x >= sorted[i][0] && x < sorted[i + 1][0]) {
                            const float f =
                                (x - sorted[i][0]) /
                                std::max(sorted[i + 1][0] - sorted[i][0],
                                         1e-8F);
                            for (std::size_t k = 0; k < 3; ++k)
                                c[k] =
                                    sorted[i][k + 1] +
                                    (sorted[i + 1][k + 1] - sorted[i][k + 1]) *
                                        f;
                            break;
                        }
                }
                std::copy(c.begin(), c.end(),
                          out.pixels.begin() +
                              static_cast<std::ptrdiff_t>(t * 4));
            }
            return out;
        }
        if (type == "hsl") {
            Img out = to_color(need(n, done, "input"));
            const float dh = p.number("hue"), ds = p.number("saturation"),
                        dl = p.number("lightness");
            for (std::size_t t = 0; t < out.texels(); ++t) {
                float *px = &out.pixels[t * 4];
                auto hsl =
                    rgb_to_hsl(clamp01(px[0]), clamp01(px[1]), clamp01(px[2]));
                const auto rgb =
                    hsl_to_rgb(fract(hsl[0] + dh), clamp01(hsl[1] + ds),
                               clamp01(hsl[2] + dl));
                std::copy(rgb.begin(), rgb.end(), px);
            }
            return out;
        }
        if (type == "transform") {
            const Img &in = need(n, done, "input");
            const float tiles = p.number("tiles");
            const float a = -p.number("rotation") * kPi / 180.F;
            const List &offset = p.list("offset");
            const float ou = offset.empty() ? 0.F : offset[0];
            const float ov = offset.size() < 2 ? 0.F : offset[1];
            const List &stretch = p.list("scale");
            const float ku = stretch.empty() ? 1.F : stretch[0];
            const float kv = stretch.size() < 2 ? ku : stretch[1];
            Img out(in.width, in.height, in.channels);
            each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
                const float x = u - 0.5F, y = v - 0.5F;
                const float su =
                    (x * std::cos(a) - y * std::sin(a)) * tiles * ku + 0.5F -
                    ou;
                const float sv =
                    (x * std::sin(a) + y * std::cos(a)) * tiles * kv + 0.5F -
                    ov;
                for (std::uint32_t c = 0; c < in.channels; ++c)
                    out.pixels[t * in.channels + c] = in.sample(su, sv, c);
            });
            return out;
        }
        if (type == "blend") {
            const Img *fg = port(n, done, "foreground");
            const Img *bg = port(n, done, "background");
            const Img *mask = port(n, done, "mask");
            const Img fallback(s, s, 1, 0.F);
            if (fg == nullptr)
                return bg != nullptr ? *bg : fallback;
            if (bg == nullptr)
                bg = &fallback;
            const std::uint32_t c = std::max(fg->channels, bg->channels);
            const std::string &mode = p.text("mode");
            const float opacity = p.number("opacity");
            const Img m = mask != nullptr ? to_gray(*mask) : Img{};
            Img out(s, s, c);
            each_texel(out, [&](std::int64_t x, std::int64_t y, float, float,
                                std::size_t t) {
                const auto f = fg->rgba(x, y);
                const auto b = bg->rgba(x, y);
                float a = opacity * f[3];
                if (mask != nullptr)
                    a *= m.at(x, y, 0);
                a = clamp01(a);
                for (std::uint32_t k = 0; k < std::min(c, 3U); ++k)
                    out.pixels[t * c + k] = clamp01(
                        b[k] * (1.F - a) + blend_value(mode, b[k], f[k]) * a);
                if (c == 4)
                    out.pixels[t * 4 + 3] = a + b[3] * (1.F - a);
            });
            return out;
        }
        if (type == "grayscale")
            return to_gray(need(n, done, "input"));
        if (type == "channel") {
            const Img &in = need(n, done, "input");
            const auto c = static_cast<std::uint32_t>(
                std::clamp(std::lround(p.number("channel")), 0L, 3L));
            Img out(in.width, in.height, 1);
            each_texel(out,
                       [&](std::int64_t x, std::int64_t y, float, float,
                           std::size_t t) { out.pixels[t] = in.at(x, y, c); });
            return out;
        }
        if (type == "merge_rgba") {
            Img out(s, s, 4, 1.F);
            const char *names[]{"r", "g", "b", "a"};
            for (std::uint32_t c = 0; c < 4; ++c) {
                const Img *in = port(n, done, names[c]);
                if (in == nullptr) {
                    if (c < 3)
                        for (std::size_t t = 0; t < out.texels(); ++t)
                            out.pixels[t * 4 + c] = 0.F;
                    continue;
                }
                const Img g = to_gray(*in);
                for (std::size_t t = 0; t < out.texels(); ++t)
                    out.pixels[t * 4 + c] = g.pixels[t];
            }
            return out;
        }
        if (type == "normal_from_height") {
            const Img g = to_gray(need(n, done, "input"));
            const float k = p.number("intensity");
            Img out(g.width, g.height, 4, 1.F);
            each_texel(out, [&](std::int64_t x, std::int64_t y, float, float,
                                std::size_t t) {
                const auto d = slope(g, x, y);
                const float nx = -d[0] * k, ny = -d[1] * k;
                const float len = std::sqrt(nx * nx + ny * ny + 1.F);
                out.pixels[t * 4] = 0.5F + 0.5F * nx / len;
                out.pixels[t * 4 + 1] = 0.5F + 0.5F * ny / len;
                out.pixels[t * 4 + 2] = 0.5F + 0.5F / len;
            });
            return out;
        }
        if (type == "curvature") {
            // Height against its own neighbourhood average: a band along
            // every ridge and crease as wide as the radius, the way a baked
            // curvature map reads.
            const Img g = to_gray(need(n, done, "input"));
            const Img around =
                blur(g, std::max(p.number("radius"),
                                 1.F / static_cast<float>(g.width)));
            const float k = p.number("intensity");
            Img out(g.width, g.height, 1);
            for (std::size_t t = 0; t < out.texels(); ++t)
                out.pixels[t] =
                    clamp01(0.5F + (g.pixels[t] - around.pixels[t]) * k);
            return out;
        }
        if (type == "ambient_occlusion") {
            const Img g = to_gray(need(n, done, "input"));
            const float r = std::max(p.number("radius"),
                                     1.F / static_cast<float>(g.width));
            const float k = p.number("intensity");
            Img out(g.width, g.height, 1);
            each_texel(out, [&](auto, auto, float u, float v, std::size_t t) {
                const float h = g.sample(u, v, 0);
                float occlusion = 0.F;
                for (int i = 0; i < 12; ++i) {
                    const float a = static_cast<float>(i) * kPi / 6.F;
                    for (const float f : {0.25F, 0.5F, 1.F})
                        occlusion += std::max(
                            0.F, g.sample(u + std::cos(a) * r * f,
                                          v + std::sin(a) * r * f, 0) -
                                     h);
                }
                out.pixels[t] = clamp01(1.F - k * occlusion / 36.F);
            });
            return out;
        }
        if (type == "color_match") {
            const List &colors = p.list("colors");
            if (colors.size() % 3 != 0 || colors.size() > kColorMatchLimit * 3)
                fail(n, "colors needs whole RGB triples, at most 16");
            const float tolerance = std::max(p.number("tolerance"), 0.F);
            const float softness = std::max(p.number("softness"), 1e-4F);
            const Img &in = need(n, done, "input");
            Img out(in.width, in.height, 1);
            each_texel(out, [&](std::int64_t x, std::int64_t y, float, float,
                                std::size_t t) {
                float nearest = 1e30F;
                for (std::size_t c = 0; c < colors.size(); c += 3)
                    nearest = std::min(
                        nearest, std::hypot(in.at(x, y, 0) - colors[c],
                                            in.at(x, y, 1) - colors[c + 1],
                                            in.at(x, y, 2) - colors[c + 2]));
                out.pixels[t] =
                    1.F - smoothstep(tolerance, tolerance + softness, nearest);
            });
            return out;
        }
        if (type == "threshold") {
            const float at = p.number("value");
            Img g = to_gray(need(n, done, "input"));
            for (auto &x : g.pixels)
                x = x >= at ? 1.F : 0.F;
            return g;
        }
        if (type == "quantize") {
            const auto steps =
                static_cast<float>(std::max(2U, whole(p.number("steps"))) - 1);
            return map_values(need(n, done, "input"), [&](float x) {
                return std::round(clamp01(x) * steps) / steps;
            });
        }
        if (type == "math") {
            const Img &a = need(n, done, "a");
            const Img *b = port(n, done, "b");
            const float constant = p.number("value");
            const std::string &op = p.text("op");
            const std::uint32_t c =
                b == nullptr ? a.channels : std::max(a.channels, b->channels);
            Img out(s, s, c);
            each_texel(out, [&](std::int64_t x, std::int64_t y, float, float,
                                std::size_t t) {
                for (std::uint32_t k = 0; k < c; ++k) {
                    const float l = a.at(x, y, k);
                    const float r = b != nullptr ? b->at(x, y, k) : constant;
                    float v = 0.F;
                    if (k == 3 && c == 4)
                        v = l;
                    else if (op == "add")
                        v = l + r;
                    else if (op == "subtract")
                        v = l - r;
                    else if (op == "multiply")
                        v = l * r;
                    else if (op == "divide")
                        v = l / (std::abs(r) < 1e-6F ? 1e-6F : r);
                    else if (op == "min")
                        v = std::min(l, r);
                    else if (op == "max")
                        v = std::max(l, r);
                    else
                        v = std::pow(std::max(l, 0.F), r);
                    out.pixels[t * c + k] = v;
                }
            });
            return out;
        }
        fail(n, "has no implementation");
    }

    // Samples `in` at each texel's UV plus the offset `by` gives.
    template <typename Offset> Img displace(const Img &in, Offset &&by) const {
        Img out(in.width, in.height, in.channels);
        each_texel(out, [&](std::int64_t x, std::int64_t y, float u, float v,
                            std::size_t t) {
            const auto d = by(x, y);
            for (std::uint32_t c = 0; c < in.channels; ++c)
                out.pixels[t * in.channels + c] =
                    in.sample(u + d[0], v + d[1], c);
        });
        return out;
    }

    const MaterialGraph &graph_;
    std::uint32_t size_;
    const GraphInputs &inputs_;
};

void check_size(std::uint32_t size) {
    if (size == 0 || size > 8192)
        throw std::invalid_argument("material size must be 1..8192");
}

} // namespace

std::map<std::string, GraphImage>
render_material_graph(const MaterialGraph &graph, std::uint32_t size,
                      const GraphInputs &inputs) {
    check_size(size);
    validate_material_graph(graph);
    std::set<std::string> wanted;
    for (const auto &[name, node] : graph.outputs)
        wanted.insert(node);
    auto images = Evaluator(graph, size, inputs).run(wanted);
    std::map<std::string, GraphImage> result;
    for (const auto &[name, node] : graph.outputs)
        result[name] = images.at(node);
    return result;
}

GraphImage render_material_node(const MaterialGraph &graph,
                                std::string_view node, std::uint32_t size,
                                const GraphInputs &inputs) {
    check_size(size);
    validate_material_graph(graph);
    if (graph.find(node) == nullptr)
        throw std::invalid_argument("no material node '" + std::string(node) +
                                    "'");
    const std::string id(node);
    return std::move(Evaluator(graph, size, inputs).run({id}).at(id));
}

GraphInputs material_preview_inputs(std::uint32_t size) {
    MaterialGraph g;
    const auto blocks = g.add("tile", {{"columns", 3.F},
                                       {"rows", 4.F},
                                       {"offset", 0.5F},
                                       {"gap", 0.03F},
                                       {"bevel", 0.06F},
                                       {"height_variation", 0.F}});
    const auto dents = g.add(
        "perlin_noise", {{"scale", 6.F}, {"octaves", 2.F}, {"seed", 3.F}});
    const auto height =
        g.add("blend", {{"mode", std::string("multiply")}, {"opacity", 0.25F}},
              {{"foreground", dents}, {"background", blocks}});
    g.output("height", height);
    g.output("curvature",
             g.add("curvature", {{"radius", 0.015F}, {"intensity", 5.F}},
                   {{"input", height}}));
    g.output(
        "ambient_occlusion",
        g.add("ambient_occlusion", {{"radius", 0.04F}}, {{"input", height}}));
    g.output("world_normal",
             g.add("normal_from_height", {}, {{"input", height}}));
    g.output("thickness",
             g.add("blur", {{"radius", 0.03F}}, {{"input", height}}));
    return render_material_graph(g, size);
}

// --- JSON
// ------------------------------------------------------------------------

namespace {

std::string value_json(const GraphValue &value) {
    if (const auto *f = std::get_if<float>(&value))
        return json::number(*f);
    if (const auto *s = std::get_if<std::string>(&value))
        return json::quote(*s);
    std::string out = "[";
    const auto &list = std::get<List>(value);
    for (std::size_t i = 0; i < list.size(); ++i)
        out += (i ? ", " : "") + json::number(list[i]);
    return out + "]";
}

// A small recursive-descent reader for the subset the format uses.
GraphValue json_value(const json::Value &j, const std::string &where) {
    switch (j.kind) {
    case json::Kind::number:
        return static_cast<float>(j.number);
    case json::Kind::boolean:
        return j.boolean ? 1.F : 0.F;
    case json::Kind::string:
        return j.text;
    case json::Kind::array: {
        List list;
        for (const auto &item : j.items) {
            if (item.kind != json::Kind::number)
                throw std::invalid_argument(where + ": lists hold numbers");
            list.push_back(static_cast<float>(item.number));
        }
        return list;
    }
    default:
        throw std::invalid_argument(where + ": unsupported value");
    }
}

const std::string kFormat = "formwright.material/1";

} // namespace

std::string material_graph_to_json(const MaterialGraph &graph) {
    std::string out = "{\n  \"format\": " + json::quote(kFormat) +
                      ",\n  \"name\": " + json::quote(graph.name) +
                      ",\n  \"size\": " + std::to_string(graph.size) +
                      ",\n  \"nodes\": [";
    for (std::size_t i = 0; i < graph.nodes.size(); ++i) {
        const auto &node = graph.nodes[i];
        out += i ? ",\n    {" : "\n    {";
        out += "\"id\": " + json::quote(node.id) +
               ", \"type\": " + json::quote(node.type);
        if (!node.params.empty()) {
            out += ", \"params\": {";
            bool first = true;
            for (const auto &[k, v] : node.params) {
                out += (first ? "" : ", ") + json::quote(k) + ": " +
                       value_json(v);
                first = false;
            }
            out += "}";
        }
        if (!node.inputs.empty()) {
            out += ", \"inputs\": {";
            bool first = true;
            for (const auto &[k, v] : node.inputs) {
                out += (first ? "" : ", ") + json::quote(k) + ": " +
                       json::quote(v);
                first = false;
            }
            out += "}";
        }
        out += "}";
    }
    out += graph.nodes.empty() ? "],\n" : "\n  ],\n";
    out += "  \"outputs\": {";
    bool first = true;
    for (const auto &[k, v] : graph.outputs) {
        out += (first ? "" : ", ") + json::quote(k) + ": " + json::quote(v);
        first = false;
    }
    return out + "}\n}\n";
}

MaterialGraph material_graph_from_json(std::string_view text) {
    const json::Value doc = json::parse(text, "material JSON");
    return material_graph_from_value(doc);
}

MaterialGraph material_graph_from_value(const json::Value &doc) {
    if (doc.kind != json::Kind::object)
        throw std::invalid_argument("material JSON must be an object");
    const auto *format = doc.get("format");
    if (format == nullptr || format->kind != json::Kind::string ||
        format->text != kFormat)
        throw std::invalid_argument("material JSON format must be " + kFormat);
    MaterialGraph graph;
    if (const auto *name = doc.get("name");
        name != nullptr && name->kind == json::Kind::string)
        graph.name = name->text;
    if (const auto *size = doc.get("size");
        size != nullptr && size->kind == json::Kind::number) {
        if (size->number < 1 || size->number > 8192)
            throw std::invalid_argument("material size must be 1..8192");
        graph.size = static_cast<std::uint32_t>(size->number);
    }
    const auto *nodes = doc.get("nodes");
    if (nodes == nullptr || nodes->kind != json::Kind::array)
        throw std::invalid_argument("material JSON needs a nodes array");
    for (const auto &item : nodes->items) {
        if (item.kind != json::Kind::object)
            throw std::invalid_argument("each node must be an object");
        const auto *id = item.get("id");
        const auto *type = item.get("type");
        if (id == nullptr || id->kind != json::Kind::string ||
            type == nullptr || type->kind != json::Kind::string)
            throw std::invalid_argument("each node needs string id and type");
        GraphNode node{id->text, type->text, {}, {}};
        if (const auto *params = item.get("params")) {
            if (params->kind != json::Kind::object)
                throw std::invalid_argument(node.id + ": params is an object");
            for (const auto &[k, v] : params->members)
                node.params[k] = json_value(v, node.id + "." + k);
        }
        if (const auto *inputs = item.get("inputs")) {
            if (inputs->kind != json::Kind::object)
                throw std::invalid_argument(node.id + ": inputs is an object");
            for (const auto &[k, v] : inputs->members) {
                if (v.kind != json::Kind::string)
                    throw std::invalid_argument(node.id + ": input '" + k +
                                                "' must name a node");
                node.inputs[k] = v.text;
            }
        }
        graph.nodes.push_back(std::move(node));
    }
    if (const auto *outputs = doc.get("outputs")) {
        if (outputs->kind != json::Kind::object)
            throw std::invalid_argument("outputs must be an object");
        for (const auto &[k, v] : outputs->members) {
            if (v.kind != json::Kind::string)
                throw std::invalid_argument("output '" + k +
                                            "' must name a node");
            graph.outputs[k] = v.text;
        }
    }
    validate_material_graph(graph);
    return graph;
}

std::uint64_t material_graph_hash(const MaterialGraph &graph) {
    std::uint64_t h = 1469598103934665603ULL;
    for (const char ch : material_graph_to_json(graph)) {
        h ^= static_cast<unsigned char>(ch);
        h *= 1099511628211ULL;
    }
    return h;
}

void write_graph_image_png(const GraphImage &image, const std::string &path) {
    if (image.pixels.empty())
        throw std::invalid_argument("empty image");
    const std::uint32_t c = image.channels;
    std::vector<unsigned char> bytes(image.pixels.size());
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<unsigned char>(
            std::lround(clamp01(image.pixels[i]) * 255.F));
    std::string png;
    const auto sink = [](void *context, void *data, int size) {
        static_cast<std::string *>(context)->append(
            static_cast<char *>(data), static_cast<std::size_t>(size));
    };
    if (stbi_write_png_to_func(sink, &png, static_cast<int>(image.width),
                               static_cast<int>(image.height),
                               static_cast<int>(c), bytes.data(),
                               static_cast<int>(image.width * c)) == 0)
        throw std::runtime_error("could not encode " + path);
    std::ofstream file(path, std::ios::binary);
    if (!file.write(png.data(), static_cast<std::streamsize>(png.size())))
        throw std::runtime_error("could not write " + path);
}

} // namespace dcc
