// GPU path tracer throughput on a real scene: milliseconds per sample at a
// fixed size, which is what every path-traced view waits on. Run by hand.
//
//   dcc_gpu_trace_bench PROJECT.andcc [width height samples]
//
// Frames the whole scene, lights it with its own lights and a grey sky, and
// times one-sample passes and batched passes on the hardware tracer (or the
// OpenGL walk where there is none).
#include "gpu_path_trace.hpp"
#include "path_trace_internal.hpp"

#include "dcc/path_trace.hpp"
#include "dcc/primitives.hpp"
#include "dcc/project.hpp"
#include "dcc/render_preferences.hpp"
#include "sdl_compat.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

namespace {
dcc::PreviewScene synthetic_scene() {
    dcc::PrimitiveParams params;
    params.radius = 1.F;
    params.rings = 48;
    params.segments = 96;
    auto mesh = dcc::build_primitive(dcc::PrimitiveKind::uv_sphere, params);
    dcc::PreviewScene scene;
    scene.vertices = std::move(mesh.vertices);
    scene.indices = std::move(mesh.indices);
    dcc::PreviewDraw draw;
    draw.index_count = static_cast<std::uint32_t>(scene.indices.size());
    draw.base_color = {0.6F, 0.3F, 0.1F};
    draw.roughness = 0.5F;
    scene.draws.push_back(draw);
    dcc::PreviewObject object;
    object.draw_count = 1;
    scene.objects.push_back(object);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 0.9F, 0.8F},
                            3.F,
                            {},
                            {-0.4F, -0.7F, -1.F}});
    return scene;
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::cerr << "usage: dcc_gpu_trace_bench PROJECT|--synthetic [w h "
                     "samples]\n";
        return 2;
    }
    const std::uint32_t width =
        argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[2])) : 1920;
    const std::uint32_t height =
        argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[3])) : 1080;
    const std::uint32_t samples =
        argc > 4 ? static_cast<std::uint32_t>(std::atoi(argv[4])) : 32;
    SDL_SetMainReady();
    if (!formwright_sdl::init_video())
        return 77;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    auto *window = formwright_sdl::create_window(
        "GPU trace bench", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    auto context = window ? SDL_GL_CreateContext(window) : nullptr;
    glewExperimental = GL_TRUE;
    if (context == nullptr || glewInit() != GLEW_OK)
        return 77;
    try {
        using Clock = std::chrono::steady_clock;
        auto t = Clock::now();
        dcc::PreviewScene scene;
        if (std::string(argv[1]) == "--synthetic") {
            scene = synthetic_scene();
        } else {
            auto loaded = dcc::load_project(argv[1]);
            if (!loaded.project.preview_scene)
                throw std::runtime_error("the project has no scene");
            scene = std::move(*loaded.project.preview_scene);
        }
        dcc::TraceSceneInput input;
        input.scene = &scene;
        input.environment = {1, 1, {0.5F, 0.5F, 0.5F}};
        const auto traced = dcc::build_trace_scene(input);
        std::cout << "scene: " << scene.indices.size() / 3 << " triangles, "
                  << scene.lights.size() << " lights, loaded and built in "
                  << std::chrono::duration<double>(Clock::now() - t).count()
                  << " s\n";
        std::cout << "hidden ray flags " << traced->hidden_ray_flags
                  << ", alpha " << traced->has_alpha << ", volumes "
                  << traced->has_volume << '\n';
        const char *local = SDL_getenv("LOCALAPPDATA");
        formwright_gpu::GpuTracer::set_pipeline_cache(
            std::filesystem::path(local ? local : ".") / "Formwright" /
            "rtx_pipeline.cache");
        formwright_gpu::GpuTracer tracer;
        std::string error;
        t = Clock::now();
        if (!tracer.init(error, true, false))
            throw std::runtime_error(error);
        std::cout << (tracer.hardware() ? "RTX: " : "OpenGL walk: ")
                  << tracer.hardware_note() << ", ready in "
                  << std::chrono::duration<double>(Clock::now() - t).count()
                  << " s\n";
        tracer.upload(*traced);
        std::cout << "backend after upload: "
                  << (tracer.hardware() ? "Vulkan" : "OpenGL") << '\n';
        std::cout << "handoff: "
                  << (tracer.asynchronous_hardware() ? "semaphores"
                                                     : "blocking")
                  << '\n';
        dcc::TraceSettings settings;
        dcc::copy_trace_controls(settings,
                                 dcc::RenderPreferences{}.light_paths);
        settings.width = width;
        settings.height = height;
        const auto camera = dcc::frame_trace_camera(
            *traced, static_cast<float>(width) / static_cast<float>(height));
        const auto run = [&](const char *name, std::uint32_t batch) {
            tracer.reset(width, height);
            tracer.passes(camera, settings, 16, 16, 2); // warm
            glFinish();
            tracer.reset(width, height);
            const auto start = Clock::now();
            std::uint32_t done = 0;
            while (done < samples) {
                const auto n = std::min(batch, samples - done);
                done += tracer.passes(camera, settings, 16, 16, n);
            }
            glFinish();
            const double ms =
                std::chrono::duration<double, std::milli>(Clock::now() - start)
                    .count();
            std::cout << name << ": " << ms / samples << " ms a sample ("
                      << width << "x" << height << ", " << samples
                      << " samples, "
                      << (static_cast<double>(width) * height * samples /
                          (ms * 1e3))
                      << " Mpaths/s)\n";
        };
        run("one per dispatch", 1);
        run("batched by 8", 8);
        // Where the time goes: the same at fewer bounces.
        for (const std::uint32_t bounces : {0U, 1U, 2U, 4U}) {
            settings.max_bounces = bounces;
            const std::string name = std::to_string(bounces) + " bounces";
            run(name.c_str(), 8);
        }
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
