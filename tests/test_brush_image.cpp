#include "dcc/brush_image.hpp"
#include "dcc/project.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

void check(bool pass, const char *what) {
    if (!pass)
        throw std::runtime_error(what);
}
dcc::BrushImage ramp(std::uint32_t w, std::uint32_t h) {
    dcc::BrushImage image{w, h, {}};
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const float v = (float(x) + 0.5F) / float(w);
            image.rgba.insert(image.rgba.end(),
                              {v, v, v, (float(y) + 0.5F) / float(h)});
        }
    return image;
}
// A PSD as Photoshop writes one, flattened: `planes` are its channels, each
// `w * h` samples top row first, at `depth` bits; `rle` packs every row as
// one literal run.
std::vector<std::uint8_t> make_psd(std::uint16_t mode, std::uint16_t depth,
                                   std::uint32_t w, std::uint32_t h,
                                   const std::vector<std::vector<int>> &planes,
                                   bool rle) {
    std::vector<std::uint8_t> b{'8', 'B', 'P', 'S', 0, 1, 0, 0, 0, 0, 0, 0};
    const auto put16 = [&](unsigned v) {
        b.push_back(std::uint8_t(v >> 8));
        b.push_back(std::uint8_t(v));
    };
    const auto put32 = [&](std::uint32_t v) {
        put16(v >> 16);
        put16(v & 0xFFFFU);
    };
    put16(static_cast<unsigned>(planes.size()));
    put32(h);
    put32(w);
    put16(depth);
    put16(mode);
    put32(0);
    put32(0);
    put32(0);
    put16(rle ? 1 : 0);
    const auto row = [&](const std::vector<int> &plane, std::uint32_t y) {
        std::vector<std::uint8_t> r;
        for (std::uint32_t x = 0; x < w; ++x) {
            const int v = plane[y * w + x];
            if (depth == 16)
                r.push_back(std::uint8_t(v >> 8));
            r.push_back(std::uint8_t(v));
        }
        return r;
    };
    if (rle) {
        for (const auto &plane : planes)
            for (std::uint32_t y = 0; y < h; ++y)
                put16(static_cast<unsigned>(row(plane, y).size() + 1));
        for (const auto &plane : planes)
            for (std::uint32_t y = 0; y < h; ++y) {
                const auto r = row(plane, y);
                b.push_back(std::uint8_t(r.size() - 1));
                b.insert(b.end(), r.begin(), r.end());
            }
    } else {
        for (const auto &plane : planes)
            for (std::uint32_t y = 0; y < h; ++y) {
                const auto r = row(plane, y);
                b.insert(b.end(), r.begin(), r.end());
            }
    }
    return b;
}

