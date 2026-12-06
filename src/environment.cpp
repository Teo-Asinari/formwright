#include "dcc/environment.hpp"

#include "parallel_for.hpp"
#include "stb_image.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

namespace dcc {
namespace {

constexpr double kTwoPi = 6.28318530717958647692;

std::vector<std::uint8_t> read_bytes(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        throw std::runtime_error("Cannot open " + path.string());
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size <= 0 || size > (std::streamoff{1} << 31))
        throw std::runtime_error("Cannot read " + path.string());
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char *>(bytes.data()), size))
        throw std::runtime_error("Cannot read " + path.string());
    return bytes;
}

float srgb_to_linear(float c) { return std::pow(c, 2.2F); }

// Bilinear fetch of the source in its own layout; longitude wraps.
void fetch(const EnvironmentImage &img, double u, double v, float out[3]) {
    const double fx = u * img.width - 0.5;
    const double fy = std::clamp(v * img.height - 0.5, 0.0,
                                 static_cast<double>(img.height - 1));
    const double x0 = std::floor(fx), y0 = std::floor(fy);
    const double tx = fx - x0, ty = fy - y0;
    const auto w = static_cast<long>(img.width);
    const auto h = static_cast<long>(img.height);
    const auto wrap = [w](long x) { return ((x % w) + w) % w; };
    const long xa = wrap(static_cast<long>(x0)), xb = wrap(xa + 1);
    const long ya = static_cast<long>(y0), yb = std::min(ya + 1, h - 1);
    for (int c = 0; c < 3; ++c) {
        const auto at = [&](long x, long y) {
            return static_cast<double>(
                img.rgb[static_cast<std::size_t>((y * w + x) * 3 + c)]);
        };
        out[c] = static_cast<float>(
            (at(xa, ya) * (1 - tx) + at(xb, ya) * tx) * (1 - ty) +
            (at(xa, yb) * (1 - tx) + at(xb, yb) * tx) * ty);
    }
}

} // namespace

EnvironmentImage load_environment_image(const std::filesystem::path &path) {
    const auto bytes = read_bytes(path);
    const auto *data = bytes.data();
    const int size = static_cast<int>(bytes.size());
    int w = 0, h = 0, channels = 0;
    EnvironmentImage img;
    if (stbi_is_hdr_from_memory(data, size) != 0) {
        const std::unique_ptr<float, void (*)(void *)> pixels(
            stbi_loadf_from_memory(data, size, &w, &h, &channels, 3),
            stbi_image_free);
        if (!pixels || w <= 0 || h <= 0)
            throw std::runtime_error("Cannot decode " + path.string());
        img.rgb.assign(pixels.get(),
                       pixels.get() + static_cast<std::size_t>(w) *
                                          static_cast<std::size_t>(h) * 3);
    } else {
        const std::unique_ptr<std::uint8_t, void (*)(void *)> pixels(
            stbi_load_from_memory(data, size, &w, &h, &channels, 3),
            stbi_image_free);
        if (!pixels || w <= 0 || h <= 0)
            throw std::runtime_error(
                "Cannot decode " + path.string() +
                " (Radiance .hdr, PNG and JPEG are supported)");
        img.rgb.resize(static_cast<std::size_t>(w) *
                       static_cast<std::size_t>(h) * 3);
        for (std::size_t i = 0; i < img.rgb.size(); ++i)
            img.rgb[i] = srgb_to_linear(pixels.get()[i] / 255.F);
    }
    for (auto &v : img.rgb)
        if (!std::isfinite(v) || v < 0.F)
            v = 0.F;
    img.width = static_cast<std::uint32_t>(w);
    img.height = static_cast<std::uint32_t>(h);
    return img;
}

// Output column x covers probe longitudes phi in [x, x+1) / width * 2 pi
// (sample_equirect's layout). Blender reads a panorama at
// u = 0.5 - phi / 2 pi, turned by the world's rotation.
std::vector<float> resample_environment(const EnvironmentImage &image,
                                        std::uint32_t width,
                                        std::uint32_t height, float rotation,
                                        float strength) {
    std::vector<float> out(static_cast<std::size_t>(width) * height * 3, 0.F);
    if (image.width == 0 || image.height == 0 || width == 0 || height == 0)
        return out;
    const int sx = std::max(1, static_cast<int>(std::ceil(
                                   static_cast<double>(image.width) / width)));
    const int sy =
        std::max(1, static_cast<int>(std::ceil(
                        static_cast<double>(image.height) / height)));
    const double turn = rotation / kTwoPi;
    const double norm = strength / static_cast<double>(sx * sy);
    detail::parallel_for(height, 1, [&](std::size_t lo, std::size_t hi) {
        for (auto y = static_cast<std::uint32_t>(lo); y < hi; ++y)
            for (std::uint32_t x = 0; x < width; ++x) {
                double sum[3]{};
                for (int j = 0; j < sy; ++j)
                    for (int i = 0; i < sx; ++i) {
                        const double u_out = (x + (i + 0.5) / sx) / width;
                        const double v = (y + (j + 0.5) / sy) / height;
                        double u = 0.5 - (u_out - turn);
                        u -= std::floor(u);
                        float c[3];
                        fetch(image, u, v, c);
                        for (int k = 0; k < 3; ++k)
                            sum[k] += c[k];
                    }
                float *o = &out[(static_cast<std::size_t>(y) * width + x) * 3];
                for (int k = 0; k < 3; ++k)
                    o[k] = static_cast<float>(sum[k] * norm);
            }
    });
    return out;
}

bool is_environment_image_path(const std::filesystem::path &path) {
    auto ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".hdr" || ext == ".png" || ext == ".jpg" || ext == ".jpeg";
}

} // namespace dcc
