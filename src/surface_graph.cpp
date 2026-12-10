#include "dcc/surface_graph.hpp"

#include "dcc/environment.hpp"
#include "json_value.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace dcc::surface {

namespace {

using json::Value;
using world::OutputInfo;
using world::ParamInfo;
using world::ParamKind;
using world::Socket;
using V3 = std::array<float, 3>;

struct Param {
    std::string name;
    ParamKind kind;
    Socket socket;
    std::string doc;
    float lo{0.F}, hi{1.F};
    V3 fallback{};
    std::vector<std::string> words{};
};
Param num(std::string name, float lo, float hi, float fallback,
          std::string doc = {}) {
    return {std::move(name),
            ParamKind::number,
            Socket::value,
            std::move(doc),
            lo,
            hi,
            {fallback, fallback, fallback}};
}
Param col(std::string name, V3 fallback, std::string doc = {}) {
    return {std::move(name),
            ParamKind::color,
            Socket::color,
            std::move(doc),
            0.F,
            1.F,
            fallback};
}
Param vec(std::string name, V3 fallback, std::string doc = {}) {
    return {std::move(name), ParamKind::color,
            Socket::vector,  std::move(doc),
            -10.F,           10.F,
            fallback};
}
// A link and nothing else: unlinked, the node has its own idea of it.
Param feed(std::string name, Socket socket, std::string doc = {}) {
    return {std::move(name), ParamKind::field, socket, std::move(doc)};
}
Param word(std::string name, std::vector<std::string> words,
           std::string doc = {}) {
    return {std::move(name),
            ParamKind::word,
            Socket::value,
            std::move(doc),
            0.F,
            1.F,
            {},
            std::move(words)};
}

enum class Kind : std::uint8_t {
    output,
    principled,
    diffuse,
    glossy,
    glass,
    emission,
    transparent,
    mix_shader,
    add_shader,
    principled_volume,
    volume_scatter,
    volume_absorption,
    tex_coord,
    uv_map,
    geometry,
    rgb,
    value,
    image,
    noise,
    voronoi,
    checker,
    gradient,
    wave,
    mix,
    invert,
    gamma,
    bright_contrast,
    hsv,
    rgb_curves,
    color_ramp,
    math,
    map_range,
    clamp,
    rgb_to_bw,
    separate,
    combine,
    mapping,
    vector_math,
    bump,
    normal_map
};

struct Spec {
    const char *name;
    Kind kind;
    const char *doc;
    std::vector<Param> params;
    std::vector<OutputInfo> outputs;
};

const std::vector<std::string> kBlends{
    "mix",        "darken",      "multiply", "color_burn", "lighten",
    "screen",     "color_dodge", "add",      "overlay",    "soft_light",
    "difference", "subtract",    "divide"};
const std::vector<std::string> kMath{
    "add",  "subtract", "multiply", "divide",  "power",     "logarithm",
    "sqrt", "absolute", "minimum",  "maximum", "less_than", "greater_than",
    "sign", "round",    "floor",    "ceil",    "fract",     "modulo",
    "sine", "cosine",   "tangent"};
const std::vector<std::string> kVectorMath{
    "add",         "subtract", "multiply", "divide", "cross_product",
    "dot_product", "distance", "length",   "scale",  "normalize"};
const std::vector<std::string> kGradients{"linear",   "quadratic", "easing",
                                          "diagonal", "spherical", "radial"};

OutputInfo out(const char *name, const char *label, Socket socket) {
    return {name, label, socket, {}};
}

// A table, not logic: inputs in the order the Evaluator reads them.
// NOLINTNEXTLINE(readability-function-size)
const std::vector<Spec> &specs() {
    const Socket S = Socket::shader;
    const Socket V = Socket::vector;
    static const std::vector<Spec> table{
        {"material_output",
         Kind::output,
         "What the material is: the shader linked to Surface, and the one "
         "linked to Volume filling its inside. A Volume with no Surface "
         "lets rays through its boundary.",
         {feed("surface", S, "The surface shader"),
          feed("volume", S, "The volume shader")},
         {}},
        {"principled_bsdf",
         Kind::principled,
         "Blender's Principled BSDF: one physically based surface.",
         {col("base_color", {0.8F, 0.8F, 0.8F}, "Diffuse or metal colour"),
          num("metallic", 0.F, 1.F, 0.F, "Metal, 1, or dielectric, 0"),
          num("roughness", 0.F, 1.F, 0.5F, "Microfacet roughness"),
          num("ior", 1.F, 4.F, 1.5F, "Index of refraction"),
          num("alpha", 0.F, 1.F, 1.F, "Coverage"),
          feed("normal", V, "From a Bump or Normal Map"),
          num("subsurface", 0.F, 1.F, 0.F, "How much scatters inside"),
          {"subsurface_radius",
           ParamKind::color,
           Socket::vector,
           "How far, per channel, in scene units",
           0.F,
           1.F,
           {0.12F, 0.06F, 0.03F}},
          num("specular", 0.F, 1.F, 0.5F, "Blender's Specular IOR Level"),
          col("specular_tint", {1.F, 1.F, 1.F}, "Dielectric specular tint"),
          num("transmission", 0.F, 1.F, 0.F, "Glass-like share"),
          num("coat", 0.F, 1.F, 0.F, "Clearcoat weight"),
          num("coat_roughness", 0.F, 1.F, 0.03F, "Clearcoat roughness"),
          num("sheen", 0.F, 1.F, 0.F, "Sheen weight"),
          num("sheen_roughness", 0.F, 1.F, 0.5F, "Sheen roughness"),
          col("sheen_tint", {1.F, 1.F, 1.F}, "Sheen colour"),
          col("emission", {0.F, 0.F, 0.F}, "Emission colour"),
          num("emission_strength", 0.F, 100.F, 1.F, "Emission brightness")},
         {out("bsdf", "BSDF", S)}},
        {"diffuse_bsdf",
         Kind::diffuse,
         "Lambertian diffuse.",
         {col("color", {0.8F, 0.8F, 0.8F}), feed("normal", V)},
         {out("bsdf", "BSDF", S)}},
        {"glossy_bsdf",
         Kind::glossy,
         "A mirror-like reflection; stands in as a metal of its colour.",
         {col("color", {0.8F, 0.8F, 0.8F}), num("roughness", 0.F, 1.F, 0.5F),
          feed("normal", V)},
         {out("bsdf", "BSDF", S)}},
        {"glass_bsdf",
         Kind::glass,
         "Glass: full transmission.",
         {col("color", {1.F, 1.F, 1.F}), num("roughness", 0.F, 1.F, 0.F),
          num("ior", 1.F, 4.F, 1.5F), feed("normal", V)},
         {out("bsdf", "BSDF", S)}},
        {"emission",
         Kind::emission,
         "Light from the surface.",
         {col("color", {1.F, 1.F, 1.F}), num("strength", 0.F, 100.F, 1.F)},
         {out("emission", "Emission", S)}},
        {"transparent_bsdf",
         Kind::transparent,
         "See through: mixing it in lowers the material's alpha.",
         {},
         {out("bsdf", "BSDF", S)}},
        {"mix_shader",
         Kind::mix_shader,
         "Blends two shaders by Fac; their inputs are blended per texel.",
         {num("fac", 0.F, 1.F, 0.5F), feed("a", S), feed("b", S)},
         {out("shader", "Shader", S)}},
        {"add_shader",
         Kind::add_shader,
         "Adds two shaders: emission sums, surfaces average, volumes add.",
         {feed("a", S), feed("b", S)},
         {out("shader", "Shader", S)}},
        {"principled_volume",
         Kind::principled_volume,
         "Blender's Principled Volume, uniform: scattering, absorption and "
         "emission inside. Linked inputs take their average.",
         {col("color", {0.5F, 0.5F, 0.5F}, "Scattering colour"),
          num("density", 0.F, 100.F, 1.F, "Per scene unit"),
          num("anisotropy", -1.F, 1.F, 0.F,
              "Forward, positive, or back, negative, scattering"),
          col("absorption_color", {0.F, 0.F, 0.F}, "Tints what is absorbed"),
          num("emission_strength", 0.F, 100.F, 0.F, "Light per unit length"),
          col("emission_color", {1.F, 1.F, 1.F}, "Emission colour")},
         {out("volume", "Volume", S)}},
        {"volume_scatter",
         Kind::volume_scatter,
         "Scattering without absorption.",
         {col("color", {0.8F, 0.8F, 0.8F}), num("density", 0.F, 100.F, 1.F),
          num("anisotropy", -1.F, 1.F, 0.F)},
         {out("volume", "Volume", S)}},
        {"volume_absorption",
         Kind::volume_absorption,
         "Absorption alone: what the colour does not pass is absorbed.",
         {col("color", {0.8F, 0.8F, 0.8F}), num("density", 0.F, 100.F, 1.F)},
         {out("volume", "Volume", S)}},
        {"texture_coordinate",
         Kind::tex_coord,
         "Coordinates on the surface. Generated and Object read the first "
         "object using the material.",
         {},
         {out("generated", "Generated", V), out("normal", "Normal", V),
          out("uv", "UV", V), out("object", "Object", V)}},
        {"uv_map", Kind::uv_map, "The mesh's UVs.", {}, {out("uv", "UV", V)}},
        {"geometry",
         Kind::geometry,
         "The surface's position and normal.",
         {},
         {out("position", "Position", V), out("normal", "Normal", V)}},
        {"rgb",
         Kind::rgb,
         "A colour.",
         {col("color", {0.5F, 0.5F, 0.5F})},
         {out("color", "Color", Socket::color)}},
        {"value",
         Kind::value,
         "A number.",
         {num("value", -10.F, 10.F, 0.5F)},
         {out("value", "Value", Socket::value)}},
        {"image_texture",
         Kind::image,
         "An image file, or a map of the scene. Wired straight into a "
         "Principled input it is bound as it is; otherwise it is baked.",
         {{"image", ParamKind::path, Socket::color, "Click to choose a file"},
          word("color_space", {"srgb", "non_color"},
               "Non-Color for data such as roughness and normals"),
          feed("vector", V, "Unlinked: the UVs")},
         {out("color", "Color", Socket::color),
          out("alpha", "Alpha", Socket::value)}},
        {"noise_texture",
         Kind::noise,
         "Fractal Perlin noise, as Blender's.",
         {feed("vector", V, "Unlinked: Generated"),
          num("scale", 0.F, 100.F, 5.F), num("detail", 0.F, 15.F, 2.F),
          num("roughness", 0.F, 1.F, 0.5F), num("lacunarity", 0.F, 10.F, 2.F),
          num("distortion", 0.F, 10.F, 0.F)},
         {out("fac", "Fac", Socket::value),
          out("color", "Color", Socket::color)}},
        {"voronoi_texture",
         Kind::voronoi,
         "Worley cells: distance to the nearest point, F1 Euclidean.",
         {feed("vector", V, "Unlinked: Generated"),
          num("scale", 0.F, 100.F, 5.F), num("randomness", 0.F, 1.F, 1.F)},
         {out("distance", "Distance", Socket::value),
          out("color", "Color", Socket::color),
          out("position", "Position", V)}},
        {"checker_texture",
         Kind::checker,
         "A 3D checkerboard.",
         {feed("vector", V, "Unlinked: Generated"),
          col("color1", {0.8F, 0.8F, 0.8F}), col("color2", {0.2F, 0.2F, 0.2F}),
          num("scale", 0.F, 100.F, 5.F)},
         {out("color", "Color", Socket::color),
          out("fac", "Fac", Socket::value)}},
        {"gradient_texture",
         Kind::gradient,
         "A gradient along X, or round the origin.",
         {feed("vector", V, "Unlinked: Generated"),
          word("gradient", kGradients)},
         {out("color", "Color", Socket::color),
          out("fac", "Fac", Socket::value)}},
        {"wave_texture",
         Kind::wave,
         "Sine bands along X, disturbed by noise.",
         {feed("vector", V, "Unlinked: Generated"),
          num("scale", 0.F, 100.F, 5.F), num("distortion", 0.F, 20.F, 0.F),
          num("detail", 0.F, 15.F, 2.F)},
         {out("color", "Color", Socket::color),
          out("fac", "Fac", Socket::value)}},
        {"mix",
         Kind::mix,
         "Mix Color: B over A by Factor.",
         {word("blend", kBlends), num("fac", 0.F, 1.F, 0.5F),
          col("a", {0.5F, 0.5F, 0.5F}), col("b", {0.5F, 0.5F, 0.5F})},
         {out("result", "Result", Socket::color)}},
        {"invert",
         Kind::invert,
         "One minus the colour, by Factor.",
         {num("fac", 0.F, 1.F, 1.F), col("input", {0.F, 0.F, 0.F})},
         {out("color", "Color", Socket::color)}},
        {"gamma",
         Kind::gamma,
         "Raises the colour to a power.",
         {col("input", {1.F, 1.F, 1.F}), num("gamma", 0.F, 5.F, 1.F)},
         {out("color", "Color", Socket::color)}},
        {"bright_contrast",
         Kind::bright_contrast,
         "Brightness and contrast.",
         {col("input", {1.F, 1.F, 1.F}), num("bright", -1.F, 1.F, 0.F),
          num("contrast", -1.F, 1.F, 0.F)},
         {out("color", "Color", Socket::color)}},
        {"hsv",
         Kind::hsv,
         "Hue, Saturation, Value; hue 0.5 and the others 1 change nothing.",
         {col("input", {0.8F, 0.8F, 0.8F}), num("hue", 0.F, 1.F, 0.5F),
          num("saturation", 0.F, 2.F, 1.F), num("value", 0.F, 2.F, 1.F),
          num("fac", 0.F, 1.F, 1.F)},
         {out("color", "Color", Socket::color)}},
        {"rgb_curves",
         Kind::rgb_curves,
         "Curves: C on every channel, then R, G and B.",
         {num("fac", 0.F, 1.F, 1.F),
          col("input", {1.F, 1.F, 1.F}),
          {"curves", ParamKind::curve, Socket::value, "The curves"}},
         {out("color", "Color", Socket::color)}},
        {"color_ramp",
         Kind::color_ramp,
         "Maps a number to a colour through stops.",
         {num("input", 0.F, 1.F, 0.5F),
          {"stops", ParamKind::stops, Socket::color, "The stops"}},
         {out("color", "Color", Socket::color),
          out("alpha", "Alpha", Socket::value)}},
        {"math",
         Kind::math,
         "Arithmetic on numbers.",
         {word("op", kMath), num("a", -10.F, 10.F, 0.5F),
          num("b", -10.F, 10.F, 0.5F)},
         {out("value", "Value", Socket::value)}},
        {"map_range",
         Kind::map_range,
         "Remaps a number linearly from one range to another, clamped.",
         {num("input", 0.F, 1.F, 1.F), num("from_min", -10.F, 10.F, 0.F),
          num("from_max", -10.F, 10.F, 1.F), num("to_min", -10.F, 10.F, 0.F),
          num("to_max", -10.F, 10.F, 1.F)},
         {out("value", "Result", Socket::value)}},
        {"clamp",
         Kind::clamp,
         "Keeps a number within Min and Max.",
         {num("input", -10.F, 10.F, 1.F), num("min", -10.F, 10.F, 0.F),
          num("max", -10.F, 10.F, 1.F)},
         {out("value", "Result", Socket::value)}},
        {"rgb_to_bw",
         Kind::rgb_to_bw,
         "A colour's luminance.",
         {col("input", {0.5F, 0.5F, 0.5F})},
         {out("value", "Val", Socket::value)}},
        {"separate",
         Kind::separate,
         "Separate XYZ.",
         {vec("input", {0.F, 0.F, 0.F})},
         {out("x", "X", Socket::value), out("y", "Y", Socket::value),
          out("z", "Z", Socket::value)}},
        {"combine",
         Kind::combine,
         "Combine XYZ.",
         {num("x", -10.F, 10.F, 0.F), num("y", -10.F, 10.F, 0.F),
          num("z", -10.F, 10.F, 0.F)},
         {out("vector", "Vector", V)}},
        {"mapping",
         Kind::mapping,
         "Moves, turns (degrees, XYZ) and scales coordinates.",
         {word("mode", {"point", "texture", "vector"}),
          vec("vector", {0.F, 0.F, 0.F}), vec("location", {0.F, 0.F, 0.F}),
          vec("rotation", {0.F, 0.F, 0.F}), vec("scale", {1.F, 1.F, 1.F})},
         {out("vector", "Vector", V)}},
        {"vector_math",
         Kind::vector_math,
         "Arithmetic on vectors.",
         {word("op", kVectorMath), vec("a", {0.F, 0.F, 0.F}),
          vec("b", {0.F, 0.F, 0.F}), num("scale", -10.F, 10.F, 1.F)},
         {out("vector", "Vector", V), out("value", "Value", Socket::value)}},
        {"bump",
         Kind::bump,
         "Tilts the normal by Height's slope along the UVs, taking one UV "
         "unit as one scene unit.",
         {num("strength", 0.F, 1.F, 1.F), num("distance", 0.F, 1.F, 0.1F),
          num("height", 0.F, 1.F, 0.F),
          feed("normal", V, "A normal to tilt further")},
         {out("normal", "Normal", V)}},
        {"normal_map",
         Kind::normal_map,
         "A tangent-space normal map, OpenGL convention.",
         {num("strength", 0.F, 2.F, 1.F),
          col("color", {0.5F, 0.5F, 1.F}, "Non-Color image")},
         {out("normal", "Normal", V)}},
    };
    return table;
}

const Spec *find_spec(std::string_view type) {
    for (const auto &s : specs())
        if (type == s.name)
            return &s;
    return nullptr;
}

const Param *find_param(const Spec &spec, std::string_view key) {
    for (const auto &p : spec.params)
        if (p.name == key)
            return &p;
    return nullptr;
}

[[noreturn]] void fail(const std::string &node, const std::string &message) {
    throw std::invalid_argument("node \"" + node + "\": " + message);
}

constexpr float luminance(V3 c) {
    return 0.2126F * c[0] + 0.7152F * c[1] + 0.0722F * c[2];
}
float srgb_decode(float c) {
    return c <= 0.04045F ? c / 12.92F : std::pow((c + 0.055F) / 1.055F, 2.4F);
}
float srgb_encode(float c) {
    c = std::clamp(c, 0.F, 1.F);
    return c <= 0.0031308F ? c * 12.92F
                           : 1.055F * std::pow(c, 1.F / 2.4F) - 0.055F;
}
std::uint8_t to_byte(float v) {
    return static_cast<std::uint8_t>(
        std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
}

// --- noise, as Blender's: Jenkins' hash and improved Perlin gradients
std::uint32_t rot(std::uint32_t x, int k) {
    return (x << k) | (x >> (32 - k));
}
std::uint32_t hash3(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    std::uint32_t a = 0xdeadbeefU + (3U << 2U) + 13U;
    std::uint32_t b = a;
    std::uint32_t c = a;
    a += x;
    b += y;
    c += z;
    c ^= b;
    c -= rot(b, 14);
    a ^= c;
    a -= rot(c, 11);
    b ^= a;
    b -= rot(a, 25);
    c ^= b;
    c -= rot(b, 16);
    a ^= c;
    a -= rot(c, 4);
    b ^= a;
    b -= rot(a, 14);
    c ^= b;
    c -= rot(b, 24);
    return c;
}
float gradient3(std::uint32_t hash, float x, float y, float z) {
    const std::uint32_t h = hash & 15U;
    const float u = h < 8U ? x : y;
    const float w = h == 12U || h == 14U ? x : z;
    const float v = h < 4U ? y : w;
    return ((h & 1U) != 0U ? -u : u) + ((h & 2U) != 0U ? -v : v);
}
float perlin(V3 p) {
    const auto corner = [](float v, int &i) {
        const float f = std::floor(v);
        i = static_cast<int>(f);
        return v - f;
    };
    int xi{}, yi{}, zi{};
    const float fx = corner(p[0], xi), fy = corner(p[1], yi),
                fz = corner(p[2], zi);
    const auto fade = [](float t) {
        return t * t * t * (t * (t * 6.F - 15.F) + 10.F);
    };
    const float u = fade(fx), v = fade(fy), w = fade(fz);
    const auto g = [&](int dx, int dy, int dz) {
        return gradient3(hash3(static_cast<std::uint32_t>(xi + dx),
                               static_cast<std::uint32_t>(yi + dy),
                               static_cast<std::uint32_t>(zi + dz)),
                         fx - static_cast<float>(dx),
                         fy - static_cast<float>(dy),
                         fz - static_cast<float>(dz));
    };
    const auto lerp = [](float a, float b, float t) {
        return a + (b - a) * t;
    };
    const float x00 = lerp(g(0, 0, 0), g(1, 0, 0), u);
    const float x10 = lerp(g(0, 1, 0), g(1, 1, 0), u);
    const float x01 = lerp(g(0, 0, 1), g(1, 0, 1), u);
    const float x11 = lerp(g(0, 1, 1), g(1, 1, 1), u);
    return 0.982F * lerp(lerp(x00, x10, v), lerp(x01, x11, v), w);
}
// 0..1, centred on 0.5, as Blender's normalized fractal.
float fractal(V3 p, float detail, float roughness, float lacunarity) {
    detail = std::clamp(detail, 0.F, 15.F);
    float amp = 1.F, top = 0.F, sum = 0.F, freq = 1.F;
    const int whole = static_cast<int>(detail);
    for (int i = 0; i <= whole; ++i) {
        sum += amp * perlin({p[0] * freq, p[1] * freq, p[2] * freq});
        top += amp;
        amp *= std::clamp(roughness, 0.F, 1.F);
        freq *= lacunarity;
    }
    const float rest = detail - static_cast<float>(whole);
    if (rest > 0.F) {
        const float more =
            sum + amp * perlin({p[0] * freq, p[1] * freq, p[2] * freq});
        const float a = 0.5F * sum / top + 0.5F;
        const float b = 0.5F * more / (top + amp) + 0.5F;
        return a + (b - a) * rest;
    }
    return 0.5F * sum / top + 0.5F;
}
float unit_hash(std::uint32_t h) {
    return static_cast<float>(h) / 4294967295.F;
}

V3 to_hsv(V3 c) {
    const float hi = std::max({c[0], c[1], c[2]});
    const float lo = std::min({c[0], c[1], c[2]});
    const float d = hi - lo;
    float h = 0.F;
    if (d > 0.F) {
        if (hi == c[0])
            h = std::fmod((c[1] - c[2]) / d + 6.F, 6.F);
        else if (hi == c[1])
            h = (c[2] - c[0]) / d + 2.F;
        else
            h = (c[0] - c[1]) / d + 4.F;
    }
    return {h / 6.F, hi > 0.F ? d / hi : 0.F, hi};
}
V3 to_rgb(V3 c) {
    const float h = (c[0] - std::floor(c[0])) * 6.F;
    const float k = c[2] * c[1];
    const float x = k * (1.F - std::abs(std::fmod(h, 2.F) - 1.F));
    const float m = c[2] - k;
    const int s = static_cast<int>(h) % 6;
    static constexpr std::array<std::array<int, 3>, 6> kOrder{
        {{0, 1, 2}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}, {1, 2, 0}, {0, 2, 1}}};
    const std::array<float, 3> parts{k + m, x + m, m};
    const auto &o = kOrder[static_cast<std::size_t>(s)];
    return {parts[static_cast<std::size_t>(o[0])],
            parts[static_cast<std::size_t>(o[1])],
            parts[static_cast<std::size_t>(o[2])]};
}

std::shared_ptr<const EnvironmentImage>
load_image(const std::filesystem::path &path) {
    struct Cached {
        std::filesystem::file_time_type stamp;
        std::shared_ptr<const EnvironmentImage> image;
    };
    static std::mutex mutex;
    static std::map<std::filesystem::path, Cached> cache;
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    const std::lock_guard lock(mutex);
    if (const auto at = cache.find(path);
        at != cache.end() && !ec && at->second.stamp == stamp)
        return at->second.image;
    auto image =
        std::make_shared<const EnvironmentImage>(load_environment_image(path));
    if (!ec)
        cache[path] = {stamp, image};
    return image;
}

struct Input {
    int from{-1};
    int output{};
    Socket from_socket{Socket::value};
    V3 constant{};
};

struct Node {
    std::string name;
    const Spec *spec{};
    std::vector<Input> in; // spec->params order; unlinkable ones stay empty
    std::string text;      // a word parameter: blend, op, mode, gradient
    std::string text2;
    std::vector<std::pair<float, V3>> stops;
    std::array<world::CurvePoints, 4> curves;
    std::shared_ptr<const EnvironmentImage> file;
    int scene_map{-1};
    bool non_color{};
};

} // namespace

