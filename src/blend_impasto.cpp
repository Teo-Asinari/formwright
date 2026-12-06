// See blend_impasto.hpp. Names and defaults follow the add-on's props.py
// and model.py (schema 3); a property left at its default is not stored.

#include "blend_impasto.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace dcc::blend {
namespace {

// Impasto's channel registry, in its CHANNEL_ORDER.
enum class Kind : std::uint8_t { color, scalar, vector };
struct ChannelDef {
    const char *key;
    Kind kind;
    bool srgb;
    std::array<float, 4> seed; // the Principled default, linear
};
constexpr std::array<ChannelDef, 13> kChannels{{
    {"base_color", Kind::color, true, {0.8F, 0.8F, 0.8F, 1.F}},
    {"metallic", Kind::scalar, false, {0.F, 0.F, 0.F, 1.F}},
    {"roughness", Kind::scalar, false, {0.5F, 0.5F, 0.5F, 1.F}},
    {"normal", Kind::color, false, {0.5F, 0.5F, 1.F, 1.F}},
    {"height", Kind::scalar, false, {0.5F, 0.5F, 0.5F, 1.F}},
    {"alpha", Kind::scalar, false, {1.F, 1.F, 1.F, 1.F}},
    {"emission_color", Kind::color, true, {1.F, 1.F, 1.F, 1.F}},
    {"emission_strength", Kind::scalar, false, {0.F, 0.F, 0.F, 1.F}},
    {"sss_weight", Kind::scalar, false, {0.F, 0.F, 0.F, 1.F}},
    {"sss_radius", Kind::vector, false, {1.F, 0.2F, 0.1F, 1.F}},
    {"sss_scale", Kind::scalar, false, {0.05F, 0.05F, 0.05F, 1.F}},
    {"sss_ior", Kind::scalar, false, {1.4F, 1.4F, 1.4F, 1.F}},
    {"sss_anisotropy", Kind::scalar, false, {0.F, 0.F, 0.F, 1.F}},
}};

std::optional<std::size_t> channel_index(std::string_view key) {
    for (std::size_t i = 0; i < kChannels.size(); ++i)
        if (key == kChannels[i].key)
            return i;
    return std::nullopt;
}

// Layer blend modes (model.BLEND_MODES); a binding's own blend enum puts
// "use the layer's" in front of the same list.
enum Blend : int { mix, multiply, screen, add, subtract, overlay };
constexpr std::array<const char *, 6> kBlendNames{
    "Mix", "Multiply", "Screen", "Add", "Subtract", "Overlay"};

// formwright channel slots (painted_channel_names) the registry feeds.
constexpr std::size_t kBase = 0, kRoughness = 1, kMetallic = 2, kNormal = 3,
                      kHeight = 4, kEmissive = 5, kSubsurface = 6;

struct Binding {
    std::size_t channel{};
    std::string image;
    bool enabled{true};
    int mode{}; // SHARED, VALUE, COLOR
    float value{};
    std::array<float, 4> color{0.8F, 0.8F, 0.8F, 1.F};
    int blend{}; // 0 = the layer's
    float opacity{1.F};
    bool use_masks{true};
};
struct Mask {
    std::string image;
    bool invert{};
    float opacity{1.F};
    bool visible{true};
    std::vector<double> channels; // empty: every channel
};
struct Layer {
    std::string uid, label, parent, image, uv_map;
    int type{}; // PAINT, FILL, GROUP
    bool visible{true};
    float opacity{1.F};
    int blend{};
    std::vector<Binding> bindings;
    std::vector<Mask> masks;
};
struct Stack {
    std::vector<Layer> layers; // top first, as stored
    std::set<std::size_t> channels;
};

std::array<float, 4> vec4(const std::vector<double> &v,
                          std::array<float, 4> fallback) {
    for (std::size_t k = 0; k < v.size() && k < 4; ++k)
        fallback[k] = static_cast<float>(v[k]);
    return fallback;
}

Stack parse(const IdProperty &root) {
    Stack stack;
    std::map<std::string, std::string> mask_assets;
    for (const auto &asset : root.items("mask_assets"))
        mask_assets[asset.str("name")] = asset.str("image_name");
    for (const auto &c : root.items("channels"))
        if (const auto index = channel_index(c.str("name"));
            index && c.num("enabled", 1) != 0)
            stack.channels.insert(*index);
    for (const auto &l : root.items("layers")) {
        Layer layer;
        layer.uid = l.str("name");
        layer.label = l.get("label") ? l.str("label") : "Layer";
        layer.parent = l.str("parent_uid");
        layer.image = l.str("image_name");
        layer.uv_map = l.str("uv_map");
        layer.type = static_cast<int>(l.num("layer_type", 0));
        layer.visible = l.num("visible", 1) != 0;
        layer.opacity = static_cast<float>(l.num("opacity", 1));
        layer.blend = static_cast<int>(l.num("blend_mode", 0));
        for (const auto &b : l.items("bindings")) {
            const auto index = channel_index(b.str("name"));
            if (!index)
                continue;
            Binding binding;
            binding.channel = *index;
            binding.image = b.str("image_name");
            binding.enabled = b.num("enabled", 1) != 0;
            binding.mode = static_cast<int>(b.num("mode", 0));
            binding.value = static_cast<float>(b.num("value", 0));
            binding.color = vec4(b.vec("color"), binding.color);
            binding.blend = static_cast<int>(b.num("blend_mode", 0));
            binding.opacity = static_cast<float>(b.num("opacity", 1));
            binding.use_masks = b.num("use_masks", 1) != 0;
            layer.bindings.push_back(binding);
        }
        for (const auto &m : l.items("masks")) {
            Mask mask;
            const auto asset = mask_assets.find(m.str("asset_uid"));
            mask.image = asset != mask_assets.end() ? asset->second
                                                    : m.str("image_name");
            mask.invert = m.num("invert", 0) != 0;
            mask.opacity = static_cast<float>(m.num("opacity", 1));
            mask.visible = m.num("visible", 1) != 0;
            mask.channels = m.vec("channels");
            layer.masks.push_back(mask);
        }
        stack.layers.push_back(std::move(layer));
    }
    return stack;
}

float encode_srgb(float linear) {
    return std::pow(std::clamp(linear, 0.F, 1.F), 1.F / 2.2F);
}
float decode_srgb(float coded) { return std::pow(std::max(coded, 0.F), 2.2F); }

std::uint8_t byte(float v) {
    return static_cast<std::uint8_t>(
        std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
}

// An image at the stack's size: RGBA8 as stored (sRGB coded for colour
// channels, linear otherwise), bottom row first. Kept as bytes, and
// composites run texel by texel, so a 4K stack costs its images and its
// output rather than float planes of every layer.
using Image8 = std::vector<std::uint8_t>;

// One binding's deposit, evaluated per texel.
struct Tap {
    const Image8 *image{}; // null: the constant
    std::array<float, 4> constant{};
    bool alpha_gates{}; // paint alpha gates it (a canvas, masks on)
    std::vector<std::pair<const Image8 *, const Mask *>> masks;
    float factor{};
    int mode{};

    [[nodiscard]] bool uniform() const { return !image && masks.empty(); }
    [[nodiscard]] std::array<float, 4> texel(std::size_t i) const {
        if (!image)
            return constant;
        const auto *p = &(*image)[i * 4];
        return {p[0] / 255.F, p[1] / 255.F, p[2] / 255.F, p[3] / 255.F};
    }
    [[nodiscard]] float gate(std::size_t i) const {
        float g = alpha_gates && image ? (*image)[i * 4 + 3] / 255.F : 1.F;
        for (const auto &[img, mask] : masks) {
            const auto *t = &(*img)[i * 4];
            float v =
                (0.2126F * t[0] + 0.7152F * t[1] + 0.0722F * t[2]) / 255.F;
            if (mask->invert)
                v = 1.F - v;
            g *= (1.F - mask->opacity) + mask->opacity * v;
        }
        return g;
    }
};

// One RGBA8 channel of `size`, or 1x1 when every texel is the same: the
// uniform case (a Fill layer, an untouched seed) then costs four bytes.
PaintedChannel compact(PaintedChannel channel) {
    const auto &p = channel.rgba;
    for (std::size_t i = 4; i < p.size(); i += 4)
        if (std::memcmp(&p[i], &p[0], 4) != 0)
            return channel;
    if (p.size() > 4) {
        channel.rgba.resize(4);
        channel.width = channel.height = 1;
    }
    return channel;
}

class Composer {
  public:
    Composer(const Stack &stack, const ImpastoImages &images,
             std::uint32_t size, std::vector<std::string> &warnings,
             const std::string &owner)
        : stack_(stack), images_(images), size_(size), warnings_(warnings),
          owner_(owner) {}

    [[nodiscard]] std::size_t texels() const {
        return std::size_t{size_} * size_;
    }

    // The channel's seed in the working domain.
    [[nodiscard]] std::array<float, 4> stored_seed(std::size_t channel) const {
        auto s = kChannels[channel].seed;
        if (kChannels[channel].srgb)
            for (std::size_t k = 0; k < 3; ++k)
                s[k] = encode_srgb(s[k]);
        return s;
    }

    // What a binding deposits and where: its canvas, colour or value, and
    // its gate of paint alpha and masks (composite_channel's `gate`).
    Tap tap(const Layer &layer, const Binding &b, float factor) {
        Tap t;
        t.factor = factor;
        t.mode = effective_blend(layer, b);
        t.constant = stored_seed(b.channel);
        const std::string name = b.image.empty() ? layer.image : b.image;
        if (b.mode == 0 && !name.empty()) {
            t.image = image(name);
            t.alpha_gates = b.use_masks;
        } else if (b.mode == 2) {
            t.constant = b.color;
            if (kChannels[b.channel].srgb)
                for (std::size_t k = 0; k < 3; ++k)
                    t.constant[k] = encode_srgb(t.constant[k]);
            t.constant[3] = 1.F;
        } else if (b.mode == 1) {
            t.constant = {b.value, b.value, b.value, 1.F};
        }
        if (!b.use_masks)
            return t;
        for (const auto &mask : layer.masks) {
            const bool applies =
                mask.channels.empty() || (b.channel < mask.channels.size() &&
                                          mask.channels[b.channel] != 0);
            if (!mask.visible || mask.image.empty() || !applies)
                continue;
            if (const auto *m = image(mask.image))
                t.masks.emplace_back(m, &mask);
        }
        return t;
    }

    // Every participating binding of a channel, bottom up.
    std::vector<Tap> chain(std::size_t channel) {
        std::vector<Tap> taps;
        for (auto it = stack_.layers.rbegin(); it != stack_.layers.rend();
             ++it) {
            if (it->type == 2)
                continue;
            for (const auto &b : it->bindings)
                if (b.channel == channel) {
                    const float factor = constant_factor(*it, b);
                    if (factor > 0.F)
                        taps.push_back(tap(*it, b, factor));
                }
        }
        return taps;
    }

    // composite_channel for one texel.
    [[nodiscard]] std::array<float, 4> evaluate(std::size_t channel,
                                                const std::vector<Tap> &taps,
                                                std::size_t i) const {
        auto v = stored_seed(channel);
        const bool normal = channel == 3;
        for (const auto &t : taps) {
            const float fac = std::clamp(t.gate(i) * t.factor, 0.F, 1.F);
            const auto s = t.texel(i);
            if (normal) {
                v = rnm_over(v, s, fac);
                continue;
            }
            for (std::size_t k = 0; k < 3; ++k)
                v[k] = v[k] * (1.F - fac) + blend(v[k], s[k], t.mode) * fac;
        }
        v[3] = 1.F;
        return v;
    }

    // The whole channel, exactly, as an opaque formwright channel.
    PaintedChannel flatten(std::size_t channel) {
        const auto taps = chain(channel);
        PaintedChannel out{size_, size_, Image8(texels() * 4), true};
        detail::parallel_for(size_, 4, [&](std::size_t lo, std::size_t hi) {
            for (std::size_t i = lo * size_; i < hi * size_; ++i) {
                const auto v = evaluate(channel, taps, i);
                for (std::size_t k = 0; k < 3; ++k)
                    out.rgba[i * 4 + k] = byte(v[k]);
                out.rgba[i * 4 + 3] = 255;
            }
        });
        return compact(std::move(out));
    }

    // Emission Color (sRGB) times Emission Strength, re-encoded.
    PaintedChannel flatten_emission(bool &clipped) {
        const auto colours = chain(6), strengths = chain(7);
        PaintedChannel out{size_, size_, Image8(texels() * 4), true};
        std::atomic<bool> over{false};
        detail::parallel_for(size_, 4, [&](std::size_t lo, std::size_t hi) {
            for (std::size_t i = lo * size_; i < hi * size_; ++i) {
                const auto c = evaluate(6, colours, i);
                const float s = evaluate(7, strengths, i)[0];
                for (std::size_t k = 0; k < 3; ++k) {
                    const float linear = decode_srgb(c[k]) * s;
                    if (linear > 1.F)
                        over = true;
                    out.rgba[i * 4 + k] = byte(encode_srgb(linear));
                }
                out.rgba[i * 4 + 3] = 255;
            }
        });
        clipped = over;
        return compact(std::move(out));
    }

    // A binding as a formwright layer channel: premultiplied colour, with
    // its enable, opacity and gate as alpha.
    PaintedChannel layer_channel(const Layer &layer, const Binding &b) {
        const float gain = (b.enabled ? 1.F : 0.F) * b.opacity;
        const Tap t = tap(layer, b, gain);
        if (t.uniform()) {
            const float a = std::clamp(gain, 0.F, 1.F);
            return {1,
                    1,
                    {byte(t.constant[0] * a), byte(t.constant[1] * a),
                     byte(t.constant[2] * a), byte(a)},
                    true};
        }
        PaintedChannel out{size_, size_, Image8(texels() * 4), true};
        detail::parallel_for(size_, 4, [&](std::size_t lo, std::size_t hi) {
            for (std::size_t i = lo * size_; i < hi * size_; ++i) {
                const float a = std::clamp(t.gate(i) * gain, 0.F, 1.F);
                const auto s = t.texel(i);
                for (std::size_t k = 0; k < 3; ++k)
                    out.rgba[i * 4 + k] = byte(s[k] * a);
                out.rgba[i * 4 + 3] = byte(a);
            }
        });
        return compact(std::move(out));
    }

    // The fold of everything constant about a binding's influence.
    [[nodiscard]] float constant_factor(const Layer &layer,
                                        const Binding &b) const {
        return (b.enabled ? 1.F : 0.F) * b.opacity * layer_factor(layer);
    }

    // Whether a layer and all its groups are visible, and the product of
    // their opacities.
    [[nodiscard]] std::pair<bool, float>
    layer_state(const Layer &layer) const {
        bool visible = layer.visible;
        float opacity = layer.opacity;
        std::string parent = layer.parent;
        for (int depth = 0; depth < 64 && !parent.empty(); ++depth) {
            const auto found =
                std::find_if(stack_.layers.begin(), stack_.layers.end(),
                             [&](const Layer &l) { return l.uid == parent; });
            if (found == stack_.layers.end())
                break;
            visible = visible && found->visible;
            opacity *= found->opacity;
            parent = found->parent;
        }
        return {visible, opacity};
    }

    [[nodiscard]] float layer_factor(const Layer &layer) const {
        const auto [visible, opacity] = layer_state(layer);
        return visible ? opacity : 0.F;
    }

    [[nodiscard]] static int effective_blend(const Layer &layer,
                                             const Binding &b) {
        return b.blend > 0 ? b.blend - 1 : layer.blend;
    }

  private:
    static float blend(float a, float b, int mode) {
        switch (mode) {
        case multiply:
            return a * b;
        case screen:
            return 1.F - (1.F - a) * (1.F - b);
        case add:
            return a + b;
        case subtract:
            return a - b;
        case overlay:
            return a <= 0.5F ? 2.F * a * b : 1.F - 2.F * (1.F - a) * (1.F - b);
        default:
            return b;
        }
    }

    static std::array<float, 3> normalized(std::array<float, 3> v) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!(l > 1e-8F))
            return {0.F, 0.F, 1.F};
        return {v[0] / l, v[1] / l, v[2] / l};
    }

