#include "dcc/texture_set.hpp"

#include "dcc/brush_image.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace dcc {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    for (auto &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The name's words: runs of letters and digits.
std::vector<std::string> words_of(std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            word += c;
        } else if (!word.empty()) {
            out.push_back(std::move(word));
            word.clear();
        }
    }
    if (!word.empty())
        out.push_back(std::move(word));
    return out;
}

// "4k", "2048", "png", "jpg", "gl", "dx": words that say how the file is
// stored, not what it holds.
bool storage_word(const std::string &w) {
    if (w == "png" || w == "jpg" || w == "jpeg" || w == "tga" || w == "bmp" ||
        w == "tif" || w == "tiff" || w == "exr" || w == "gl" || w == "dx" ||
        w == "opengl" || w == "directx" || w == "lod0" || w == "srgb" ||
        w == "linear" || w == "8bit" || w == "16bit")
        return true;
    if (w.size() >= 2 && w.back() == 'k' &&
        std::all_of(w.begin(), w.end() - 1,
                    [](char c) { return std::isdigit(c) != 0; }))
        return true; // 1k, 2k, 4k, 8k
    return std::all_of(w.begin(), w.end(),
                       [](char c) { return std::isdigit(c) != 0; }) &&
           (w == "256" || w == "512" || w == "1024" || w == "2048" ||
            w == "4096" || w == "8192");
}

TextureMapKind map_word(const std::string &w) {
    using K = TextureMapKind;
    static const std::pair<const char *, K> table[]{
        {"color", K::base_color},
        {"colour", K::base_color},
        {"basecolor", K::base_color},
        {"basecolour", K::base_color},
        {"albedo", K::base_color},
        {"diffuse", K::base_color},
        {"diff", K::base_color},
        {"col", K::base_color},
        {"alb", K::base_color},
        {"roughness", K::roughness},
        {"rough", K::roughness},
        {"rgh", K::roughness},
        {"gloss", K::gloss},
        {"glossiness", K::gloss},
        {"metallic", K::metallic},
        {"metalness", K::metallic},
        {"metal", K::metallic},
        {"height", K::height},
        {"heightmap", K::height},
        {"displacement", K::height},
        {"disp", K::height},
        {"displ", K::height},
        {"bump", K::height},
        {"normal", K::normal},
        {"normalgl", K::normal},
        {"normaldx", K::normal},
        {"nor", K::normal},
        {"nrm", K::normal},
        {"norm", K::normal},
        {"ao", K::ambient_occlusion},
        {"ambientocclusion", K::ambient_occlusion},
        {"occlusion", K::ambient_occlusion},
        {"arm", K::packed_arm},
        {"orm", K::packed_arm},
        {"opacity", K::opacity},
        {"alpha", K::opacity},
        {"mask", K::opacity},
    };
    for (const auto &[word, kind] : table)
        if (w == word)
            return kind;
    return K::none;
}

bool image_file(const std::filesystem::path &path) {
    const auto ext = lower(path.extension().string());
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" ||
           ext == ".bmp";
}

// Which of two files for one map to keep: PNG over TGA over the lossy
// formats, then the shorter name (no "_preview" suffixes).
int format_rank(const std::filesystem::path &path) {
    const auto ext = lower(path.extension().string());
    return ext == ".png" ? 0 : ext == ".tga" ? 1 : ext == ".bmp" ? 2 : 3;
}

