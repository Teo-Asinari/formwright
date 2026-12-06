#include "dcc/smart_material.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool near(float a, float b) { return std::abs(a - b) < 1e-5F; }

template <typename Fn> void rejects(Fn &&fn, const std::string &what) {
    try {
        fn();
    } catch (const std::invalid_argument &) {
        return;
    }
    require(false, "accepted " + what);
}

void effect_arithmetic() {
    dcc::MaskEffect e;
    e.kind = dcc::MaskEffectKind::fill;
    require(near(dcc::apply_mask_effect(e, 0.2F, 0.7F, 1.F), 0.7F),
            "normal replaces");
    e.opacity = 0.5F;
    require(near(dcc::apply_mask_effect(e, 0.2F, 0.6F, 1.F), 0.4F),
            "opacity mixes");
    e.opacity = 1.F;
    e.op = dcc::MaskOp::subtract;
    require(near(dcc::apply_mask_effect(e, 0.5F, 0.8F, 1.F), 0.F),
            "subtract clamps");
    e.op = dcc::MaskOp::multiply;
    require(near(dcc::apply_mask_effect(e, 0.5F, 0.5F, 1.F), 0.25F),
            "multiply");
    e.op = dcc::MaskOp::normal;
    require(near(dcc::apply_mask_effect(e, 0.3F, 1.F, 0.F), 0.3F),
            "uncovered paint leaves the mask");
    e.enabled = false;
    require(near(dcc::apply_mask_effect(e, 0.3F, 1.F, 1.F), 0.3F),
            "disabled effect is skipped");
    dcc::MaskEffect levels;
    levels.kind = dcc::MaskEffectKind::levels;
    levels.low = 0.25F;
    levels.high = 0.75F;
    levels.invert = true;
    require(near(dcc::apply_mask_effect(levels, 0.5F, 0.F, 1.F), 0.5F) &&
                near(dcc::apply_mask_effect(levels, 0.75F, 0.F, 1.F), 0.F),
            "levels remaps and inverts the mask so far");
}

void stack_evaluation() {
    dcc::MaskStack stack;
    stack.start = 1.F;
    auto wear = dcc::make_generator_effect(dcc::mask_generator_library()[0]);
    wear.op = dcc::MaskOp::subtract;
    stack.effects.push_back(wear);
    stack.effects.push_back({});
    require(dcc::mask_stack_uses_bake(stack), "a generator reads the bake");
    // Flat curvature: no edges, the whole layer shows.
    dcc::GraphInputs flat;
    flat["curvature"] = dcc::GraphImage(8, 8, 1, 0.5F);
    const auto plain = dcc::evaluate_mask_stack(stack, 16, flat);
    for (const float v : plain.pixels)
        require(near(v, 1.F), "flat bake wore nothing away");
    // Everything convex: edge wear takes most of it.
    dcc::GraphInputs sharp;
    sharp["curvature"] = dcc::GraphImage(8, 8, 1, 1.F);
    const auto worn = dcc::evaluate_mask_stack(stack, 16, sharp);
    float mean = 0.F;
    for (const float v : worn.pixels)
        mean += v;
    require(mean / 256.F < 0.8F, "edges wore nothing away");
    // A painted texel with full coverage overrides; an empty one does not.
    dcc::GraphImage paint(16, 16, 4, 0.F);
    paint.pixels[(5 * 16 + 5) * 4 + 3] = 1.F; // black, covered
    const auto painted = dcc::evaluate_mask_stack(stack, 16, flat, &paint);
    require(near(painted.at(5, 5, 0), 0.F) && near(painted.at(12, 12, 0), 1.F),
            "paint effect: covered texel black, the rest untouched");
}

