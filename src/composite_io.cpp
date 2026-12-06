#include "composite_io.hpp"
#include "dcc/render_output.hpp"

#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>

namespace dcc::composite::io {
namespace {
std::string extension(const std::filesystem::path &path) {
    auto out = path.extension().string();
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}
void check_size(std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0 || width > 16384 || height > 16384 ||
        static_cast<std::size_t>(width) * height > 64U * 1024U * 1024U)
        throw std::length_error("compositor image exceeds size limits");
}

Image load_exr(const ImageSource &source) {
    const auto file = read_render_exr(source.path);
    std::string prefix = source.layer.empty() ? "" : source.layer + ".";
    if (source.layer.empty() && !file.channels.contains("R") &&
        file.channels.contains("ViewLayer.Combined.R"))
        prefix = "ViewLayer.Combined.";
    const auto get = [&](const char *channel) -> const std::vector<float> * {
        const auto i = file.channels.find(prefix + channel);
        return i == file.channels.end() ? nullptr : &i->second;
    };
    const auto *r = get("R"), *g = get("G"), *b = get("B"), *a = get("A");
    if (!r) {
        r = get("Y");
        if (!r)
            r = get("Z");
        g = b = r;
    }
    if (!r)
        throw std::invalid_argument("EXR layer has no RGB, Y or Z image: " +
                                    source.layer);
    Image image{file.width, file.height, {}};
    image.rgba.resize(static_cast<std::size_t>(file.width) * file.height * 4);
    for (std::size_t i = 0; i < r->size(); ++i) {
        image.rgba[i * 4] = (*r)[i];
        image.rgba[i * 4 + 1] = g ? (*g)[i] : 0.F;
        image.rgba[i * 4 + 2] = b ? (*b)[i] : 0.F;
        image.rgba[i * 4 + 3] = a ? (*a)[i] : 1.F;
    }
    return image;
}

Image load_bitmap(const std::filesystem::path &path) {
    if (std::filesystem::file_size(path) > 512U * 1024U * 1024U)
        throw std::length_error("compositor image exceeds 512 MiB");
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot open compositor image: " +
                                 path.string());
    const std::vector<unsigned char> bytes(
        (std::istreambuf_iterator<char>(file)), {});
    int width{}, height{}, components{};
    const auto size = static_cast<int>(bytes.size());
    if (!stbi_info_from_memory(bytes.data(), size, &width, &height,
                               &components))
        throw std::runtime_error("cannot read compositor image header");
    check_size(static_cast<std::uint32_t>(width),
               static_cast<std::uint32_t>(height));
    Image image{static_cast<std::uint32_t>(width),
                static_cast<std::uint32_t>(height),
                {}};
    image.rgba.resize(static_cast<std::size_t>(width) *
                      static_cast<std::size_t>(height) * 4);
    if (stbi_is_hdr_from_memory(bytes.data(), size)) {
        std::unique_ptr<float, decltype(&stbi_image_free)> data(
            stbi_loadf_from_memory(bytes.data(), size, &width, &height,
                                   &components, 4),
            stbi_image_free);
        if (!data)
            throw std::runtime_error("cannot decode HDR compositor image");
        std::copy_n(data.get(), image.rgba.size(), image.rgba.begin());
    } else if (stbi_is_16_bit_from_memory(bytes.data(), size)) {
        std::unique_ptr<stbi_us, decltype(&stbi_image_free)> data(
            stbi_load_16_from_memory(bytes.data(), size, &width, &height,
                                     &components, 4),
            stbi_image_free);
        if (!data)
            throw std::runtime_error("cannot decode 16-bit compositor image");
        for (std::size_t i = 0; i < image.rgba.size(); ++i)
            image.rgba[i] = data.get()[i] / 65535.F;
    } else {
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> data(
            stbi_load_from_memory(bytes.data(), size, &width, &height,
                                  &components, 4),
            stbi_image_free);
        if (!data)
            throw std::runtime_error("cannot decode compositor image");
        for (std::size_t i = 0; i < image.rgba.size(); ++i)
            image.rgba[i] = data.get()[i] / 255.F;
    }
    return image;
}

float srgb_to_linear(float value) {
    return value <= 0.04045F ? value / 12.92F
                             : std::pow((value + 0.055F) / 1.055F, 2.4F);
}
} // namespace

Image load_image(const ImageSource &source) {
    const auto ext = extension(source.path);
    Image image = ext == ".exr" ? load_exr(source) : load_bitmap(source.path);
    const bool associated = source.alpha_mode == "premultiplied" ||
                            (source.alpha_mode == "auto" && ext == ".exr");
    const bool ignore = source.alpha_mode == "ignore";
    const bool srgb =
        source.color_space == "srgb" ||
        (source.color_space == "auto" && ext != ".exr" && ext != ".hdr");
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        float alpha = image.rgba[i + 3];
        if (!std::isfinite(alpha))
            throw std::invalid_argument(
                "compositor image has non-finite alpha");
        alpha = std::clamp(alpha, 0.F, 1.F);
        image.rgba[i + 3] = ignore ? 1.F : alpha;
        for (std::size_t c = 0; c < 3; ++c) {
            float &value = image.rgba[i + c];
            if (!std::isfinite(value))
                throw std::invalid_argument(
                    "compositor image has non-finite color");
            if (associated)
                value = alpha > 0.F ? value / alpha : 0.F;
            if (srgb)
                value = srgb_to_linear(value);
        }
    }
    if (source.color_space == "ocio") {
        auto color = source.color;
        make_color_space_processor(color, source.working_space)
            ->apply(image.rgba);
    }
    for (std::size_t i = 0; i < image.rgba.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c)
            image.rgba[i + c] *= image.rgba[i + 3];
    return image;
}
} // namespace dcc::composite::io
