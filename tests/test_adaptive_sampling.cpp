#include "adaptive_sampling_cases.hpp"
#include <iostream>

void chroma_changes_stay_active() {
    auto film = dcc::make_trace_film(1, 1);
    dcc::TraceSettings settings;
    settings.adaptive_sampling = true;
    settings.adaptive_min_samples = 16;
    for (unsigned sample = 0; sample < 32; ++sample) {
        const unsigned channel = (sample / 8) % 2;
        film.rgba[channel] += channel == 0 ? 1.F / 0.2126F : 1.F / 0.7152F;
        film.rgba[3] += 1;
        film.features[7] += 1;
        ++film.samples;
        dcc::advance_trace_sampling(film.sampling, 1);
        dcc::check_trace_sampling(film.sampling, film, settings);
    }
    adaptive_require(!dcc::trace_sampling_done(film),
                     "Equal-luminance chroma changes settled prematurely");
}

int main() {
    try {
        chroma_changes_stay_active();
        adaptive_sampling_cases([](const auto &scene, const auto &settings,
                                   unsigned limit) {
            dcc::TraceSceneInput input;
            input.scene = &scene;
            input.environment = {1, 1, {0, 0, 0}};
            const auto traced = dcc::build_trace_scene(input);
            auto film =
                dcc::make_trace_film(settings.width, settings.height, true);
            dcc::enable_trace_crypto(film, *traced);
            for (unsigned i = 0; i < limit && !dcc::trace_sampling_done(film);
                 ++i)
                (void)dcc::trace_sample_pass(*traced, control_camera(),
                                             settings, film);
            return film;
        });
        dcc::PreviewScene scene;
        dcc::TraceSceneInput input;
        input.scene = &scene;
        const auto traced = dcc::build_trace_scene(input);
        dcc::TraceSettings settings;
        settings.width = settings.height = 8;
        settings.adaptive_sampling = true;
        auto film = dcc::make_trace_film(8, 8);
        const std::atomic<bool> cancel{true};
        adaptive_require(!dcc::trace_sample_pass(*traced, control_camera(),
                                                 settings, film, &cancel) &&
                             film.samples == 0 && film.sampling.counts.empty(),
                         "Cancelled adaptive pass mutated state");
        (void)dcc::trace_sample_pass(*traced, control_camera(), settings,
                                     film);
        const auto before = film;
        adaptive_require(
            dcc::trace_film_passes(film, {}).crypto.empty(),
            "Adaptive film without Cryptomatte failed to resolve");
        adaptive_require(!dcc::trace_sample_pass(*traced, control_camera(),
                                                 settings, film, &cancel) &&
                             film.rgba == before.rgba &&
                             film.samples == before.samples &&
                             film.sampling.counts == before.sampling.counts &&
                             film.sampling.active == before.sampling.active,
                         "Cancelled adaptive continuation mutated state");
        std::cout << "adaptive sampling passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