void json_round_trip() {
    dcc::SmartMaterial m;
    m.name = "Test";
    dcc::SmartLayer base;
    base.name = "Base";
    dcc::MaterialGraph g;
    g.output(
        "base_color",
        g.add("uniform", {{"color", std::vector<float>{0.2F, 0.3F, 0.4F}}}));
    base.fill = g;
    base.fill_scale = 4.F;
    dcc::SmartLayer top;
    top.name = "Top";
    top.blend = dcc::LayerBlend::overlay;
    top.opacity = 0.5F;
    top.fill = g;
    top.fill_projection = dcc::FillProjection::triplanar;
    top.fill_sharpness = 8.F;
    dcc::MaskStack stack;
    stack.start = 0.F;
    stack.effects.push_back(
        dcc::make_generator_effect(dcc::mask_generator_library()[1]));
    dcc::MaskEffect levels;
    levels.kind = dcc::MaskEffectKind::levels;
    levels.low = 0.1F;
    levels.invert = true;
    levels.op = dcc::MaskOp::max;
    stack.effects.push_back(levels);
    top.mask = stack;
    m.layers = {base, top};
    const auto text = dcc::smart_material_to_json(m);
    const auto back = dcc::smart_material_from_json(text);
    require(dcc::smart_material_to_json(back) == text, "round trip");
    require(back.layers.size() == 2 &&
                back.layers[1].blend == dcc::LayerBlend::overlay,
            "layers and blend");
    require(back.layers[0].fill_projection == dcc::FillProjection::uv &&
                back.layers[1].fill_projection ==
                    dcc::FillProjection::triplanar &&
                back.layers[1].fill_sharpness == 8.F,
            "fill projection");
    require(back.layers[1].mask && back.layers[1].mask->effects.size() == 2 &&
                back.layers[1].mask->effects[1].invert &&
                back.layers[1].mask->effects[1].op == dcc::MaskOp::max,
            "mask stack");
    const auto stack_text = dcc::mask_stack_to_json(stack);
    require(dcc::mask_stack_to_json(dcc::mask_stack_from_json(stack_text)) ==
                stack_text,
            "stack round trip");
    rejects([] { (void)dcc::smart_material_from_json(R"({"format": "x"})"); },
            "a foreign format");
    rejects(
        [] {
            (void)dcc::smart_material_from_json(
                R"({"format": "formwright.smart_material/1", "layers": [
                   {"name": "a", "blend": "sparkle"}]})");
        },
        "an unknown blend");
    rejects(
        [] {
            (void)dcc::mask_stack_from_json(
                R"({"effects": [{"kind": "generator", "generator": {
                   "format": "formwright.material/1", "nodes": [
                   {"id": "n", "type": "checker"}],
                   "outputs": {"height": "n"}}}]})");
        },
        "a generator with no mask output");
}

void shipped(const std::filesystem::path &dir) {
    std::size_t count = 0;
    for (const auto &entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".json")
            continue;
        std::ifstream file(entry.path(), std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        const auto m = dcc::smart_material_from_json(text.str());
        require(!m.layers.empty(), entry.path().string() + " is empty");
        const auto inputs = dcc::material_preview_inputs(32);
        const auto preview = dcc::render_smart_material_preview(m, 32, inputs);
        for (const float v : preview.pixels)
            require(std::isfinite(v), "non-finite preview");
        // The thumbnail's channels: base colour is the preview's, and every
        // shaded texel is a finite, opaque colour.
        const auto channels =
            dcc::render_smart_material_channels(m, 32, inputs);
        require(channels.at("base_color").pixels == preview.pixels,
                "channel base colour differs from the preview");
        for (const char *name : {"roughness", "metallic", "normal"})
            require(channels.contains(name), "missing thumbnail channel");
        const auto shaded = dcc::shade_material_thumbnail(channels, 32);
        for (std::size_t t = 0; t < shaded.texels(); ++t) {
            for (std::size_t k = 0; k < 3; ++k)
                require(std::isfinite(shaded.pixels[t * 4 + k]) &&
                            shaded.pixels[t * 4 + k] >= 0.F &&
                            shaded.pixels[t * 4 + k] <= 1.F,
                        "thumbnail out of range");
            require(shaded.pixels[t * 4 + 3] == 1.F, "thumbnail not opaque");
        }
        ++count;
    }
    require(count >= 15, "fewer than fifteen shipped smart materials");
}

