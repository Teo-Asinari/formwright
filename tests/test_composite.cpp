// The compositor: graphs are checked as they are read, so a mistake in a
// hand- or prompt-written file names its node and key, and each node does
// what docs/COMPOSITOR.md says on small known images.
#include "dcc/composite.hpp"
#include "dcc/render_output.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using dcc::composite::Image;
using dcc::composite::Inputs;

void require(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "composite test failed: " << message << '\n';
        std::exit(1);
    }
}

bool near(float a, float b, float tolerance) {
    return std::abs(a - b) <= tolerance;
}

Image flat(std::uint32_t w, std::uint32_t h, float r, float g, float b,
           float a = 1.F) {
    Image img{w, h, {}};
    for (std::uint32_t i = 0; i < w * h; ++i)
        img.rgba.insert(img.rgba.end(), {r * a, g * a, b * a, a});
    return img;
}

float at(const Image &img, std::uint32_t x, std::uint32_t y, int c) {
    return img.rgba[(static_cast<std::size_t>(y) * img.width + x) * 4 +
                    static_cast<std::size_t>(c)];
}

// The message a bad graph is refused with.
std::string refusal(const std::string &json) {
    try {
        (void)dcc::composite::parse_graph(json);
    } catch (const std::invalid_argument &e) {
        return e.what();
    }
    return {};
}

Image run(const std::string &nodes, const Inputs &inputs) {
    const auto graph = dcc::composite::parse_graph(
        R"({"format": "formwright-compositor", "version": 1, "nodes": {)" +
        nodes + "}}");
    return dcc::composite::run(graph, inputs);
}

void bad_graphs_name_the_fault() {
    require(
        refusal(R"({"nodes":{
      "t":{"type":"transform","angle":1e300},
      "out":{"type":"composite","input":"t"}}})")
                .find("float range") != std::string::npos,
        "oversized transform parameter was not rejected before evaluation");
    require(!refusal(R"({"groups":{"g":{
      "inputs":[{"name":"x"},{"name":"x"}],
      "nodes":{"i":{"type":"group_input"},
               "o":{"type":"group_output"}}}},
      "nodes":{"g":{"type":"group","group":"g"},
               "out":{"type":"composite"}}})")
                 .empty(),
            "duplicate group sockets were accepted");
    const std::string base =
        R"("in": {"type": "render_layers"}, "out": {"type": "composite", )";
    require(refusal(R"({"nodes": {"a": {"type": "bloom"}}})")
                    .find("unknown type \"bloom\"") != std::string::npos,
            "an unknown type is named");
    require(refusal(R"({"nodes": {)" + base +
                    R"("input": "g"}, "g": {"type": "glare", "input": "in",
                    "treshold": 2}}})")
                    .find("unknown parameter \"treshold\"") !=
                std::string::npos,
            "a misspelt parameter is named, with the ones it takes");
    require(refusal(R"({"nodes": {"in": {"type": "render_layers"}}})")
                    .find("no node of type \"composite\"") !=
                std::string::npos,
            "a graph without its output is refused");
    require(refusal(R"({"nodes": {)" + base +
                    R"("input": "a"}, "a": {"type": "blur", "input": "b"},
                    "b": {"type": "blur", "input": "a"}}})")
                    .find("cycle") != std::string::npos,
            "a cycle is refused");
    require(refusal(R"({"nodes": {)" + base + R"("input": "in.shadow"}}})")
                    .find("no output \"shadow\"") != std::string::npos,
            "an unknown output is refused");
    require(refusal(R"({"nodes": {)" + base +
                    R"("input": "e"}, "e": {"type": "exposure",
                    "input": "in", "stops": "two"}}})")
                    .find("\"stops\" must be a number") != std::string::npos,
            "a value of the wrong kind is refused");
}