struct Graph::Impl {
    std::vector<Node> nodes;
    int output{};
};

namespace {

// The surface at one texel, and what a shader node makes of it.
struct Sample {
    V3 uv{}, generated{}, object{}, normal{0.F, 0.F, 1.F};
    float du{}, dv{}; // one texel, for a Bump's slope
};
struct Closure {
    V3 base{0.8F, 0.8F, 0.8F};
    float roughness{0.5F}, metallic{}, alpha{1.F};
    V3 normal{0.F, 0.F, 1.F}; // tangent space
    V3 emission{};
    float transmission{}, ior{1.5F}, coat{}, coat_roughness{0.03F}, sheen{};
    float sheen_roughness{0.5F}, specular{0.5F}, subsurface{};
    V3 sheen_tint{1.F, 1.F, 1.F}, specular_tint{1.F, 1.F, 1.F};
    V3 radius{0.12F, 0.06F, 0.03F};
};

// A volume shader's coefficients, per scene unit: they add and mix
// exactly. Anisotropy is carried weighted by how much scatters.
struct VolumeClosure {
    V3 scatter{}, absorb{}, emission{};
    float g_weight{};
};

V3 lerp3(V3 a, V3 b, float t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
            a[2] + (b[2] - a[2]) * t};
}
Closure weigh(const Closure &a, const Closure &b, float wa, float wb) {
    const float total = wa + wb;
    if (total <= 1e-6F)
        return a;
    const float t = wb / total;
    const auto f = [t](float x, float y) { return x + (y - x) * t; };
    Closure c;
    c.base = lerp3(a.base, b.base, t);
    c.roughness = f(a.roughness, b.roughness);
    c.metallic = f(a.metallic, b.metallic);
    c.normal = lerp3(a.normal, b.normal, t);
    c.transmission = f(a.transmission, b.transmission);
    c.ior = f(a.ior, b.ior);
    c.coat = f(a.coat, b.coat);
    c.coat_roughness = f(a.coat_roughness, b.coat_roughness);
    c.sheen = f(a.sheen, b.sheen);
    c.sheen_roughness = f(a.sheen_roughness, b.sheen_roughness);
    c.specular = f(a.specular, b.specular);
    c.subsurface = f(a.subsurface, b.subsurface);
    c.sheen_tint = lerp3(a.sheen_tint, b.sheen_tint, t);
    c.specular_tint = lerp3(a.specular_tint, b.specular_tint, t);
    c.radius = lerp3(a.radius, b.radius, t);
    return c;
}