// `image` (bottom row first, as brush images load) shrunk by area averaging
// to `side` on its longer side (never enlarged), top row first, keeping
// `channels` (1 takes red, 4 keeps RGB with alpha 1).
GraphImage shrink(const BrushImage &image, std::uint32_t side,
                  std::uint32_t channels) {
    const std::uint32_t longer = std::max(image.width, image.height);
    const double scale = longer > side ? double(side) / double(longer) : 1.0;
    const auto w = std::max<std::uint32_t>(
        1, static_cast<std::uint32_t>(std::lround(image.width * scale)));
    const auto h = std::max<std::uint32_t>(
        1, static_cast<std::uint32_t>(std::lround(image.height * scale)));
    GraphImage out(w, h, channels, 1.F);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            // The source box under this pixel, at least one texel.
            const auto x0 =
                static_cast<std::uint32_t>(double(x) * image.width / w);
            const auto x1 =
                std::max(x0 + 1, static_cast<std::uint32_t>(double(x + 1) *
                                                            image.width / w));
            const auto y0 =
                static_cast<std::uint32_t>(double(y) * image.height / h);
            const auto y1 =
                std::max(y0 + 1, static_cast<std::uint32_t>(double(y + 1) *
                                                            image.height / h));
            std::array<double, 3> sum{};
            for (std::uint32_t sy = y0; sy < std::min(y1, image.height); ++sy)
                for (std::uint32_t sx = x0; sx < std::min(x1, image.width);
                     ++sx) {
                    // Top row first: source row from the bottom.
                    const std::size_t row = image.height - 1 - sy;
                    const float *p = &image.rgba[(row * image.width + sx) * 4];
                    for (std::size_t c = 0; c < 3; ++c)
                        sum[c] += p[c];
                }
            const double n = double(std::min(x1, image.width) - x0) *
                             double(std::min(y1, image.height) - y0);
            auto *px = &out.pixels[(std::size_t(y) * w + x) * channels];
            if (channels == 1) {
                px[0] = float(sum[0] / n);
            } else {
                for (std::size_t c = 0; c < 3; ++c)
                    px[c] = float(sum[c] / n);
                px[3] = 1.F;
            }
        }
    return out;
}

// One channel of an RGBA image as a gray one.
GraphImage channel_of(const GraphImage &image, std::uint32_t c) {
    GraphImage out(image.width, image.height, 1);
    for (std::size_t i = 0; i < out.texels(); ++i)
        out.pixels[i] = image.gray() ? image.pixels[i]
                                     : image.pixels[i * image.channels + c];
    return out;
}

// A height map stretched to fill 0..1: packs store displacement in narrow
// bands (0.4..0.6), which would lay almost no relief.
void stretch(GraphImage &image) {
    const auto [lo, hi] =
        std::minmax_element(image.pixels.begin(), image.pixels.end());
    if (lo == image.pixels.end())
        return;
    const float a = *lo, range = *hi - *lo;
    for (auto &v : image.pixels)
        v = range > 1e-6F ? (v - a) / range : 0.5F;
}

std::string join(const std::vector<std::string> &items) {
    std::string out;
    for (const auto &item : items)
        out += (out.empty() ? "" : ",") + item;
    return out;
}

std::vector<std::string> split(std::string_view text) {
    std::vector<std::string> out;
    for (auto &w : [&] {
             std::vector<std::string> parts;
             std::string part;
             for (const char c : text) {
                 if (c == ',') {
                     parts.push_back(part);
                     part.clear();
                 } else {
                     part += c;
                 }
             }
             parts.push_back(part);
             return parts;
         }())
        if (!w.empty())
            out.push_back(std::move(w));
    return out;
}

std::string flat(std::string text) {
    for (auto &c : text)
        if (c == '\t' || c == '\n' || c == '\r')
            c = ' ';
    return text;
}

GraphImage load_png(const std::filesystem::path &path,
                    std::uint32_t channels) {
    return shrink(load_brush_image(path), 1U << 16U, channels);
}

constexpr const char *kMaps[]{"base_color", "roughness", "metallic", "height"};

} // namespace

TextureMapKind classify_texture_map(std::string_view file_name) {
    const auto dot = file_name.rfind('.');
    const auto stem =
        dot == std::string_view::npos ? file_name : file_name.substr(0, dot);
    auto words = words_of(lower(stem));
    // The map word is the last one that is not about storage.
    for (auto it = words.rbegin(); it != words.rend(); ++it)
        if (!storage_word(*it))
            return map_word(*it);
    return TextureMapKind::none;
}

const char *texture_map_label(TextureMapKind kind) {
    switch (kind) {
    case TextureMapKind::base_color:
        return "colour";
    case TextureMapKind::roughness:
        return "roughness";
    case TextureMapKind::gloss:
        return "gloss";
    case TextureMapKind::metallic:
        return "metallic";
    case TextureMapKind::height:
        return "height";
    case TextureMapKind::normal:
        return "normal";
    case TextureMapKind::ambient_occlusion:
        return "ambient occlusion";
    case TextureMapKind::packed_arm:
        return "AO/roughness/metallic";
    case TextureMapKind::opacity:
        return "opacity";
    default:
        return "none";
    }
}

