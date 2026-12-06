#include "dcc/smart_material.hpp"

#include "json_value.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dcc {

const char *mask_op_name(MaskOp op) noexcept {
    switch (op) {
    case MaskOp::normal:
        return "normal";
    case MaskOp::multiply:
        return "multiply";
    case MaskOp::add:
        return "add";
    case MaskOp::subtract:
        return "subtract";
    case MaskOp::min:
        return "min";
    case MaskOp::max:
        return "max";
    default:
        return "?";
    }
}

namespace {

MaterialGraph edge_wear() {
    MaterialGraph g;
    g.name = "Edge wear";
    const auto curvature = g.add(
        "input", {{"name", std::string("curvature")}, {"default", 0.5F}});
    const auto edges =
        g.add("histogram_scan", {{"position", 0.3F}, {"contrast", 0.7F}},
              {{"input", curvature}});
    const auto noise =
        g.add("perlin_noise", {{"scale", 8.F}, {"octaves", 6.F}});
    const auto broken = g.add("blend", {{"mode", std::string("multiply")}},
                              {{"foreground", noise}, {"background", edges}});
    g.output("mask", g.add("histogram_scan",
                           {{"position", 0.55F}, {"contrast", 0.75F}},
                           {{"input", broken}}));
    return g;
}
MaterialGraph cavity_dirt() {
    MaterialGraph g;
    g.name = "Cavity dirt";
    const auto ao = g.add("input", {{"name", std::string("ambient_occlusion")},
                                    {"default", 1.F}});
    const auto curvature = g.add(
        "input", {{"name", std::string("curvature")}, {"default", 0.5F}});
    const auto cavity =
        g.add("blend", {{"mode", std::string("lighten")}},
              {{"foreground", g.add("invert", {}, {{"input", curvature}})},
               {"background", g.add("invert", {}, {{"input", ao}})}});
    g.output("mask",
             g.add("histogram_scan", {{"position", 0.3F}, {"contrast", 0.5F}},
                   {{"input", cavity}}));
    return g;
}
MaterialGraph top_dust() {
    MaterialGraph g;
    g.name = "Top-down dust";
    const auto normal = g.add(
        "input", {{"name", std::string("world_normal")}, {"default", 0.5F}});
    const auto up = g.add("channel", {{"channel", 1.F}}, {{"input", normal}});
    const auto noise = g.add("perlin_noise", {{"scale", 12.F}});
    const auto facing = g.add("levels", {{"in_low", 0.75F}, {"in_high", 1.F}},
                              {{"input", up}});
    g.output("mask",
             g.add("blend",
                   {{"mode", std::string("multiply")}, {"opacity", 0.5F}},
                   {{"foreground", noise}, {"background", facing}}));
    return g;
}
MaterialGraph thin_areas() {
    MaterialGraph g;
    g.name = "Thin areas";
    const auto thickness =
        g.add("input", {{"name", std::string("thickness")}, {"default", 1.F}});
    g.output("mask",
             g.add("histogram_scan", {{"position", 0.3F}, {"contrast", 0.4F}},
                   {{"input", g.add("invert", {}, {{"input", thickness}})}}));
    return g;
}
MaterialGraph grunge() {
    MaterialGraph g;
    g.name = "Grunge";
    const auto clouds = g.add("perlin_noise", {{"scale", 5.F},
                                               {"octaves", 7.F},
                                               {"persistence", 0.6F},
                                               {"seed", 23.F}});
    const auto spots =
        g.add("cells",
              {{"scale", 24.F}, {"mode", std::string("f1")}, {"seed", 5.F}});
    const auto mixed =
        g.add("blend", {{"mode", std::string("overlay")}, {"opacity", 0.6F}},
              {{"foreground", spots}, {"background", clouds}});
    g.output("mask",
             g.add("histogram_scan", {{"position", 0.45F}, {"contrast", 0.6F}},
                   {{"input", mixed}}));
    return g;
}

constexpr MaskGeneratorPreset kGenerators[]{{"edge wear", edge_wear},
                                            {"cavity dirt", cavity_dirt},
                                            {"top-down dust", top_dust},
                                            {"thin areas", thin_areas},
                                            {"grunge", grunge}};

float clamp01(float v) { return std::clamp(v, 0.F, 1.F); }

const char *kind_name(MaskEffectKind kind) {
    switch (kind) {
    case MaskEffectKind::paint:
        return "paint";
    case MaskEffectKind::generator:
        return "generator";
    case MaskEffectKind::fill:
        return "fill";
    case MaskEffectKind::levels:
        return "levels";
    case MaskEffectKind::anchor:
        return "anchor";
    }
    return "paint";
}

[[noreturn]] void bad(const std::string &what) {
    throw std::invalid_argument("smart material: " + what);
}

const json::Value &field(const json::Value &object, std::string_view key,
                         json::Kind kind) {
    const auto *v = object.get(key);
    if (v == nullptr || v->kind != kind)
        bad("missing or mistyped '" + std::string(key) + "'");
    return *v;
}
float number_or(const json::Value &object, std::string_view key,
                float fallback) {
    const auto *v = object.get(key);
    if (v == nullptr)
        return fallback;
    if (v->kind != json::Kind::number || !std::isfinite(v->number))
        bad("'" + std::string(key) + "' must be a number");
    return static_cast<float>(v->number);
}
bool bool_or(const json::Value &object, std::string_view key, bool fallback) {
    const auto *v = object.get(key);
    if (v == nullptr)
        return fallback;
    if (v->kind != json::Kind::boolean)
        bad("'" + std::string(key) + "' must be true or false");
    return v->boolean;
}
std::string text_or(const json::Value &object, std::string_view key,
                    std::string fallback) {
    const auto *v = object.get(key);
    if (v == nullptr)
        return fallback;
    if (v->kind != json::Kind::string)
        bad("'" + std::string(key) + "' must be text");
    return v->text;
}

json::Value graph_value(const MaterialGraph &graph) {
    return json::parse(material_graph_to_json(graph), "material JSON");
}

json::Value stack_value(const MaskStack &stack) {
    auto out = json::Value::object();
    out.set("start", json::Value::of(static_cast<double>(stack.start)));
    auto effects = json::Value::array();
    for (const auto &e : stack.effects) {
        auto v = json::Value::object();
        v.set("kind", json::Value::of(std::string(kind_name(e.kind))));
        v.set("label", json::Value::of(e.label));
        v.set("op", json::Value::of(std::string(mask_op_name(e.op))));
        v.set("opacity", json::Value::of(static_cast<double>(e.opacity)));
        v.set("enabled", json::Value::of(e.enabled));
        if (e.kind == MaskEffectKind::generator && e.generator)
            v.set("generator", graph_value(*e.generator));
        if (e.kind == MaskEffectKind::fill)
            v.set("value", json::Value::of(static_cast<double>(e.value)));
        if (e.kind == MaskEffectKind::levels) {
            v.set("low", json::Value::of(static_cast<double>(e.low)));
            v.set("high", json::Value::of(static_cast<double>(e.high)));
            v.set("invert", json::Value::of(e.invert));
        }
        if (e.kind == MaskEffectKind::anchor) {
            v.set("layer",
                  json::Value::of(static_cast<double>(e.anchor_layer)));
            v.set("channel",
                  json::Value::of(static_cast<double>(e.anchor_channel)));
        }
        effects.items.push_back(std::move(v));
    }
    out.set("effects", std::move(effects));
    return out;
}

MaskStack stack_from(const json::Value &v) {
    if (v.kind != json::Kind::object)
        bad("a mask is an object");
    MaskStack stack;
    stack.start = clamp01(number_or(v, "start", 1.F));
    for (const auto &item : field(v, "effects", json::Kind::array).items) {
        if (item.kind != json::Kind::object)
            bad("each mask effect is an object");
        MaskEffect e;
        const auto kind = text_or(item, "kind", "paint");
        if (kind == "paint")
            e.kind = MaskEffectKind::paint;
        else if (kind == "generator")
            e.kind = MaskEffectKind::generator;
        else if (kind == "fill")
            e.kind = MaskEffectKind::fill;
        else if (kind == "levels")
            e.kind = MaskEffectKind::levels;
        else if (kind == "anchor")
            e.kind = MaskEffectKind::anchor;
        else
            bad("unknown mask effect kind '" + kind + "'");
        e.label = text_or(item, "label", kind);
        const auto op = text_or(item, "op", "normal");
        bool found = false;
        for (int i = 0; i < static_cast<int>(MaskOp::count); ++i)
            if (op == mask_op_name(static_cast<MaskOp>(i))) {
                e.op = static_cast<MaskOp>(i);
                found = true;
            }
        if (!found)
            bad("unknown mask op '" + op + "'");
        e.opacity = clamp01(number_or(item, "opacity", 1.F));
        e.enabled = bool_or(item, "enabled", true);
        if (e.kind == MaskEffectKind::generator) {
            e.generator = material_graph_from_value(
                field(item, "generator", json::Kind::object));
            if (!e.generator->outputs.contains("mask"))
                bad("a generator needs a 'mask' output");
        }
        e.value = clamp01(number_or(item, "value", 1.F));
        e.low = number_or(item, "low", 0.F);
        e.high = number_or(item, "high", 1.F);
        e.invert = bool_or(item, "invert", false);
        if (e.kind == MaskEffectKind::anchor) {
            const auto index = [&](std::string_view key, float limit) {
                const float n = number_or(item, key, -1.F);
                if (!(n >= 0.F) || n >= limit || n != std::floor(n))
                    bad("an anchor needs a whole '" + std::string(key) + "'");
                return static_cast<std::uint32_t>(n);
            };
            e.anchor_layer = index("layer", 4294967295.F);
            e.anchor_channel = index("channel", 7.F);
        }
        stack.effects.push_back(std::move(e));
    }
    return stack;
}

const std::string kSmartFormat = "formwright.smart_material/1";

} // namespace