float blend_channel(const std::string &m, float a, float b) {
    if (m == "multiply")
        return a * b;
    if (m == "add")
        return a + b;
    if (m == "subtract")
        return a - b;
    if (m == "screen")
        return 1.F - (1.F - a) * (1.F - b);
    if (m == "divide")
        return b != 0.F ? a / b : 0.F;
    if (m == "difference")
        return std::abs(a - b);
    if (m == "darken")
        return std::min(a, b);
    if (m == "lighten")
        return std::max(a, b);
    if (m == "overlay")
        return a < 0.5F ? 2.F * a * b : 1.F - 2.F * (1.F - a) * (1.F - b);
    if (m == "soft_light") {
        const float s = 1.F - (1.F - a) * (1.F - b);
        return (1.F - a) * a * b + a * s;
    }
    if (m == "color_dodge")
        return b < 1.F ? std::min(a / (1.F - b), 1.F) : (a > 0.F ? 1.F : 0.F);
    if (m == "color_burn")
        return b > 0.F ? std::max(1.F - (1.F - a) / b, 0.F) : 0.F;
    return b;
}

float math_op(const std::string &op, float a, float b) {
    if (op == "add")
        return a + b;
    if (op == "subtract")
        return a - b;
    if (op == "multiply")
        return a * b;
    if (op == "divide")
        return b != 0.F ? a / b : 0.F;
    if (op == "power")
        return a >= 0.F ? std::pow(a, b) : 0.F;
    if (op == "logarithm")
        return a > 0.F && b > 0.F && b != 1.F ? std::log(a) / std::log(b)
                                              : 0.F;
    if (op == "sqrt")
        return a > 0.F ? std::sqrt(a) : 0.F;
    if (op == "absolute")
        return std::abs(a);
    if (op == "minimum")
        return std::min(a, b);
    if (op == "maximum")
        return std::max(a, b);
    if (op == "less_than")
        return a < b ? 1.F : 0.F;
    if (op == "greater_than")
        return a > b ? 1.F : 0.F;
    if (op == "sign")
        return a > 0.F ? 1.F : a < 0.F ? -1.F : 0.F;
    if (op == "round")
        return std::floor(a + 0.5F);
    if (op == "floor")
        return std::floor(a);
    if (op == "ceil")
        return std::ceil(a);
    if (op == "fract")
        return a - std::floor(a);
    if (op == "modulo")
        return b != 0.F ? std::fmod(a, b) : 0.F;
    if (op == "sine")
        return std::sin(a);
    if (op == "cosine")
        return std::cos(a);
    if (op == "tangent")
        return std::tan(a);
    return a;
}

V3 normalized(V3 v) {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    return l > 1e-8F ? V3{v[0] / l, v[1] / l, v[2] / l} : V3{0.F, 0.F, 1.F};
}

V3 rotate_euler(V3 v, V3 degrees, bool inverse) {
    const float k = std::numbers::pi_v<float> / 180.F;
    const auto turn = [&](int a, int b, float deg) {
        const float s = std::sin(deg * k), c = std::cos(deg * k);
        const float x = v[static_cast<std::size_t>(a)];
        const float y = v[static_cast<std::size_t>(b)];
        v[static_cast<std::size_t>(a)] = c * x - s * y;
        v[static_cast<std::size_t>(b)] = s * x + c * y;
    };
    if (!inverse) {
        turn(1, 2, degrees[0]);
        turn(2, 0, degrees[1]);
        turn(0, 1, degrees[2]);
    } else {
        turn(0, 1, -degrees[2]);
        turn(2, 0, -degrees[1]);
        turn(1, 2, -degrees[0]);
    }
    return v;
}

// One thread's evaluation of the graph: each node's outputs once per sample.
class Evaluator {
  public:
    Evaluator(const Graph::Impl &graph, const PreviewScene &scene)
        : graph_(graph), scene_(scene), done_(graph.nodes.size(), 0),
          values_(graph.nodes.size()) {}

    void start() { ++stamp_; }

    Closure surface(const Sample &s) {
        const auto &link =
            graph_.nodes[static_cast<std::size_t>(graph_.output)].in.front();
        Closure none;
        return link.from >= 0 ? closure(link.from, s) : none;
    }

    VolumeClosure volume(const Sample &s) {
        const auto &link =
            graph_.nodes[static_cast<std::size_t>(graph_.output)].in[1];
        return link.from >= 0 ? volume_closure(link.from, s) : VolumeClosure{};
    }

  private:
    using Outputs = std::array<V3, 4>;

    V3 color(const Node &n, std::size_t i, const Sample &s) {
        const auto &in = n.in[i];
        if (in.from < 0)
            return in.constant;
        return outputs(in.from, s)[static_cast<std::size_t>(in.output)];
    }
    float number(const Node &n, std::size_t i, const Sample &s) {
        const auto &in = n.in[i];
        if (in.from < 0)
            return in.constant[0];
        const auto c =
            outputs(in.from, s)[static_cast<std::size_t>(in.output)];
        return in.from_socket == Socket::color    ? luminance(c)
               : in.from_socket == Socket::vector ? (c[0] + c[1] + c[2]) / 3.F
                                                  : c[0];
    }
    V3 coords(const Node &n, std::size_t i, const Sample &s, V3 fallback) {
        return n.in[i].from >= 0 ? color(n, i, s) : fallback;
    }

    const Outputs &outputs(int index, const Sample &s) {
        const auto at = static_cast<std::size_t>(index);
        if (done_[at] != stamp_) {
            values_[at] = compute(graph_.nodes[at], s);
            done_[at] = stamp_;
        }
        return values_[at];
    }

    // A value in every channel, as a Value socket carries it.
    static V3 all(float v) { return {v, v, v}; }

    V3 image(const Node &n, V3 uv) {
        const float u = uv[0] - std::floor(uv[0]);
        const float v = uv[1] - std::floor(uv[1]);
        if (n.file && n.file->width > 0) {
            const auto &f = *n.file;
            // Top row first in the file; v runs up.
            const float x = u * static_cast<float>(f.width) - 0.5F;
            const float y = (1.F - v) * static_cast<float>(f.height) - 0.5F;
            const float fx = std::floor(x), fy = std::floor(y);
            const auto wrap = [](float t, std::uint32_t size) {
                const auto m = static_cast<std::int64_t>(t) %
                               static_cast<std::int64_t>(size);
                return static_cast<std::size_t>(m < 0 ? m + size : m);
            };
            const auto texel = [&](float tx, float ty, std::size_t c) {
                return f
                    .rgb[(wrap(ty, f.height) * f.width + wrap(tx, f.width)) *
                             3 +
                         c];
            };
            V3 out{};
            for (std::size_t c = 0; c < 3; ++c) {
                const float a =
                    texel(fx, fy, c) +
                    (texel(fx + 1.F, fy, c) - texel(fx, fy, c)) * (x - fx);
                const float b =
                    texel(fx, fy + 1.F, c) +
                    (texel(fx + 1.F, fy + 1.F, c) - texel(fx, fy + 1.F, c)) *
                        (x - fx);
                out[c] = a + (b - a) * (y - fy);
                // The loader linearises every 8-bit file as sRGB; data wants
                // its bytes back.
                if (n.non_color)
                    out[c] = srgb_encode(out[c]);
            }
            return out;
        }
        if (n.scene_map >= 0 &&
            static_cast<std::size_t>(n.scene_map) < scene_.textures.size()) {
            const auto &t =
                scene_.textures[static_cast<std::size_t>(n.scene_map)];
            if (t.width == 0 || t.height == 0 ||
                t.rgba.size() < std::size_t{t.width} * t.height * 4)
                return {};
            const auto x = std::min(
                static_cast<std::size_t>(u * static_cast<float>(t.width)),
                std::size_t{t.width} - 1);
            const auto y = std::min(
                static_cast<std::size_t>(v * static_cast<float>(t.height)),
                std::size_t{t.height} - 1);
            const auto *p = &t.rgba[(y * t.width + x) * 4];
            V3 out{};
            for (std::size_t c = 0; c < 3; ++c) {
                const float byte = static_cast<float>(p[c]) / 255.F;
                out[c] = n.non_color ? byte : srgb_decode(byte);
            }
            last_alpha_ = static_cast<float>(p[3]) / 255.F;
            return out;
        }
        return {1.F, 0.F, 1.F};
    }