void nodes_do_what_they_say() {
    Inputs in;
    in.combined = flat(8, 8, 0.25F, 0.5F, 1.F);
    // Exposure doubles per stop; the passes are untouched.
    {
        const auto out = run(R"("in": {"type": "render_layers"},
            "e": {"type": "exposure", "input": "in", "stops": 1},
            "out": {"type": "composite", "input": "e"})",
                             in);
        require(near(at(out, 3, 3, 0), 0.5F, 1e-6F) &&
                    near(at(out, 3, 3, 2), 2.F, 1e-6F) &&
                    near(at(out, 3, 3, 3), 1.F, 1e-6F),
                "exposure doubles per stop and leaves alpha");
    }
    // A flat image survives a blur, a sharpen, curves through the
    // identity and a lens with no distortion unchanged.
    {
        const auto out = run(R"("in": {"type": "render_layers"},
            "b": {"type": "blur", "input": "in", "radius": 0.3},
            "s": {"type": "sharpen", "input": "b"},
            "c": {"type": "curves", "input": "s", "points": [[0,0],[1,1]]},
            "l": {"type": "lens_distortion", "input": "c"},
            "out": {"type": "composite", "input": "l"})",
                             in);
        require(near(at(out, 0, 0, 1), 0.5F, 1e-4F) &&
                    near(at(out, 7, 7, 2), 1.F, 1e-4F),
                "flat stays flat through blur, sharpen, curves, lens");
    }
    // Multiply mixes against a constant; fac 0 leaves a alone.
    {
        const auto out = run(R"("in": {"type": "render_layers"},
            "m": {"type": "mix", "a": "in", "b": [2, 2, 0.5],
                  "blend": "multiply"},
            "out": {"type": "composite", "input": "m"})",
                             in);
        require(near(at(out, 1, 1, 0), 0.5F, 1e-6F) &&
                    near(at(out, 1, 1, 2), 0.5F, 1e-6F),
                "multiply by a constant");
        const auto kept = run(R"("in": {"type": "render_layers"},
            "m": {"type": "mix", "a": "in", "b": [0, 0, 0], "fac": 0},
            "out": {"type": "composite", "input": "m"})",
                              in);
        require(near(at(kept, 1, 1, 1), 0.5F, 1e-6F), "fac 0 keeps a");
    }
    // Contrast pivots on scene-linear mid grey: 0.18 stays, darker goes
    // darker and lighter lighter, and a deep shadow is not crushed to black.
    {
        Inputs greys;
        greys.combined = flat(3, 1, 0.18F, 0.05F, 1.F);
        const auto out = run(R"("in": {"type": "render_layers"},
            "c": {"type": "brightness_contrast", "input": "in",
                  "contrast": 0.2},
            "out": {"type": "composite", "input": "c"})",
                             greys);
        require(near(at(out, 0, 0, 0), 0.18F, 1e-5F) &&
                    at(out, 0, 0, 1) < 0.05F && at(out, 0, 0, 1) > 0.03F &&
                    at(out, 0, 0, 2) > 1.F,
                "contrast about mid grey keeps the shadows");
    }
    // A vignette darkens the corners and not the centre.
    {
        Inputs big;
        big.combined = flat(64, 36, 1.F, 1.F, 1.F);
        const auto out = run(R"("in": {"type": "render_layers"},
            "v": {"type": "vignette", "input": "in", "amount": 0.8},
            "out": {"type": "composite", "input": "v"})",
                             big);
        require(near(at(out, 32, 18, 0), 1.F, 1e-4F) &&
                    at(out, 0, 0, 0) < 0.6F,
                "vignette darkens corners only");
    }
    // Bloom spreads a bright pixel's light onto its dark neighbours; below
    // the threshold nothing glows.
    {
        Inputs spot;
        spot.combined = flat(32, 32, 0.F, 0.F, 0.F);
        spot.combined.rgba[(16 * 32 + 16) * 4] = 50.F;
        const auto out = run(R"("in": {"type": "render_layers"},
            "g": {"type": "glare", "input": "in", "size": 0.1},
            "out": {"type": "composite", "input": "g"})",
                             spot);
        require(at(out, 18, 16, 0) > 0.01F, "bloom reaches the neighbours");
        const auto dim = run(R"("in": {"type": "render_layers"},
            "g": {"type": "glare", "input": "in", "threshold": 100},
            "out": {"type": "composite", "input": "g"})",
                             spot);
        require(at(dim, 18, 16, 0) == 0.F, "under the threshold, no glow");
    }
    // Depth in focus stays sharp; far depth is blurred. map_range turns
    // depth into a 0..1 mask.
    {
        Inputs scene;
        scene.combined = flat(32, 32, 0.F, 0.F, 0.F);
        scene.depth = flat(32, 32, 1.F, 1.F, 1.F);
        for (std::uint32_t y = 0; y < 32; ++y)
            for (std::uint32_t x = 0; x < 32; ++x) {
                const auto i = (static_cast<std::size_t>(y) * 32 + x) * 4;
                // A checker, near on the left half, far on the right.
                const float v = ((x / 2 + y / 2) % 2 == 0) ? 1.F : 0.F;
                scene.combined.rgba[i] = v;
                const float d = x < 16 ? 1.F : 9.F;
                scene.depth.rgba[i] = scene.depth.rgba[i + 1] =
                    scene.depth.rgba[i + 2] = d;
            }
        const auto out = run(R"("in": {"type": "render_layers"},
            "d": {"type": "defocus", "input": "in", "focus": 1, "range": 4,
                  "max_blur": 0.1},
            "out": {"type": "composite", "input": "d"})",
                             scene);
        require(at(out, 4, 4, 0) == scene.combined.rgba[(4 * 32 + 4) * 4],
                "in focus stays sharp");
        require(near(at(out, 26, 4, 0), 0.5F, 0.2F),
                "out of focus averages the checker");
        const auto mask = run(R"("in": {"type": "render_layers"},
            "m": {"type": "map_range", "input": "in.depth", "from_min": 1,
                  "from_max": 9},
            "out": {"type": "composite", "input": "m"})",
                              scene);
        require(near(at(mask, 4, 4, 0), 0.F, 1e-6F) &&
                    near(at(mask, 26, 4, 0), 1.F, 1e-6F),
                "map_range makes a depth mask");
    }
}

} // namespace

