#include "dcc/render_output.hpp"

#include "dcc/project.hpp"
#include "render_output_internal.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace dcc {

void detail::write_render_file(
    const std::filesystem::path &destination,
    const std::function<void(const std::filesystem::path &)> &writer) {
    auto temporary = destination;
    static std::atomic<std::uint64_t> sequence{};
    temporary +=
        ".tmp." +
        std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) +
        "." + std::to_string(sequence.fetch_add(1));
    try {
        writer(temporary);
#ifdef _WIN32
        if (!::MoveFileExW(temporary.c_str(), destination.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::system_error(static_cast<int>(::GetLastError()),
                                    std::system_category(),
                                    "cannot install the render output file");
#else
        std::filesystem::rename(temporary, destination);
#endif
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

namespace {
void save_png_bytes(const std::filesystem::path &destination,
                    const std::vector<std::uint8_t> &png) {
    detail::write_render_file(destination, [&](const auto &temporary) {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file)
            throw std::runtime_error("cannot open the render output file");
        file.write(reinterpret_cast<const char *>(png.data()),
                   static_cast<std::streamsize>(png.size()));
        file.flush();
        if (!file)
            throw std::runtime_error("cannot write the render output file");
        file.close();
        if (!file)
            throw std::runtime_error("cannot close the render output file");
    });
}
} // namespace

void save_render_png(const std::filesystem::path &destination,
                     std::uint32_t width, std::uint32_t height,
                     std::span<const std::uint8_t> rgba) {
    save_png_bytes(destination, encode_png_rgba8(width, height, rgba));
}

void save_render_png16(const std::filesystem::path &destination,
                       std::uint32_t width, std::uint32_t height,
                       std::span<const float> rgba) {
    const auto pixels = static_cast<std::size_t>(width) * height;
    if (width == 0 || height == 0 || width > 16384 || height > 16384 ||
        pixels > 64U * 1024U * 1024U || rgba.size() != pixels * 4)
        throw std::invalid_argument("invalid render image size");
    std::vector<std::uint16_t> encoded(rgba.size());
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        if (!std::isfinite(rgba[i]))
            throw std::invalid_argument("PNG cannot store non-finite values");
        encoded[i] = static_cast<std::uint16_t>(
            std::lround(std::clamp(rgba[i], 0.F, 1.F) * 65535.F));
    }
    save_png_bytes(destination, encode_png_rgba16(width, height, encoded));
}

bool render_format_is_exr(RenderFormat format) {
    return format >= RenderFormat::exr_half;
}
bool render_format_is_multilayer(RenderFormat format) {
    return format >= RenderFormat::exr_multilayer_half;
}
const char *render_format_extension(RenderFormat format) {
    return render_format_is_exr(format) ? ".exr" : ".png";
}

} // namespace dcc