    // NOLINTNEXTLINE(readability-function-size)
    Outputs compute(const Node &n, const Sample &s) {
        Outputs o{};
        switch (n.spec->kind) {
        case Kind::tex_coord:
            o = {s.generated, s.normal, s.uv, s.object};
            break;
        case Kind::uv_map:
            o[0] = s.uv;
            break;
        case Kind::geometry:
            o[0] = s.object;
            o[1] = s.normal;
            break;
        case Kind::rgb:
            o[0] = n.in[0].constant;
            break;
        case Kind::value:
            o[0] = all(n.in[0].constant[0]);
            break;
        case Kind::image: {
            last_alpha_ = 1.F;
            o[0] = image(n, coords(n, 2, s, s.uv));
            o[1] = all(last_alpha_);
            break;
        }
        case Kind::noise: {
            auto p = coords(n, 0, s, s.generated);
            const float scale = number(n, 1, s);
            for (auto &c : p)
                c *= scale;
            const float detail = number(n, 2, s), rough = number(n, 3, s),
                        lac = number(n, 4, s), dist = number(n, 5, s);
            if (dist != 0.F) {
                const float a = fractal(
                    {p[0] + 13.5F, p[1] + 7.1F, p[2] + 3.3F}, 0.F, 0.5F, 2.F);
                const float b = fractal(
                    {p[0] + 1.7F, p[1] + 21.3F, p[2] + 9.2F}, 0.F, 0.5F, 2.F);
                const float c = fractal(
                    {p[0] + 5.2F, p[1] + 2.9F, p[2] + 17.F}, 0.F, 0.5F, 2.F);
                p[0] += (a - 0.5F) * 2.F * dist;
                p[1] += (b - 0.5F) * 2.F * dist;
                p[2] += (c - 0.5F) * 2.F * dist;
            }
            const float fac = fractal(p, detail, rough, lac);
            o[0] = all(fac);
            o[1] = {fac,
                    fractal({p[0] + 97.F, p[1] + 13.F, p[2] + 51.F}, detail,
                            rough, lac),
                    fractal({p[0] + 29.F, p[1] + 71.F, p[2] + 5.F}, detail,
                            rough, lac)};
            break;
        }
        case Kind::voronoi: {
            auto p = coords(n, 0, s, s.generated);
            const float scale = number(n, 1, s), rnd = number(n, 2, s);
            for (auto &c : p)
                c *= scale;
            const V3 cell{std::floor(p[0]), std::floor(p[1]),
                          std::floor(p[2])};
            float best = 1e9F;
            V3 best_pos{};
            std::array<std::uint32_t, 3> best_cell{};
            for (int z = -1; z <= 1; ++z)
                for (int y = -1; y <= 1; ++y)
                    for (int x = -1; x <= 1; ++x) {
                        const auto cx = static_cast<std::uint32_t>(
                            static_cast<int>(cell[0]) + x);
                        const auto cy = static_cast<std::uint32_t>(
                            static_cast<int>(cell[1]) + y);
                        const auto cz = static_cast<std::uint32_t>(
                            static_cast<int>(cell[2]) + z);
                        const V3 q{cell[0] + static_cast<float>(x) +
                                       rnd * unit_hash(hash3(cx, cy, cz)),
                                   cell[1] + static_cast<float>(y) +
                                       rnd * unit_hash(hash3(cx + 7U, cy, cz)),
                                   cell[2] + static_cast<float>(z) +
                                       rnd *
                                           unit_hash(hash3(cx, cy + 11U, cz))};
                        const float dx = q[0] - p[0], dy = q[1] - p[1],
                                    dz = q[2] - p[2];
                        const float d = dx * dx + dy * dy + dz * dz;
                        if (d < best) {
                            best = d;
                            best_pos = q;
                            best_cell = {cx, cy, cz};
                        }
                    }
            o[0] = all(std::sqrt(best));
            o[1] = {unit_hash(
                        hash3(best_cell[0], best_cell[1], best_cell[2] + 3U)),
                    unit_hash(
                        hash3(best_cell[0] + 5U, best_cell[1], best_cell[2])),
                    unit_hash(
                        hash3(best_cell[0], best_cell[1] + 9U, best_cell[2]))};
            const float inv = scale != 0.F ? 1.F / scale : 0.F;
            o[2] = {best_pos[0] * inv, best_pos[1] * inv, best_pos[2] * inv};
            break;
        }
        case Kind::checker: {
            const auto p = coords(n, 0, s, s.generated);
            const float scale = number(n, 3, s);
            const auto cell = [&](float v) {
                return static_cast<int>(
                           std::abs(std::floor(v * scale + 1e-6F))) %
                       2;
            };
            const bool one = (cell(p[0]) == cell(p[1])) == (cell(p[2]) != 0);
            o[0] = one ? color(n, 1, s) : color(n, 2, s);
            o[1] = all(one ? 1.F : 0.F);
            break;
        }
        case Kind::gradient: {
            const auto p = coords(n, 0, s, s.generated);
            float t = p[0];
            if (n.text == "quadratic") {
                t = std::max(p[0], 0.F);
                t *= t;
            } else if (n.text == "easing") {
                t = std::clamp(p[0], 0.F, 1.F);
                t = t * t * (3.F - 2.F * t);
            } else if (n.text == "diagonal") {
                t = (p[0] + p[1]) * 0.5F;
            } else if (n.text == "radial") {
                t = std::atan2(p[1], p[0]) /
                    (2.F * std::numbers::pi_v<float>)+0.5F;
            } else if (n.text == "spherical") {
                t = std::max(
                    1.F - std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]),
                    0.F);
            }
            t = std::clamp(t, 0.F, 1.F);
            o[0] = all(t);
            o[1] = all(t);
            break;
        }
        case Kind::wave: {
            auto p = coords(n, 0, s, s.generated);
            const float scale = number(n, 1, s);
            for (auto &c : p)
                c *= scale;
            float x = p[0] * 20.F;
            const float dist = number(n, 2, s);
            if (dist != 0.F)
                x += dist *
                     (fractal(p, number(n, 3, s), 0.5F, 2.F) * 2.F - 1.F);
            const float t =
                0.5F + 0.5F * std::sin(x - std::numbers::pi_v<float> / 2.F);
            o[0] = all(t);
            o[1] = all(t);
            break;
        }
        case Kind::mix: {
            const float f = std::clamp(number(n, 1, s), 0.F, 1.F);
            const auto a = color(n, 2, s), b = color(n, 3, s);
            for (std::size_t c = 0; c < 3; ++c)
                o[0][c] =
                    a[c] + (blend_channel(n.text, a[c], b[c]) - a[c]) * f;
            break;
        }
        case Kind::invert: {
            const float f = number(n, 0, s);
            const auto c = color(n, 1, s);
            o[0] = lerp3(c, {1.F - c[0], 1.F - c[1], 1.F - c[2]}, f);
            break;
        }
        case Kind::gamma: {
            const auto c = color(n, 0, s);
            const float g = number(n, 1, s);
            for (std::size_t i = 0; i < 3; ++i)
                o[0][i] = c[i] > 0.F ? std::pow(c[i], g) : c[i];
            break;
        }
        case Kind::bright_contrast: {
            const auto c = color(n, 0, s);
            const float bright = number(n, 1, s), contrast = number(n, 2, s);
            const float a = 1.F + contrast;
            const float b = bright - contrast * 0.5F;
            for (std::size_t i = 0; i < 3; ++i)
                o[0][i] = std::max(a * c[i] + b, 0.F);
            break;
        }
        case Kind::hsv: {
            const auto c = color(n, 0, s);
            auto h = to_hsv(c);
            h[0] += number(n, 1, s) - 0.5F;
            h[1] = std::clamp(h[1] * number(n, 2, s), 0.F, 1.F);
            h[2] *= number(n, 3, s);
            o[0] = lerp3(c, to_rgb(h), number(n, 4, s));
            break;
        }
        case Kind::rgb_curves: {
            const float f = number(n, 0, s);
            const auto c = color(n, 1, s);
            V3 r{};
            for (std::size_t i = 0; i < 3; ++i) {
                float v = std::clamp(c[i], 0.F, 1.F);
                if (!n.curves[0].empty())
                    v = world::curve_at(n.curves[0], v);
                if (!n.curves[i + 1].empty())
                    v = world::curve_at(n.curves[i + 1], v);
                r[i] = v;
            }
            o[0] = lerp3(c, r, f);
            break;
        }
        case Kind::color_ramp: {
            const float t = number(n, 0, s);
            const auto &stops = n.stops;
            V3 c{};
            if (!stops.empty()) {
                c = stops.back().second;
                if (t <= stops.front().first) {
                    c = stops.front().second;
                } else {
                    for (std::size_t i = 1; i < stops.size(); ++i)
                        if (t <= stops[i].first) {
                            const float span =
                                stops[i].first - stops[i - 1].first;
                            c = lerp3(stops[i - 1].second, stops[i].second,
                                      span > 0.F
                                          ? (t - stops[i - 1].first) / span
                                          : 0.F);
                            break;
                        }
                }
            }
            o[0] = c;
            o[1] = all(1.F);
            break;
        }
        case Kind::math:
            o[0] = all(math_op(n.text, number(n, 1, s), number(n, 2, s)));
            break;
        case Kind::map_range: {
            const float from0 = number(n, 1, s), from1 = number(n, 2, s);
            const float t =
                from1 != from0
                    ? std::clamp((number(n, 0, s) - from0) / (from1 - from0),
                                 0.F, 1.F)
                    : 0.F;
            const float to0 = number(n, 3, s);
            o[0] = all(to0 + (number(n, 4, s) - to0) * t);
            break;
        }
        case Kind::clamp: {
            const float lo = number(n, 1, s), hi = number(n, 2, s);
            o[0] = all(std::clamp(number(n, 0, s), std::min(lo, hi),
                                  std::max(lo, hi)));
            break;
        }
        case Kind::rgb_to_bw:
            o[0] = all(luminance(color(n, 0, s)));
            break;
        case Kind::separate: {
            const auto c = color(n, 0, s);
            o[0] = all(c[0]);
            o[1] = all(c[1]);
            o[2] = all(c[2]);
            break;
        }
        case Kind::combine:
            o[0] = {number(n, 0, s), number(n, 1, s), number(n, 2, s)};
            break;
        case Kind::mapping: {
            auto v = color(n, 1, s);
            const auto loc = color(n, 2, s), rotation = color(n, 3, s),
                       scale = color(n, 4, s);
            if (n.text == "texture") {
                for (std::size_t i = 0; i < 3; ++i)
                    v[i] -= loc[i];
                v = rotate_euler(v, rotation, true);
                for (std::size_t i = 0; i < 3; ++i)
                    v[i] = scale[i] != 0.F ? v[i] / scale[i] : 0.F;
            } else {
                for (std::size_t i = 0; i < 3; ++i)
                    v[i] *= scale[i];
                v = rotate_euler(v, rotation, false);
                if (n.text != "vector")
                    for (std::size_t i = 0; i < 3; ++i)
                        v[i] += loc[i];
            }
            o[0] = v;
            break;
        }
        case Kind::vector_math: {
            const auto a = color(n, 1, s), b = color(n, 2, s);
            const auto each = [&](auto f) {
                o[0] = {f(a[0], b[0]), f(a[1], b[1]), f(a[2], b[2])};
            };
            const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            if (n.text == "subtract")
                each([](float x, float y) { return x - y; });
            else if (n.text == "multiply")
                each([](float x, float y) { return x * y; });
            else if (n.text == "divide")
                each([](float x, float y) { return y != 0.F ? x / y : 0.F; });
            else if (n.text == "cross_product")
                o[0] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                        a[0] * b[1] - a[1] * b[0]};
            else if (n.text == "dot_product")
                o[1] = all(dot);
            else if (n.text == "distance")
                o[1] = all(std::sqrt((a[0] - b[0]) * (a[0] - b[0]) +
                                     (a[1] - b[1]) * (a[1] - b[1]) +
                                     (a[2] - b[2]) * (a[2] - b[2])));
            else if (n.text == "length")
                o[1] = all(std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]));
            else if (n.text == "scale") {
                const float k = number(n, 3, s);
                o[0] = {a[0] * k, a[1] * k, a[2] * k};
            } else if (n.text == "normalize")
                o[0] = normalized(a);
            else
                each([](float x, float y) { return x + y; });
            break;
        }
        case Kind::bump: {
            V3 base{0.F, 0.F, 1.F};
            if (n.in[3].from >= 0)
                base = normalized(color(n, 3, s));
            const float strength = number(n, 0, s) * number(n, 1, s);
            const float here = number(n, 2, s);
            if (s.du <= 0.F || n.in[2].from < 0 || strength == 0.F) {
                o[0] = base;
                break;
            }
            // Away from this sample, on an evaluation of its own.
            if (!nested_)
                nested_ = std::make_unique<Evaluator>(graph_, scene_);
            const auto at = [&](float du, float dv) {
                Sample t = s;
                t.uv[0] += du;
                t.uv[1] += dv;
                // Move the coordinates that follow the surface along too.
                t.du = 0.F;
                t.generated[0] += du;
                t.generated[1] += dv;
                t.object[0] += du;
                t.object[1] += dv;
                nested_->start();
                return nested_->number(n, 2, t);
            };
            const float dx = (at(s.du, 0.F) - here) / s.du;
            const float dy = (at(0.F, s.dv) - here) / s.dv;
            o[0] = normalized(
                {base[0] - dx * strength, base[1] - dy * strength, base[2]});
            break;
        }
        case Kind::normal_map: {
            const auto c = color(n, 1, s);
            const float k = number(n, 0, s);
            o[0] = normalized({(c[0] * 2.F - 1.F) * k, (c[1] * 2.F - 1.F) * k,
                               std::max(c[2] * 2.F - 1.F, 0.F)});
            break;
        }
        default:
            break;
        }
        return o;
    }

    V3 tangent(const Node &n, std::size_t i, const Sample &s) {
        return n.in[i].from >= 0 ? normalized(color(n, i, s))
                                 : V3{0.F, 0.F, 1.F};
    }

    // NOLINTNEXTLINE(readability-function-size)
    Closure closure(int index, const Sample &s) {
        const auto &n = graph_.nodes[static_cast<std::size_t>(index)];
        Closure c;
        switch (n.spec->kind) {
        case Kind::principled: {
            c.base = color(n, 0, s);
            c.metallic = number(n, 1, s);
            c.roughness = number(n, 2, s);
            c.ior = number(n, 3, s);
            c.alpha = number(n, 4, s);
            c.normal = tangent(n, 5, s);
            c.subsurface = number(n, 6, s);
            c.radius = color(n, 7, s);
            c.specular = number(n, 8, s);
            c.specular_tint = color(n, 9, s);
            c.transmission = number(n, 10, s);
            c.coat = number(n, 11, s);
            c.coat_roughness = number(n, 12, s);
            c.sheen = number(n, 13, s);
            c.sheen_roughness = number(n, 14, s);
            c.sheen_tint = color(n, 15, s);
            const auto e = color(n, 16, s);
            const float k = number(n, 17, s);
            c.emission = {e[0] * k, e[1] * k, e[2] * k};
            break;
        }
        case Kind::diffuse:
            c.base = color(n, 0, s);
            c.roughness = 1.F;
            c.specular = 0.F;
            c.normal = tangent(n, 1, s);
            break;
        case Kind::glossy:
            c.base = color(n, 0, s);
            c.metallic = 1.F;
            c.roughness = number(n, 1, s);
            c.normal = tangent(n, 2, s);
            break;
        case Kind::glass:
            c.base = color(n, 0, s);
            c.roughness = number(n, 1, s);
            c.ior = number(n, 2, s);
            c.transmission = 1.F;
            c.normal = tangent(n, 3, s);
            break;
        case Kind::emission: {
            const auto e = color(n, 0, s);
            const float k = number(n, 1, s);
            c.base = {};
            c.specular = 0.F;
            c.roughness = 1.F;
            c.emission = {e[0] * k, e[1] * k, e[2] * k};
            break;
        }
        case Kind::transparent:
            c.alpha = 0.F;
            break;
        case Kind::mix_shader: {
            const float f = std::clamp(number(n, 0, s), 0.F, 1.F);
            const Closure a =
                n.in[1].from >= 0 ? closure(n.in[1].from, s) : black();
            const Closure b =
                n.in[2].from >= 0 ? closure(n.in[2].from, s) : black();
            const float wa = (1.F - f) * a.alpha, wb = f * b.alpha;
            c = weigh(a, b, wa, wb);
            c.alpha = wa + wb;
            c.emission = lerp3(a.emission, b.emission, f);
            break;
        }
        case Kind::add_shader: {
            const Closure a =
                n.in[0].from >= 0 ? closure(n.in[0].from, s) : black();
            const Closure b =
                n.in[1].from >= 0 ? closure(n.in[1].from, s) : black();
            c = weigh(a, b, a.alpha, b.alpha);
            c.alpha = std::min(a.alpha + b.alpha, 1.F);
            c.emission = {a.emission[0] + b.emission[0],
                          a.emission[1] + b.emission[1],
                          a.emission[2] + b.emission[2]};
            break;
        }
        case Kind::principled_volume:
        case Kind::volume_scatter:
        case Kind::volume_absorption:
            // A volume linked to Surface: nothing there.
            c = black();
            c.alpha = 0.F;
            break;
        default: {
            // A colour into a shader input is light of that colour.
            const auto e = outputs(index, s)[0];
            c.base = {};
            c.specular = 0.F;
            c.emission = e;
            break;
        }
        }
        return c;
    }

    // Cycles' volume closures: Principled Volume scatters density * color
    // and absorbs density * (1 - color) * (1 - sqrt(absorption color));
    // Volume Scatter only scatters, Volume Absorption absorbs density *
    // (1 - color); Emission into Volume is light per unit length.
    VolumeClosure volume_closure(int index, const Sample &s) {
        const auto &n = graph_.nodes[static_cast<std::size_t>(index)];
        VolumeClosure v;
        const auto scale = [](V3 c, float k) {
            return V3{std::max(c[0], 0.F) * k, std::max(c[1], 0.F) * k,
                      std::max(c[2], 0.F) * k};
        };
        const auto add = [](V3 a, V3 b) {
            return V3{a[0] + b[0], a[1] + b[1], a[2] + b[2]};
        };
        switch (n.spec->kind) {
        case Kind::principled_volume: {
            const auto c = color(n, 0, s);
            const float d = std::max(number(n, 1, s), 0.F);
            const auto a = color(n, 3, s);
            v.scatter = scale(c, d);
            for (std::size_t k = 0; k < 3; ++k)
                v.absorb[k] =
                    std::max(1.F - c[k], 0.F) *
                    std::max(1.F - std::sqrt(std::max(a[k], 0.F)), 0.F) * d;
            v.g_weight =
                std::clamp(number(n, 2, s), -1.F, 1.F) * luminance(v.scatter);
            v.emission = scale(color(n, 5, s), std::max(number(n, 4, s), 0.F));
            break;
        }
        case Kind::volume_scatter:
            v.scatter = scale(color(n, 0, s), std::max(number(n, 1, s), 0.F));
            v.g_weight =
                std::clamp(number(n, 2, s), -1.F, 1.F) * luminance(v.scatter);
            break;
        case Kind::volume_absorption: {
            const auto c = color(n, 0, s);
            v.absorb =
                scale({1.F - std::min(c[0], 1.F), 1.F - std::min(c[1], 1.F),
                       1.F - std::min(c[2], 1.F)},
                      std::max(number(n, 1, s), 0.F));
            break;
        }
        case Kind::emission:
            v.emission = scale(color(n, 0, s), std::max(number(n, 1, s), 0.F));
            break;
        case Kind::mix_shader: {
            const float f = std::clamp(number(n, 0, s), 0.F, 1.F);
            const auto a = n.in[1].from >= 0 ? volume_closure(n.in[1].from, s)
                                             : VolumeClosure{};
            const auto b = n.in[2].from >= 0 ? volume_closure(n.in[2].from, s)
                                             : VolumeClosure{};
            v.scatter = lerp3(a.scatter, b.scatter, f);
            v.absorb = lerp3(a.absorb, b.absorb, f);
            v.emission = lerp3(a.emission, b.emission, f);
            v.g_weight = a.g_weight + (b.g_weight - a.g_weight) * f;
            break;
        }
        case Kind::add_shader: {
            const auto a = n.in[0].from >= 0 ? volume_closure(n.in[0].from, s)
                                             : VolumeClosure{};
            const auto b = n.in[1].from >= 0 ? volume_closure(n.in[1].from, s)
                                             : VolumeClosure{};
            v.scatter = add(a.scatter, b.scatter);
            v.absorb = add(a.absorb, b.absorb);
            v.emission = add(a.emission, b.emission);
            v.g_weight = a.g_weight + b.g_weight;
            break;
        }
        default:
            break;
        }
        return v;
    }

    // An unlinked shader: no surface there, as Blender's is black.
    static Closure black() {
        Closure c;
        c.base = {};
        c.specular = 0.F;
        c.roughness = 1.F;
        return c;
    }

    const Graph::Impl &graph_;
    const PreviewScene &scene_;
    std::uint32_t stamp_{0};
    std::vector<std::uint32_t> done_;
    std::vector<Outputs> values_;
    std::unique_ptr<Evaluator> nested_;
    float last_alpha_{1.F};
};