// What the World editor writes into a compositor: links as "node:output",
// names with dots, its layout, frames and collapsed nodes, flags as words,
// muted nodes and reroutes taken out; and what it reads to draw the nodes.
void the_editor_can_write_a_graph() {
    Inputs in;
    in.combined = flat(4, 4, 0.25F, 0.5F, 1.F);
    in.depth = flat(4, 4, 3.F, 3.F, 3.F);
    const auto out = run(R"("Render Layers": {"type": "render_layers"},
        "Exposure.001": {"type": "exposure", "input": "Render Layers:image",
                         "stops": 1, "hide": true},
        "Muted": {"type": "exposure", "input": "Exposure.001", "stops": 5,
                  "mute": true},
        "Bend": {"type": "reroute", "input": "Muted"},
        "Range": {"type": "map_range", "input": "Bend", "clamp": "false",
                  "to_max": 2},
        "out": {"type": "composite", "input": "Range:image"}},
        "layout": {"out": [0, 0]}, "frames": {"F": {"nodes": []})",
                         in);
    require(near(at(out, 1, 1, 0), 1.F, 1e-5F) &&
                near(at(out, 1, 1, 2), 4.F, 1e-5F),
            "links by ':', dotted names, a muted node and a reroute bypassed, "
            "a flag written as a word");
    const auto depth = run(R"("in": {"type": "render_layers"},
            "out": {"type": "composite", "input": "in:depth"})",
                           in);
    require(near(at(depth, 0, 0, 0), 3.F, 1e-6F), "an output named by ':'");

    // A node added and not yet linked reads transparent black.
    const auto lone = run(R"("in": {"type": "render_layers"},
        "lens": {"type": "lens_distortion"},
        "m": {"type": "mix", "a": "in"},
        "out": {"type": "composite", "input": "m"})",
                          in);
    // A mix at factor 1 shows b, which is unlinked.
    require(near(at(lone, 1, 1, 2), 0.F, 1e-6F),
            "an unlinked input is transparent black, not a refusal");
    namespace c = dcc::composite;
    const auto layers = c::node_outputs("render_layers");
    require(layers.size() == 16 && layers[4].name == "depth" &&
                layers[15].name == "material_index" &&
                c::node_outputs("composite").empty() &&
                c::node_outputs("glare").size() == 1,
            "each node's outputs, for the editor");
    const auto glare = c::node_params("glare");
    require(glare.front().kind == dcc::world::ParamKind::field &&
                glare.front().socket == dcc::world::Socket::color,
            "an image input is a colour link");
    require(c::word_choices("glare", "mode").size() == 3 &&
                c::word_choices("map_range", "clamp").front() == "true",
            "words and flags offer their choices");
    require(c::node_params("curves")[1].kind == dcc::world::ParamKind::curve,
            "a curve's points are a curve");
    const auto types = c::node_types();
    require(std::ranges::find(types, "vignette") != types.end(),
            "every type is listed");
}

