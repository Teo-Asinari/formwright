#include "dcc/texture_export.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

// A 2x2 stack, one opaque layer: base colour (200, 100, 50), roughness 64,
// metallic 255, normal (128, 40, 255), the rest unpainted.
dcc::PaintedTextureSet sample_set() {
    dcc::PaintedTextureSet set;
    set.object = "Crate";
    set.resolution = 2;
    dcc::PaintedLayer layer;
    layer.name = "Base";
    const std::array<std::array<std::uint8_t, 4>, 7> values{{
        {200, 100, 50, 255},
        {64, 64, 64, 255},
        {255, 255, 255, 255},
        {128, 40, 255, 255},
        {0, 0, 0, 255},
        {0, 0, 0, 255},
        {0, 0, 0, 255},
    }};
    for (std::size_t c = 0; c < 7; ++c) {
        auto &ch = layer.channels[c];
        ch.width = 2;
        ch.height = 2;
        ch.authored = c <= 3;
        for (int i = 0; i < 4; ++i)
            ch.rgba.insert(ch.rgba.end(), values[c].begin(), values[c].end());
    }
    set.layers.push_back(layer);
    return set;
}

std::vector<std::uint8_t> read_png(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    std::uint32_t w = 0, h = 0;
    auto rgba = dcc::decode_png_rgba8(bytes, w, h);
    require(w == 2 && h == 2, path.string() + ": wrong size");
    return rgba;
}

const dcc::ExportPreset &preset(const std::string &name) {
    for (const auto &p : dcc::export_presets())
        if (p.name == name)
            return p;
    std::cerr << "no preset " << name << '\n';
    std::exit(1);
}

} // namespace

int main() {
    const auto dir =
        std::filesystem::temp_directory_path() / "formwright_export_presets";
    std::filesystem::remove_all(dir);
    const auto set = sample_set();
    const dcc::GraphImage ao(4, 4, 1, 0.25F);

    const auto gltf =
        dcc::export_painted_preset(dir, "t", set, preset("glTF"), &ao);
    require(gltf.size() == 3, "glTF writes base, ORM and normal; emissive "
                              "was not painted");
    const auto orm = read_png(dir / "t_Crate_occlusionRoughnessMetallic.png");
    require(orm[0] == 64 && orm[1] == 64 && orm[2] == 255 && orm[3] == 255,
            "glTF ORM packing");
    const auto base = read_png(dir / "t_Crate_baseColor.png");
    require(base[0] == 200 && base[1] == 100 && base[2] == 50,
            "base colour passes through");
    const auto gl_normal = read_png(dir / "t_Crate_normal.png");
    require(gl_normal[1] == 40, "OpenGL normal keeps green");

    static_cast<void>(dcc::export_painted_preset(
        dir, "t", set, preset("Unreal Engine"), &ao));
    const auto dx_normal = read_png(dir / "t_Crate_Normal.png");
    require(dx_normal[1] == 215 && dx_normal[0] == 128,
            "DirectX normal flips green");

    static_cast<void>(
        dcc::export_painted_preset(dir, "t", set, preset("Unity"), &ao));
    const auto mask = read_png(dir / "t_Crate_MaskMap.png");
    require(mask[0] == 255 && mask[1] == 64 && mask[2] == 0 && mask[3] == 191,
            "Unity mask map: metallic, occlusion, detail, smoothness");

    // No bake: occlusion reads as none, and the separate AO map is skipped.
    const auto separate =
        dcc::export_painted_preset(dir, "s", set, preset("Separate maps"));
    for (const auto &file : separate)
        require(file.channel != "ambient_occlusion" &&
                    file.channel != "height",
                "unpainted maps are not written: " + file.channel);
    require(separate.size() == 4, "four painted separate maps");
    // A value between adjacent 8-bit steps must survive the layer composite
    // and the separate-map PNG. Engine presets remain 8-bit.
    auto deep = set;
    auto &normal = deep.layers[0].channels[3];
    auto &height = deep.layers[0].channels[4];
    height.authored = true;
    normal.rgba16.assign(16, 65535);
    height.rgba16.assign(16, 65535);
    for (std::size_t i = 0; i < 16; i += 4) {
        normal.rgba16[i] = 32769;
        normal.rgba16[i + 1] = 10001;
        height.rgba16[i] = 12345;
    }
    const auto deep_files =
        dcc::export_painted_preset(dir, "deep", deep, preset("Separate maps"));
    require(deep_files.size() == 5, "deep height exported");
    const auto png16 = [](const std::filesystem::path &path) {
        std::ifstream file(path, std::ios::binary);
        const std::vector<std::uint8_t> bytes(
            (std::istreambuf_iterator<char>(file)),
            std::istreambuf_iterator<char>());
        require(bytes.size() > 25 && bytes[24] == 16,
                "expected 16-bit PNG: " + path.string());
        std::uint32_t w = 0, h = 0;
        auto decoded = dcc::decode_png_rgba16(bytes, w, h);
        require(w == 2 && h == 2, "deep PNG dimensions");
        return decoded;
    };
    const auto normal16 = png16(dir / "deep_Crate_normal.png");
    const auto height16 = png16(dir / "deep_Crate_height.png");
    require(normal16[0] == 32769 && normal16[1] == 10001,
            "normal precision round trip");
    require(height16[0] == 12345 && height16[1] == 12345,
            "height precision round trip");
    std::filesystem::remove_all(dir);
    std::cout << "texture export preset tests passed\n";
    return 0;
}
