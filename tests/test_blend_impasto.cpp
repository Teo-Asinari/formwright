// Impasto stacks as formwright paint layers, against Impasto's own compositing
// equations (flatten_export.composite_channel), on a stack built in memory.

#include "blend_impasto.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using dcc::blend::IdProperty;

void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}

IdProperty text(std::string name, std::string value) {
    IdProperty p;
    p.name = std::move(name);
    p.type = IdProperty::string;
    p.text = std::move(value);
    return p;
}
IdProperty number(std::string name, double value,
                  int type = IdProperty::real) {
    IdProperty p;
    p.name = std::move(name);
    p.type = type;
    p.number = value;
    return p;
}
IdProperty array(std::string name, std::vector<double> values) {
    IdProperty p;
    p.name = std::move(name);
    p.type = IdProperty::array;
    p.values = std::move(values);
    return p;
}
IdProperty group(std::string name, std::vector<IdProperty> children) {
    IdProperty p;
    p.name = std::move(name);
    p.type = IdProperty::group;
    p.children = std::move(children);
    return p;
}
IdProperty items(std::string name, std::vector<IdProperty> children) {
    IdProperty p = group(std::move(name), std::move(children));
    p.type = IdProperty::group_array;
    return p;
}

float encode(float linear) { return std::pow(linear, 1.F / 2.2F); }

// Two layers over the seed, top first as Impasto stores them:
//   "Top"   paint canvas, Multiply, base colour and roughness, in a group
//           at opacity 0.5; a half-strength inverted mask gates it
//   "Fill"  constant colour (0.2, 0.4, 0.6) linear at opacity 0.75, Mix;
//           roughness value 0.9; metallic 0.3 through Subtract
IdProperty stack() {
    auto top = group(
        "",
        {text("name", "top"), text("label", "Top"), text("parent_uid", "grp"),
         text("image_name", "canvas"),
         number("blend_mode", 1, IdProperty::integer),
         items("bindings", {group("", {text("name", "base_color")}),
                            group("", {text("name", "roughness")})}),
         items("masks", {group("", {text("image_name", "mask"),
                                    number("invert", 1, IdProperty::integer),
                                    number("opacity", 0.5)})})});
    auto folder = group("", {text("name", "grp"), text("label", "Group"),
                             number("layer_type", 2, IdProperty::integer),
                             number("opacity", 0.5)});
    auto fill = group(
        "",
        {text("name", "fill"), text("label", "Fill"),
         number("layer_type", 1, IdProperty::integer), number("opacity", 0.75),
         items("bindings",
               {group("", {text("name", "base_color"),
                           number("mode", 2, IdProperty::integer),
                           array("color", {0.2, 0.4, 0.6, 1.0})}),
                group("", {text("name", "roughness"),
                           number("mode", 1, IdProperty::integer),
                           number("value", 0.9)}),
                group("", {text("name", "metallic"),
                           number("mode", 1, IdProperty::integer),
                           number("value", 0.3),
                           number("blend_mode", 5, IdProperty::integer)})})});
    return group("impasto",
                 {number("is_stack", 1, IdProperty::integer),
                  items("channels", {group("", {text("name", "base_color")}),
                                     group("", {text("name", "metallic")}),
                                     group("", {text("name", "roughness")})}),
                  items("layers", {top, folder, fill})});
}

// A 2x2 canvas: bottom-left opaque (0.4 grey coded), bottom-right half
// transparent white, top row clear. The mask is white on the left.
dcc::blend::ImpastoImages images() {
    return [](const std::string &name)
               -> std::optional<dcc::blend::ImpastoImage> {
        dcc::blend::ImpastoImage img{2, 2, {}};
        if (name == "canvas")
            img.rgba = {102, 102, 102, 255, 255, 255, 255, 128,
                        0,   0,   0,   0,   0,   0,   0,   0};
        else if (name == "mask")
            img.rgba = {255, 255, 255, 255, 0, 0, 0, 255,
                        255, 255, 255, 255, 0, 0, 0, 255};
        else
            return std::nullopt;
        return img;
    };
}

float at(const dcc::PaintedChannel &c, std::size_t texel, std::size_t k) {
    const auto i = c.width == 1 ? 0 : texel;
    return static_cast<float>(c.rgba[i * 4 + k]) / 255.F;
}

void layers_match_impasto() {
    std::vector<std::string> warnings;
    const auto set = dcc::blend::impasto_painted_set(stack(), "Obj", images(),
                                                     "Impasto M", warnings);
    require(set.object == "Obj" && set.resolution == 16,
            "the stack is sized from its canvases (at least 16)");
    // Base, Fill, Top; the group is folded into Top.
    require(set.layers.size() == 3 && set.layers[1].name == "Fill" &&
                set.layers[2].name == "Top",
            "layers bottom up, groups folded");
    require(std::abs(set.layers[2].opacity - 0.5F) < 1e-6F &&
                set.layers[2].blend == dcc::LayerBlend::multiply,
            "the group's opacity and the layer's blend carry over");
    require(std::abs(set.layers[1].opacity - 0.75F) < 1e-6F,
            "layer opacity carries over");
    // Metallic uses Subtract: flattened into the base, exactly
    // 0 - 0.3 * 0.75 clamped.
    const auto &metal = set.layers[0].channels[2];
    require(metal.width == 1 && at(metal, 0, 0) == 0.F,
            "a Subtract channel is flattened into the base");
    require(!warnings.empty(), "and the flattening is reported");

    // Base colour, through formwright' own compositor, against Impasto's
    // equations texel by texel (at 16x16 the canvas is resampled; the
    // corner texel keeps the corner values).
    const auto base = dcc::composite_painted_channel(set, 0);
    const float seed = encode(0.8F);
    const float fill = encode(0.2F);
    // Texel 0 (bottom left): canvas 0.4 opaque, mask white inverted -> 0,
    // at half strength -> gate 0.5; group 0.5 -> fac 0.25.
    const float mixed = seed * 0.25F + fill * 0.75F;
    const float expected = mixed * (1.F - 0.25F) + mixed * 0.4F * 0.25F;
    require(std::abs(at(base, 0, 0) - expected) < 3.F / 255.F,
            "Mix then Multiply match Impasto: got " +
                std::to_string(at(base, 0, 0)) + ", want " +
                std::to_string(expected));
    // Roughness at the same texel: 0.5 seed, 0.9 fill at 0.75, then the
    // canvas's 0.4 multiplied at 0.25.
    const auto rough = dcc::composite_painted_channel(set, 1);
    const float r = (0.5F * 0.25F + 0.9F * 0.75F);
    require(std::abs(at(rough, 0, 0) - (r * 0.75F + r * 0.4F * 0.25F)) <
                3.F / 255.F,
            "roughness matches Impasto");
    // A clear canvas texel leaves the fill alone.
    const auto top_left = std::size_t{15} * 16;
    require(std::abs(at(base, top_left, 0) - mixed) < 3.F / 255.F,
            "paint alpha gates the layer");
}

} // namespace

int main() {
    try {
        layers_match_impasto();
        std::cout << "Impasto import tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
