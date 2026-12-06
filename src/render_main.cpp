// formwright_render: path traces a scene file to a PNG without a window.
//
//   formwright_render SCENE OUT.png [--width N] [--height N] [--samples N]
//                   [--bounces N] [--camera N] [--exposure F]
//                   [--environment] [--tone-map standard|filmic|agx]
//                   [--stops F] [--denoise off|edge|oidn]
//                   [--denoise-strength F] [--composite GRAPH.json]
//                   [--no-emission-sampling] [--no-light-tree]
//
// --exposure scales the environment and emission, as in the viewport;
// --stops is display exposure applied before the tone map. The display
// defaults match the viewport's F12 render: AgX, OpenImageDenoise (falling
// back to the edge-aware filter where OIDN cannot be opened).

#include "dcc/color_management.hpp"
#include "dcc/composite.hpp"
#include "dcc/path_trace.hpp"
#include "dcc/project.hpp"
#include "dcc/realtime_render.hpp"
#include "dcc/render_output.hpp"
#include "dcc/render_preferences.hpp"
#include "dcc/scene_load.hpp"
#include "dcc/world_graph.hpp"
#include <cmath>
#include <numeric>

#include <chrono>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

struct Options {
    std::string scene;
    std::string output;
    dcc::TraceSettings settings;
    std::uint32_t samples{64};
    int camera{-1};
    dcc::TraceDisplay display{dcc::TraceToneMap::agx, 0.F,
                              dcc::TraceDenoiser::oidn, 1.F};
    // A compositor graph (docs/COMPOSITOR.md) run before the display.
    std::string composite, world;
    bool ignore_world{};
    dcc::ColorSettings color;
    dcc::RenderFormat format{dcc::RenderFormat::png8};
    bool format_explicit{}, transparent{true}, write_outputs{}, passes{},
        cryptomatte{};
};

dcc::RenderFormat parse_format(std::string_view value) {
    constexpr const char *names[]{"png8",
                                  "png16",
                                  "exr-half",
                                  "exr-float",
                                  "exr-multilayer-half",
                                  "exr-multilayer-float"};
    for (std::size_t i = 0; i < std::size(names); ++i)
        if (value == names[i])
            return static_cast<dcc::RenderFormat>(i);
    throw std::invalid_argument("unknown output format: " +
                                std::string(value));
}

dcc::TraceToneMap parse_tone_map(std::string_view text) {
    if (text == "standard")
        return dcc::TraceToneMap::standard;
    if (text == "filmic")
        return dcc::TraceToneMap::filmic;
    if (text == "agx")
        return dcc::TraceToneMap::agx;
    throw std::invalid_argument("tone map must be standard, filmic or agx");
}

dcc::TraceDenoiser parse_denoise(std::string_view text) {
    if (text == "oidn" || text == "on")
        return dcc::TraceDenoiser::oidn;
    if (text == "edge")
        return dcc::TraceDenoiser::edge_aware;
    if (text == "off")
        return dcc::TraceDenoiser::off;
    throw std::invalid_argument("denoise must be off, edge, oidn or on");
}

// Display options; false if `name` is not one.
bool apply_display_option(Options &o, std::string_view name,
                          std::string_view value) {
    if (name == "--format") {
        o.format = parse_format(value);
        o.format_explicit = true;
    } else if (name == "--ocio-config")
        o.color.config = value;
    else if (name == "--input-space")
        o.color.input_space = value;
    else if (name == "--display")
        o.color.display = value;
    else if (name == "--view")
        o.color.view = value;
    else if (name == "--look")
        o.color.look = value;
    else if (name == "--world")
        o.world = value;
    else if (name == "--composite")
        o.composite = value;
    else if (name == "--tone-map")
        o.display.tone_map = parse_tone_map(value);
    else if (name == "--stops")
        o.display.exposure = std::stof(std::string(value));
    else if (name == "--denoise")
        o.display.denoiser = parse_denoise(value);
    else if (name == "--denoise-strength")
        o.display.denoise_strength =
            std::max(std::stof(std::string(value)), 0.01F);
    else
        return false;
    return true;
}

constexpr std::uint32_t kEnvWidth = 512;
constexpr std::uint32_t kEnvHeight = 256;

std::uint32_t parse_count(std::string_view text) {
    const unsigned long value = std::stoul(std::string(text));
    if (value == 0 || value > 16384)
        throw std::invalid_argument("count out of range");
    return static_cast<std::uint32_t>(value);
}