// The Render Layers node hands on Blender's passes, a graph that reads one
// says so (so the render makes them), and ID Mask picks out an index.
void passes_reach_the_graph() {
    namespace c = dcc::composite;
    Inputs in{flat(3, 1, 0.5F, 0.5F, 0.5F), {}, {}, {}};
    in.diffuse_color = flat(3, 1, 0.25F, 0.5F, 1.F);
    in.object_index = Image{3, 1, {1, 1, 1, 1, 2, 2, 2, 1, 3, 3, 3, 1}};
    const std::string head =
        R"("rl": {"type": "render_layers"}, "out": {"type": "composite", )";
    const auto colour = run(head + R"("input": "rl:diffuse_color"})", in);
    require(near(at(colour, 0, 0, 2), 1.F, 1e-6F),
            "a pass arrives as the render made it");
    const auto missing = run(head + R"("input": "rl:glossy_direct"})", in);
    require(at(missing, 1, 0, 0) == 0.F && at(missing, 1, 0, 3) == 0.F,
            "a pass the render did not make is transparent black");
    const auto mask = run(head + R"("input": "m"}, "m": {"type": "id_mask",
                          "input": "rl:object_index", "index": 2})",
                          in);
    require(at(mask, 0, 0, 0) == 0.F && at(mask, 1, 0, 0) == 1.F &&
                at(mask, 2, 0, 0) == 0.F,
            "ID Mask keeps one index");
    const auto soft = run(head + R"("input": "m"}, "m": {"type": "id_mask",
                          "input": "rl:object_index", "index": 2,
                          "anti_aliasing": true})",
                          in);
    require(near(at(soft, 0, 0, 0), 0.5F, 1e-6F) &&
                near(at(soft, 1, 0, 0), 1.F / 3.F, 1e-6F),
            "anti-aliasing averages the mask over its neighbours");
    const auto graph = [&](const std::string &input) {
        return dcc::composite::parse_graph(
            R"({"nodes": {)" + head + R"("input": ")" + input + R"("}}})");
    };
    require(!c::reads_passes(graph("rl:depth")) &&
                c::reads_passes(graph("rl:mist")),
            "only the Blender passes make a render record them");
    require(refusal(R"({"nodes": {)" + head + R"("input": "rl:shadow"}}})")
                    .find("material_index") != std::string::npos,
            "an unknown output lists the ones there are");
}

