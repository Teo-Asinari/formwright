// World environment images: file decoding and the resampling into the
// renderers' equirect layout, in Blender's orientation.

#include "dcc/environment.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}

float at(const std::vector<float> &rgb, std::uint32_t width, std::uint32_t x,
         std::uint32_t y) {
    return rgb[(static_cast<std::size_t>(y) * width + x) * 3];
}

// A 64x32 panorama, black except one bright column at u = 0.5 in the upper
// half: Blender puts the centre of a panorama at +X.
dcc::EnvironmentImage marker() {
    dcc::EnvironmentImage img{64, 32, std::vector<float>(64 * 32 * 3, 0.F)};
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 31; x <= 32; ++x)
            for (int c = 0; c < 3; ++c)
                img.rgb[(y * 64 + x) * 3 + static_cast<std::size_t>(c)] = 4.F;
    return img;
}

void orientation() {
    const auto img = marker();
    const auto out = dcc::resample_environment(img, 32, 16, 0.F, 1.F);
    // Longitude 0 (+X) is output column 0; the zenith is row 0.
    require(at(out, 32, 0, 2) > 1.F || at(out, 32, 31, 2) > 1.F,
            "the panorama's centre faces +X");
    require(at(out, 32, 16, 2) == 0.F, "and not -X");
    require(at(out, 32, 0, 14) == 0.F, "its upper half is the sky");
    // A quarter turn carries it to longitude pi/2, a quarter of the way.
    const auto turned =
        dcc::resample_environment(img, 32, 16, 1.5707963F, 2.F);
    require(at(turned, 32, 8, 2) > 2.F || at(turned, 32, 7, 2) > 2.F,
            "rotation turns the world about the vertical");
    require(at(turned, 32, 0, 2) == 0.F, "and moves it off +X");
}

void strength_and_average() {
    dcc::EnvironmentImage flat{256, 128,
                               std::vector<float>(256 * 128 * 3, 0.5F)};
    const auto out = dcc::resample_environment(flat, 32, 16, 0.3F, 3.F);
    for (const float v : out)
        require(std::abs(v - 1.5F) < 1e-4F,
                "a uniform world stays uniform, scaled by strength");
}

void hdr_file() {
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_world.hdr";
    // A flat (uncompressed) Radiance file, four texels wide, written by
    // hand: RGBE, a shared exponent per texel.
    std::vector<float> rgb(4 * 4 * 3, 0.25F);
    rgb[0] = 7.5F; // HDR range survives
    std::string bytes = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 4 +X 4\n";
    for (std::size_t i = 0; i < rgb.size(); i += 3) {
        const float peak = std::max({rgb[i], rgb[i + 1], rgb[i + 2]});
        int exponent = 0;
        const float mantissa = std::frexp(peak, &exponent) * 256.F / peak;
        for (int c = 0; c < 3; ++c)
            bytes.push_back(static_cast<char>(static_cast<unsigned char>(
                rgb[i + static_cast<std::size_t>(c)] * mantissa)));
        bytes.push_back(static_cast<char>(exponent + 128));
    }
    {
        std::ofstream file(path, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    const auto img = dcc::load_environment_image(path);
    std::filesystem::remove(path);
    require(img.width == 4 && img.height == 4, "the .hdr size");
    require(std::abs(img.rgb[0] - 7.5F) < 0.1F &&
                std::abs(img.rgb[3] - 0.25F) < 0.01F,
            "the .hdr values, beyond 1");
    require(dcc::is_environment_image_path("sky.HDR") &&
                !dcc::is_environment_image_path("sky.exr"),
            "supported extensions");
    bool threw = false;
    try {
        (void)dcc::load_environment_image(path);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    require(threw, "a missing file throws");
}

} // namespace

int main() {
    try {
        orientation();
        strength_and_average();
        hdr_file();
        std::cout << "environment tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
