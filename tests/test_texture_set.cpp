#include "dcc/paint_pattern.hpp"
#include "dcc/texture_set.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace {
void require(bool ok, const char *what) {
    if (!ok) {
        std::cerr << "texture set: " << what << '\n';
        std::exit(1);
    }
}

// A width x height image whose value at each texel `f(x, y)` gives.
template <class F>
dcc::GraphImage image(std::uint32_t w, std::uint32_t h, std::uint32_t c, F f) {
    dcc::GraphImage out(w, h, c, 1.F);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x)
            for (std::uint32_t k = 0; k < c; ++k)
                out.pixels[(std::size_t(y) * w + x) * c + k] =
                    c == 4 && k == 3 ? 1.F : f(x, y, k);
    return out;
}
} // namespace

int main() {
    using K = dcc::TextureMapKind;
    // File names as the big material sites ship them.
    require(dcc::classify_texture_map("Bricks076_4K-JPG_Color.jpg") ==
                K::base_color,
            "ambientCG colour");
    require(dcc::classify_texture_map("Bricks076_4K-JPG_NormalGL.jpg") ==
                K::normal,
            "ambientCG normal");
    require(dcc::classify_texture_map("Bricks076_4K-PNG_Displacement.png") ==
                K::height,
            "ambientCG displacement");
    require(dcc::classify_texture_map("brick_wall_02_diff_4k.jpg") ==
                K::base_color,
            "Poly Haven diffuse, resolution last");
    require(dcc::classify_texture_map("brick_wall_02_nor_gl_4k.exr") ==
                K::normal,
            "Poly Haven GL normal");
    require(dcc::classify_texture_map("brick_wall_02_arm_4k.jpg") ==
                K::packed_arm,
            "packed AO/roughness/metallic");
    require(dcc::classify_texture_map("T_Rock_Albedo.png") == K::base_color &&
                dcc::classify_texture_map("T_Rock_Gloss.png") == K::gloss &&
                dcc::classify_texture_map("Metal032_2K_Metalness.png") ==
                    K::metallic,
            "albedo, gloss, metalness");
    require(dcc::classify_texture_map("Bricks076.png") == K::none,
            "a pack's preview image is no map");
    require(dcc::texture_set_name("Bricks076_4K-JPG") == "Bricks076",
            "resolution and format dropped from the name");
    require(dcc::texture_set_name("brick_wall_02_4k") == "Brick wall 02",
            "words joined, first capitalised");
    require(dcc::texture_set_category("Rusty metal 02") ==
                "Metal/Corroded & worn",
            "corroded metal filed as worn");
    require(dcc::texture_set_category("Brick wall 02") ==
                "Stone & Earth/Built",
            "bricks filed as built stone");
    require(dcc::texture_set_category("Xyzzy") == "Imported",
            "unknown words file under Imported");

    const auto root =
        std::filesystem::temp_directory_path() /
        ("formwright-texture-set-test-" + std::to_string(std::rand()));
    std::filesystem::remove_all(root);
    // An ambientCG-like folder: colour (red/blue halves), roughness as a
    // gloss map, a narrow-band displacement, a normal map and a preview.
    const auto pack = root / "Tiles042_1K-PNG";
    std::filesystem::create_directories(pack);
    const auto write = [&](const char *name, const dcc::GraphImage &img) {
        dcc::write_graph_image_png(img, (pack / name).string());
    };
    write("Tiles042_1K-PNG_Color.png",
          image(64, 32, 4, [](auto x, auto, auto k) {
              return x < 32 ? (k == 0 ? 0.9F : 0.1F) : (k == 2 ? 0.9F : 0.1F);
          }));
    write("Tiles042_1K-PNG_Color.jpg.png", // a worse duplicate is ignored
          image(8, 8, 4, [](auto, auto, auto) { return 0.F; }));
    write("Tiles042_1K-PNG_Gloss.png",
          image(64, 32, 1, [](auto, auto, auto) { return 0.8F; }));
    write("Tiles042_1K-PNG_Displacement.png",
          image(64, 32, 1,
                [](auto x, auto, auto) { return x < 32 ? 0.45F : 0.55F; }));
    write("Tiles042_1K-PNG_NormalGL.png",
          image(64, 32, 4, [](auto, auto, auto) { return 0.5F; }));
    write("Tiles042.png",
          image(16, 16, 4, [](auto, auto, auto) { return 0.3F; }));
    const auto set = dcc::import_texture_set(pack, 16);
    require(set.name == "Tiles042" &&
                set.category == "Stone & Earth/Clay & ceramic",
            "named and filed from the folder");
    require(set.images.contains("base_color") &&
                set.images.contains("roughness") &&
                set.images.contains("height") &&
                !set.images.contains("metallic"),
            "the maps found, and no others");
    const auto &color = set.images.at("base_color");
    require(color.width == 16 && color.height == 8 && color.channels == 4,
            "shrunk to the tile side, aspect kept");
    require(color.at(2, 4, 0) > 0.8F && color.at(13, 4, 2) > 0.8F,
            "colour halves kept left and right");
    require(std::abs(set.images.at("roughness").at(3, 3, 0) - 0.2F) < 0.02F,
            "gloss becomes roughness");
    const auto &height = set.images.at("height");
    require(height.at(2, 2, 0) < 0.02F && height.at(13, 2, 0) > 0.98F,
            "a narrow displacement band is stretched to 0..1");
    require(set.unused.size() == 1 && set.unused[0] == "normal",
            "the normal map is reported as not painted");

    // Saved and loaded back: the same maps and notes.
    const auto saved = root / "saved" / "Tiles042";
    dcc::save_texture_set(set, saved);
    const auto back = dcc::load_texture_set(saved);
    require(back.name == set.name && back.category == set.category &&
                back.tags == set.tags && back.uses == set.uses &&
                back.source == set.source && back.unused == set.unused,
            "manifest round-trips");
    require(back.images.size() == set.images.size() &&
                back.images.at("base_color").width == 16 &&
                std::abs(back.images.at("base_color").at(2, 4, 0) -
                         color.at(2, 4, 0)) < 0.01F,
            "maps round-trip");

    // A pattern from the images paints the colour and the height.
    const auto pattern =
        dcc::PaintPattern::from_images(back.name, back.images);
    require(pattern.has_height(), "the pattern has height");
    const auto avg = pattern.average();
    require(avg.color[0] > 0.4F && avg.color[2] > 0.4F &&
                std::abs(avg.roughness - 0.2F) < 0.03F,
            "the pattern's average mixes both halves");

    // A folder with no colour or height is refused, saying what it wants.
    const auto empty = root / "Nothing";
    std::filesystem::create_directories(empty);
    dcc::write_graph_image_png(
        image(4, 4, 4, [](auto, auto, auto) { return 0.5F; }),
        (empty / "x_normal.png").string());
    bool refused = false;
    try {
        (void)dcc::import_texture_set(empty);
    } catch (const std::runtime_error &e) {
        refused = std::string(e.what()).find("no colour or height") !=
                  std::string::npos;
    }
    require(refused, "no colour or height map is refused");
    std::filesystem::remove_all(root);
    std::cout << "texture set: ok\n";
    return 0;
}