void image_viewer_and_file_output() {
    namespace c = dcc::composite;
    struct Folder {
        std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            ("formwright compositor io " +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
        Folder() { std::filesystem::create_directories(path); }
        ~Folder() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } folder;
    const std::vector<float> png{0.5F, 0.25F, 1.F, 0.25F};
    dcc::save_render_png16(folder.path / "input.png", 1, 1, png);
    const auto graph = c::parse_graph(R"({"nodes": {
      "photo": {"type":"image", "path":"input.png"},
      "blue": {"type":"rgb", "color":[0,0,1]},
      "inspect": {"type":"viewer", "input":"photo"},
      "alpha": {"type":"viewer", "input":"photo:alpha"},
      "file": {"type":"file_output", "input":"photo",
               "path":"layer.exr", "format":"exr_float"},
      "out": {"type":"composite", "input":"blue"}
    }})",
                                      folder.path);
    Inputs input{flat(2, 2, 0.1F, 0.1F, 0.1F), {}, {}, {}};
    require(c::viewer_names(graph).size() == 2,
            "Viewer nodes not discoverable");
    const auto composite = c::run(graph, input);
    require(composite.rgba[2] == 1.F, "Viewer changed Composite output");
    const auto image = c::run(graph, input, "inspect");
    require(near(image.rgba[0], 0.214041F * 0.25F, 2e-5F) &&
                near(image.rgba[3], 0.25F, 2e-5F),
            "PNG source was not decoded from sRGB and associated with alpha");
    const auto alpha = c::run(graph, input, "alpha");
    require(near(alpha.rgba[0], 0.25F, 2e-5F) && alpha.rgba[3] == 1.F,
            "Image Alpha socket is not a coverage value");
    require(!std::filesystem::exists(folder.path / "layer.exr"),
            "ordinary graph evaluation wrote a File Output");
    const auto written = c::write_outputs(graph, input, {});
    require(written.size() == 1 && written[0] == folder.path / "layer.exr",
            "File Output did not resolve its project-relative destination");
    const auto exr = dcc::read_render_exr(written[0]);
    require(near(exr.channels.at("R")[0], image.rgba[0], 1e-6F),
            "File Output altered its scene-linear input");

    const std::vector<float> hdr{8.F, -0.25F, 0.F, 0.5F};
    const std::vector<dcc::RenderChannel> channels{{"R", hdr, 4, 0},
                                                   {"G", hdr, 4, 1},
                                                   {"B", hdr, 4, 2},
                                                   {"A", hdr, 4, 3}};
    dcc::save_render_exr(folder.path / "input.exr", 1, 1, channels, false);
    const auto hdr_graph = c::parse_graph(R"({"nodes": {
      "photo": {"type":"image", "path":"input.exr"},
      "out": {"type":"composite", "input":"photo"}}})",
                                          folder.path);
    require(c::run(hdr_graph, input).rgba[0] == 8.F &&
                c::run(hdr_graph, input).rgba[1] == -0.25F,
            "EXR Image source clipped HDR or double-multiplied alpha");
    bool failed = false;
    try {
        (void)c::parse_graph(R"({"nodes": {
          "missing": {"type":"image", "path":"absent.png"},
          "out": {"type":"composite", "input":"missing"}}})",
                             folder.path);
    } catch (const std::exception &e) {
        failed = std::string(e.what()).find("missing") != std::string::npos;
    }
    require(failed, "missing external image did not name its node");
}

void group_image_defaults() {
    namespace c = dcc::composite;
    const std::string base = R"({"groups":{"g":{
      "inputs":[{"name":"image","socket":"color"}],
      "outputs":[{"name":"image","socket":"color"}],
      "nodes":{"in":{"type":"group_input"},
               "out":{"type":"group_output","image":"in:image"}}}},
      "nodes":{"g":{"type":"group","group":"g" INPUT},
               "out":{"type":"composite","input":"g:image"}}})";
    Inputs input{flat(1, 1, 1.F, 1.F, 1.F), {}, {}, {}};
    for (const auto &[binding, expected] :
         {std::pair{std::string(), std::vector<float>{0.F, 0.F, 0.F, 0.F}},
          {std::string(",\"image\":2"), {2.F, 2.F, 2.F, 1.F}},
          {std::string(",\"image\":[2,0,0,0.25]"), {0.5F, 0.F, 0.F, 0.25F}}}) {
        auto doc = base;
        doc.replace(doc.find(" INPUT"), 6, binding);
        require(c::run(c::parse_graph(doc), input).rgba == expected,
                "image group lost its default, scalar binding or RGBA alpha");
    }
}