void apply_option(Options &o, std::string_view name, std::string_view value) {
    if (name == "--adaptive-threshold") {
        std::size_t used{};
        const auto threshold = std::stof(std::string(value), &used);
        if (used != value.size() || !std::isfinite(threshold) ||
            threshold < 0 || threshold > 1)
            throw std::invalid_argument("invalid adaptive threshold");
        o.settings.adaptive_sampling = threshold > 0;
        if (threshold > 0)
            o.settings.noise_threshold = threshold;
        return;
    }
    if (name == "--adaptive-min-samples") {
        std::size_t used{};
        const auto minimum = std::stoul(std::string(value), &used);
        if (used != value.size() || minimum < 16 || minimum > 4096)
            throw std::invalid_argument("invalid adaptive minimum");
        o.settings.adaptive_min_samples = static_cast<std::uint32_t>(minimum);
        return;
    }
    if (apply_display_option(o, name, value))
        return;
    if (name == "--bounces" || name == "--diffuse-bounces" ||
        name == "--glossy-bounces" || name == "--transmission-bounces" ||
        name == "--transparent-bounces") {
        const auto key = name == "--bounces"
                             ? std::string("total")
                             : std::string(name.substr(2, name.size() - 10));
        for (const auto &limit : dcc::kTraceLimits)
            if (key == limit.key) {
                std::size_t used{};
                const auto v = std::stoul(std::string(value), &used);
                if (used != value.size() || v > limit.maximum)
                    throw std::invalid_argument("invalid bounce limit");
                o.settings.*limit.member = static_cast<std::uint32_t>(v);
                return;
            }
    }
    if (name == "--volume-bounces") {
        std::size_t used{};
        const auto v = std::stoul(std::string(value), &used);
        if (used != value.size() || v > 64)
            throw std::invalid_argument("invalid volume bounce limit");
        o.settings.volume_bounces = static_cast<std::uint32_t>(v);
        return;
    }
    if (name == "--width")
        o.settings.width = parse_count(value);
    else if (name == "--height")
        o.settings.height = parse_count(value);
    else if (name == "--samples")
        o.samples = parse_count(value);

    else if (name == "--camera")
        o.camera = std::stoi(std::string(value));
    else if (name == "--exposure")
        o.settings.env_exposure = std::stof(std::string(value));
    else
        throw std::invalid_argument("unknown option " + std::string(name));
}

Options parse(int argc, char **argv) {
    Options o;
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--environment") {
            o.settings.show_environment = true;
        } else if (arg == "--no-world") {
            o.ignore_world = true;
        } else if (arg == "--no-light-tree") {
            // Every light at every point, emitters by power alone (C4).
            o.settings.light_tree = false;
        } else if (arg == "--no-emission-sampling") {
            // Emissive surfaces lit only by the rays that meet them.
            o.settings.emission_sampling = false;
        } else if (arg == "--passes" || arg == "--cryptomatte") {
            if (arg == "--passes")
                o.passes = true;
            else
                o.cryptomatte = true;
        } else if (arg == "--write-outputs") {
            o.write_outputs = true;
        } else if (arg == "--opaque" || arg == "--transparent") {
            o.transparent = arg == "--transparent";
        } else if (arg.starts_with("--")) {
            if (i + 1 >= argc)
                throw std::invalid_argument("missing value for option");
            apply_option(o, arg, argv[++i]);
        } else if (positional == 0) {
            o.scene = arg;
            ++positional;
        } else if (positional == 1) {
            o.output = arg;
            ++positional;
        } else {
            throw std::invalid_argument("too many arguments");
        }
    }
    if (positional != 2)
        throw std::invalid_argument(
            "usage: formwright_render SCENE OUT.png "
            "[--width N] [--height N] [--samples N] "
            "[--bounces N] [--camera N] [--adaptive-threshold F] "
            "[--adaptive-min-samples N] "
            "[--diffuse-bounces N] [--glossy-bounces N] "
            "[--transmission-bounces N] [--transparent-bounces N] "
            "[--volume-bounces N] "
            "[--exposure F] [--environment] [--no-emission-sampling] "
            "[--no-light-tree] "
            "[--tone-map standard|filmic|agx] "
            "[--stops F] [--denoise off|edge|oidn] "
            "[--denoise-strength F] "
            "[--composite GRAPH.json] [--world GRAPH.json | --no-world] "
            "[--format png8|png16|exr-half|exr-float|"
            "exr-multilayer-half|exr-multilayer-float] "
            "[--ocio-config CONFIG --input-space SPACE "
            "--display DISPLAY --view VIEW --look LOOK] "
            "[--opaque|--transparent]");
    if (!o.format_explicit &&
        std::filesystem::path(o.output).extension() == ".exr")
        o.format = dcc::RenderFormat::exr_half;
    if (std::filesystem::path(o.output).extension() !=
        dcc::render_format_extension(o.format))
        throw std::invalid_argument("output extension must match --format");
    return o;
}

