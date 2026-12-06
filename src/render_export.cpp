#include "dcc/render_output.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dcc {
namespace {
std::span<const float> selected_image(const TracePasses &p, TracePass selected,
                                      std::span<const float> composite) {
    if (!composite.empty())
        return composite;
    switch (selected) {
    case TracePass::combined:
        return p.combined;
    case TracePass::albedo:
        return p.albedo;
    case TracePass::normal:
        return p.normal;
    case TracePass::depth:
        return p.depth;
    }
    throw std::invalid_argument("unknown render pass");
}

void append_rgba(std::vector<RenderChannel> &channels, std::string prefix,
                 std::span<const float> rgba, bool data = false) {
    if (rgba.empty())
        return;
    constexpr const char *names[]{"R", "G", "B", "A"};
    for (std::size_t c = 0; c < 4; ++c)
        channels.push_back({prefix + names[c], rgba, 4, c, data});
}

std::vector<RenderChannel> pass_channels(const TracePasses &p,
                                         std::span<const float> composite,
                                         std::span<const float> depth,
                                         std::string_view processed_name,
                                         bool processed_data) {
    std::vector<RenderChannel> channels;
    append_rgba(channels, "ViewLayer.Combined.", p.combined);
    append_rgba(channels, "ViewLayer." + std::string(processed_name) + ".",
                composite, processed_data);
    append_rgba(channels, "ViewLayer.Albedo.", p.albedo);
    append_rgba(channels, "ViewLayer.Normal.", p.normal, true);
    if (!depth.empty())
        channels.push_back({"ViewLayer.Depth.Z", depth, 1, 0, true});
    append_rgba(channels, "ViewLayer.Emit.", p.emission);
    append_rgba(channels, "ViewLayer.DiffDir.", p.diffuse_direct);
    append_rgba(channels, "ViewLayer.DiffInd.", p.diffuse_indirect);
    append_rgba(channels, "ViewLayer.DiffCol.", p.diffuse_color);
    append_rgba(channels, "ViewLayer.GlossDir.", p.glossy_direct);
    append_rgba(channels, "ViewLayer.GlossInd.", p.glossy_indirect);
    append_rgba(channels, "ViewLayer.GlossCol.", p.glossy_color);
    for (const auto &[name, image] : {std::pair{"AO", &p.ao},
                                      {"Mist", &p.mist},
                                      {"IndexOB", &p.object_index},
                                      {"IndexMA", &p.material_index}})
        if (!image->empty())
            channels.push_back(
                {std::string("ViewLayer.") + name + ".V", *image, 4, 0, true});
    for (const auto &layer : p.crypto)
        for (std::size_t rank = 0; rank < layer.ranks.size(); ++rank) {
            const auto suffix =
                rank < 10 ? "0" + std::to_string(rank) : std::to_string(rank);
            append_rgba(channels, layer.name + suffix + ".", layer.ranks[rank],
                        true);
        }
    return channels;
}

std::vector<float> data_display(std::span<const float> source,
                                TracePass selected) {
    std::vector<float> result(source.begin(), source.end());
    float near = std::numeric_limits<float>::max(), far = 0.F;
    if (selected == TracePass::depth)
        for (std::size_t i = 0; i < source.size(); i += 4)
            if (source[i + 3] > 0.F) {
                near = std::min(near, source[i] / source[i + 3]);
                far = std::max(far, source[i] / source[i + 3]);
            }
    for (std::size_t i = 0; i < source.size(); i += 4) {
        const float alpha = std::clamp(source[i + 3], 0.F, 1.F);
        for (std::size_t c = 0; c < 3; ++c) {
            const float value = alpha > 0.F ? source[i + c] / alpha : 0.F;
            result[i + c] =
                alpha == 0.F ? 0.F
                : selected == TracePass::normal
                    ? value * 0.5F + 0.5F
                    : 1.F - (value - near) / (far > near ? far - near : 1.F);
        }
        result[i + 3] = alpha;
    }
    return result;
}
} // namespace

void save_render_frame(const std::filesystem::path &destination,
                       const TracePasses &passes, TracePass selected,
                       std::span<const float> composite,
                       const TraceDisplay &display, RenderFormat format,
                       bool transparent, Vec3 background,
                       std::string_view processed_name, bool processed_data) {
    const auto source = selected_image(passes, selected, composite);
    const auto pixels = static_cast<std::size_t>(passes.width) * passes.height;
    if (passes.width == 0 || passes.height == 0 || passes.width > 16384 ||
        passes.height > 16384 || source.size() != pixels * 4)
        throw std::invalid_argument("render output has no complete image");
    if (render_format_is_exr(format)) {
        std::vector<RenderChannel> channels;
        std::vector<float> depth;
        if (render_format_is_multilayer(format)) {
            if (!passes.depth.empty()) {
                if (passes.depth.size() != pixels * 4)
                    throw std::invalid_argument("incomplete depth pass");
                depth.resize(pixels);
                for (std::size_t i = 0; i < pixels; ++i)
                    depth[i] =
                        passes.depth[i * 4 + 3] > 0.F
                            ? passes.depth[i * 4] / passes.depth[i * 4 + 3]
                            : 0.F;
            }
            channels = pass_channels(passes, composite, depth, processed_name,
                                     processed_data);
        } else
            append_rgba(channels, "", source,
                        processed_data || (composite.empty() &&
                                           (selected == TracePass::normal ||
                                            selected == TracePass::depth)));
        auto metadata = render_format_is_multilayer(format)
                            ? crypto_metadata(passes.crypto)
                            : std::map<std::string, std::string>{};
        metadata["formwright/color_space"] = "scene-linear";
        metadata["formwright/alpha"] = "premultiplied";
        save_render_exr(destination, passes.width, passes.height, channels,
                        format == RenderFormat::exr_half ||
                            format == RenderFormat::exr_multilayer_half,
                        metadata);
        return;
    }
    auto rgba =
        composite.empty() &&
                (selected == TracePass::normal || selected == TracePass::depth)
            ? data_display(source, selected)
            : encode_trace_display_float(
                  source, composite.empty() && selected == TracePass::albedo
                              ? TraceDisplay{}
                              : display);
    const std::array<float, 3> background_rgb{background.x, background.y,
                                              background.z};
    if (!transparent)
        for (std::size_t i = 0; i < rgba.size(); i += 4) {
            for (std::size_t c = 0; c < 3; ++c)
                rgba[i + c] = rgba[i + c] * rgba[i + 3] +
                              background_rgb[c] * (1.F - rgba[i + 3]);
            rgba[i + 3] = 1.F;
        }
    if (format == RenderFormat::png16) {
        save_render_png16(destination, passes.width, passes.height, rgba);
        return;
    }
    if (format != RenderFormat::png8)
        throw std::invalid_argument("unknown render file format");
    std::vector<std::uint8_t> bytes(rgba.size());
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        if (!std::isfinite(rgba[i]))
            throw std::invalid_argument("PNG cannot store non-finite values");
        bytes[i] = static_cast<std::uint8_t>(
            std::lround(std::clamp(rgba[i], 0.F, 1.F) * 255.F));
    }
    save_render_png(destination, passes.width, passes.height, bytes);
}

} // namespace dcc