void groups_and_utilities() {
    namespace c = dcc::composite;
    Inputs input{flat(4, 4, 1.F, 0.F, 0.F, 0.5F), {}, {}, {}};
    const std::string doc = R"({"groups": {
      "bright": {"inputs":[{"name":"image","socket":"color"}],
        "outputs":[{"name":"image","socket":"color"}], "nodes":{
          "in":{"type":"group_input"},
          "gain":{"type":"exposure","input":"in:image","stops":1},
          "out":{"type":"group_output","image":"gain"}}},
      "nested": {"inputs":[{"name":"image","socket":"color"}],
        "outputs":[{"name":"image","socket":"color"}], "nodes":{
          "in":{"type":"group_input"},
          "g":{"type":"group","group":"bright","image":"in:image"},
          "out":{"type":"group_output","image":"g:image"}}}
    }, "nodes": {
      "in":{"type":"render_layers"},
      "g":{"type":"group","group":"nested","image":"in"},
      "out":{"type":"composite","input":"g:image"}}})";
    require(near(c::run(c::parse_graph(doc), input).rgba[0], 1.F, 1e-6F),
            "nested image group lost its input or output");
    require(!refusal(R"({"groups":{"loop":{
      "nodes":{"g":{"type":"group","group":"loop"}}}},
      "nodes":{"g":{"type":"group","group":"loop"},
      "out":{"type":"composite"}}})")
                 .empty(),
            "recursive group accepted");
    const auto shifted = run(R"(
      "in":{"type":"render_layers"},
      "move":{"type":"transform","input":"in","x":1},
      "out":{"type":"composite","input":"move"})",
                             input);
    require(at(shifted, 0, 1, 3) == 0.F && at(shifted, 1, 1, 3) == 0.5F,
            "translation did not preserve coverage and transparent border");
    const auto cropped = run(R"(
      "in":{"type":"render_layers"},
      "crop":{"type":"crop","input":"in","min_x":0.5},
      "out":{"type":"composite","input":"crop"})",
                             input);
    require(at(cropped, 1, 1, 3) == 0.F && at(cropped, 2, 1, 3) == 0.5F,
            "crop did not mask the expected rectangle");
    const auto math = run(R"(
      "m":{"type":"math","operation":"divide","a":3,"b":2},
      "out":{"type":"composite","input":"m"})",
                          input);
    require(math.rgba[0] == 1.5F && math.rgba[3] == 1.F,
            "Math lost HDR scalar output");
    const auto z = run(R"(
      "a":{"type":"rgb","color":[1,0,0],"alpha":0.5},
      "b":{"type":"rgb","color":[0,0,1]},
      "z":{"type":"z_combine","a":"a","b":"b",
            "depth_a":2,"depth_b":4},
      "out":{"type":"composite","input":"z"})",
                       input);
    require(z.rgba[0] == 0.5F && z.rgba[2] == 0.5F && z.rgba[3] == 1.F,
            "Z Combine did not put the near layer over the far layer");
    const auto depth = run(R"(
      "a":{"type":"rgb","color":[1,0,0]},
      "z":{"type":"z_combine","a":"a","depth_a":7},
      "out":{"type":"composite","input":"z:depth"})",
                           input);
    require(depth.rgba[0] == 7.F, "Z Combine depth socket lost units");
    const auto unused = run(R"(
      "in":{"type":"render_layers"},
      "unused":{"type":"denoise","input":"in"},
      "out":{"type":"composite","input":"in"})",
                            input);
    require(unused.rgba == input.combined.rgba,
            "unused Viewer/File Output branch affected Composite");
    if (dcc::trace_oidn_available()) {
        const auto denoised = run(R"(
          "in":{"type":"render_layers"},
          "d":{"type":"denoise","input":"in"},
          "out":{"type":"composite","input":"d"})",
                                  input);
        require(denoised.rgba[3] == 0.5F, "compositor Denoise altered alpha");
    }
}