    // Reoriented normal mapping (Hill and Barre-Brisebois) of a detail
    // normal, attenuated toward flat by `fac`, over the base.
    static std::array<float, 4>
    rnm_over(const std::array<float, 4> &base_rgb,
             const std::array<float, 4> &detail_rgb, float fac) {
        const auto decode = [](const std::array<float, 4> &c) {
            return normalized(
                {c[0] * 2.F - 1.F, c[1] * 2.F - 1.F, c[2] * 2.F - 1.F});
        };
        const auto base = decode(base_rgb);
        auto detail = decode(detail_rgb);
        detail = normalized(
            {detail[0] * fac, detail[1] * fac, (1.F - fac) + detail[2] * fac});
        const std::array<float, 3> t{base[0], base[1], base[2] + 1.F};
        const std::array<float, 3> u{-detail[0], -detail[1], detail[2]};
        const float tu = t[0] * u[0] + t[1] * u[1] + t[2] * u[2];
        const float tz = std::max(t[2], 1e-8F);
        const auto r =
            normalized({t[0] * tu / tz - u[0], t[1] * tu / tz - u[1],
                        t[2] * tu / tz - u[2]});
        return {std::clamp(r[0] * 0.5F + 0.5F, 0.F, 1.F),
                std::clamp(r[1] * 0.5F + 0.5F, 0.F, 1.F),
                std::clamp(r[2] * 0.5F + 0.5F, 0.F, 1.F), 1.F};
    }