std::span<const MaskGeneratorPreset> mask_generator_library() {
    return kGenerators;
}

MaskEffect make_generator_effect(const MaskGeneratorPreset &preset) {
    MaskEffect e;
    e.kind = MaskEffectKind::generator;
    e.label = preset.name;
    e.generator = preset.build();
    return e;
}

const char *id_map_name(IdMapSource source) noexcept {
    return source == IdMapSource::face_set ? "face_set_id" : "material_id";
}

MaskEffect make_id_mask_effect(const IdMask &id) {
    MaterialGraph g;
    g.name = "ID mask";
    // Unbaked, nothing matches.
    const auto map = g.add(
        "input",
        {{"name", std::string(id_map_name(id.source))}, {"default", 0.F}}, {},
        "id_map");
    std::vector<float> colors;
    for (std::size_t i = 0; i < std::min(id.colors.size(), kColorMatchLimit);
         ++i)
        colors.insert(colors.end(), id.colors[i].begin(), id.colors[i].end());
    g.output("mask", g.add("color_match",
                           {{"colors", std::move(colors)},
                            {"tolerance", std::max(id.tolerance, 0.F)}},
                           {{"input", map}}, "id_match"));
    MaskEffect e;
    e.kind = MaskEffectKind::generator;
    e.label = std::string("ID ") +
              (id.source == IdMapSource::face_set ? "face set" : "material");
    e.generator = std::move(g);
    return e;
}