// Thumbnail shading tells metal from paint of the same colour: the metal's
// reflection carries its colour, the paint's highlight stays white-ish.
void thumbnail_shading() {
    const auto flat = [](float metal) {
        std::map<std::string, dcc::GraphImage> c;
        c.emplace("base_color", dcc::GraphImage(8, 8, 4, 0.F));
        auto &base = c.at("base_color");
        for (std::size_t t = 0; t < base.texels(); ++t) {
            base.pixels[t * 4] = 0.9F;
            base.pixels[t * 4 + 1] = 0.6F;
            base.pixels[t * 4 + 2] = 0.2F;
            base.pixels[t * 4 + 3] = 1.F;
        }
        c.emplace("roughness", dcc::GraphImage(8, 8, 1, 0.3F));
        c.emplace("metallic", dcc::GraphImage(8, 8, 1, metal));
        return dcc::shade_material_thumbnail(c, 8);
    };
    const auto paint = flat(0.F), metal = flat(1.F);
    require(paint.pixels != metal.pixels, "metal shades like paint");
    // No channels at all still makes a neutral, finite swatch.
    const auto empty = dcc::shade_material_thumbnail({}, 4);
    require(std::isfinite(empty.pixels[0]) && empty.pixels[3] == 1.F,
            "empty thumbnail");
}