void psd_images() {
    const auto dir = std::filesystem::temp_directory_path();
    const auto write = [&](const char *name,
                           const std::vector<std::uint8_t> &bytes) {
        const auto path = dir / name;
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        return path;
    };
    // ZBrush's kind: grayscale, 16-bit, RLE. Top row 0..65535 left to right,
    // bottom row all white.
    const auto gray =
        write("formwright_gray16.psd",
              make_psd(1, 16, 2, 2, {{0, 65535, 65535, 65535}}, true));
    const auto g = dcc::load_brush_image(gray);
    check(g.width == 2 && g.height == 2, "grayscale PSD size");
    // Rows come bottom first: row 1 is the file's top row.
    check(g.rgba[(2 + 0) * 4] == 0.F && g.rgba[(2 + 1) * 4] == 1.F,
          "grayscale PSD top row");
    check(g.rgba[0] == 1.F && g.rgba[1] == 1.F && g.rgba[3] == 1.F,
          "grayscale PSD is grey and opaque");
    // RGB with alpha, 8-bit, raw.
    const auto rgb =
        write("formwright_rgba8.psd",
              make_psd(3, 8, 1, 1, {{255}, {0}, {51}, {102}}, false));
    const auto c = dcc::load_brush_image(rgb);
    check(std::abs(c.rgba[0] - 1.F) < 1e-6F && c.rgba[1] == 0.F &&
              std::abs(c.rgba[2] - 0.2F) < 1e-6F &&
              std::abs(c.rgba[3] - 0.4F) < 1e-6F,
          "RGB PSD with alpha");
    // Truncated: an error, not a read past the end.
    auto cut = make_psd(1, 16, 2, 2, {{0, 1, 2, 3}}, true);
    cut.resize(cut.size() - 3);
    bool threw = false;
    try {
        (void)dcc::load_brush_image(write("formwright_cut.psd", cut));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    check(threw, "truncated PSD is refused");
    // A 4096-pixel alpha comes in at 2048, averaged.
    std::vector<int> big(4096 * 2, 0);
    for (std::size_t i = 0; i < big.size(); i += 2)
        big[i] = 255;
    const auto large = dcc::load_brush_image(
        write("formwright_big.psd", make_psd(1, 8, 4096, 2, {big}, false)));
    check(large.width == 2048 && large.height == 1,
          "large brush image is halved");
    check(std::abs(large.rgba[0] - 0.5F) < 1e-6F,
          "large brush image is averaged");
    for (const char *name : {"formwright_gray16.psd", "formwright_rgba8.psd",
                             "formwright_cut.psd", "formwright_big.psd"})
        std::filesystem::remove(dir / name);
}

// Normalize levels: a dark image is stretched so what the brush reads peaks
// at 1, on the channel it reads, and 1/gain puts it back.
void image_levels() {
    dcc::BrushImage dark{
        2, 1, {0.1F, 0.1F, 0.1F, 0.5F, 0.37F, 0.37F, 0.37F, 0.25F}};
    const auto before = dark.rgba;
    using dcc::BrushImageChannel;
    const float gray =
        dcc::brush_image_level_gain(dark, BrushImageChannel::grayscale);
    check(std::abs(gray - 1.F / 0.37F) < 1e-4F, "grayscale level gain");
    dcc::scale_brush_image(dark, BrushImageChannel::grayscale, gray);
    check(std::abs(dcc::brush_image_peak(dark, BrushImageChannel::grayscale) -
                   1.F) < 1e-5F,
          "grayscale normalized to 1");
    check(dark.rgba[3] == 0.5F && dark.rgba[7] == 0.25F,
          "grayscale levels leave alpha alone");
    dcc::scale_brush_image(dark, BrushImageChannel::grayscale, 1.F / gray);
    for (std::size_t i = 0; i < before.size(); ++i)
        check(std::abs(dark.rgba[i] - before[i]) < 1e-6F,
              "levels undo exactly");
    const float alpha =
        dcc::brush_image_level_gain(dark, BrushImageChannel::alpha);
    check(std::abs(alpha - 2.F) < 1e-5F, "alpha level gain");
    dcc::BrushImage white{1, 1, {1.F, 1.F, 1.F, 1.F}};
    check(dcc::brush_image_level_gain(white, BrushImageChannel::grayscale) ==
              1.F,
          "a white image is left alone");
    dcc::BrushImage black{1, 1, {0.F, 0.F, 0.F, 1.F}};
    check(dcc::brush_image_level_gain(black, BrushImageChannel::grayscale) ==
              1.F,
          "a black image is not stretched");
}

// 3DCoat's .mclp: "PLCM", width, height, then 16 bytes a pixel, top row
// first, the depth as the second field.
void mclp_images() {
    std::vector<std::uint8_t> b{'P', 'L', 'C', 'M', 2, 0, 0, 0, 2, 0, 0, 0};
    for (const float depth : {0.F, 1.F, 0.5F, 0.25F}) {
        std::uint8_t px[16]{0xff, 0xff, 0xff, 0};
        std::memcpy(px + 4, &depth, 4);
        const float one = 1.F;
        std::memcpy(px + 8, &one, 4);
        b.insert(b.end(), px, px + 16);
    }
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_alpha.mclp";
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char *>(b.data()),
               static_cast<std::streamsize>(b.size()));
    const auto m = dcc::load_brush_image(path);
    check(m.width == 2 && m.height == 2, "3DCoat alpha size");
    // Bottom row first: row 1 is the file's top row (0 then 1).
    check(m.rgba[(2 + 0) * 4] == 0.F && m.rgba[(2 + 1) * 4] == 1.F,
          "3DCoat alpha top row");
    check(std::abs(m.rgba[0] - 0.5F) < 1e-4F &&
              std::abs(m.rgba[4] - 0.25F) < 1e-4F &&
              std::abs(m.rgba[3] - 0.5F) < 1e-4F,
          "3DCoat alpha depth is grey and alpha");
    b.resize(40);
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char *>(b.data()),
               static_cast<std::streamsize>(b.size()));
    bool threw = false;
    try {
        (void)dcc::load_brush_image(path);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    check(threw, "truncated 3DCoat alpha is refused");
    std::filesystem::remove(path);
}