std::optional<IdMask> id_mask_of(const MaskEffect &e) {
    if (e.kind != MaskEffectKind::generator || !e.generator)
        return std::nullopt;
    const auto *match = e.generator->find("id_match");
    const auto *map = e.generator->find("id_map");
    if (match == nullptr || map == nullptr || match->type != "color_match" ||
        map->type != "input")
        return std::nullopt;
    IdMask id;
    id.source =
        std::get<std::string>(material_param(*map, "name")) == "face_set_id"
            ? IdMapSource::face_set
            : IdMapSource::material;
    const auto &colors =
        std::get<std::vector<float>>(material_param(*match, "colors"));
    for (std::size_t i = 0; i + 2 < colors.size(); i += 3)
        id.colors.push_back({colors[i], colors[i + 1], colors[i + 2]});
    id.tolerance = std::get<float>(material_param(*match, "tolerance"));
    return id;
}

float apply_mask_effect(const MaskEffect &e, float mask, float v,
                        float coverage) noexcept {
    if (!e.enabled)
        return mask;
    if (e.kind == MaskEffectKind::levels) {
        const float span =
            std::abs(e.high - e.low) < 1e-6F ? 1e-6F : e.high - e.low;
        float r = clamp01((mask - e.low) / span);
        if (e.invert)
            r = 1.F - r;
        return clamp01(mask + (r - mask) * e.opacity);
    }
    float r = v;
    switch (e.op) {
    case MaskOp::multiply:
        r = mask * v;
        break;
    case MaskOp::add:
        r = mask + v;
        break;
    case MaskOp::subtract:
        r = mask - v;
        break;
    case MaskOp::min:
        r = std::min(mask, v);
        break;
    case MaskOp::max:
        r = std::max(mask, v);
        break;
    default:
        break;
    }
    return clamp01(mask + (clamp01(r) - mask) * e.opacity * coverage);
}

