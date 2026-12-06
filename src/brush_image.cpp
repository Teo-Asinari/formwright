#include "dcc/brush_image.hpp"
#include "dcc/project.hpp"
#include "stb_image.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <span>
#include <stdexcept>
#include <vector>

namespace dcc {
bool BrushImage::empty() const noexcept {
    return width == 0 || height == 0 || rgba.size() % 4 != 0 ||
           rgba.size() / 4 != static_cast<std::size_t>(width) * height;
}
namespace {
// Photoshop's flattened image: the composite a PSD keeps after its layers.
// stb_image reads only RGB ones, and ZBrush alpha packs ship grayscale,
// 16-bit, often RLE-packed PSDs, so they are read here: grayscale or RGB,
// 8 or 16 bits, raw or PackBits, with an alpha channel when there is one.
// Out: RGBA16, rows top first (as stb gives them).
std::vector<std::uint16_t> decode_psd_rgba16(std::span<const std::uint8_t> b,
                                             std::uint32_t &width,
                                             std::uint32_t &height) {
    std::size_t at = 0;
    const auto need = [&](std::size_t n) {
        if (n > b.size() || at > b.size() - n)
            throw std::runtime_error("truncated PSD");
    };
    const auto u16 = [&] {
        need(2);
        const auto v = static_cast<std::uint32_t>(b[at] << 8 | b[at + 1]);
        at += 2;
        return v;
    };
    const auto u32 = [&] {
        need(4);
        const std::uint32_t v = std::uint32_t{b[at]} << 24 |
                                std::uint32_t{b[at + 1]} << 16 |
                                std::uint32_t{b[at + 2]} << 8 | b[at + 3];
        at += 4;
        return v;
    };
    const auto skip_section = [&] {
        const auto length = u32();
        need(length);
        at += length;
    };
    need(26);
    if (b[0] != '8' || b[1] != 'B' || b[2] != 'P' || b[3] != 'S')
        throw std::runtime_error("not a PSD");
    at = 4;
    if (u16() != 1)
        throw std::runtime_error("PSB (large document) files are not read");
    at += 6;
    const auto channels = u16();
    height = u32();
    width = u32();
    const auto depth = u16();
    const auto mode = u16();
    if (mode != 1 && mode != 3)
        throw std::runtime_error("PSD must be grayscale or RGB");
    if (depth != 8 && depth != 16)
        throw std::runtime_error("PSD must be 8 or 16 bits per channel");
    const std::uint32_t colour = mode == 1 ? 1 : 3;
    if (channels < colour || channels > 56 || width == 0 || height == 0 ||
        std::uint64_t{width} * height > 16'777'216)
        throw std::runtime_error("unsupported PSD size or channels");
    const bool has_alpha = channels > colour;
    const std::uint32_t used = colour + (has_alpha ? 1 : 0);
    skip_section(); // colour mode data
    skip_section(); // image resources
    skip_section(); // layers and masks
    const auto compression = u16();
    const std::size_t bytes_per = depth / 8;
    const std::size_t row_bytes = std::size_t{width} * bytes_per;
    const std::size_t plane = row_bytes * height;
    std::vector<std::uint8_t> planes(plane * used);
    if (compression == 0) {
        for (std::uint32_t c = 0; c < used; ++c) {
            need(plane);
            std::copy_n(b.begin() + static_cast<std::ptrdiff_t>(at), plane,
                        planes.begin() +
                            static_cast<std::ptrdiff_t>(plane * c));
            at += plane;
        }
    } else if (compression == 1) {
        // Every row's packed length, for every channel, then the rows.
        std::vector<std::uint32_t> counts(std::size_t{height} * channels);
        for (auto &n : counts)
            n = u16();
        for (std::uint32_t c = 0; c < channels; ++c)
            for (std::uint32_t y = 0; y < height; ++y) {
                const auto packed = counts[std::size_t{c} * height + y];
                need(packed);
                if (c >= used) {
                    at += packed;
                    continue;
                }
                std::uint8_t *out = planes.data() + plane * c + row_bytes * y;
                std::size_t written = 0, read = 0;
                while (read < packed && written < row_bytes) {
                    const auto n = static_cast<std::int8_t>(b[at + read++]);
                    if (n >= 0) {
                        const std::size_t run = std::size_t(n) + 1;
                        if (run > packed - read || run > row_bytes - written)
                            throw std::runtime_error("corrupt PSD row");
                        std::copy_n(b.begin() +
                                        static_cast<std::ptrdiff_t>(at + read),
                                    run, out + written);
                        read += run;
                        written += run;
                    } else if (n != -128) {
                        const std::size_t run = std::size_t(1 - n);
                        if (read >= packed || run > row_bytes - written)
                            throw std::runtime_error("corrupt PSD row");
                        std::fill_n(out + written, run, b[at + read++]);
                        written += run;
                    }
                }
                if (written != row_bytes)
                    throw std::runtime_error("corrupt PSD row");
                at += packed;
            }
    } else {
        throw std::runtime_error("PSD compression must be raw or RLE");
    }
    std::vector<std::uint16_t> out(std::size_t{width} * height * 4);
    const auto sample = [&](std::uint32_t c, std::size_t i) -> std::uint16_t {
        const std::uint8_t *p = planes.data() + plane * c + i * bytes_per;
        return depth == 16 ? static_cast<std::uint16_t>(p[0] << 8 | p[1])
                           : static_cast<std::uint16_t>(p[0] * 257);
    };
    for (std::size_t i = 0; i < std::size_t{width} * height; ++i) {
        for (std::uint32_t k = 0; k < 3; ++k)
            out[i * 4 + k] = sample(colour == 1 ? 0 : k, i);
        out[i * 4 + 3] = has_alpha ? sample(colour, i) : 65535;
    }
    return out;
}

// 3DCoat's alpha (.mclp): "PLCM", width and height as little-endian u32,
// then 16 bytes a pixel, top row first: a colour (u32), the depth as a
// float 0..1, and two floats the brush does not read. The depth is the
// alpha: it becomes the grey and the alpha channel alike.
std::vector<std::uint16_t> decode_mclp_rgba16(std::span<const std::uint8_t> b,
                                              std::uint32_t &width,
                                              std::uint32_t &height) {
    const auto u32 = [&](std::size_t at) {
        return std::uint32_t(b[at]) | std::uint32_t(b[at + 1]) << 8 |
               std::uint32_t(b[at + 2]) << 16 | std::uint32_t(b[at + 3]) << 24;
    };
    if (b.size() < 12)
        throw std::runtime_error("truncated 3DCoat alpha");
    width = u32(4);
    height = u32(8);
    if (width == 0 || height == 0 ||
        std::uint64_t{width} * height > 16'777'216)
        throw std::runtime_error(
            "3DCoat alpha must contain 1 to 16 million pixels");
    const std::size_t count = std::size_t{width} * height;
    if (b.size() < 12 + count * 16)
        throw std::runtime_error("truncated 3DCoat alpha");
    std::vector<std::uint16_t> out(count * 4);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t bits = u32(12 + i * 16 + 4);
        float depth{};
        std::memcpy(&depth, &bits, sizeof depth);
        if (!std::isfinite(depth))
            depth = 0.F;
        const auto v = static_cast<std::uint16_t>(
            std::lround(std::clamp(depth, 0.F, 1.F) * 65535.F));
        out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = out[i * 4 + 3] = v;
    }
    return out;
}
} // namespace