int main() {
    psd_images();
    mclp_images();
    image_levels();
    using namespace dcc;
    const auto image = ramp(16, 8);
    const auto gray = BrushImageChannel::grayscale,
               alpha = BrushImageChannel::alpha;
    const auto n = brush_profile_normal(image, 0.5F, 0.5F, gray, 1.F, false);
    check(std::abs(n[0] - (0.5F - 0.5F / std::sqrt(2.F))) < 1e-5F &&
              std::abs(n[1] - 0.5F) < 1e-5F,
          "height ramp normal polarity");
    const auto inverted =
        brush_profile_normal(image, 0.5F, 0.5F, gray, 1.F, true);
    check(std::abs(n[0] + inverted[0] - 1.F) < 1e-5F &&
              std::abs(n[2] - inverted[2]) < 1e-5F,
          "relief inversion");
    const auto a = brush_profile_normal(image, 0.5F, 0.5F, alpha, 1.F, false);
    check(std::abs(a[0] - 0.5F) < 1e-5F && std::abs(a[1] - n[0]) < 1e-5F,
          "alpha and intensity are distinct");
    const auto larger =
        brush_profile_normal(ramp(32, 16), 0.5F, 0.5F, gray, 1.F, false);
    for (std::size_t i = 0; i < 3; ++i)
        check(std::abs(n[i] - larger[i]) < 1e-5F,
              "resolution independent non-square gradient");
    check(brush_profile_normal(image, 0.5F, 0.5F, gray, 0.F, false) ==
              std::array<float, 3>{0.5F, 0.5F, 1.F},
          "zero relief is flat");
    check(brush_image_intensity(image, -2.F, -2.F, gray) >= 0.F,
          "border clamps without wrapping");
    const auto composed = compose_brush_normal({0.5F, 0.5F, 1.F}, n);
    for (std::size_t i = 0; i < 3; ++i)
        check(std::abs(n[i] - composed[i]) < 1e-5F,
              "flat normal composition preserves detail");
    std::vector<std::uint16_t> samples{
        10000, 10000, 10000, 65535, 10001, 10001, 10001, 0,
        30000, 30000, 30000, 65535, 30001, 30001, 30001, 0};
    const auto bytes = encode_png_rgba16(2, 2, samples);
    const auto path = std::filesystem::temp_directory_path() /
                      "formwright-brush-image-test.png";
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    const auto loaded = load_brush_image(path);
    std::filesystem::remove(path);
    check(loaded.width == 2 && loaded.height == 2, "image dimensions");
    check(std::abs(loaded.rgba[0] - 30000.F / 65535.F) < 1e-7F,
          "bottom-left image origin");
    check(loaded.rgba[4] > loaded.rgba[0] &&
              loaded.rgba[4] - loaded.rgba[0] < 1.F / 255.F,
          "16 bit precision survives import");
    std::cout << "brush image profile tests passed\n";
}
