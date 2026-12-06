#include "dcc/texture_export.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <optional>
#include <stdexcept>

namespace dcc {
namespace {

using S = ExportSource;
ExportPick pick(S source, std::uint8_t component = 0) {
    return {source, component};
}

std::vector<ExportPreset> build_presets() {
    const auto rgb = [](S s) {
        return std::array<ExportPick, 4>{pick(s, 0), pick(s, 1), pick(s, 2),
                                         pick(S::one)};
    };
    const auto gray = [](S s) {
        return std::array<ExportPick, 4>{pick(s), pick(s), pick(s),
                                         pick(S::one)};
    };
    return {
        {"Separate maps",
         {{"base_color", rgb(S::base_color)},
          {"roughness", gray(S::roughness)},
          {"metallic", gray(S::metallic)},
          {"normal", rgb(S::normal_opengl), true, true},
          {"height", gray(S::height), true, true},
          {"emissive", rgb(S::emissive)},
          {"subsurface", gray(S::subsurface)},
          {"ambient_occlusion", gray(S::ambient_occlusion)},
          {"emission_strength", gray(S::emission_strength)},
          {"subsurface_radius", rgb(S::subsurface_radius)},
          {"subsurface_scale", gray(S::subsurface_scale)}}},
        // glTF 2.0: occlusion in R, roughness in G, metallic in B of one
        // texture; normals OpenGL.
        {"glTF",
         {{"baseColor", rgb(S::base_color), false},
          {"occlusionRoughnessMetallic",
           {pick(S::ambient_occlusion), pick(S::roughness), pick(S::metallic),
            pick(S::one)},
           false},
          {"normal", rgb(S::normal_opengl), false},
          {"emissive", rgb(S::emissive)}}},
        // Unreal: the same packing, DirectX normals.
        {"Unreal Engine",
         {{"BaseColor", rgb(S::base_color), false},
          {"OcclusionRoughnessMetallic",
           {pick(S::ambient_occlusion), pick(S::roughness), pick(S::metallic),
            pick(S::one)},
           false},
          {"Normal", rgb(S::normal_directx), false},
          {"Emissive", rgb(S::emissive)}}},
        // Unity Lit (URP/HDRP): the mask map is metallic, occlusion, detail
        // mask, smoothness.
        {"Unity",
         {{"BaseMap", rgb(S::base_color), false},
          {"MaskMap",
           {pick(S::metallic), pick(S::ambient_occlusion), pick(S::zero),
            pick(S::smoothness)},
           false},
          {"Normal", rgb(S::normal_opengl), false},
          {"Emission", rgb(S::emissive)}}},
    };
}

// Which painted channel a source reads, if any.
std::optional<std::size_t> painted_channel(S s) {
    switch (s) {
    case S::base_color:
        return 0;
    case S::roughness:
    case S::smoothness:
        return 1;
    case S::metallic:
        return 2;
    case S::normal_opengl:
    case S::normal_directx:
        return 3;
    case S::height:
        return 4;
    case S::emissive:
        return 5;
    case S::subsurface:
        return 6;
    case S::emission_strength:
        return 7;
    case S::subsurface_radius:
        return 8;
    case S::subsurface_scale:
        return 9;
    default:
        return std::nullopt;
    }
}

// A channel's value for a texel when nothing was painted there: what the
// renderer assumes.
std::array<std::uint8_t, 4> neutral(std::size_t channel) {
    switch (channel) {
    case 0:
        return {204, 204, 204, 255};
    case 1:
        return {128, 128, 128, 255};
    case 3:
        return {128, 128, 255, 255};
    case 8:
        return {255, 51, 26, 255};
    default:
        return {0, 0, 0, 255};
    }
}

} // namespace

std::span<const ExportPreset> export_presets() {
    static const std::vector<ExportPreset> presets = build_presets();
    return presets;
}

std::vector<ExportedTexture> export_painted_preset(
    const std::filesystem::path &directory, const std::string &stem,
    const PaintedTextureSet &set, const ExportPreset &preset,
    const GraphImage *ambient_occlusion, std::atomic<float> *progress) {
    const auto report = [progress](float done) {
        if (progress != nullptr)
            progress->store(done);
    };
    // Flatten each channel once, straight colour, and note what was painted.
    std::array<std::optional<PaintedChannel>, painted_channel_count> flat;
    std::array<bool, painted_channel_count> painted{};
    std::uint32_t width = 0, height = 0;
    for (std::size_t c = 0; c < painted_channel_count; ++c) {
        flat[c] = composite_painted_channel(set, c);
        for (const auto &layer : set.layers)
            painted[c] = painted[c] || layer.channels[c].authored;
        if (!painted[c] && !painted_channel_is_flat(*flat[c]))
            painted[c] = true;
        if (flat[c]->width * flat[c]->height > width * height) {
            width = flat[c]->width;
            height = flat[c]->height;
        }
    }
    if (width == 0 || height == 0)
        return {};
    report(0.25F);
    const auto texels = static_cast<std::size_t>(width) * height;
    const bool have_ao =
        ambient_occlusion != nullptr && !ambient_occlusion->pixels.empty();

    // One texel of one source, 0..65535; x, y with row 0 at the bottom.
    const auto value = [&](const ExportPick &p, std::uint32_t x,
                           std::uint32_t y) -> std::uint16_t {
        if (p.source == S::zero)
            return 0;
        if (p.source == S::one)
            return 65535;
        if (p.source == S::ambient_occlusion) {
            if (!have_ao)
                return 65535;
            return static_cast<std::uint16_t>(
                std::lround(std::clamp(ambient_occlusion->sample(
                                           (static_cast<float>(x) + 0.5F) /
                                               static_cast<float>(width),
                                           (static_cast<float>(y) + 0.5F) /
                                               static_cast<float>(height),
                                           0),
                                       0.F, 1.F) *
                            65535.F));
        }
        const auto channel = *painted_channel(p.source);
        const auto &image = *flat[channel];
        std::array<std::uint8_t, 4> texel = neutral(channel);
        if (image.width == width && image.height == height) {
            const auto at = (static_cast<std::size_t>(y) * width + x) * 4;
            // A texel the stack left transparent is unpainted gutter or an
            // unpainted layer set: it reads as the renderer's default.
            if (image.rgba[at + 3] > 0)
                std::memcpy(texel.data(), image.rgba.data() + at, 4);
        } else if (image.width == 1 && image.height == 1 &&
                   image.rgba.size() >= 4 && image.rgba[3] > 0) {
            std::memcpy(texel.data(), image.rgba.data(), 4);
        }
        const bool gray =
            channel == 1 || channel == 2 || channel == 4 || channel == 6;
        const std::size_t component =
            gray ? 0U : std::min<std::uint8_t>(p.component, 2);
        std::uint16_t v = static_cast<std::uint16_t>(texel[component]) * 257U;
        if (!image.rgba16.empty() &&
            ((image.width == width && image.height == height) ||
             (image.width == 1 && image.height == 1))) {
            const auto at =
                image.width == 1
                    ? 0U
                    : (static_cast<std::size_t>(y) * width + x) * 4;
            if (image.rgba16[at + 3] > 0)
                v = image.rgba16[at + component];
        }
        if (p.source == S::smoothness)
            v = static_cast<std::uint16_t>(65535 - v);
        if (p.source == S::normal_directx && p.component == 1)
            v = static_cast<std::uint16_t>(65535 - v);
        return v;
    };

    const auto safe = [](std::string_view name) {
        std::string out;
        for (const char c : name) {
            const auto u = static_cast<unsigned char>(c);
            const bool keep = (u >= 'a' && u <= 'z') ||
                              (u >= 'A' && u <= 'Z') ||
                              (u >= '0' && u <= '9') || c == '-' || c == '.';
            out.push_back(keep ? c : '_');
        }
        while (!out.empty() && out.front() == '.')
            out.front() = '_';
        return out.empty() ? std::string("object") : out;
    };
    const auto prefix =
        safe(stem.empty() ? "formwright" : stem) + "_" + safe(set.object);
    // Which targets to write, then each one packed and encoded on its own
    // thread -- they share nothing but the read-only flattened channels --
    // and the files written in order.
    std::vector<const ExportTarget *> todo;
    for (const auto &target : preset.targets) {
        bool any_painted = false, any_source = false;
        for (const auto &p : target.rgba) {
            if (p.source == S::ambient_occlusion) {
                any_source = true;
                any_painted = any_painted || have_ao;
            } else if (const auto c = painted_channel(p.source)) {
                any_source = true;
                any_painted = any_painted || painted[*c];
            }
        }
        if (target.skip_unpainted && any_source && !any_painted)
            continue;
        todo.push_back(&target);
    }
    std::vector<ExportedTexture> files(todo.size());
    std::atomic<std::size_t> finished{0};
    detail::parallel_for(todo.size(), 1, [&](std::size_t b, std::size_t e) {
        for (std::size_t t = b; t < e; ++t) {
            const auto &target = *todo[t];
            std::vector<std::uint16_t> rgba(texels * 4);
            for (std::uint32_t y = 0; y < height; ++y)
                for (std::uint32_t x = 0; x < width; ++x) {
                    // PNG rows run top down; the atlas's row 0 is its bottom.
                    const auto out =
                        (static_cast<std::size_t>(height - 1 - y) * width +
                         x) *
                        4;
                    for (std::size_t k = 0; k < 4; ++k)
                        rgba[out + k] = value(target.rgba[k], x, y);
                }
            ExportedTexture &file = files[t];
            file.channel = target.suffix;
            if (target.wide) {
                file.png = encode_png_rgba16(width, height, rgba);
            } else {
                std::vector<std::uint8_t> rgba8(rgba.size());
                for (std::size_t i = 0; i < rgba.size(); ++i)
                    rgba8[i] = static_cast<std::uint8_t>(
                        (static_cast<std::uint32_t>(rgba[i]) + 128U) / 257U);
                file.png = encode_png_rgba8(width, height, rgba8);
            }
            file.path =
                directory.empty()
                    ? std::filesystem::path(prefix + "_" + target.suffix +
                                            ".png")
                    : directory / (prefix + "_" + target.suffix + ".png");
            report(0.25F + 0.7F * static_cast<float>(++finished) /
                               static_cast<float>(todo.size()));
        }
    });
    std::vector<ExportedTexture> written;
    for (auto &file : files) {
        if (!file.path.parent_path().empty())
            std::filesystem::create_directories(file.path.parent_path());
        std::ofstream stream(file.path, std::ios::binary | std::ios::trunc);
        if (!stream ||
            !stream.write(reinterpret_cast<const char *>(file.png.data()),
                          static_cast<std::streamsize>(file.png.size())) ||
            !stream.flush())
            throw std::runtime_error("cannot write " + file.path.string());
        written.push_back(std::move(file));
    }
    report(1.F);
    return written;
}

} // namespace dcc