std::string texture_set_name(std::string_view folder_name) {
    std::vector<std::string> kept;
    for (auto &w : words_of(folder_name)) {
        const auto l = lower(w);
        if (storage_word(l) || map_word(l) != TextureMapKind::none)
            continue;
        kept.push_back(std::move(w));
    }
    std::string out;
    for (const auto &w : kept)
        out += (out.empty() ? "" : " ") + w;
    if (out.empty())
        out = std::string(folder_name);
    // "brick wall 02" -> "Brick wall 02"; "Bricks076" stays.
    if (!out.empty())
        out[0] = static_cast<char>(
            std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

std::string texture_set_category(std::string_view name) {
    const auto text = lower(name);
    const auto has = [&](std::initializer_list<const char *> keys) {
        return std::any_of(keys.begin(), keys.end(), [&](const char *k) {
            return text.find(k) != std::string::npos;
        });
    };
    // Most specific first: "rusty metal" is corroded, not just metal.
    if (has({"rust", "corrod", "patina", "painted metal", "chipped"}))
        return "Metal/Corroded & worn";
    if (has({"brushed", "aluminium", "aluminum", "galvan", "steel", "iron"}))
        return "Metal/Raw & brushed";
    if (has({"gold", "silver", "chrome", "copper", "brass", "bronze"}))
        return "Metal/Polished";
    if (has({"metal"}))
        return "Metal";
    if (has({"brick", "concrete", "asphalt", "plaster", "stucco", "cobble",
             "pavement", "paving", "road", "wall", "slate", "roof"}))
        return "Stone & Earth/Built";
    if (has({"tile", "ceramic", "terracotta", "porcelain", "clay"}))
        return "Stone & Earth/Clay & ceramic";
    if (has({"marble", "granite", "rock", "stone", "gravel", "sandstone",
             "cliff", "pebble", "lava", "basalt"}))
        return "Stone & Earth/Natural stone";
    if (has({"wood", "plank", "bark", "ground", "dirt", "soil", "grass",
             "moss", "leaf", "leaves", "forest", "mud", "sand", "snow"}))
        return "Nature & Wood";
    if (has({"fabric", "cloth", "leather", "carpet", "wool", "denim", "velvet",
             "linen", "canvas", "felt"}))
        return "Fabric & Leather";
    if (has({"plastic", "rubber", "wax", "foam"}))
        return "Plastic, Rubber & Wax";
    if (has({"skin", "flesh", "scale", "chitin", "bone", "shell"}))
        return "Skin & Flesh";
    return "Imported";
}

TextureSetMaterial import_texture_set(const std::filesystem::path &folder,
                                      std::uint32_t side) {
    std::error_code ec;
    if (!std::filesystem::is_directory(folder, ec))
        throw std::runtime_error("not a folder: " + folder.string());
    std::map<TextureMapKind, std::filesystem::path> chosen;
    for (const auto &entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec) || !image_file(entry.path()))
            continue;
        const auto kind =
            classify_texture_map(entry.path().filename().string());
        if (kind == TextureMapKind::none)
            continue;
        auto &slot = chosen[kind];
        const auto better = [&](const std::filesystem::path &a,
                                const std::filesystem::path &b) {
            const int ra = format_rank(a), rb = format_rank(b);
            if (ra != rb)
                return ra < rb;
            return a.filename().string().size() < b.filename().string().size();
        };
        if (slot.empty() || better(entry.path(), slot))
            slot = entry.path();
    }
    if (!chosen.contains(TextureMapKind::base_color) &&
        !chosen.contains(TextureMapKind::height))
        throw std::runtime_error(
            "no colour or height map in " + folder.filename().string() +
            " (expected names like _Color, _albedo, _diff, _Displacement or "
            "_height)");
    TextureSetMaterial out;
    out.name = texture_set_name(folder.filename().string());
    out.category = texture_set_category(out.name);
    out.source = folder.string();
    out.uses = "Imported texture set: " + folder.filename().string();
    out.tags = {"imported", "texture set"};
    for (const auto &w : words_of(lower(out.name)))
        if (w.size() >= 3 && std::none_of(w.begin(), w.end(), [](char c) {
                return std::isdigit(c) != 0;
            }))
            out.tags.push_back(w);
    const auto read = [&](TextureMapKind kind, std::uint32_t channels) {
        try {
            return shrink(load_brush_image(chosen.at(kind)), side, channels);
        } catch (const std::exception &e) {
            throw std::runtime_error(chosen.at(kind).filename().string() +
                                     ": " + e.what());
        }
    };
    if (chosen.contains(TextureMapKind::base_color))
        out.images["base_color"] = read(TextureMapKind::base_color, 4);
    if (chosen.contains(TextureMapKind::roughness)) {
        out.images["roughness"] = read(TextureMapKind::roughness, 1);
    } else if (chosen.contains(TextureMapKind::gloss)) {
        auto gloss = read(TextureMapKind::gloss, 1);
        for (auto &v : gloss.pixels)
            v = 1.F - v;
        out.images["roughness"] = std::move(gloss);
    }
    if (chosen.contains(TextureMapKind::metallic))
        out.images["metallic"] = read(TextureMapKind::metallic, 1);
    if (chosen.contains(TextureMapKind::packed_arm)) {
        const auto arm = read(TextureMapKind::packed_arm, 4);
        if (!out.images.contains("roughness"))
            out.images["roughness"] = channel_of(arm, 1);
        if (!out.images.contains("metallic"))
            out.images["metallic"] = channel_of(arm, 2);
    }
    if (chosen.contains(TextureMapKind::height)) {
        auto height = read(TextureMapKind::height, 1);
        stretch(height);
        out.images["height"] = std::move(height);
    }
    for (const auto kind :
         {TextureMapKind::normal, TextureMapKind::ambient_occlusion,
          TextureMapKind::opacity})
        if (chosen.contains(kind) &&
            !(kind == TextureMapKind::ambient_occlusion &&
              chosen.contains(TextureMapKind::packed_arm)))
            out.unused.emplace_back(texture_map_label(kind));
    return out;
}

