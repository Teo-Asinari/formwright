#pragma once
// World environments from image files: an HDRI (Radiance .hdr) or an 8-bit
// PNG/JPEG panorama, resampled into the equirect layout the renderers use
// (see realtime_render.hpp: the probe frame, zenith in row 0).
//
// Files are read in Blender's longitude convention, so an HDRI lights a
// scene imported from Blender the way it did there at the same rotation.

#include <cstdint>
#include <filesystem>
#include <vector>

namespace dcc {

struct EnvironmentImage {
    std::uint32_t width{}, height{};
    std::vector<float> rgb; // linear, three floats a texel, top row first
};

// Throws std::runtime_error when the file cannot be read or decoded. 8-bit
// images are taken as sRGB and linearised.
[[nodiscard]] EnvironmentImage
load_environment_image(const std::filesystem::path &path);

// The image resampled to `width` by `height` in the probe layout, turned by
// `rotation` radians about the vertical axis and scaled by `strength`.
// Each output texel averages the source over its footprint, so a large HDRI
// shrinks without aliasing its sun.
[[nodiscard]] std::vector<float>
resample_environment(const EnvironmentImage &image, std::uint32_t width,
                     std::uint32_t height, float rotation, float strength);

[[nodiscard]] bool is_environment_image_path(const std::filesystem::path &);

} // namespace dcc
