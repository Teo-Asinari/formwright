#pragma once

#include "dcc/path_trace.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace dcc {

enum class RenderFormat : std::uint8_t {
    png8,
    png16,
    exr_half,
    exr_float,
    exr_multilayer_half,
    exr_multilayer_float
};
inline constexpr const char *kRenderFormatNames[]{"PNG 8-bit",
                                                  "PNG 16-bit",
                                                  "OpenEXR Half",
                                                  "OpenEXR Float",
                                                  "OpenEXR Multilayer Half",
                                                  "OpenEXR Multilayer Float"};
[[nodiscard]] bool render_format_is_exr(RenderFormat format);
[[nodiscard]] bool render_format_is_multilayer(RenderFormat format);
[[nodiscard]] const char *render_format_extension(RenderFormat format);
// The selected pass (or compositor result), with all available passes for a
// multilayer EXR. Color EXRs retain scene-linear associated alpha; PNG uses
// the display transform and straight alpha. Data EXR channels stay raw.
void save_render_frame(const std::filesystem::path &destination,
                       const TracePasses &passes, TracePass selected,
                       std::span<const float> composite,
                       const TraceDisplay &display, RenderFormat format,
                       bool transparent = true,
                       Vec3 background = {0.1F, 0.1F, 0.1F},
                       std::string_view processed_name = "Composite",
                       bool processed_data = false);

// One channel of an interleaved or planar float image. Full precision keeps
// data such as depth, indices and Cryptomatte hashes as FLOAT in a half EXR.
struct RenderChannel {
    std::string name;
    std::span<const float> samples;
    std::size_t stride{1}, offset{};
    bool full_precision{};
};
struct RenderImageFile {
    std::uint32_t width{}, height{};
    std::map<std::string, std::vector<float>> channels;
    std::map<std::string, std::string> metadata;
};

void save_render_exr(const std::filesystem::path &destination,
                     std::uint32_t width, std::uint32_t height,
                     std::span<const RenderChannel> channels, bool half,
                     const std::map<std::string, std::string> &metadata = {});
[[nodiscard]] RenderImageFile
read_render_exr(const std::filesystem::path &source);
// Display-referred straight RGBA, quantized directly to the chosen depth.
void save_render_png16(const std::filesystem::path &destination,
                       std::uint32_t width, std::uint32_t height,
                       std::span<const float> rgba);

// Writes the displayed render without damaging an earlier PNG on failure.
// Returns only after the file is closed and installed at its destination.
void save_render_png(const std::filesystem::path &destination,
                     std::uint32_t width, std::uint32_t height,
                     std::span<const std::uint8_t> rgba);

} // namespace dcc