// The first object's surface in UV space, for coordinates that read it.
struct Surface {
    std::vector<Sample> samples;
};

Surface rasterize(const PreviewScene &scene, const PreviewDraw *draw,
                  std::uint32_t size) {
    Surface out;
    const auto total = std::size_t{size} * size;
    out.samples.resize(total);
    const float du = 1.F / static_cast<float>(size);
    for (std::uint32_t y = 0; y < size; ++y)
        for (std::uint32_t x = 0; x < size; ++x) {
            auto &s = out.samples[std::size_t{y} * size + x];
            s.uv = {(static_cast<float>(x) + 0.5F) * du,
                    (static_cast<float>(y) + 0.5F) * du, 0.F};
            s.du = s.dv = du;
            s.generated = s.uv;
            s.object = s.uv;
        }
    if (draw == nullptr || draw->index_count < 3)
        return out;
    V3 lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
    const auto end = std::min<std::size_t>(std::size_t{draw->first_index} +
                                               draw->index_count,
                                           scene.indices.size());
    for (std::size_t i = draw->first_index; i < end; ++i) {
        const auto &p = scene.vertices[scene.indices[i]].position;
        lo = {std::min(lo[0], p.x), std::min(lo[1], p.y),
              std::min(lo[2], p.z)};
        hi = {std::max(hi[0], p.x), std::max(hi[1], p.y),
              std::max(hi[2], p.z)};
    }
    const V3 centre{(lo[0] + hi[0]) * 0.5F, (lo[1] + hi[1]) * 0.5F,
                    (lo[2] + hi[2]) * 0.5F};
    const auto extent = [&](std::size_t c) {
        return hi[c] > lo[c] ? hi[c] - lo[c] : 1.F;
    };
    std::vector<std::uint8_t> filled(total, 0);
    const auto fsize = static_cast<float>(size);
    for (std::size_t i = draw->first_index; i + 2 < end; i += 3) {
        const auto &a = scene.vertices[scene.indices[i]];
        const auto &b = scene.vertices[scene.indices[i + 1]];
        const auto &c = scene.vertices[scene.indices[i + 2]];
        const float ax = a.u * fsize, ay = a.v * fsize, bx = b.u * fsize,
                    by = b.v * fsize, cx = c.u * fsize, cy = c.v * fsize;
        const float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        if (std::abs(area) < 1e-9F)
            continue;
        const auto x0 =
            static_cast<std::int64_t>(std::floor(std::min({ax, bx, cx})));
        const auto x1 =
            static_cast<std::int64_t>(std::ceil(std::max({ax, bx, cx})));
        const auto y0 =
            static_cast<std::int64_t>(std::floor(std::min({ay, by, cy})));
        const auto y1 =
            static_cast<std::int64_t>(std::ceil(std::max({ay, by, cy})));
        for (auto y = y0; y <= y1; ++y)
            for (auto x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5F;
                const float py = static_cast<float>(y) + 0.5F;
                const float w1 =
                    ((px - ax) * (cy - ay) - (cx - ax) * (py - ay)) / area;
                const float w2 =
                    ((bx - ax) * (py - ay) - (px - ax) * (by - ay)) / area;
                const float w0 = 1.F - w1 - w2;
                if (w0 < 0.F || w1 < 0.F || w2 < 0.F)
                    continue;
                const auto wrap = [size](std::int64_t v) {
                    const auto m = v % static_cast<std::int64_t>(size);
                    return static_cast<std::size_t>(
                        m < 0 ? m + static_cast<std::int64_t>(size) : m);
                };
                const auto at = wrap(y) * size + wrap(x);
                auto &s = out.samples[at];
                const V3 p{
                    w0 * a.position.x + w1 * b.position.x + w2 * c.position.x,
                    w0 * a.position.y + w1 * b.position.y + w2 * c.position.y,
                    w0 * a.position.z + w1 * b.position.z + w2 * c.position.z};
                s.object = {p[0] - centre[0], p[1] - centre[1],
                            p[2] - centre[2]};
                s.generated = {(p[0] - lo[0]) / extent(0),
                               (p[1] - lo[1]) / extent(1),
                               (p[2] - lo[2]) / extent(2)};
                s.normal = normalized(
                    {w0 * a.normal.x + w1 * b.normal.x + w2 * c.normal.x,
                     w0 * a.normal.y + w1 * b.normal.y + w2 * c.normal.y,
                     w0 * a.normal.z + w1 * b.normal.z + w2 * c.normal.z});
                filled[at] = 1;
            }
    }
    // A few texels past each island, so filtering at its edge reads its own
    // surface rather than whatever lies outside the UVs.
    for (int pass = 0; pass < 4; ++pass) {
        auto next = filled;
        for (std::uint32_t y = 0; y < size; ++y)
            for (std::uint32_t x = 0; x < size; ++x) {
                const auto at = std::size_t{y} * size + x;
                if (filled[at] != 0)
                    continue;
                for (const auto &[dx, dy] :
                     {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                    const auto nx =
                        (x + size + static_cast<std::uint32_t>(dx)) % size;
                    const auto ny =
                        (y + size + static_cast<std::uint32_t>(dy)) % size;
                    const auto from = std::size_t{ny} * size + nx;
                    if (filled[from] == 0)
                        continue;
                    const V3 uv = out.samples[at].uv;
                    out.samples[at] = out.samples[from];
                    out.samples[at].uv = uv;
                    next[at] = 1;
                    break;
                }
            }
        filled = std::move(next);
    }
    return out;
}

// The surface per stamp, draw and size: what a drag would otherwise rasterize
// on every step. Only the sizes a preview or an ordinary bake uses.
constexpr std::uint32_t kKeptSurfaceLimit = 1024;
struct KeptSurfaces {
    std::mutex mutex;
    std::uint64_t stamp{};
    std::uint32_t first_index{}, index_count{};
    std::map<std::uint32_t, std::shared_ptr<const Surface>> by_size;
};
KeptSurfaces &kept_surfaces() {
    static KeptSurfaces kept;
    return kept;
}

bool surface_kept(const PreviewDraw &draw, std::uint32_t size,
                  std::uint64_t stamp) {
    auto &kept = kept_surfaces();
    const std::lock_guard lock(kept.mutex);
    return stamp != 0 && kept.stamp == stamp &&
           kept.first_index == draw.first_index &&
           kept.index_count == draw.index_count && kept.by_size.contains(size);
}

std::shared_ptr<const Surface> surface_of(const PreviewScene &scene,
                                          const PreviewDraw *draw,
                                          std::uint32_t size,
                                          std::uint64_t stamp) {
    if (draw == nullptr || stamp == 0 || size > kKeptSurfaceLimit)
        return std::make_shared<const Surface>(rasterize(scene, draw, size));
    auto &kept = kept_surfaces();
    {
        const std::lock_guard lock(kept.mutex);
        if (kept.stamp != stamp || kept.first_index != draw->first_index ||
            kept.index_count != draw->index_count) {
            kept.by_size.clear();
            kept.stamp = stamp;
            kept.first_index = draw->first_index;
            kept.index_count = draw->index_count;
        }
        if (const auto at = kept.by_size.find(size); at != kept.by_size.end())
            return at->second;
    }
    auto made = std::make_shared<const Surface>(rasterize(scene, draw, size));
    const std::lock_guard lock(kept.mutex);
    if (kept.stamp == stamp)
        kept.by_size[size] = made;
    return made;
}

// Whether anything feeding the output differs from texel to texel, and
// whether anything reads the object's surface rather than its UVs.
struct Reach {
    bool varies{}, surface{};
    int largest_image{};
};
Reach reach_of(const Graph::Impl &g, const PreviewScene &scene) {
    Reach r;
    std::vector<char> seen(g.nodes.size(), 0);
    const auto walk = [&](auto &self, int index) -> void {
        const auto at = static_cast<std::size_t>(index);
        if (seen[at] != 0)
            return;
        seen[at] = 1;
        const auto &n = g.nodes[at];
        switch (n.spec->kind) {
        case Kind::tex_coord:
        case Kind::geometry:
            r.varies = r.surface = true;
            break;
        case Kind::uv_map:
            r.varies = true;
            break;
        case Kind::image: {
            r.varies = true;
            int size = 0;
            if (n.file)
                size =
                    static_cast<int>(std::max(n.file->width, n.file->height));
            else if (n.scene_map >= 0 &&
                     static_cast<std::size_t>(n.scene_map) <
                         scene.textures.size()) {
                const auto &t =
                    scene.textures[static_cast<std::size_t>(n.scene_map)];
                size = static_cast<int>(std::max(t.width, t.height));
            }
            r.largest_image = std::max(r.largest_image, size);
            break;
        }
        case Kind::noise:
        case Kind::voronoi:
        case Kind::checker:
        case Kind::gradient:
        case Kind::wave:
            r.varies = true;
            // Unlinked, these read Generated.
            if (n.in[0].from < 0)
                r.surface = true;
            break;
        default:
            break;
        }
        for (const auto &in : n.in)
            if (in.from >= 0)
                self(self, in.from);
    };
    walk(walk, g.output);
    return r;
}

// A scene map wired straight into an input of the Principled BSDF the output
// reads: bound as it is, whatever the bake size.
int direct_map(const Graph::Impl &g, const Input &in) {
    if (in.from < 0)
        return -1;
    const auto &n = g.nodes[static_cast<std::size_t>(in.from)];
    if (n.spec->kind == Kind::normal_map) {
        const auto &strength = n.in[0];
        if (strength.from >= 0 || strength.constant[0] != 1.F)
            return -1;
        return direct_map(g, n.in[1]);
    }
    if (n.spec->kind != Kind::image || n.scene_map < 0 || in.output != 0 ||
        n.in[2].from >= 0)
        return -1;
    return n.scene_map;
}

V3 parse_color(const std::string &node, const std::string &key,
               const Value &v) {
    if (v.kind == json::Kind::number) {
        const auto f = static_cast<float>(v.number);
        return {f, f, f};
    }
    V3 c{};
    if (v.kind != json::Kind::array || v.items.size() != 3)
        fail(node, "\"" + key + "\" must be a number, [r, g, b] or a node");
    for (std::size_t i = 0; i < 3; ++i) {
        if (v.items[i].kind != json::Kind::number)
            fail(node, "\"" + key + "\" must hold numbers");
        c[i] = static_cast<float>(v.items[i].number);
    }
    return c;
}

world::CurvePoints parse_curve(const Value &v) {
    world::CurvePoints points;
    if (v.kind != json::Kind::array)
        return points;
    for (const auto &p : v.items)
        if (p.kind == json::Kind::array && p.items.size() == 2)
            points.push_back(
                {std::clamp(static_cast<float>(p.items[0].number), 0.F, 1.F),
                 std::clamp(static_cast<float>(p.items[1].number), 0.F, 1.F)});
    std::stable_sort(points.begin(), points.end(),
                     [](const auto &a, const auto &b) { return a[0] < b[0]; });
    return points.size() >= 2 ? points : world::CurvePoints{};
}

bool flag(const Value &body, std::string_view key) {
    const Value *v = body.get(key);
    return v != nullptr && v->kind == json::Kind::boolean && v->boolean;
}

std::string text_of(const Value &body, std::string_view key) {
    const Value *v = body.get(key);
    return v != nullptr && v->kind == json::Kind::string ? v->text
                                                         : std::string();
}

std::uint32_t bake_size_for(const Reach &r, std::uint32_t size) {
    return !r.varies
               ? 1U
               : std::max(
                     size,
                     std::min<std::uint32_t>(
                         static_cast<std::uint32_t>(r.largest_image), 4096U) *
                         (size >= 1024U ? 1U : 0U));
}

} // namespace