dcc::TraceCamera choose_camera(const Options &o, const dcc::PreviewScene &s,
                               const dcc::TraceScene &traced) {
    if (o.camera < 0) {
        const float aspect = static_cast<float>(o.settings.width) /
                             static_cast<float>(o.settings.height);
        return dcc::frame_trace_camera(traced, aspect);
    }
    const auto index = static_cast<std::size_t>(o.camera);
    if (index >= s.cameras.size())
        throw std::invalid_argument("camera index out of range");
    const auto &shot = s.cameras[index];
    auto camera = dcc::trace_camera_from_preview(shot, nullptr, s.unit_scale);
    if (shot.dof && shot.focus_object >= 0 &&
        static_cast<std::size_t>(shot.focus_object) < s.objects.size())
        dcc::focus_trace_camera(
            camera,
            dcc::preview_object_origin(
                s, static_cast<std::size_t>(shot.focus_object), nullptr));
    return camera;
}

void load_world(const Options &o, dcc::TraceSceneInput &input) {
    if (o.ignore_world) {
        if (!o.world.empty())
            throw std::invalid_argument("--world and --no-world conflict");
        return;
    }
    auto path = std::filesystem::path(o.world);
    if (path.empty()) {
        path = o.scene;
        path.replace_extension(".world.json");
        if (!std::filesystem::exists(path))
            return;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("could not read World graph: " +
                                 path.string());
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    const auto graph = dcc::world::parse_graph(text, path.parent_path());
    input.environment = {kEnvWidth, kEnvHeight,
                         dcc::world::render(graph, kEnvWidth, kEnvHeight)};
    if (dcc::world::reads_camera_ray(graph))
        input.background = {
            kEnvWidth, kEnvHeight,
            dcc::world::render(graph, kEnvWidth, kEnvHeight, true)};
}

int run(const Options &o) {
    auto display = o.display;
    display.color_processor = dcc::make_color_processor(o.color);
    const auto scene = dcc::load_scene_file(o.scene);
    dcc::TraceSceneInput input;
    input.scene = &scene;
    input.environment = {kEnvWidth, kEnvHeight,
                         dcc::build_procedural_env(kEnvWidth, kEnvHeight)};
    input.ambient = scene.ambient;
    load_world(o, input);
    const auto started = std::chrono::steady_clock::now();
    const auto traced = dcc::build_trace_scene(input);
    const auto stats = dcc::trace_scene_stats(*traced);
    std::cerr << stats.triangles << " triangles, " << stats.lights
              << " lights, " << stats.textures << " textures\n";
    const auto camera = choose_camera(o, scene, *traced);
    std::optional<dcc::composite::Graph> graph;
    if (!o.composite.empty()) {
        std::ifstream in(o.composite, std::ios::binary);
        if (!in)
            throw std::runtime_error("could not read " + o.composite);
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        graph = dcc::composite::parse_graph(
            text, std::filesystem::path(o.composite).parent_path());
    }
    if (o.write_outputs && !graph)
        throw std::invalid_argument("--write-outputs requires --composite");
    if (o.write_outputs)
        static_cast<void>(dcc::composite::file_output_paths(*graph));
    auto film = dcc::make_trace_film(
        o.settings.width, o.settings.height,
        o.passes || o.cryptomatte ||
            dcc::render_format_is_multilayer(o.format) ||
            (graph && dcc::composite::reads_passes(*graph)));
    if (o.cryptomatte || (graph && dcc::composite::reads_crypto(*graph)))
        dcc::enable_trace_crypto(film, *traced);
    for (std::uint32_t i = 0; i < o.samples && !dcc::trace_sampling_done(film);
         ++i)
        (void)dcc::trace_sample_pass(*traced, camera, o.settings, film);
    const auto seconds = std::chrono::duration<double>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    std::cerr << film.samples << " sample passes in " << seconds << " s\n";
    if (o.settings.adaptive_sampling) {
        const auto camera_samples =
            std::accumulate(film.sampling.counts.begin(),
                            film.sampling.counts.end(), std::uint64_t{0});
        std::cerr << camera_samples << " camera samples, "
                  << film.sampling.active_pixels << " active pixels\n";
    }
    const auto passes = dcc::trace_film_passes(film, display);
    const auto composite =
        graph
            ? dcc::composite::run(*graph, dcc::composite::inputs_from(passes))
            : dcc::composite::Image{};
    dcc::save_render_frame(o.output, passes, dcc::TracePass::combined,
                           composite.rgba, display, o.format, o.transparent);
    if (o.write_outputs)
        for (const auto &path : dcc::composite::write_outputs(
                 *graph, dcc::composite::inputs_from(passes), display))
            std::cerr << "Wrote " << path.string() << '\n';
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char **argv) {
    try {
        return run(parse(argc, argv));
    } catch (const std::exception &e) {
        std::cerr << "formwright_render: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