    // Decoded, resampled to the stack size, cached by name.
    const Image8 *image(const std::string &name) {
        if (const auto it = cache_.find(name); it != cache_.end())
            return it->second ? &*it->second : nullptr;
        auto &slot = cache_[name];
        auto decoded = images_(name);
        if (!decoded || decoded->width == 0 || decoded->height == 0) {
            warnings_.push_back(owner_ + ": Impasto image '" + name +
                                "' not found; treated as empty");
            return nullptr;
        }
        slot = decoded->width == size_ && decoded->height == size_
                   ? std::move(decoded->rgba)
                   : resample(*decoded);
        return &*slot;
    }

    [[nodiscard]] Image8 resample(const ImpastoImage &img) const {
        Image8 out(texels() * 4);
        const auto w = img.width, h = img.height;
        const float scale_x =
            static_cast<float>(w) / static_cast<float>(size_);
        const float scale_y =
            static_cast<float>(h) / static_cast<float>(size_);
        for (std::uint32_t y = 0; y < size_; ++y)
            for (std::uint32_t x = 0; x < size_; ++x) {
                const float fx =
                    std::clamp((static_cast<float>(x) + 0.5F) * scale_x - 0.5F,
                               0.F, static_cast<float>(w - 1));
                const float fy =
                    std::clamp((static_cast<float>(y) + 0.5F) * scale_y - 0.5F,
                               0.F, static_cast<float>(h - 1));
                const auto x0 = static_cast<std::uint32_t>(fx),
                           y0 = static_cast<std::uint32_t>(fy);
                const auto x1 = std::min(x0 + 1, w - 1),
                           y1 = std::min(y0 + 1, h - 1);
                const float tx = fx - static_cast<float>(x0),
                            ty = fy - static_cast<float>(y0);
                for (std::size_t k = 0; k < 4; ++k) {
                    const auto at = [&](std::uint32_t px, std::uint32_t py) {
                        return static_cast<float>(
                            img.rgba[(std::size_t{py} * w + px) * 4 + k]);
                    };
                    const float v =
                        (at(x0, y0) * (1 - tx) + at(x1, y0) * tx) * (1 - ty) +
                        (at(x0, y1) * (1 - tx) + at(x1, y1) * tx) * ty;
                    out[(std::size_t{y} * size_ + x) * 4 + k] =
                        static_cast<std::uint8_t>(
                            std::lround(std::clamp(v, 0.F, 255.F)));
                }
            }
        return out;
    }