void save_texture_set(const TextureSetMaterial &material,
                      const std::filesystem::path &dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::is_directory(dir, ec))
        throw std::runtime_error("cannot create " + dir.string());
    for (const char *map : kMaps) {
        const auto file = dir / (std::string(map) + ".png");
        if (const auto it = material.images.find(map);
            it != material.images.end())
            write_graph_image_png(it->second, file.string());
        else
            std::filesystem::remove(file, ec);
    }
    std::ofstream out(dir / "material.txt",
                      std::ios::binary | std::ios::trunc);
    out << "name\t" << flat(material.name) << '\n'
        << "category\t" << flat(material.category) << '\n'
        << "tags\t" << flat(join(material.tags)) << '\n'
        << "uses\t" << flat(material.uses) << '\n'
        << "source\t" << flat(material.source) << '\n'
        << "unused\t" << flat(join(material.unused)) << '\n';
    if (!out)
        throw std::runtime_error("cannot write " +
                                 (dir / "material.txt").string());
}

TextureSetMaterial load_texture_set(const std::filesystem::path &dir) {
    std::ifstream in(dir / "material.txt", std::ios::binary);
    if (!in)
        throw std::runtime_error("no material.txt in " + dir.string());
    TextureSetMaterial out;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const auto tab = line.find('\t');
        if (tab == std::string::npos)
            continue;
        const auto key = line.substr(0, tab);
        auto value = line.substr(tab + 1);
        if (key == "name")
            out.name = std::move(value);
        else if (key == "category")
            out.category = std::move(value);
        else if (key == "tags")
            out.tags = split(value);
        else if (key == "uses")
            out.uses = std::move(value);
        else if (key == "source")
            out.source = std::move(value);
        else if (key == "unused")
            out.unused = split(value);
    }
    if (out.name.empty())
        out.name = dir.filename().string();
    if (out.category.empty())
        out.category = "Imported";
    std::error_code ec;
    for (const char *map : kMaps) {
        const auto file = dir / (std::string(map) + ".png");
        if (std::filesystem::is_regular_file(file, ec))
            out.images[map] =
                load_png(file, std::string_view(map) == "base_color" ? 4 : 1);
    }
    if (out.images.empty())
        throw std::runtime_error("no maps in " + dir.string());
    return out;
}

} // namespace dcc