float anchor_value(PremultipliedRgba texel, std::uint32_t channel) noexcept {
    if (channel == 0 || channel == 5)
        return clamp01(0.2126F * texel.r + 0.7152F * texel.g +
                       0.0722F * texel.b);
    return clamp01(texel.r);
}

bool mask_stack_uses_anchor(const MaskStack &stack) noexcept {
    return std::ranges::any_of(stack.effects, [](const MaskEffect &e) {
        return e.enabled && e.kind == MaskEffectKind::anchor;
    });
}

bool mask_stack_uses_bake(const MaskStack &stack) noexcept {
    return std::ranges::any_of(stack.effects, [](const MaskEffect &e) {
        return e.enabled && e.kind == MaskEffectKind::generator;
    });
}

GraphImage evaluate_mask_stack(const MaskStack &stack, std::uint32_t size,
                               const GraphInputs &bake,
                               const GraphImage *paint,
                               std::span<const GraphImage> anchors) {
    GraphImage mask(size, size, 1, clamp01(stack.start));
    std::size_t anchor_index = 0;
    for (const auto &e : stack.effects) {
        const GraphImage *anchor = nullptr;
        if (e.kind == MaskEffectKind::anchor) {
            if (anchor_index < anchors.size())
                anchor = &anchors[anchor_index];
            ++anchor_index;
        }
        if (!e.enabled)
            continue;
        GraphImage value;
        if (e.kind == MaskEffectKind::generator && e.generator)
            value = render_material_graph(*e.generator, size, bake).at("mask");
        for (std::size_t t = 0; t < mask.texels(); ++t) {
            const auto x = static_cast<std::int64_t>(t % size);
            const auto y = static_cast<std::int64_t>(t / size);
            const float u =
                (static_cast<float>(x) + 0.5F) / static_cast<float>(size);
            const float w =
                (static_cast<float>(y) + 0.5F) / static_cast<float>(size);
            float v = e.value, coverage = 1.F;
            if (e.kind == MaskEffectKind::generator)
                v = value.pixels.empty() ? 0.F : value.at(x, y, 0);
            else if (e.kind == MaskEffectKind::anchor)
                v = anchor == nullptr || anchor->pixels.empty()
                        ? 0.F
                        : anchor->sample(u, w, 0);
            else if (e.kind == MaskEffectKind::paint) {
                if (paint == nullptr || paint->pixels.empty()) {
                    coverage = 0.F;
                } else {
                    v = paint->sample(u, w, 0);
                    coverage = paint->sample(u, w, 3);
                }
            }
            mask.pixels[t] = apply_mask_effect(e, mask.pixels[t], v, coverage);
        }
    }
    return mask;
}

std::string mask_stack_to_json(const MaskStack &stack) {
    return json::dump(stack_value(stack)) + "\n";
}

MaskStack mask_stack_from_json(std::string_view text) {
    return stack_from(json::parse(text, "mask stack JSON"));
}