std::vector<std::string> node_types() {
    std::vector<std::string> out;
    for (const auto &s : specs())
        out.emplace_back(s.name);
    return out;
}

std::vector<ParamInfo> node_params(std::string_view type) {
    std::vector<ParamInfo> out;
    if (const auto *s = find_spec(type))
        for (const auto &p : s->params)
            out.push_back({p.name, p.kind, p.doc, p.socket});
    return out;
}

std::vector<OutputInfo> node_outputs(std::string_view type) {
    const auto *s = find_spec(type);
    return s != nullptr ? s->outputs : std::vector<OutputInfo>{};
}

std::string node_doc(std::string_view type) {
    const auto *s = find_spec(type);
    return s != nullptr ? s->doc : std::string();
}

std::vector<std::string> word_choices(std::string_view type,
                                      std::string_view key) {
    if (const auto *s = find_spec(type))
        if (const auto *p = find_param(*s, key))
            return p->words;
    return {};
}

NumberRange number_range(std::string_view type, std::string_view key) {
    if (const auto *s = find_spec(type))
        if (const auto *p = find_param(*s, key))
            return {p->lo, p->hi, p->fallback[0]};
    return {};
}

std::array<float, 3> color_default(std::string_view type,
                                   std::string_view key) {
    if (const auto *s = find_spec(type))
        if (const auto *p = find_param(*s, key))
            return p->fallback;
    return {};
}