void cryptomatte_extracts_rank_coverage() {
    dcc::CryptoAccumulator crypto;
    crypto.object_names = {"", "Cube", "Sphere"};
    crypto.material_names = {"", "Red"};
    crypto.reset(4);
    for (std::size_t i = 0; i < 4; ++i) {
        crypto.add(i, 1, 1);
        crypto.add(i, 2, 1);
        crypto.add(i, 1, 1);
    }
    Inputs input{flat(2, 2, 0.F, 0.F, 0.F), {}, {}, {}};
    input.crypto = crypto.resolve(4);
    const auto matte = run(R"(
      "mask":{"type":"cryptomatte","selection":"Cube"},
      "out":{"type":"composite","input":"mask"})",
                           input);
    require(matte.rgba[0] == 0.5F && matte.rgba[3] == 1.F,
            "Cryptomatte selected a hard index instead of sample coverage");
    const auto empty = run(R"(
      "mask":{"type":"cryptomatte","selection":"absent"},
      "out":{"type":"composite","input":"mask"})",
                           input);
    require(empty.rgba[0] == 0.F, "unknown Cryptomatte name selected pixels");
}

// What the editor's node previews and a selected node's preview read.
void every_node_can_be_previewed() {
    Inputs in;
    in.combined = flat(8, 4, 0.25F, 0.5F, 1.F, 0.5F);
    const auto graph = dcc::composite::parse_graph(
        R"({"format": "formwright-compositor", "version": 1, "nodes": {
            "in": {"type": "render_layers"},
            "e": {"type": "exposure", "input": "in", "stops": 1},
            "out": {"type": "composite", "input": "e"}}})");
    const auto names = dcc::composite::node_names(graph);
    const auto all = dcc::composite::run_all(graph, in);
    require(all.size() == names.size(), "run_all gives one entry per node");
    const auto e = static_cast<std::size_t>(
        std::find(names.begin(), names.end(), "e") - names.begin());
    require(e < names.size() && !all[e].empty() &&
                near(at(all[e][0], 1, 1, 0), 0.25F, 1e-6F),
            "run_all gives a middle node's output");
    // The node's own output, before the graph's end.
    const auto shown = dcc::composite::run(graph, in, "e");
    require(near(at(shown, 1, 1, 0), 0.25F, 1e-6F), "run shows a named node");
    // "name:1" is a node's second output: Render Layers' alpha.
    const auto alpha = dcc::composite::run(graph, in, "in:1");
    require(near(at(alpha, 1, 1, 0), 0.5F, 1e-6F) &&
                near(at(alpha, 1, 1, 2), 0.5F, 1e-6F),
            "name:k shows a node's k-th output");
    const auto shrunk = dcc::composite::shrink(in, 4);
    require(shrunk.combined.width == 4 && shrunk.combined.height == 2 &&
                near(at(shrunk.combined, 1, 1, 1), 0.25F, 1e-6F),
            "shrink box-filters to the longer side");
}

int main() {
    every_node_can_be_previewed();
    group_image_defaults();
    cryptomatte_extracts_rank_coverage();
    groups_and_utilities();
    image_viewer_and_file_output();
    the_editor_can_write_a_graph();
    passes_reach_the_graph();
    bad_graphs_name_the_fault();
    nodes_do_what_they_say();
    std::cout << "composite tests passed\n";
    return 0;
}