std::string smart_material_to_json(const SmartMaterial &material) {
    auto out = json::Value::object();
    out.set("format", json::Value::of(kSmartFormat));
    out.set("name", json::Value::of(material.name));
    auto layers = json::Value::array();
    for (const auto &l : material.layers) {
        auto v = json::Value::object();
        v.set("name", json::Value::of(l.name));
        v.set("blend",
              json::Value::of(std::string(layer_blend_name(l.blend))));
        v.set("opacity", json::Value::of(static_cast<double>(l.opacity)));
        if (l.fill) {
            v.set("fill", graph_value(*l.fill));
            v.set("fill_scale",
                  json::Value::of(static_cast<double>(l.fill_scale)));
            if (l.fill_projection == FillProjection::triplanar) {
                v.set("fill_projection",
                      json::Value::of(std::string("triplanar")));
                v.set("fill_sharpness",
                      json::Value::of(static_cast<double>(l.fill_sharpness)));
            }
        }
        if (l.mask)
            v.set("mask", stack_value(*l.mask));
        if (l.filter) {
            v.set("filter", json::parse(layer_filter_to_json(*l.filter),
                                        "layer filter JSON"));
            std::string channels;
            for (const bool on : l.filter_channels)
                channels += on ? '1' : '0';
            v.set("filter_channels", json::Value::of(channels));
        }
        layers.items.push_back(std::move(v));
    }
    out.set("layers", std::move(layers));
    return json::dump(out) + "\n";
}

SmartMaterial smart_material_from_json(std::string_view text) {
    const auto doc = json::parse(text, "smart material JSON");
    if (doc.kind != json::Kind::object)
        bad("the document is an object");
    if (text_or(doc, "format", "") != kSmartFormat)
        bad("format must be " + kSmartFormat);
    SmartMaterial material;
    material.name = text_or(doc, "name", "");
    for (const auto &item : field(doc, "layers", json::Kind::array).items) {
        if (item.kind != json::Kind::object)
            bad("each layer is an object");
        SmartLayer l;
        l.name = text_or(item, "name", "Layer");
        const auto blend = text_or(item, "blend", "normal");
        bool found = false;
        for (int i = 0; i < static_cast<int>(LayerBlend::count); ++i)
            if (blend == layer_blend_name(static_cast<LayerBlend>(i))) {
                l.blend = static_cast<LayerBlend>(i);
                found = true;
            }
        if (!found)
            bad("unknown blend '" + blend + "'");
        l.opacity = clamp01(number_or(item, "opacity", 1.F));
        if (const auto *fill = item.get("fill")) {
            if (fill->kind != json::Kind::object)
                bad("a fill is a material graph object");
            l.fill = material_graph_from_value(*fill);
            l.fill_scale =
                std::clamp(number_or(item, "fill_scale", 1.F), 1.F, 64.F);
            if (const auto *projection = item.get("fill_projection")) {
                if (projection->kind != json::Kind::string ||
                    (projection->text != "uv" &&
                     projection->text != "triplanar"))
                    bad("fill_projection is \"uv\" or \"triplanar\"");
                if (projection->text == "triplanar")
                    l.fill_projection = FillProjection::triplanar;
            }
            l.fill_sharpness = std::clamp(
                number_or(item, "fill_sharpness", kDefaultTriplanarSharpness),
                kMinTriplanarSharpness, kMaxTriplanarSharpness);
        }
        if (const auto *mask = item.get("mask"))
            l.mask = stack_from(*mask);
        if (const auto *filter = item.get("filter")) {
            try {
                l.filter = layer_filter_from_json(json::dump(*filter));
            } catch (const std::invalid_argument &error) {
                bad(error.what());
            }
            const auto channels = text_or(item, "filter_channels", "1000000");
            if (channels.size() != l.filter_channels.size() ||
                channels.find_first_not_of("01") != std::string::npos)
                bad("'filter_channels' is seven 0s and 1s");
            for (std::size_t c = 0; c < channels.size(); ++c)
                l.filter_channels[c] = channels[c] == '1';
        }
        // An anchor names one of the material's own layers, below this one.
        if (l.mask)
            for (const auto &e : l.mask->effects)
                if (e.kind == MaskEffectKind::anchor &&
                    e.anchor_layer >= material.layers.size())
                    bad("an anchor names a layer below it in the material");
        material.layers.push_back(std::move(l));
    }
    return material;
}

