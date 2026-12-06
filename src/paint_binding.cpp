#include "dcc/paint_binding.hpp"

#include <cstdint>
#include <vector>

namespace dcc {
namespace {

bool used_elsewhere(const PreviewScene &scene,
                    const std::vector<std::size_t> &draws, std::int32_t slot) {
    for (std::size_t draw_index = 0; draw_index < scene.draws.size();
         ++draw_index) {
        bool owned = false;
        for (const auto owned_index : draws)
            if (owned_index == draw_index)
                owned = true;
        if (owned)
            continue;
        for (const auto texture : scene.draws[draw_index].textures)
            if (texture == slot)
                return true;
    }
    return false;
}

bool channel_authored(const PaintedTextureSet &set, std::size_t channel) {
    for (const auto &layer : set.layers)
        if (layer.channels[channel].authored)
            return true;
    return false;
}

std::vector<std::size_t> object_draws(const PreviewScene &scene,
                                      const std::string &name) {
    std::vector<std::size_t> draws;
    for (const auto &object : scene.objects) {
        if (object.name != name || object.type != PreviewObjectType::mesh)
            continue;
        const auto first = static_cast<std::size_t>(object.first_draw);
        const auto count = static_cast<std::size_t>(object.draw_count);
        for (std::size_t draw = 0; draw < count; ++draw) {
            const auto index = first + draw;
            if (index < scene.draws.size())
                draws.push_back(index);
        }
    }
    return draws;
}

} // namespace

PaintedComposite composite_painted_set(const PaintedTextureSet &set) {
    PaintedComposite out;
    for (std::size_t channel = 0;
         channel < kPreviewChannelCount && channel < painted_channel_count;
         ++channel) {
        auto image = composite_painted_channel(set, channel);
        if (image.rgba.empty() || image.width == 0 || image.height == 0)
            continue;
        if (!channel_authored(set, channel) && painted_channel_is_flat(image))
            continue;
        out.channels[channel] = std::move(image);
    }
    return out;
}

namespace {
// One stack's composite onto its draws; the slots must already be repaired.
std::size_t bind_composite(PreviewScene &scene, const PaintedTextureSet &set,
                           const PaintedComposite &composite) {
    auto draws = object_draws(scene, set.object);
    for (const auto &other : set.shared)
        for (const auto draw : object_draws(scene, other))
            draws.push_back(draw);
    if (draws.empty())
        return 0;
    std::size_t written = 0;
    for (std::size_t channel = 0; channel < kPreviewChannelCount; ++channel) {
        const auto &image = composite.channels[channel];
        if (image.rgba.empty())
            continue;
        const auto shared = scene.draws[draws.front()].textures[channel];
        bool common = true;
        for (const auto draw : draws)
            if (scene.draws[draw].textures[channel] != shared)
                common = false;
        const bool same_size =
            common && shared >= 0 &&
            static_cast<std::size_t>(shared) < scene.textures.size() &&
            scene.textures[static_cast<std::size_t>(shared)].width ==
                image.width &&
            scene.textures[static_cast<std::size_t>(shared)].height ==
                image.height &&
            !used_elsewhere(scene, draws, shared);
        if (same_size) {
            auto &texture = scene.textures[static_cast<std::size_t>(shared)];
            if (texture.rgba == image.rgba)
                continue;
            texture.rgba = image.rgba;
            ++written;
            continue;
        }
        const auto index = static_cast<std::int32_t>(scene.textures.size());
        scene.textures.push_back(
            PreviewTexture{image.width, image.height, image.rgba});
        for (const auto draw : draws)
            scene.draws[draw].textures[channel] = index;
        ++written;
    }
    return written;
}
} // namespace

std::size_t apply_painted_composite(PreviewScene &scene,
                                    const PaintedTextureSet &set,
                                    const PaintedComposite &composite) {
    // Before any new image is appended: otherwise a zero-filled slot
    // becomes "texture 0", which is the paint just added.
    repair_unbound_channel_slots(scene);
    return bind_composite(scene, set, composite);
}

std::size_t apply_painted_materials(
    PreviewScene &scene, std::span<const PaintedTextureSet> painted,
    const std::function<void(std::size_t, std::size_t)> &step) {
    // Do this before any new image is appended. Otherwise a zero-filled
    // roughness slot becomes "texture 0", which is the paint just added.
    repair_unbound_channel_slots(scene);
    std::size_t written = 0;
    std::size_t sets_done = 0;
    for (const auto &set : painted) {
        if (step)
            step(sets_done, painted.size());
        ++sets_done;
        // Nothing to bind it onto: skip the costly composite.
        bool any = !object_draws(scene, set.object).empty();
        for (const auto &other : set.shared)
            any = any || !object_draws(scene, other).empty();
        if (!any)
            continue;
        written += bind_composite(scene, set, composite_painted_set(set));
    }
    if (step)
        step(painted.size(), painted.size());
    return written;
}

} // namespace dcc