// Anchors: a stack reading another layer's composite, in one channel.
void anchors() {
    using namespace dcc;
    const auto check = [](bool ok) { require(ok, "anchor mask effect"); };
    MaskStack anchored;
    anchored.start = 0.F;
    MaskEffect a;
    a.kind = MaskEffectKind::anchor;
    a.label = "height below";
    a.anchor_layer = 7;
    a.anchor_channel = 4;
    anchored.effects.push_back(a);
    MaskEffect lv;
    lv.kind = MaskEffectKind::levels;
    lv.low = 0.25F;
    lv.high = 0.75F;
    anchored.effects.push_back(lv);
    const auto back = mask_stack_from_json(mask_stack_to_json(anchored));
    check(back.effects[0].kind == MaskEffectKind::anchor &&
          back.effects[0].anchor_layer == 7 &&
          back.effects[0].anchor_channel == 4);
    check(mask_stack_uses_anchor(back) && !mask_stack_uses_bake(back));
    for (const char *bad :
         {R"({"effects":[{"kind":"anchor","layer":1,"channel":7}]})",
          R"({"effects":[{"kind":"anchor","layer":-1,"channel":0}]})",
          R"({"effects":[{"kind":"anchor","layer":1.5,"channel":0}]})",
          R"({"effects":[{"kind":"anchor","channel":0}]})"}) {
        bool threw = false;
        try {
            static_cast<void>(mask_stack_from_json(bad));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        check(threw);
    }
    // Colour channels read luminance, the others red, premultiplied.
    check(std::abs(anchor_value({1, 1, 1, 1}, 0) - 1.F) < 1e-5F);
    check(std::abs(anchor_value({0, 1, 0, 1}, 5) - 0.7152F) < 1e-5F);
    check(std::abs(anchor_value({0.3F, 0, 0, 0.5F}, 4) - 0.3F) < 1e-6F);
    // The anchor image drives the mask, and levels after it remap it.
    GraphImage height(2, 2, 1, 0.F);
    height.pixels = {0.F, 0.5F, 0.75F, 1.F};
    const std::array<GraphImage, 1> images{height};
    const auto mask = evaluate_mask_stack(back, 2, {}, nullptr, images);
    check(std::abs(mask.pixels[0] - 0.F) < 1e-5F);
    check(std::abs(mask.pixels[1] - 0.5F) < 1e-5F);
    check(std::abs(mask.pixels[2] - 1.F) < 1e-5F);
    // With no image for it, an anchor reads black.
    check(evaluate_mask_stack(back, 2, {}).pixels[3] == 0.F);

    // In a smart material, filters travel with their channels, and anchors
    // name positions among the material's own layers below them.
    {
        SmartMaterial material;
        material.name = "Worn paint";
        SmartLayer base;
        base.name = "Base";
        SmartLayer wear;
        wear.name = "Wear";
        MaskStack follows;
        MaskEffect on_base;
        on_base.kind = MaskEffectKind::anchor;
        on_base.anchor_layer = 0;
        on_base.anchor_channel = 4;
        follows.effects.push_back(on_base);
        wear.mask = follows;
        SmartLayer grade;
        grade.name = "Grade";
        grade.filter = LayerFilter{
            .kind = LayerFilterKind::sharpen, .radius = 0.01F, .amount = 0.5F};
        grade.filter_channels = {true, false, false, false,
                                 true, false, false};
        material.layers = {base, wear, grade};
        const auto reread =
            smart_material_from_json(smart_material_to_json(material));
        check(reread.layers.size() == 3);
        check(reread.layers[1].mask->effects[0].anchor_layer == 0);
        check(reread.layers[2].filter == grade.filter);
        check(reread.layers[2].filter_channels == grade.filter_channels);
        // An anchor on a layer at or above itself is refused.
        auto self = material;
        self.layers[1].mask->effects[0].anchor_layer = 1;
        bool threw = false;
        try {
            static_cast<void>(
                smart_material_from_json(smart_material_to_json(self)));
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        check(threw);
    }
}

// ID masks: a colour pick on a baked ID map, kept as an ordinary generator.
void id_masks() {
    using namespace dcc;
    const auto check = [](bool ok, const char *what) {
        require(ok, std::string("id mask: ") + what);
    };
    // Left half region A, right half region B, as a bake would give.
    const std::array<float, 3> a{0.9F, 0.2F, 0.2F}, b{0.2F, 0.2F, 0.9F};
    GraphImage map(32, 32, 4, 1.F);
    for (std::size_t t = 0; t < map.texels(); ++t) {
        const auto &c = t % 32 < 16 ? a : b;
        std::copy(c.begin(), c.end(),
                  map.pixels.begin() + static_cast<std::ptrdiff_t>(t * 4));
    }
    const GraphInputs bake{{"material_id", map}};
    IdMask id;
    id.colors = {a};
    MaskStack stack;
    stack.start = 0.F;
    stack.effects.push_back(make_id_mask_effect(id));
    check(mask_stack_uses_bake(stack), "reads the bake");
    const auto mask = evaluate_mask_stack(stack, 32, bake);
    check(near(mask.at(3, 5, 0), 1.F) && near(mask.at(28, 5, 0), 0.F),
          "selects the picked region only");
    // A second colour adds its region.
    id.colors.push_back(b);
    stack.effects[0] = make_id_mask_effect(id);
    check(near(evaluate_mask_stack(stack, 32, bake).at(28, 5, 0), 1.F),
          "second colour");
    // Unbaked, or reading the other map, nothing matches.
    check(near(evaluate_mask_stack(stack, 32, {}).at(3, 5, 0), 0.F),
          "unbaked selects nothing");
    // Saved and read back, it is still an ID mask with its picks.
    const auto back = mask_stack_from_json(mask_stack_to_json(stack));
    const auto reread = id_mask_of(back.effects[0]);
    check(reread && reread->colors.size() == 2 &&
              reread->source == IdMapSource::material &&
              near(reread->colors[1][2], 0.9F) &&
              near(reread->tolerance, 0.1F),
          "round trip");
    id.source = IdMapSource::face_set;
    const auto faces = id_mask_of(make_id_mask_effect(id));
    check(faces && faces->source == IdMapSource::face_set, "face set source");
    check(!id_mask_of(make_generator_effect(mask_generator_library()[0])),
          "other generators are not ID masks");
    // The node refuses a colour list that is not whole triples.
    MaterialGraph bad;
    bad.output("mask", bad.add("color_match",
                               {{"colors", std::vector<float>{1.F, 0.F}}},
                               {{"input", bad.add("uniform", {})}}));
    rejects([&] { static_cast<void>(render_material_graph(bad, 8)); },
            "a colour list of partial triples");
}

} // namespace

int main(int argc, char **argv) {
    effect_arithmetic();
    stack_evaluation();
    json_round_trip();
    if (argc > 1)
        shipped(argv[1]);
    anchors();
    id_masks();
    thumbnail_shading();
    std::cout << "smart material tests passed\n";
    return 0;
}