GraphImage render_smart_material_preview(const SmartMaterial &material,
                                         std::uint32_t size,
                                         const GraphInputs &inputs) {
    return render_smart_material_channels(material, size, inputs)
        .at("base_color");
}

std::map<std::string, GraphImage>
render_smart_material_channels(const SmartMaterial &material,
                               std::uint32_t size, const GraphInputs &inputs) {
    std::map<std::string, GraphImage> out;
    auto &base = out.emplace("base_color", GraphImage(size, size, 4, 0.5F))
                     .first->second;
    auto &rough = out.emplace("roughness", GraphImage(size, size, 1, 0.5F))
                      .first->second;
    auto &metal =
        out.emplace("metallic", GraphImage(size, size, 1, 0.F)).first->second;
    auto &normal =
        out.emplace("normal", GraphImage(size, size, 4, 0.5F)).first->second;
    for (std::size_t t = 0; t < base.texels(); ++t) {
        base.pixels[t * 4 + 3] = 1.F;
        normal.pixels[t * 4 + 2] = 1.F;
        normal.pixels[t * 4 + 3] = 1.F;
    }
    for (const auto &layer : material.layers) {
        if (!layer.fill)
            continue;
        const auto images = render_material_graph(*layer.fill, size, inputs);
        const GraphImage mask =
            layer.mask ? evaluate_mask_stack(*layer.mask, size, inputs)
                       : GraphImage(size, size, 1, 1.F);
        const auto find = [&](const char *name) -> const GraphImage * {
            const auto it = images.find(name);
            return it == images.end() ? nullptr : &it->second;
        };
        const auto *b = find("base_color");
        const auto *r = find("roughness");
        const auto *m = find("metallic");
        const auto *n = find("normal");
        for (std::size_t t = 0; t < base.texels(); ++t) {
            const auto x = static_cast<std::int64_t>(t % size);
            const auto y = static_cast<std::int64_t>(t / size);
            // The fill's repeats, as the viewport stamps them.
            const auto sx = static_cast<std::int64_t>(static_cast<float>(x) *
                                                      layer.fill_scale);
            const auto sy = static_cast<std::int64_t>(static_cast<float>(y) *
                                                      layer.fill_scale);
            const float a = clamp01(layer.opacity * mask.pixels[t]);
            if (b) {
                const auto src = b->rgba(sx, sy);
                const auto blended = blend_premultiplied(
                    {base.pixels[t * 4], base.pixels[t * 4 + 1],
                     base.pixels[t * 4 + 2], 1.F},
                    {src[0] * a, src[1] * a, src[2] * a, a}, layer.blend);
                base.pixels[t * 4] = clamp01(blended.r);
                base.pixels[t * 4 + 1] = clamp01(blended.g);
                base.pixels[t * 4 + 2] = clamp01(blended.b);
            }
            if (r)
                rough.pixels[t] += (r->rgba(sx, sy)[0] - rough.pixels[t]) * a;
            if (m)
                metal.pixels[t] += (m->rgba(sx, sy)[0] - metal.pixels[t]) * a;
            if (n) {
                const auto src = n->rgba(sx, sy);
                for (std::size_t k = 0; k < 3; ++k)
                    normal.pixels[t * 4 + k] +=
                        (src[k] - normal.pixels[t * 4 + k]) * a;
            }
        }
    }
    return out;
}

