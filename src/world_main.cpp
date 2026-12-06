// formwright_world: renders a world graph's panorama to a PNG, to look at a
// sky without a scene in front of it.
//
//   formwright_world GRAPH.world.json OUT.png [--width N] [--stops F]
//
// The panorama is shown through AgX, as F12 shows a render, `--stops` of
// exposure first. Image paths in the graph are relative to its folder. The
// format is docs/WORLD.md.
#include "dcc/path_trace.hpp"
#include "dcc/project.hpp"
#include "dcc/world_graph.hpp"

#include <cmath>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Options {
    std::string graph, output;
    std::uint32_t width = 2048;
    float stops = 0.F;
};

Options parse(int argc, char **argv) {
    Options o;
    std::vector<std::string> plain;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--width" && i + 1 < argc)
            o.width = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--stops" && i + 1 < argc)
            o.stops = std::stof(argv[++i]);
        else
            plain.emplace_back(arg);
    }
    if (plain.size() != 2)
        throw std::invalid_argument(
            "usage: formwright_world GRAPH.world.json OUT.png [--width N] "
            "[--stops F]");
    o.graph = plain[0];
    o.output = plain[1];
    return o;
}

// The panorama through the display path a render takes, as a fully
// covered image.
std::vector<std::uint8_t> shown(const std::vector<float> &rgb, float stops) {
    std::vector<float> linear(rgb.size() / 3 * 4, 1.F);
    for (std::size_t i = 0; i * 3 < rgb.size(); ++i)
        for (std::size_t c = 0; c < 3; ++c)
            linear[i * 4 + c] = rgb[i * 3 + c];
    dcc::TraceDisplay display;
    display.tone_map = dcc::TraceToneMap::agx;
    display.exposure = stops;
    return dcc::encode_trace_display(linear, {0.F, 0.F, 0.F}, display);
}

int run(const Options &o) {
    const std::filesystem::path source(o.graph);
    std::ifstream in(source, std::ios::binary);
    if (!in)
        throw std::runtime_error("could not read " + o.graph);
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    const auto graph = dcc::world::parse_graph(text, source.parent_path());
    const std::uint32_t height = o.width / 2;
    const auto png = dcc::encode_png_rgba8(
        o.width, height,
        shown(dcc::world::render(graph, o.width, height), o.stops));
    std::ofstream out(o.output, std::ios::binary);
    out.write(reinterpret_cast<const char *>(png.data()),
              static_cast<std::streamsize>(png.size()));
    if (!out)
        throw std::runtime_error("could not write " + o.output);
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char **argv) {
    try {
        return run(parse(argc, argv));
    } catch (const std::exception &e) {
        std::cerr << "formwright_world: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
