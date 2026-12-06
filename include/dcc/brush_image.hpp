#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace dcc {
// Non-color image data, bottom row first. Preserves 16-bit input precision.
struct BrushImage {
    std::uint32_t width{}, height{};
    std::vector<float> rgba;
    [[nodiscard]] bool empty() const noexcept;
};
enum class BrushImageChannel : std::uint8_t { grayscale, alpha };
enum class BrushImageUsage : std::uint8_t {
    coverage,
    normal_relief,
    height_profile,
    normal_height,
    normal_map
};
// Larger brush images are averaged down by a whole factor to this many
// pixels on their longer side at most.
inline constexpr std::uint32_t kMaxBrushImageSide = 2048;
// PNG, JPEG, TGA, BMP, or a grayscale or RGB PSD (8 or 16 bits, raw or RLE,
// as ZBrush alpha packs ship them), or a 3DCoat alpha (.mclp).
[[nodiscard]] BrushImage load_brush_image(const std::filesystem::path &path);
[[nodiscard]] float brush_image_intensity(const BrushImage &image, float u,
                                          float v, BrushImageChannel channel);
// The brightest value the brush reads from the image on `channel` (Rec.709
// luminance, or alpha); 0 for an empty image.
[[nodiscard]] float brush_image_peak(const BrushImage &image,
                                     BrushImageChannel channel);
// Multiplies what the brush reads on `channel` by `factor`: the RGB values
// for grayscale (luminance is linear in them), the alpha for alpha. Not
// clamped, so a later 1/factor puts the image back exactly as it was.
void scale_brush_image(BrushImage &image, BrushImageChannel channel,
                       float factor);
// Normalize levels: the factor that makes `channel` peak at 1, or 1 when
// it already does, is blank, or is too dark to stretch (below 1/1000).
[[nodiscard]] float brush_image_level_gain(const BrushImage &image,
                                           BrushImageChannel channel);
// Height gradients per normalized image UV, matching the GPU central
// differences.
[[nodiscard]] std::array<float, 3>
brush_profile_normal(const BrushImage &image, float u, float v,
                     BrushImageChannel channel, float strength, bool invert);
[[nodiscard]] std::array<float, 3>
compose_brush_normal(std::array<float, 3> base, std::array<float, 3> detail);
// GLSL helpers used by the production paint pass and GPU regression tests.
[[nodiscard]] const char *brush_image_glsl();
} // namespace dcc