// NOLINTNEXTLINE(readability-function-size)
Graph parse_graph(std::string_view text, const std::filesystem::path &folder) {
    const auto doc = json::parse(text, "surface graph");
    const Value *nodes = doc.get("nodes");
    if (nodes == nullptr || nodes->kind != json::Kind::object)
        throw std::invalid_argument("a surface graph needs \"nodes\"");
    // A reroute and a muted node pass their first linked input on.
    std::map<std::string, std::string, std::less<>> through;
    std::map<std::string, const Spec *, std::less<>> known;
    for (const auto &[name, body] : nodes->members) {
        const auto type = text_of(body, "type");
        const bool reroute = type == "reroute";
        const auto *spec = reroute ? nullptr : find_spec(type);
        if (!reroute && spec == nullptr)
            fail(name, "unknown type \"" + type + "\"");
        if (spec != nullptr)
            known.emplace(name, spec);
        if (!reroute && !flag(body, "mute"))
            continue;
        std::string first;
        if (reroute)
            first = text_of(body, "input");
        else
            for (const auto &p : spec->params)
                if (p.kind != ParamKind::word && p.kind != ParamKind::path) {
                    first = text_of(body, p.name);
                    if (!first.empty())
                        break;
                }
        through.emplace(name, first);
    }
    const auto resolve = [&](std::string link) {
        for (int guard = 0; guard < 256; ++guard) {
            const auto at = through.find(world::parse_link(link).node);
            if (at == through.end())
                return link;
            link = at->second;
        }
        return std::string();
    };

    Graph::Impl impl;
    std::map<std::string, int, std::less<>> index;
    for (const auto &[name, body] : nodes->members)
        if (known.contains(name) && !through.contains(name)) {
            index.emplace(name, static_cast<int>(impl.nodes.size()));
            impl.nodes.emplace_back();
            impl.nodes.back().name = name;
            impl.nodes.back().spec = known.at(name);
        }
    int output = -1;
    for (const auto &[name, body] : nodes->members) {
        const auto at = index.find(name);
        if (at == index.end())
            continue;
        auto &n = impl.nodes[static_cast<std::size_t>(at->second)];
        if (n.spec->kind == Kind::output) {
            if (output >= 0)
                fail(name, "a material has one Material Output");
            output = at->second;
        }
        n.in.resize(n.spec->params.size());
        for (std::size_t i = 0; i < n.spec->params.size(); ++i) {
            const auto &p = n.spec->params[i];
            const Value *v = body.get(p.name);
            n.in[i].constant = p.fallback;
            if (p.kind == ParamKind::word) {
                const auto chosen =
                    v != nullptr && v->kind == json::Kind::string
                        ? v->text
                        : p.words.front();
                if (std::find(p.words.begin(), p.words.end(), chosen) ==
                    p.words.end())
                    fail(name, "\"" + p.name + "\" has no \"" + chosen + "\"");
                if (n.spec->kind == Kind::image)
                    n.non_color = chosen == "non_color";
                else
                    n.text = chosen;
                continue;
            }
            if (v == nullptr)
                continue;
            if (p.kind == ParamKind::path) {
                if (v->kind != json::Kind::string || v->text.empty())
                    fail(name, "\"image\" must be a file or \"#n\"");
                if (v->text[0] == '#') {
                    n.scene_map = std::atoi(v->text.c_str() + 1);
                } else {
                    std::filesystem::path path(v->text);
                    if (path.is_relative())
                        path = folder / path;
                    n.file = load_image(path);
                }
                continue;
            }
            if (p.kind == ParamKind::stops) {
                if (v->kind == json::Kind::array)
                    for (const auto &stop : v->items)
                        if (stop.kind == json::Kind::array &&
                            stop.items.size() == 2)
                            n.stops.emplace_back(
                                static_cast<float>(stop.items[0].number),
                                parse_color(name, "stops", stop.items[1]));
                std::stable_sort(n.stops.begin(), n.stops.end(),
                                 [](const auto &a, const auto &b) {
                                     return a.first < b.first;
                                 });
                continue;
            }
            if (p.kind == ParamKind::curve) {
                if (v->kind == json::Kind::object)
                    for (std::size_t c = 0; c < 4; ++c)
                        if (const Value *points =
                                v->get(world::kCurveChannels[c]))
                            n.curves[c] = parse_curve(*points);
                continue;
            }
            if (v->kind == json::Kind::string) {
                const auto link = resolve(v->text);
                if (link.empty())
                    continue; // a muted input with nothing behind it
                const auto ref = world::parse_link(link);
                const auto from = index.find(ref.node);
                if (from == index.end())
                    fail(name, "\"" + p.name + "\" reads no node \"" +
                                   ref.node + "\"");
                const auto &source =
                    impl.nodes[static_cast<std::size_t>(from->second)];
                const auto &outs = source.spec->outputs;
                std::size_t which = 0;
                if (!ref.output.empty()) {
                    while (which < outs.size() &&
                           outs[which].name != ref.output)
                        ++which;
                    if (which == outs.size())
                        fail(name, "\"" + ref.node + "\" has no output \"" +
                                       ref.output + "\"");
                }
                if (outs.empty())
                    fail(name, "\"" + ref.node + "\" gives nothing to read");
                // A shader into any other input is no link, as in Blender.
                if (outs[which].socket == Socket::shader &&
                    p.socket != Socket::shader)
                    continue;
                n.in[i].from = from->second;
                n.in[i].output = static_cast<int>(which);
                n.in[i].from_socket = outs[which].socket;
            } else if (p.kind == ParamKind::number) {
                if (v->kind != json::Kind::number)
                    fail(name, "\"" + p.name + "\" must be a number");
                const auto f = static_cast<float>(v->number);
                n.in[i].constant = {f, f, f};
            } else if (p.kind == ParamKind::color) {
                n.in[i].constant = parse_color(name, p.name, *v);
            }
        }
    }
    if (output < 0)
        throw std::invalid_argument("a material needs a Material Output");
    impl.output = output;
    // No cycles: every node is left before it is reached again.
    std::vector<char> state(impl.nodes.size(), 0);
    const auto visit = [&](auto &self, int at) -> void {
        auto &mark = state[static_cast<std::size_t>(at)];
        if (mark == 2)
            return;
        const auto &n = impl.nodes[static_cast<std::size_t>(at)];
        if (mark == 1)
            fail(n.name, "is part of a cycle");
        mark = 1;
        for (const auto &in : n.in)
            if (in.from >= 0)
                self(self, in.from);
        mark = 2;
    };
    for (std::size_t i = 0; i < impl.nodes.size(); ++i)
        visit(visit, static_cast<int>(i));
    Graph g;
    g.impl = std::make_shared<const Graph::Impl>(std::move(impl));
    return g;
}

std::string starter_graph(const PreviewDraw &draw) {
    std::ostringstream o;
    const auto triple = [&](V3 c) {
        o << '[' << c[0] << ", " << c[1] << ", " << c[2] << ']';
    };
    const auto &b = draw.bsdf;
    const auto map = [&](std::size_t channel) {
        return draw.textures[channel];
    };
    o << "{\n  \"format\": \"formwright-surface\",\n  \"version\": 1,\n"
         "  \"nodes\": {\n";
    const auto image = [&](const char *name, std::int32_t slot, bool data) {
        o << "    \"" << name << "\": {\"type\": \"image_texture\", "
          << "\"image\": \"#" << slot << "\", \"color_space\": \""
          << (data ? "non_color" : "srgb") << "\"},\n";
    };
    if (map(0) >= 0)
        image("Base Color Map", map(0), false);
    if (map(1) >= 0)
        image("Roughness Map", map(1), true);
    if (map(2) >= 0)
        image("Metallic Map", map(2), true);
    if (map(3) >= 0) {
        image("Normal Map Image", map(3), true);
        o << "    \"Normal Map\": {\"type\": \"normal_map\", "
             "\"color\": \"Normal Map Image\"},\n";
    }
    if (map(5) >= 0)
        image("Emission Map", map(5), false);
    o << "    \"Principled BSDF\": {\"type\": \"principled_bsdf\"";
    o << ", \"base_color\": ";
    if (map(0) >= 0) {
        o << "\"Base Color Map\"";
    } else {
        triple({srgb_decode(draw.base_color.x), srgb_decode(draw.base_color.y),
                srgb_decode(draw.base_color.z)});
    }
    if (map(1) >= 0)
        o << ", \"roughness\": \"Roughness Map\"";
    else
        o << ", \"roughness\": " << draw.roughness;
    if (map(2) >= 0)
        o << ", \"metallic\": \"Metallic Map\"";
    else
        o << ", \"metallic\": " << draw.metallic;
    if (map(3) >= 0)
        o << ", \"normal\": \"Normal Map\"";
    o << ", \"ior\": " << b.ior << ", \"alpha\": " << b.alpha
      << ", \"subsurface\": " << draw.subsurface
      << ", \"subsurface_radius\": ";
    triple({draw.subsurface_radius.x, draw.subsurface_radius.y,
            draw.subsurface_radius.z});
    o << ", \"specular\": " << b.specular_level << ", \"specular_tint\": ";
    triple({b.specular_tint.x, b.specular_tint.y, b.specular_tint.z});
    o << ", \"transmission\": " << b.transmission << ", \"coat\": " << b.coat
      << ", \"coat_roughness\": " << b.coat_roughness
      << ", \"sheen\": " << b.sheen
      << ", \"sheen_roughness\": " << b.sheen_roughness
      << ", \"sheen_tint\": ";
    triple({b.sheen_tint.x, b.sheen_tint.y, b.sheen_tint.z});
    o << ", \"emission\": ";
    if (map(5) >= 0) {
        o << "\"Emission Map\"";
    } else {
        triple({b.emission_color.x, b.emission_color.y, b.emission_color.z});
    }
    o << ", \"emission_strength\": " << b.emission_strength << "},\n";
    const auto &v = draw.volume;
    if (v.present()) {
        o << "    \"Principled Volume\": {\"type\": \"principled_volume\", "
             "\"color\": ";
        triple({v.color.x, v.color.y, v.color.z});
        o << ", \"density\": " << v.density
          << ", \"anisotropy\": " << v.anisotropy
          << ", \"absorption_color\": ";
        triple({v.absorption_color.x, v.absorption_color.y,
                v.absorption_color.z});
        o << ", \"emission_strength\": " << v.emission_strength
          << ", \"emission_color\": ";
        triple({v.emission_color.x, v.emission_color.y, v.emission_color.z});
        o << "},\n";
    }
    o << "    \"Material Output\": {\"type\": \"material_output\"";
    if (v.surface)
        o << ", \"surface\": \"Principled BSDF\"";
    if (v.present())
        o << ", \"volume\": \"Principled Volume\"";
    o << "}\n  }\n}\n";
    return o.str();
}

// What the Volume output reads, averaged over the surface's samples (a
// Formwright volume is uniform), as Principled Volume values: the density is
// the largest extinction, which keeps the colours within 0..1, and the
// absorption colour is what that leaves to absorb. Without a Volume link,
// none; without a Surface link beside it, no surface either.
VolumeInputs volume_of(const Graph::Impl &g, const PreviewScene &scene,
                       const Surface &where) {
    const auto &output = g.nodes[static_cast<std::size_t>(g.output)];
    VolumeInputs v;
    if (output.in.size() < 2 || output.in[1].from < 0)
        return v;
    v.surface = output.in[0].from >= 0;
    // One Principled Volume with nothing linked: its own values.
    const auto &top = g.nodes[static_cast<std::size_t>(output.in[1].from)];
    if (top.spec->kind == Kind::principled_volume &&
        std::all_of(top.in.begin(), top.in.end(),
                    [](const Input &in) { return in.from < 0; })) {
        const auto c3 = [&](std::size_t i) {
            return Vec3{std::max(top.in[i].constant[0], 0.F),
                        std::max(top.in[i].constant[1], 0.F),
                        std::max(top.in[i].constant[2], 0.F)};
        };
        v.color = c3(0);
        v.density = std::max(top.in[1].constant[0], 0.F);
        v.anisotropy = std::clamp(top.in[2].constant[0], -1.F, 1.F);
        v.absorption_color = c3(3);
        v.emission_strength = std::max(top.in[4].constant[0], 0.F);
        v.emission_color = c3(5);
        return v;
    }
    Evaluator eval(g, scene);
    const std::size_t n = std::max<std::size_t>(where.samples.size(), 1);
    const std::size_t stride = std::max<std::size_t>(n / 4096, 1);
    VolumeClosure sum;
    float count = 0.F;
    for (std::size_t i = 0; i < n; i += stride) {
        eval.start();
        const auto c =
            eval.volume(where.samples.empty() ? Sample{} : where.samples[i]);
        for (std::size_t k = 0; k < 3; ++k) {
            sum.scatter[k] += c.scatter[k];
            sum.absorb[k] += c.absorb[k];
            sum.emission[k] += c.emission[k];
        }
        sum.g_weight += c.g_weight;
        count += 1.F;
    }
    const float inv = 1.F / count;
    const auto avg = [inv](V3 c) {
        return Vec3{c[0] * inv, c[1] * inv, c[2] * inv};
    };
    const Vec3 scatter = avg(sum.scatter);
    const float scattered =
        0.2126F * scatter.x + 0.7152F * scatter.y + 0.0722F * scatter.z;
    const bool surface = v.surface;
    v = volume_from_coefficients(
        scatter, avg(sum.absorb), avg(sum.emission),
        scattered > 0.F ? sum.g_weight * inv / scattered : 0.F);
    v.surface = surface;
    return v;
}