    const Stack &stack_;
    const ImpastoImages &images_;
    std::uint32_t size_;
    std::vector<std::string> &warnings_;
    const std::string &owner_;
    std::map<std::string, std::optional<Image8>> cache_;
};

LayerBlend formwright_blend(int mode) {
    switch (mode) {
    case multiply:
        return LayerBlend::multiply;
    case screen:
        return LayerBlend::screen;
    case add:
        return LayerBlend::add;
    default:
        return LayerBlend::normal;
    }
}

// The formwright slot a registry channel feeds; emission's two channels are
// combined separately.
std::optional<std::size_t> slot_of(std::size_t channel) {
    switch (channel) {
    case 0:
        return kBase;
    case 1:
        return kMetallic;
    case 2:
        return kRoughness;
    case 3:
        return kNormal;
    case 4:
        return kHeight;
    case 8:
        return kSubsurface;
    default:
        return std::nullopt;
    }
}

std::uint32_t stack_size(const Stack &stack, const ImpastoImages &images) {
    std::uint32_t size = 0;
    for (const auto &layer : stack.layers) {
        std::vector<std::string> names{layer.image};
        for (const auto &b : layer.bindings)
            names.push_back(b.image);
        for (const auto &name : names)
            if (!name.empty())
                if (const auto img = images(name))
                    size = std::max({size, img->width, img->height});
    }
    return std::clamp<std::uint32_t>(size == 0 ? 1024 : size, 16, 4096);
}

