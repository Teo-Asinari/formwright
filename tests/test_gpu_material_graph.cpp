// The GPU material evaluator against the CPU one: every node, and every
// shipped material, must agree to float rounding.
#include "dcc/gpu_material_graph.hpp"
#include "sdl_compat.hpp"

#include <GL/glew.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}

// Mean and 99th-percentile absolute difference. A handful of texels may
// legitimately flip -- a threshold or a nearest-cell choice that rounding
// puts on the other side -- so the tail is bounded, not the maximum.
struct Difference {
    double mean{}, p99{};
};
Difference compare(const dcc::GraphImage &cpu, const dcc::GraphImage &gpu) {
    require(cpu.width == gpu.width && cpu.channels == gpu.channels,
            "shape differs");
    std::vector<double> d(cpu.pixels.size());
    double total = 0;
    for (std::size_t i = 0; i < d.size(); ++i) {
        d[i] = std::abs(static_cast<double>(cpu.pixels[i]) - gpu.pixels[i]);
        total += d[i];
    }
    std::ranges::sort(d);
    return {
        total / static_cast<double>(d.size()),
        d[static_cast<std::size_t>(static_cast<double>(d.size() - 1) * 0.99)]};
}

void check(const dcc::MaterialGraph &graph, std::uint32_t size,
           const dcc::GraphInputs &inputs, dcc::GpuMaterialGraph &gpu,
           const std::string &what) {
    const auto cpu_images = dcc::render_material_graph(graph, size, inputs);
    auto gpu_images = gpu.render(graph, size, inputs);
    for (const auto &[name, image] : cpu_images) {
        const auto diff =
            compare(image, dcc::GpuMaterialGraph::read(gpu_images.at(name)));
        if (diff.mean > 2e-3 || diff.p99 > 2e-2)
            throw std::runtime_error(what + " / " + name + ": mean " +
                                     std::to_string(diff.mean) + ", p99 " +
                                     std::to_string(diff.p99));
    }
    gpu.release(gpu_images);
}

void every_node(dcc::GpuMaterialGraph &gpu) {
    const auto preview = dcc::material_preview_inputs(32);
    for (const auto &spec : dcc::material_node_catalog()) {
        dcc::MaterialGraph graph;
        const auto noise = graph.add("perlin_noise", {{"scale", 3.F}});
        const auto colour =
            graph.add("gradient_map",
                      {{"stops", std::vector<float>{0.F, 0.1F, 0.3F, 0.8F, 1.F,
                                                    0.9F, 0.6F, 0.2F}}},
                      {{"input", noise}});
        std::map<std::string, std::string> inputs;
        for (const auto &port : spec.inputs)
            inputs[port] = port == "gradient" || port == "slope" ||
                                   port == "mask" || port == "intensity_map"
                               ? noise
                               : colour;
        std::map<std::string, dcc::GraphValue> params;
        if (spec.type == "input")
            params["name"] = std::string("curvature");
        graph.output("out", graph.add(spec.type, params, inputs));
        check(graph, 64, preview, gpu, spec.type);
    }
    // Choices that the defaults above never reach.
    for (const char *mode : {"f2", "f2_f1", "value", "edges"}) {
        dcc::MaterialGraph g;
        g.output("out", g.add("cells", {{"mode", std::string(mode)}}));
        check(g, 64, {}, gpu, std::string("cells ") + mode);
    }
    for (const auto &mode :
         dcc::find_material_node_spec("blend")->params[0].choices) {
        dcc::MaterialGraph g;
        const auto a = g.add("perlin_noise", {{"seed", 1.F}});
        const auto b = g.add("perlin_noise", {{"seed", 2.F}});
        g.output("out",
                 g.add("blend", {{"mode", mode}, {"opacity", 0.7F}},
                       {{"foreground", a}, {"background", b}, {"mask", a}}));
        check(g, 64, {}, gpu, "blend " + mode);
    }
    for (const char *op :
         {"add", "subtract", "multiply", "divide", "min", "max", "pow"}) {
        dcc::MaterialGraph g;
        const auto a = g.add("perlin_noise", {{"seed", 1.F}});
        g.output("out",
                 g.add("math", {{"op", std::string(op)}, {"value", 0.6F}},
                       {{"a", a}}));
        check(g, 64, {}, gpu, std::string("math ") + op);
    }
    // Colours the gradient map really produces, so the match is not empty.
    {
        dcc::MaterialGraph g;
        const auto noise = g.add("perlin_noise", {{"scale", 3.F}});
        const auto colour =
            g.add("gradient_map",
                  {{"stops", std::vector<float>{0.F, 0.1F, 0.3F, 0.8F, 1.F,
                                                0.9F, 0.6F, 0.2F}}},
                  {{"input", noise}});
        g.output("out",
                 g.add("color_match",
                       {{"colors", std::vector<float>{0.5F, 0.45F, 0.5F, 0.1F,
                                                      0.3F, 0.8F}},
                        {"tolerance", 0.08F},
                        {"softness", 0.1F}},
                       {{"input", colour}}));
        check(g, 64, {}, gpu, "color_match");
    }
}

void examples(dcc::GpuMaterialGraph &gpu, const std::filesystem::path &dir) {
    for (const auto &entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".json")
            continue;
        std::ifstream file(entry.path(), std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        const auto graph = dcc::material_graph_from_json(text.str());
        check(graph, 128, dcc::material_preview_inputs(128), gpu,
              entry.path().filename().string());
    }
}

void timing(dcc::GpuMaterialGraph &gpu, const std::filesystem::path &dir) {
    std::ifstream file(dir / "brick_wall.json", std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    const auto graph = dcc::material_graph_from_json(text.str());
    auto warm = gpu.render(graph, 64);
    gpu.release(warm);
    glFinish();
    const auto start = std::chrono::steady_clock::now();
    auto images = gpu.render(graph, 2048);
    glFinish();
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    gpu.release(images);
    const auto cpu_start = std::chrono::steady_clock::now();
    static_cast<void>(dcc::render_material_graph(graph, 2048));
    const auto cpu_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - cpu_start)
                            .count();
    std::cout << "brick_wall at 2048: GPU " << ms << " ms, CPU " << cpu_ms
              << " ms ("
              << reinterpret_cast<const char *>(glGetString(GL_RENDERER))
              << ")\n";
}

} // namespace

int main(int argc, char **argv) {
    SDL_SetMainReady();
    if (argc < 2) {
        std::cerr << "usage: dcc_gpu_material_tests MATERIAL_DIR\n";
        return 2;
    }
    if (!formwright_sdl::init_video()) {
        std::cout << "SKIP: " << SDL_GetError() << '\n';
        return 77;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    auto *window = formwright_sdl::create_window(
        "material GPU test", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    auto context = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!context) {
        std::cout << "SKIP: " << SDL_GetError() << '\n';
        if (window)
            SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    glewExperimental = GL_TRUE;
    if (glewInit() != GLEW_OK || !GLEW_VERSION_3_3 ||
        glCreateShader == nullptr) {
        std::cout << "SKIP: no OpenGL 3.3\n";
        SDL_GL_DeleteContext(context);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    while (glGetError() != GL_NO_ERROR) {
    }
    int result = 0;
    try {
        dcc::GpuMaterialGraph gpu;
        every_node(gpu);
        examples(gpu, argv[1]);
        timing(gpu, argv[1]);
        require(glGetError() == GL_NO_ERROR, "OpenGL error");
        std::cout << "GPU material graph matches the CPU\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