// NOLINTNEXTLINE(readability-function-size)
Bake bake_graph(const PreviewScene &scene, std::size_t material,
                const Graph &graph, std::uint32_t size, std::uint64_t stamp,
                const std::atomic<bool> *cancel) {
    Bake out;
    out.material = material;
    if (material >= scene.materials.size() || !graph.impl) {
        out.cancelled = true;
        return out;
    }
    const auto &g = *graph.impl;
    const auto reach = reach_of(g, scene);
    const PreviewDraw *first = nullptr;
    for (const auto &d : scene.draws)
        if (d.material == static_cast<std::int32_t>(material)) {
            first = &d;
            break;
        }
    const auto bake = bake_size_for(reach, std::clamp(size, 1U, 8192U));
    out.size = bake;
    out.values = scene.materials[material];
    const auto total = std::size_t{bake} * bake;
    const auto where =
        surface_of(scene, reach.surface ? first : nullptr, bake, stamp);

    std::vector<Closure> closures(total);
    dcc::detail::parallel_for(
        total, 1024, [&](std::size_t lo, std::size_t hi) {
            Evaluator eval(g, scene);
            for (std::size_t i = lo; i < hi; ++i) {
                if (cancel != nullptr && (i & 255U) == 0U &&
                    cancel->load(std::memory_order_relaxed))
                    return;
                eval.start();
                closures[i] = eval.surface(where->samples[i]);
            }
        });
    if (cancel != nullptr && cancel->load()) {
        out.cancelled = true;
        return out;
    }

    // What is the same at every texel is a value, not a map.
    const auto same = [&](auto get) {
        const auto first_value = get(closures.front());
        return std::all_of(
            closures.begin(), closures.end(), [&](const Closure &c) {
                const auto v = get(c);
                for (std::size_t i = 0; i < v.size(); ++i)
                    if (std::abs(v[i] - first_value[i]) > 0.002F)
                        return false;
                return true;
            });
    };
    const auto mean = [&](auto get) {
        double sum = 0.0;
        for (const auto &c : closures)
            sum += static_cast<double>(get(c));
        return static_cast<float>(sum / static_cast<double>(total));
    };
    const auto mean3 = [&](auto get) {
        return Vec3{mean([&](const Closure &c) { return get(c)[0]; }),
                    mean([&](const Closure &c) { return get(c)[1]; }),
                    mean([&](const Closure &c) { return get(c)[2]; })};
    };

    // Inputs bound as they are, when the output reads a plain Principled.
    std::array<int, kPreviewChannelCount> direct{-1, -1, -1, -1, -1, -1};
    const auto &output_in = g.nodes[static_cast<std::size_t>(g.output)].in[0];
    if (output_in.from >= 0) {
        const auto &top = g.nodes[static_cast<std::size_t>(output_in.from)];
        if (top.spec->kind == Kind::principled) {
            direct[0] = direct_map(g, top.in[0]);
            direct[1] = direct_map(g, top.in[2]);
            direct[2] = direct_map(g, top.in[1]);
            direct[3] = direct_map(g, top.in[5]);
            direct[5] = direct_map(g, top.in[16]);
            for (const int d : direct)
                if (d >= static_cast<int>(scene.textures.size()))
                    throw std::invalid_argument("no scene texture #" +
                                                std::to_string(d));
        }
    }

    auto &m = out.values;
    const auto write = [&](std::size_t channel, auto texel) {
        auto &px = out.pixels[channel];
        px.resize(total * 4);
        for (std::size_t i = 0; i < total; ++i)
            texel(closures[i], &px[i * 4]);
    };
    const auto release = [&](std::size_t channel) {
        m.textures[channel] = -1;
    };

    // Base colour; its alpha is the surface's.
    const bool alpha_varies =
        !same([](const Closure &c) { return std::array{c.alpha}; });
    const bool base_varies = !same([](const Closure &c) { return c.base; });
    const float mean_alpha = mean([](const Closure &c) { return c.alpha; });
    if (direct[0] >= 0) {
        m.textures[0] = direct[0];
    } else if (base_varies || alpha_varies) {
        write(0, [](const Closure &c, std::uint8_t *p) {
            for (std::size_t k = 0; k < 3; ++k)
                p[k] = to_byte(srgb_encode(c.base[k]));
            p[3] = to_byte(c.alpha);
        });
    } else {
        release(0);
    }
    const auto &front = closures.front();
    m.base_color = {srgb_encode(front.base[0]), srgb_encode(front.base[1]),
                    srgb_encode(front.base[2])};
    const auto gray = [&](std::size_t channel, float Closure::*field,
                          float &value) {
        const bool varies =
            !same([field](const Closure &c) { return std::array{c.*field}; });
        value = std::clamp(front.*field, 0.F, 1.F);
        if (direct[channel] >= 0) {
            m.textures[channel] = direct[channel];
        } else if (varies) {
            write(channel, [field](const Closure &c, std::uint8_t *p) {
                const auto b = to_byte(c.*field);
                p[0] = p[1] = p[2] = b;
                p[3] = 255;
            });
        } else {
            release(channel);
        }
    };
    gray(1, &Closure::roughness, m.roughness);
    gray(2, &Closure::metallic, m.metallic);

    if (direct[3] >= 0) {
        m.textures[3] = direct[3];
    } else if (!same([](const Closure &c) { return c.normal; }) ||
               std::abs(front.normal[2] - 1.F) > 0.002F) {
        write(3, [](const Closure &c, std::uint8_t *p) {
            const auto n = normalized(c.normal);
            for (std::size_t k = 0; k < 3; ++k)
                p[k] = to_byte(n[k] * 0.5F + 0.5F);
            p[3] = 255;
        });
    } else {
        release(3);
    }

    // Emission: the map is the colour under the brightest texel's strength.
    auto &b = m.bsdf;
    const auto peak_of = [](const Closure &c) {
        return std::max({c.emission[0], c.emission[1], c.emission[2]});
    };
    float peak = 0.F;
    for (const auto &c : closures)
        peak = std::max(peak, peak_of(c));
    if (direct[5] >= 0) {
        m.textures[5] = direct[5];
        const auto &top = g.nodes[static_cast<std::size_t>(output_in.from)];
        b.emission_strength =
            top.in[17].from < 0 ? std::max(top.in[17].constant[0], 0.F) : 1.F;
    } else if (!same([](const Closure &c) { return c.emission; })) {
        write(5, [peak](const Closure &c, std::uint8_t *p) {
            for (std::size_t k = 0; k < 3; ++k)
                p[k] = to_byte(srgb_encode(c.emission[k] / peak));
            p[3] = 255;
        });
        b.emission_strength = peak;
    } else {
        release(5);
        if (peak > 0.F) {
            b.emission_color = {front.emission[0] / peak,
                                front.emission[1] / peak,
                                front.emission[2] / peak};
            b.emission_strength = peak;
        } else {
            b.emission_color = {};
            b.emission_strength = 1.F;
        }
    }

    // A draw has one value of these, so what varies gives its average.
    b.alpha = alpha_varies || base_varies || direct[0] >= 0
                  ? 1.F
                  : std::clamp(mean_alpha, 0.F, 1.F);
    const bool see_through = alpha_varies || mean_alpha < 0.999F;
    if (see_through && b.alpha_mode == AlphaMode::opaque)
        b.alpha_mode = AlphaMode::blend;
    const auto unit = [&](float Closure::*field) {
        return std::clamp(mean([field](const Closure &c) { return c.*field; }),
                          0.F, 1.F);
    };
    b.transmission = unit(&Closure::transmission);
    b.ior = std::max(mean([](const Closure &c) { return c.ior; }), 1.F);
    b.coat = unit(&Closure::coat);
    b.coat_roughness = unit(&Closure::coat_roughness);
    b.sheen = unit(&Closure::sheen);
    b.sheen_roughness = unit(&Closure::sheen_roughness);
    b.specular_level = unit(&Closure::specular);
    m.subsurface = unit(&Closure::subsurface);
    const auto positive = [](Vec3 c) {
        return Vec3{std::max(c.x, 0.F), std::max(c.y, 0.F),
                    std::max(c.z, 0.F)};
    };
    b.sheen_tint =
        positive(mean3([](const Closure &c) { return c.sheen_tint; }));
    b.specular_tint =
        positive(mean3([](const Closure &c) { return c.specular_tint; }));
    m.subsurface_radius =
        positive(mean3([](const Closure &c) { return c.radius; }));
    m.volume = volume_of(g, scene, *where);

    return out;
}

PreviewScene bake_source(const PreviewScene &scene, std::size_t material,
                         const Graph &graph, std::uint32_t size,
                         std::uint64_t stamp) {
    PreviewScene source;
    source.materials = scene.materials;
    if (!graph.impl)
        return source;
    source.textures.resize(scene.textures.size());
    for (const auto &n : graph.impl->nodes)
        if (n.scene_map >= 0 &&
            static_cast<std::size_t>(n.scene_map) < scene.textures.size())
            source.textures[static_cast<std::size_t>(n.scene_map)] =
                scene.textures[static_cast<std::size_t>(n.scene_map)];
    for (const auto &d : scene.draws)
        if (d.material == static_cast<std::int32_t>(material)) {
            source.draws.push_back(d);
            break;
        }
    const auto reach = reach_of(*graph.impl, scene);
    if (reach.surface && !source.draws.empty() &&
        !surface_kept(source.draws.front(),
                      bake_size_for(reach, std::clamp(size, 1U, 8192U)),
                      stamp)) {
        source.vertices = scene.vertices;
        source.indices = scene.indices;
    }
    return source;
}

std::vector<std::int32_t> apply_bake(PreviewScene &scene, Bake &&bake,
                                     std::set<std::int32_t> &owned) {
    std::vector<std::int32_t> changed;
    if (bake.cancelled || bake.material >= scene.materials.size())
        return changed;
    auto &m = scene.materials[bake.material];
    const auto was = m.textures;
    bake.values.name = m.name; // renamed since it began, perhaps
    m = std::move(bake.values);
    for (std::size_t c = 0; c < kPreviewChannelCount; ++c) {
        if (bake.pixels[c].empty()) {
            // Bound as it is, or none: what m.textures says, unless a value
            // left the slot as it was when the bake began.
            continue;
        }
        std::int32_t slot = was[c];
        if (slot < 0 || !owned.contains(slot)) {
            slot = static_cast<std::int32_t>(scene.textures.size());
            scene.textures.emplace_back();
            owned.insert(slot);
        }
        auto &t = scene.textures[static_cast<std::size_t>(slot)];
        t.width = t.height = bake.size;
        t.rgba = std::move(bake.pixels[c]);
        m.textures[c] = slot;
        changed.push_back(slot);
    }
    apply_material(scene, bake.material);
    for (auto &d : scene.draws)
        if (d.material == static_cast<std::int32_t>(bake.material))
            d.textures = m.textures;
    return changed;
}

std::vector<std::int32_t> apply_graph(PreviewScene &scene,
                                      std::size_t material, const Graph &graph,
                                      std::uint32_t size,
                                      std::set<std::int32_t> &owned) {
    return apply_bake(scene, bake_graph(scene, material, graph, size), owned);
}

} // namespace dcc::surface
