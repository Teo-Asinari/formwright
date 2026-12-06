#include "dcc/color_management.hpp"
#include "dcc/composite.hpp"
#include "dcc/project.hpp"
#include "dcc/render_output.hpp"
#include "dcc/render_preferences.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::vector<std::uint8_t> read(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file),
            std::istreambuf_iterator<char>()};
}

struct TemporaryDirectory {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("formwright render save " +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    TemporaryDirectory() { std::filesystem::create_directories(path); }
    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void saves_and_replaces_a_decodable_png(const std::filesystem::path &folder) {
    const auto path = folder / "scene with spaces_render.png";
    auto temporary = path;
    temporary += ".tmp";
    std::vector<std::uint8_t> pixels{255, 0, 0, 255, 0, 255, 0, 255};
    dcc::save_render_png(path, 2, 1, pixels);
    std::uint32_t width{}, height{};
    require(dcc::decode_png_rgba8(read(path), width, height) == pixels,
            "saved PNG does not contain the displayed pixels");
    require(width == 2 && height == 1, "saved dimensions are incorrect");
    pixels[0] = 73;
    dcc::save_render_png(path, 2, 1, pixels);
    require(dcc::decode_png_rgba8(read(path), width, height) == pixels,
            "saving again did not replace the previous render");
    require(!std::filesystem::exists(temporary),
            "successful save left its temporary file behind");
    const auto before = read(path);
    bool failed = false;
    try {
        dcc::save_render_png(path, 2, 1, {});
    } catch (const std::exception &) {
        failed = true;
    }
    require(failed && read(path) == before,
            "an invalid render damaged the earlier image");
}

void failures_are_reported_and_cleaned_up(
    const std::filesystem::path &folder) {
    const auto path = folder / "missing" / "render.png";
    const std::vector<std::uint8_t> pixels{0, 0, 0, 255};
    bool failed = false;
    try {
        dcc::save_render_png(path, 1, 1, pixels);
    } catch (const std::exception &) {
        failed = true;
    }
    require(failed, "an unwritable destination reported success");
    const auto directory = folder / "render.png";
    std::filesystem::create_directory(directory);
    failed = false;
    try {
        dcc::save_render_png(directory, 1, 1, pixels);
    } catch (const std::exception &) {
        failed = true;
    }
    auto temporary = directory;
    temporary += ".tmp";
    require(failed && std::filesystem::is_directory(directory) &&
                !std::filesystem::exists(temporary),
            "a failed install changed the destination or left partial data");
}

void hdr_and_multilayer_round_trip(const std::filesystem::path &folder) {
    const auto path = folder / std::filesystem::path(u8"render \u6e2c.exr");
    const std::vector<float> rgba{4.F,    -0.25F, 0.5F, 0.25F,
                                  0.125F, 16.F,   0.F,  1.F};
    const std::vector<float> depth{100001.125F,  0.F, 0.F, 1.F,
                                   0.001234567F, 0.F, 0.F, 1.F};
    const std::vector<dcc::RenderChannel> channels{
        {"ViewLayer.Combined.R", rgba, 4, 0},
        {"ViewLayer.Combined.G", rgba, 4, 1},
        {"ViewLayer.Combined.A", rgba, 4, 3},
        {"ViewLayer.Depth.Z", depth, 4, 0, true}};
    for (const bool half : {false, true}) {
        dcc::save_render_exr(path, 2, 1, channels, half,
                             {{"test/metadata", "kept"}});
        const auto restored = dcc::read_render_exr(path);
        require(restored.width == 2 && restored.height == 1,
                "EXR dimensions changed");
        require(restored.channels.at("ViewLayer.Combined.R") ==
                    std::vector<float>({4.F, 0.125F}),
                "EXR clipped HDR");
        require(restored.channels.at("ViewLayer.Combined.G")[0] == -0.25F,
                "EXR lost negative linear values");
        require(restored.channels.at("ViewLayer.Combined.A")[0] == 0.25F,
                "EXR lost coverage");
        require(restored.channels.at("ViewLayer.Depth.Z")[0] == depth[0] &&
                    restored.channels.at("ViewLayer.Depth.Z")[1] == depth[4],
                "half EXR quantized a full precision data channel");
        require(restored.metadata.at("test/metadata") == "kept",
                "EXR metadata missing");
    }
    const auto before = read(path);
    auto invalid = channels;
    invalid[0].stride = 100;
    bool refused = false;
    try {
        dcc::save_render_exr(path, 2, 1, invalid, false);
    } catch (const std::exception &) {
        refused = true;
    }
    require(refused && read(path) == before,
            "invalid EXR overwrote a previous render");
}

void png16_and_linear_export(const std::filesystem::path &folder) {
    const auto png = folder / "precision.png";
    const std::vector<float> values{0.123456F, 0.5F, 1.F, 0.25F};
    dcc::save_render_png16(png, 1, 1, values);
    std::uint32_t width{}, height{};
    const auto decoded = dcc::decode_png_rgba16(read(png), width, height);
    require(decoded[0] == static_cast<std::uint16_t>(
                              std::lround(values[0] * 65535.F)) &&
                decoded[0] % 257 != 0,
            "PNG16 passed through an 8-bit image");
    require(decoded[3] == 16384, "PNG16 alpha lost");
    dcc::TracePasses passes;
    passes.width = passes.height = 1;
    passes.combined = {2.F, -0.25F, 0.5F, 0.25F};
    passes.depth = {30864.03125F, 0.F, 0.F, 0.25F};
    dcc::TraceDisplay display;
    display.exposure = 5.F;
    const auto exr = folder / "linear.exr";
    dcc::save_render_frame(exr, passes, dcc::TracePass::combined, {}, display,
                           dcc::RenderFormat::exr_multilayer_half);
    const auto restored = dcc::read_render_exr(exr);
    require(restored.channels.at("ViewLayer.Combined.R")[0] == 2.F,
            "EXR baked in display exposure or tone mapping");
    require(restored.channels.at("ViewLayer.Depth.Z")[0] == 123456.125F,
            "multilayer EXR omitted or alpha-weighted the depth pass");
}

void ocio_display_and_look(const std::filesystem::path &folder) {
    if (!dcc::color_management_available())
        return;
    const auto path = folder / "test.ocio";
    std::ofstream(path) << R"(ocio_profile_version: 2
search_path: ""
strictparsing: true
roles: {scene_linear: linear}
file_rules:
  - !<Rule> {name: Default, colorspace: linear}
displays:
  Test:
    - !<View> {name: Plain, colorspace: display}
active_displays: [Test]
active_views: [Plain]
colorspaces:
  - !<ColorSpace>
    name: linear
    bitdepth: 32f
    isdata: false
    allocation: uniform
  - !<ColorSpace>
    name: display
    bitdepth: 32f
    isdata: false
    allocation: uniform
    from_scene_reference: !<MatrixTransform>
      matrix: [2,0,0,0, 0,2,0,0, 0,0,2,0, 0,0,0,1]
looks:
  - !<Look>
    name: Boost
    process_space: linear
    transform: !<MatrixTransform>
      matrix: [3,0,0,0, 0,3,0,0, 0,0,3,0, 0,0,0,1]
)";
    const auto info = dcc::color_config_info(path.string());
    require(info.default_display == "Test" && info.default_view == "Plain",
            "OCIO display/view defaults not discovered");
    dcc::ColorSettings color;
    color.config = path.string();
    dcc::TraceDisplay display;
    display.color_processor = dcc::make_color_processor(color);
    const std::vector<float> linear{0.0625F, 0.125F, 0.03125F, 0.25F};
    auto result = dcc::encode_trace_display_float(linear, display);
    require(std::abs(result[0] - 0.5F) < 1e-5F && result[3] == 0.25F,
            "OCIO transform double-encoded color or changed alpha");
    color.look = "Boost";
    display.color_processor = dcc::make_color_processor(color);
    result = dcc::encode_trace_display_float(linear, display);
    require(std::abs(result[0] - 1.5F) < 1e-5F,
            "OCIO look not applied in scene-linear space");
    color.view = "missing";
    bool failed = false;
    try {
        (void)dcc::make_color_processor(color);
    } catch (const std::exception &) {
        failed = true;
    }
    require(failed, "invalid OCIO selection silently fell back");
    dcc::RenderPreferences preferences;
    preferences.format = dcc::RenderFormat::exr_multilayer_float;
    preferences.transparent = false;
    preferences.light_paths.max_bounces = 0;
    preferences.light_paths.diffuse_bounces = 3;
    preferences.light_paths.transparent_bounces = 100;
    preferences.light_paths.adaptive_sampling = true;
    preferences.light_paths.noise_threshold = 0.025F;
    preferences.light_paths.adaptive_min_samples = 32;
    preferences.viewport = {dcc::TraceToneMap::filmic,
                            dcc::TraceDenoiser::oidn,
                            1.5F,
                            .75F,
                            64,
                            3,
                            false};
    color.view.clear();
    preferences.color = color;
    const auto settings_path = folder / "project.render.json";
    dcc::save_render_preferences(settings_path, preferences);
    const auto loaded = dcc::load_render_preferences(settings_path);
    require(loaded.format == preferences.format && !loaded.transparent &&
                dcc::equal_trace_controls(loaded.light_paths,
                                          preferences.light_paths) &&
                loaded.color.config == color.config &&
                loaded.color.look == color.look,
            "render export/color settings did not survive reload");
    const auto &v = loaded.viewport;
    require(v.tone_map == dcc::TraceToneMap::filmic &&
                v.denoiser == dcc::TraceDenoiser::oidn && v.exposure == 1.5F &&
                v.denoise_strength == .75F && v.samples == 64 &&
                v.resolution == 3 && !v.gpu,
            "viewport settings did not survive reload");
    const auto legacy_path = folder / "legacy.render.json";
    std::ofstream(legacy_path)
        << R"({"format":"formwright-render-settings","version":1})";
    const auto defaults = dcc::load_render_preferences(legacy_path).viewport;
    require(defaults.resolution == 5 &&
                defaults.denoiser == dcc::TraceDenoiser::off,
            "legacy files should default to 1080p with viewport denoise off");
    require(
        dcc::viewport_trace_extent(3840, 2160, 5, 1) ==
                std::array<std::uint32_t, 2>{1920, 1080} &&
            dcc::viewport_trace_extent(2560, 1440, 5, 1) ==
                std::array<std::uint32_t, 2>{1920, 1080} &&
            dcc::viewport_trace_extent(1280, 720, 5, 1) ==
                std::array<std::uint32_t, 2>{1280, 720} &&
            dcc::viewport_trace_extent(3440, 1440, 5, 1) ==
                std::array<std::uint32_t, 2>{1920, 803} &&
            dcc::viewport_trace_extent(1080, 1920, 5, 1) ==
                std::array<std::uint32_t, 2>{607, 1080} &&
            dcc::viewport_trace_extent(3840, 2160, 5, 1, true) ==
                std::array<std::uint32_t, 2>{960, 540} &&
            dcc::viewport_trace_extent(3840, 2160, 0, 3) ==
                std::array<std::uint32_t, 2>{1280, 720} &&
            dcc::viewport_trace_extent(3840, 2160, 2, 3) ==
                std::array<std::uint32_t, 2>{1920, 1080},
        "viewport resolution cap, navigation or divisor compatibility failed");
    const auto before = read(settings_path);
    preferences.light_paths.transparent_bounces = 1025;
    bool rejected = false;
    try {
        dcc::save_render_preferences(settings_path, preferences);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected && read(settings_path) == before,
            "invalid bounce limits replaced the saved preferences");
    preferences.light_paths.transparent_bounces = 100;
    preferences.viewport.resolution = 6;
    rejected = false;
    try {
        dcc::save_render_preferences(settings_path, preferences);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected && read(settings_path) == before,
            "invalid viewport settings replaced saved preferences");
    std::ofstream(legacy_path)
        << R"({"format":"formwright-render-settings","version":1,)"
           R"("viewport":{"samples":-1}})";
    rejected = false;
    try {
        static_cast<void>(dcc::load_render_preferences(legacy_path));
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected, "negative viewport sample count accepted");
}

void cryptomatte_round_trip(const std::filesystem::path &folder) {
    require(dcc::crypto_hash("foo") == 0xf6a5c420U &&
                dcc::crypto_hash("") == 0U,
            "Cryptomatte hash does not match MurmurHash3 x86_32");
    dcc::CryptoAccumulator crypto;
    crypto.object_names = {"", "Cube", "Sphere"};
    crypto.material_names = {"", "Red", "Blue"};
    crypto.reset(1);
    for (int i = 0; i < 3; ++i)
        crypto.add(0, 1, 1);
    crypto.add(0, 2, 2);
    const auto layers = crypto.resolve(8);
    require(
        layers[0].ranks[0][0] == dcc::crypto_float(dcc::crypto_hash("Cube")) &&
            layers[0].ranks[0][1] == 0.375F && layers[0].ranks[0][3] == 0.125F,
        "Cryptomatte coverage was normalized by hits instead of samples");
    dcc::TracePasses passes;
    passes.width = passes.height = 1;
    passes.combined = {1.F, 0.F, 0.F, 0.5F};
    passes.crypto = layers;
    const auto path = folder / "crypto.exr";
    dcc::save_render_frame(path, passes, dcc::TracePass::combined, {}, {},
                           dcc::RenderFormat::exr_multilayer_half);
    const auto decoded = dcc::read_crypto_exr(path);
    const auto restored = std::find_if(
        decoded.layers.begin(), decoded.layers.end(), [](const auto &layer) {
            return layer.name == "ViewLayer.CryptoObject";
        });
    require(decoded.layers.size() == 2 && restored != decoded.layers.end() &&
                restored->ranks == layers[0].ranks,
            "Cryptomatte hashes or coverage changed in half EXR");
    const auto graph = dcc::composite::parse_graph(R"({"nodes": {
      "mask":{"type":"cryptomatte","path":"crypto.exr",
              "selection":"Cube"},
      "out":{"type":"composite","input":"mask"}}})",
                                                   folder);
    dcc::composite::Inputs input;
    input.combined = {1, 1, {0.F, 0.F, 0.F, 0.F}};
    require(dcc::composite::run(graph, input).rgba[0] == 0.375F,
            "external Cryptomatte node changed coverage or applied color "
            "conversion");
    const auto raw = dcc::read_render_exr(path);
    require(raw.channels.at("ViewLayer.CryptoObject00.R")[0] ==
                layers[0].ranks[0][0],
            "Cryptomatte hash was stored as HALF");
}

} // namespace

int main() {
    const TemporaryDirectory folder;
    saves_and_replaces_a_decodable_png(folder.path);
    failures_are_reported_and_cleaned_up(folder.path);
    hdr_and_multilayer_round_trip(folder.path);
    png16_and_linear_export(folder.path);
    ocio_display_and_look(folder.path);
    cryptomatte_round_trip(folder.path);
    std::cout << "render output tests passed\n";
}