// The base counts as a layer: flattening it is often the larger part.
std::size_t step_count(const Stack &stack) {
    return 1 + static_cast<std::size_t>(std::count_if(
                   stack.layers.begin(), stack.layers.end(),
                   [](const Layer &layer) { return layer.type != 2; }));
}

} // namespace

std::size_t impasto_step_count(const IdProperty &stack) {
    return step_count(parse(stack));
}

std::optional<IdProperty> impasto_stack(const BlendFile &file,
                                        const View &material) {
    const auto tree = material.deref("nodetree");
    if (!tree)
        return std::nullopt;
    for (const auto &node : file.list(tree, "nodes")) {
        if (node.str("idname") != "ShaderNodeGroup")
            continue;
        const auto group = node.deref("id");
        if (!group)
            continue;
        auto stack = read_id_property(file, group, "impasto");
        if (stack && stack->num("is_stack", 0) != 0)
            return stack;
    }
    return std::nullopt;
}

// NOLINTNEXTLINE(readability-function-size)
PaintedTextureSet
impasto_painted_set(const IdProperty &root, const std::string &object,
                    const ImpastoImages &images, const std::string &owner,
                    std::vector<std::string> &warnings,
                    std::optional<std::array<float, 3>> *subsurface_radius,
                    const ImpastoStep &step) {
    const Stack stack = parse(root);
    const std::uint32_t size = stack_size(stack, images);
    Composer composer(stack, images, size, warnings, owner);
    const std::size_t steps = step_count(stack);
    std::size_t stepped = 0;
    const auto advance = [&] {
        if (step)
            step(++stepped, steps);
    };
    if (step)
        step(0, steps);

    // Which registry channels participate, and whether each can stay
    // layered: only Mix, Multiply, Screen and Add, and not normal.
    std::set<std::size_t> used, flattened;
    std::set<std::string> uv_maps;
    for (const auto &layer : stack.layers) {
        if (layer.type == 2)
            continue;
        if (!layer.uv_map.empty())
            uv_maps.insert(layer.uv_map);
        for (const auto &b : layer.bindings) {
            if (!stack.channels.contains(b.channel))
                continue;
            used.insert(b.channel);
            const int mode = Composer::effective_blend(layer, b);
            if (mode == subtract || mode == overlay) {
                if (!flattened.contains(b.channel))
                    warnings.push_back(
                        owner + ": " + kChannels[b.channel].key + " uses " +
                        kBlendNames[static_cast<std::size_t>(mode)] +
                        ", which formwright layers lack; flattened");
                flattened.insert(b.channel);
            }
        }
    }
    if (uv_maps.size() > 1)
        warnings.push_back(owner +
                           ": layers use several UV maps; formwright paints "
                           "in one, the render UV map");
    // Radius and scale become the material's one subsurface radius: the
    // canvas average of each, multiplied, as Blender multiplies them.
    constexpr std::size_t kSssRadius = 9, kSssScale = 10;
    if (subsurface_radius != nullptr &&
        (used.contains(kSssRadius) || used.contains(kSssScale))) {
        const auto mean = [&](std::size_t channel) {
            if (!used.contains(channel))
                return composer.stored_seed(channel);
            const auto flat = composer.flatten(channel);
            std::array<double, 4> sum{};
            std::array<std::uint8_t, 4> lo{255, 255, 255, 255}, hi{};
            const std::size_t n = flat.rgba.size() / 4;
            for (std::size_t i = 0; i < n; ++i)
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto v = flat.rgba[i * 4 + k];
                    sum[k] += v;
                    lo[k] = std::min(lo[k], v);
                    hi[k] = std::max(hi[k], v);
                }
            if (hi[0] - lo[0] > 8 || hi[1] - lo[1] > 8 || hi[2] - lo[2] > 8)
                warnings.push_back(owner + ": painted " +
                                   kChannels[channel].key +
                                   " varies; its average is the material's");
            std::array<float, 4> out{0.F, 0.F, 0.F, 1.F};
            for (std::size_t k = 0; k < 3; ++k)
                out[k] = n > 0 ? static_cast<float>(
                                     sum[k] / static_cast<double>(n) / 255.0)
                               : 0.F;
            return out;
        };
        const auto radius = mean(kSssRadius);
        const float scale = mean(kSssScale)[0];
        *subsurface_radius = std::array<float, 3>{
            radius[0] * scale, radius[1] * scale, radius[2] * scale};
    }
    for (const auto channel : used)
        if (!slot_of(channel) && channel != 6 && channel != 7 &&
            !(subsurface_radius != nullptr &&
              (channel == kSssRadius || channel == kSssScale)))
            warnings.push_back(owner + ": Impasto channel " +
                               kChannels[channel].key +
                               " has no formwright equivalent; skipped");

    PaintedTextureSet set;
    set.object = object;
    set.resolution = size;
    // The base layer: each touched channel's seed, or its exact flattened
    // stack. Channels no layer touches stay the material's own.
    PaintedLayer base;
    base.name = "Impasto base";
    for (const auto channel : stack.channels) {
        const auto slot = slot_of(channel);
        if (!slot || !used.contains(channel))
            continue;
        if (channel == 3 || flattened.contains(channel)) {
            base.channels[*slot] = composer.flatten(channel);
        } else {
            const auto seed = composer.stored_seed(channel);
            base.channels[*slot] = {
                1,
                1,
                {byte(seed[0]), byte(seed[1]), byte(seed[2]), 255},
                true};
        }
    }
    if (used.contains(6) || used.contains(7)) {
        bool clipped = false;
        base.channels[kEmissive] = composer.flatten_emission(clipped);
        if (clipped)
            warnings.push_back(owner + ": emission above 1 clipped");
    }
    set.layers.push_back(std::move(base));
    advance();

    // Every other layer, bottom up; a layer whose layered bindings differ in
    // blend mode becomes one formwright layer per mode.
    for (auto it = stack.layers.rbegin(); it != stack.layers.rend(); ++it) {
        const Layer &layer = *it;
        if (layer.type == 2)
            continue;
        std::map<int, PaintedLayer> by_blend;
        for (const auto &b : layer.bindings) {
            const auto slot = slot_of(b.channel);
            if (!slot || !stack.channels.contains(b.channel) ||
                b.channel == 3 || flattened.contains(b.channel))
                continue;
            by_blend[Composer::effective_blend(layer, b)].channels[*slot] =
                composer.layer_channel(layer, b);
        }
        // Groups pass down their visibility and opacity.
        const auto [visible, opacity] = composer.layer_state(layer);
        for (auto &[mode, out] : by_blend) {
            out.name = layer.label;
            if (by_blend.size() > 1)
                out.name += std::string(" (") +
                            kBlendNames[static_cast<std::size_t>(mode)] + ")";
            out.visible = visible;
            out.opacity = std::clamp(opacity, 0.F, 1.F);
            out.blend = formwright_blend(mode);
            set.layers.push_back(std::move(out));
        }
        advance();
    }
    // Every channel a project stores has a size: the ones a layer leaves
    // alone are one transparent, unauthored texel.
    for (auto &layer : set.layers)
        for (auto &channel : layer.channels)
            if (channel.width == 0)
                channel = {1, 1, {0, 0, 0, 0}, false};
    return set;
}

} // namespace dcc::blend
