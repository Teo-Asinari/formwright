#pragma once

#include "dcc/path_trace.hpp"

#include <cmath>
#include <stdexcept>

// A sparse HDR sky must survive the tracer at exactly camera resolution,
// with correct row order, exposure, coverage and transparent-film behavior.
template <class Render> void camera_background_cases(Render render) {
    dcc::PreviewScene scene;
    dcc::TraceSceneInput input;
    input.scene = &scene;
    input.environment = {1, 1, {0.2F, 0.3F, 0.4F}};
    const auto traced = dcc::build_trace_scene(input);
    dcc::TraceSettings settings;
    settings.width = 9;
    settings.height = 7;
    settings.show_environment = true;
    settings.env_exposure = 2.F;
    auto sky = std::make_shared<dcc::TraceEnvironment>();
    sky->width = settings.width;
    sky->height = settings.height;
    sky->rgb.assign(settings.width * settings.height * 3, 0.F);
    sky->rgb[3] = 20.F;                  // one red star on the top row
    sky->rgb[(6 * 9 + 7) * 3 + 2] = 4.F; // blue, near the bottom
    settings.camera_background = sky;
    const auto film = render(*traced, settings);
    for (std::size_t i = 0; i < sky->rgb.size() / 3; ++i) {
        for (std::size_t c = 0; c < 3; ++c)
            if (std::abs(film.rgba[i * 4 + c] / float(film.samples) -
                         sky->rgb[i * 3 + c] * 2.F) > 1e-5F)
                throw std::runtime_error(
                    "camera sky was blurred, flipped or tone mapped");
        if (film.rgba[i * 4 + 3] != float(film.samples))
            throw std::runtime_error("camera sky lost coverage");
    }
    if (auto denoised = dcc::denoise_trace_film_oidn(film))
        for (std::size_t i = 0; i < film.rgba.size(); ++i)
            if (std::abs((*denoised)[i] - film.rgba[i] / float(film.samples)) >
                1e-5F)
                throw std::runtime_error("OIDN erased the camera sky's stars");
    settings.show_environment = false;
    const auto transparent = render(*traced, settings);
    for (float value : transparent.rgba)
        if (value != 0.F)
            throw std::runtime_error("camera sky ignored transparent film");
    settings.show_environment = true;
    settings.camera_background.reset();
    const auto plain = render(*traced, settings);
    if (std::abs(plain.rgba[0] / float(plain.samples) - 0.4F) > 1e-5F)
        throw std::runtime_error(
            "removing camera sky did not restore environment");
    // A mirror must keep sampling the lighting environment rather than the
    // camera image. Cover the whole camera view with a reflective plane.
    scene.vertices = {{{-10.F, -10.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 0.F},
                      {{10.F, -10.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 0.F},
                      {{10.F, 10.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 1.F},
                      {{-10.F, 10.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 1.F}};
    scene.indices = {0, 1, 2, 0, 2, 3};
    dcc::PreviewDraw mirror;
    mirror.index_count = 6;
    mirror.base_color = {1.F, 1.F, 1.F};
    mirror.metallic = 1.F;
    mirror.roughness = 0.02F;
    scene.draws.push_back(mirror);
    dcc::PreviewObject object;
    object.name = "Mirror";
    object.draw_count = 1;
    scene.objects.push_back(object);
    const auto reflected = dcc::build_trace_scene(input);
    const auto regular = render(*reflected, settings);
    settings.camera_background = sky;
    const auto with_sky = render(*reflected, settings);
    if (regular.rgba != with_sky.rgba)
        throw std::runtime_error("camera sky changed reflections or lighting");
    sky->height = 8;
    settings.camera_background = sky;
    bool rejected = false;
    try {
        (void)render(*traced, settings);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    if (!rejected)
        throw std::runtime_error("invalid camera sky size was accepted");
}