BrushImage load_brush_image(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        throw std::runtime_error("cannot open brush image");
    const auto length = in.tellg();
    if (length <= 0 || length > 128 * 1024 * 1024)
        throw std::runtime_error(
            "brush image must be between 1 byte and 128 MiB");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char *>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("cannot read brush image");
    std::uint32_t width{}, height{};
    std::vector<std::uint16_t> decoded;
    const bool psd = bytes.size() >= 4 && bytes[0] == '8' && bytes[1] == 'B' &&
                     bytes[2] == 'P' && bytes[3] == 'S';
    const bool mclp = bytes.size() >= 4 && bytes[0] == 'P' &&
                      bytes[1] == 'L' && bytes[2] == 'C' && bytes[3] == 'M';
    if (psd) {
        decoded = decode_psd_rgba16(bytes, width, height);
    } else if (mclp) {
        decoded = decode_mclp_rgba16(bytes, width, height);
    } else {
        int source_width{}, source_height{}, components{};
        if (!stbi_info_from_memory(bytes.data(),
                                   static_cast<int>(bytes.size()),
                                   &source_width, &source_height, &components))
            throw std::runtime_error(
                "unreadable brush image (PNG, JPEG, PSD, TGA or BMP)");
        if (source_width <= 0 || source_height <= 0 ||
            static_cast<std::uint64_t>(source_width) *
                    static_cast<std::uint64_t>(source_height) >
                16'777'216)
            throw std::runtime_error(
                "brush image must contain at most 16 million pixels");
        decoded = decode_png_rgba16(bytes, width, height);
        if (static_cast<std::uint64_t>(width) * height > 16'777'216)
            throw std::runtime_error("brush image exceeds 16 million pixels");
    }
    // A brush reads far less than a 4K alpha holds, and each loaded image is
    // kept as float RGBA on both sides of the bus (256 MB at 4K): larger
    // ones are averaged down by a whole factor to at most kMaxBrushImageSide.
    const std::uint32_t factor =
        (std::max(width, height) + kMaxBrushImageSide - 1) /
        kMaxBrushImageSide;
    const std::uint32_t f = std::max<std::uint32_t>(factor, 1);
    BrushImage image;
    image.width = std::max<std::uint32_t>(width / f, 1);
    image.height = std::max<std::uint32_t>(height / f, 1);
    image.rgba.assign(std::size_t{image.width} * image.height * 4, 0.F);
    const float scale = 1.F / (65535.F * float(f) * float(f));
    for (std::uint32_t y = 0; y < image.height; ++y)
        for (std::uint32_t x = 0; x < image.width; ++x)
            for (std::size_t c = 0; c < 4; ++c) {
                std::uint32_t sum = 0;
                for (std::uint32_t dy = 0; dy < f; ++dy)
                    for (std::uint32_t dx = 0; dx < f; ++dx) {
                        // Bottom row first, as the brush samples it.
                        const std::size_t sy = std::size_t{height} - 1 -
                                               (std::size_t{y} * f + dy);
                        const std::size_t sx = std::size_t{x} * f + dx;
                        sum += decoded[(sy * width + sx) * 4 + c];
                    }
                image.rgba[(std::size_t{y} * image.width + x) * 4 + c] =
                    float(sum) * scale;
            }
    return image;
}
float brush_image_peak(const BrushImage &image, BrushImageChannel channel) {
    if (image.empty())
        return 0.F;
    float peak = 0.F;
    for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4)
        peak = std::max(peak, channel == BrushImageChannel::alpha
                                  ? image.rgba[i + 3]
                                  : image.rgba[i] * 0.2126F +
                                        image.rgba[i + 1] * 0.7152F +
                                        image.rgba[i + 2] * 0.0722F);
    return peak;
}
void scale_brush_image(BrushImage &image, BrushImageChannel channel,
                       float factor) {
    if (!std::isfinite(factor) || factor == 1.F)
        return;
    for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
        if (channel == BrushImageChannel::alpha) {
            image.rgba[i + 3] *= factor;
        } else {
            image.rgba[i] *= factor;
            image.rgba[i + 1] *= factor;
            image.rgba[i + 2] *= factor;
        }
    }
}
float brush_image_level_gain(const BrushImage &image,
                             BrushImageChannel channel) {
    const float peak = brush_image_peak(image, channel);
    return peak > 1e-3F && peak < 0.999F ? 1.F / peak : 1.F;
}
float brush_image_intensity(const BrushImage &image, float u, float v,
                            BrushImageChannel channel) {
    if (image.empty() || !std::isfinite(u) || !std::isfinite(v))
        return 0.F;
    const float x =
        std::clamp(u * float(image.width) - 0.5F, 0.F, float(image.width - 1));
    const float y = std::clamp(v * float(image.height) - 0.5F, 0.F,
                               float(image.height - 1));
    const auto x0 = static_cast<std::uint32_t>(x),
               y0 = static_cast<std::uint32_t>(y);
    const auto at = [&](std::uint32_t a, std::uint32_t b) {
        const auto i = (static_cast<std::size_t>(b) * image.width + a) * 4;
        return channel == BrushImageChannel::alpha
                   ? image.rgba[i + 3]
                   : image.rgba[i] * 0.2126F + image.rgba[i + 1] * 0.7152F +
                         image.rgba[i + 2] * 0.0722F;
    };
    const auto x1 = std::min(x0 + 1, image.width - 1),
               y1 = std::min(y0 + 1, image.height - 1);
    return std::lerp(std::lerp(at(x0, y0), at(x1, y0), x - float(x0)),
                     std::lerp(at(x0, y1), at(x1, y1), x - float(x0)),
                     y - float(y0));
}
std::array<float, 3> brush_profile_normal(const BrushImage &image, float u,
                                          float v, BrushImageChannel channel,
                                          float strength, bool invert) {
    if (image.empty())
        return {0.5F, 0.5F, 1.F};
    const float sx = 1.F / float(image.width), sy = 1.F / float(image.height);
    const float gain =
        (std::isfinite(strength) ? std::clamp(strength, 0.F, 10.F) : 0.F) *
        (invert ? -1.F : 1.F);
    const float dx = (brush_image_intensity(image, u + sx, v, channel) -
                      brush_image_intensity(image, u - sx, v, channel)) *
                     0.5F * float(image.width) * gain;
    const float dy = (brush_image_intensity(image, u, v + sy, channel) -
                      brush_image_intensity(image, u, v - sy, channel)) *
                     0.5F * float(image.height) * gain;
    const float length = std::sqrt(dx * dx + dy * dy + 1.F);
    return {0.5F - 0.5F * dx / length, 0.5F - 0.5F * dy / length,
            0.5F + 0.5F / length};
}
std::array<float, 3> compose_brush_normal(std::array<float, 3> base,
                                          std::array<float, 3> detail) {
    const float x =
        (base[0] * 2.F - 1.F) / std::max(1e-4F, base[2] * 2.F - 1.F) +
        (detail[0] * 2.F - 1.F) / std::max(1e-4F, detail[2] * 2.F - 1.F);
    const float y =
        (base[1] * 2.F - 1.F) / std::max(1e-4F, base[2] * 2.F - 1.F) +
        (detail[1] * 2.F - 1.F) / std::max(1e-4F, detail[2] * 2.F - 1.F);
    const float length = std::sqrt(x * x + y * y + 1.F);
    return {0.5F + 0.5F * x / length, 0.5F + 0.5F * y / length,
            0.5F + 0.5F / length};
}
const char *brush_image_glsl() {
    return R"(
float image_intensity(sampler2D image, vec2 uv, int channel) {
  vec4 c = texture(image, clamp(uv, vec2(0.0), vec2(1.0)));
  return channel == 1 ? c.a : dot(c.rgb, vec3(0.2126, 0.7152, 0.0722));
}
vec3 profile_normal(sampler2D image, vec2 uv, int channel, float strength, bool invert) {
  vec2 size = vec2(textureSize(image, 0)), step = 1.0 / size;
  vec2 gradient = 0.5 * size * vec2(
      image_intensity(image, uv + vec2(step.x, 0), channel) - image_intensity(image, uv - vec2(step.x, 0), channel),
      image_intensity(image, uv + vec2(0, step.y), channel) - image_intensity(image, uv - vec2(0, step.y), channel));
  gradient *= strength * (invert ? -1.0 : 1.0);
  return normalize(vec3(-gradient, 1.0)) * 0.5 + 0.5;
}
vec3 compose_image_normal(vec3 base, vec3 detail) {
  vec3 b = base * 2.0 - 1.0, d = detail * 2.0 - 1.0;
  return normalize(vec3(b.xy / max(b.z, 1e-4) + d.xy / max(d.z, 1e-4), 1.0)) * 0.5 + 0.5;
}
)";
}
} // namespace dcc