GraphImage
shade_material_thumbnail(const std::map<std::string, GraphImage> &channels,
                         std::uint32_t size) {
    GraphImage out(size, size, 4, 0.F);
    const auto find = [&](const char *name) -> const GraphImage * {
        const auto it = channels.find(name);
        return it == channels.end() ? nullptr : &it->second;
    };
    const auto *base = find("base_color");
    const auto *rough = find("roughness");
    const auto *metal = find("metallic");
    const auto *normal = find("normal");
    // The view straight on.
    const float view[3] = {0.F, 0.F, 1.F};
    const auto linear = [](float c) {
        return std::pow(std::clamp(c, 0.F, 1.F), 2.2F);
    };
    for (std::size_t t = 0; t < out.texels(); ++t) {
        const auto x = static_cast<std::int64_t>(t % size);
        const auto y = static_cast<std::int64_t>(t / size);
        const float u =
            (static_cast<float>(x) + 0.5F) / static_cast<float>(size);
        const float v =
            (static_cast<float>(y) + 0.5F) / static_cast<float>(size);
        std::array<float, 3> albedo{0.5F, 0.5F, 0.5F};
        if (base) {
            for (std::size_t k = 0; k < 3; ++k)
                albedo[k] =
                    linear(base->sample(u, v, static_cast<std::uint32_t>(k)));
        }
        const float r =
            std::clamp(rough ? rough->sample(u, v, 0) : 0.5F, 0.04F, 1.F);
        const float m = clamp01(metal ? metal->sample(u, v, 0) : 0.F);
        float n[3] = {0.F, 0.F, 1.F};
        if (normal) {
            for (std::size_t k = 0; k < 3; ++k)
                n[k] =
                    normal->sample(u, v, static_cast<std::uint32_t>(k)) * 2.F -
                    1.F;
            const float nl =
                std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (nl > 1e-6F)
                for (auto &c : n)
                    c /= nl;
            else
                n[0] = n[1] = 0.F, n[2] = 1.F;
        }
        // The key is a point light above the swatch's upper left, so a flat
        // surface still shows a falloff and a highlight across it.
        float l[3] = {0.12F - u, 0.9F - v, 0.55F};
        const float ll = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
        for (auto &c : l)
            c /= ll;
        float hv[3] = {l[0], l[1], l[2] + 1.F};
        const float hvl =
            std::sqrt(hv[0] * hv[0] + hv[1] * hv[1] + hv[2] * hv[2]);
        for (auto &c : hv)
            c /= hvl;
        const float ndl =
            std::max(0.F, n[0] * l[0] + n[1] * l[1] + n[2] * l[2]);
        const float ndh =
            std::max(0.F, n[0] * hv[0] + n[1] * hv[1] + n[2] * hv[2]);
        const float ndv =
            std::max(1e-3F, n[0] * view[0] + n[1] * view[1] + n[2] * view[2]);
        // A highlight no tighter than a fairly smooth surface's, so a
        // mirror-smooth swatch shows a glint rather than a pinpoint.
        const float rs = std::max(r, 0.3F);
        const float a2 = rs * rs * rs * rs;
        const float d = ndh * ndh * (a2 - 1.F) + 1.F;
        const float ggx = a2 / (3.14159265F * d * d);
        // Schlick's Fresnel at the view, a sky brighter overhead (+y) for
        // the ambient, its reflection blurred by roughness.
        const float fresnel = std::pow(1.F - ndv, 5.F);
        const float sky =
            0.55F + 0.45F * std::clamp(n[1] * 0.5F + 0.5F, 0.F, 1.F);
        // Its reflection: brighter toward the top of the swatch, blurred
        // by roughness.
        const float reflect_sky =
            (1.F - r) *
                (0.2F +
                 0.8F * std::clamp(n[1] * 0.7F + v * 0.7F - 0.05F, 0.F, 1.F)) +
            r * sky * 0.6F;
        std::array<float, 3> c{};
        for (std::size_t k = 0; k < 3; ++k) {
            const float f0 = 0.04F * (1.F - m) + albedo[k] * m;
            const float f = f0 + (1.F - f0) * fresnel * (1.F - r);
            const float diffuse =
                albedo[k] * (1.F - m) * (ndl * 0.85F + sky * 0.35F);
            const float specular =
                f * (ggx * ndl * 0.25F * 3.14159265F + reflect_sky * 0.8F);
            float value = (diffuse + specular) * 1.15F;
            value = value / (1.F + value * 0.35F); // soft shoulder
            c[k] = std::pow(std::clamp(value, 0.F, 1.F), 1.F / 2.2F);
        }
        for (std::size_t k = 0; k < 3; ++k)
            out.pixels[t * 4 + k] = c[k];
        out.pixels[t * 4 + 3] = 1.F;
    }
    return out;
}

} // namespace dcc
