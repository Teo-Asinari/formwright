#pragma once
#include "path_control_cases.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

inline void adaptive_require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
inline void adaptive_coverage(const dcc::TraceFilm &film) {
    const auto passes = dcc::trace_film_passes(film, {});
    adaptive_require(passes.crypto.size() == 2,
                     "Adaptive Cryptomatte missing");
    for (std::size_t i = 0; i < film.rgba.size() / 4; ++i) {
        const float count =
            static_cast<float>(dcc::trace_pixel_samples(film, i));
        const float cover = film.rgba[i * 4 + 3] / count;
        adaptive_require(std::abs(passes.combined[i * 4 + 3] - cover) < 1e-6F,
                         "Adaptive coverage misnormalized");
        adaptive_require(
            std::abs(passes.crypto[0].ranks[0][i * 4 + 1] - cover) < 1e-6F,
            "Adaptive Cryptomatte coverage misnormalized");
        adaptive_require(std::abs(passes.emission[i * 4 + 2] -
                                  film.rgba[i * 4 + 2] / count) < 1e-5F,
                         "Adaptive emission pass misnormalized");
    }
}
template <class Render> void adaptive_sampling_cases(Render render) {
    dcc::TraceSettings s;
    s.width = s.height = 8;
    s.max_bounces = 0;
    s.adaptive_sampling = true;
    s.adaptive_min_samples = 16;
    s.noise_threshold = 0.01F;
    dcc::PreviewDraw glow;
    glow.base_color = {1, 1, 1};
    glow.bsdf.specular_level = 0;
    glow.bsdf.emission_color = {0.2F, 0.4F, 0.8F};
    dcc::PreviewScene scene;
    path_quad(scene, 0, glow);
    auto film = render(scene, s, 128);
    adaptive_require(dcc::trace_sampling_done(film) && film.samples == 24,
                     "Constant adaptive image did not stop after minimum and "
                     "repeated checks");
    adaptive_require(std::all_of(film.sampling.counts.begin(),
                                 film.sampling.counts.end(),
                                 [](auto n) { return n == 24; }),
                     "Constant adaptive sample counts differ");
    adaptive_coverage(film);
    // Constant empty pixels on the left; stochastic alpha on the right.
    // The neighbourhood guard also keeps a border of left pixels active.
    scene.draws[0].bsdf.alpha_mode = dcc::AlphaMode::blend;
    scene.draws[0].bsdf.alpha = 0.5F;
    scene.vertices[0].position.x = scene.vertices[3].position.x = 0;
    film = render(scene, s, 128);
    adaptive_require(!dcc::trace_sampling_done(film) && film.samples == 128,
                     "Noisy coverage stopped before the hard budget");
    const auto [lo, hi] = std::minmax_element(film.sampling.counts.begin(),
                                              film.sampling.counts.end());
    adaptive_require(*lo == 24 && *hi == 128,
                     "Adaptive fixture did not produce unequal counts");
    const auto rays =
        std::accumulate(film.sampling.counts.begin(),
                        film.sampling.counts.end(), std::uint64_t{0});
    adaptive_require(
        rays * 5U < 64U * 128U * 4U,
        "Adaptive fixture did not save at least 20% of camera samples");
    adaptive_coverage(film);
    s.adaptive_sampling = false;
    const auto uniform = render(scene, s, 128);
    const auto a = dcc::trace_film_passes(film, {}),
               b = dcc::trace_film_passes(uniform, {});
    for (std::size_t i = 0; i < a.combined.size(); ++i)
        adaptive_require(
            std::abs(a.combined[i] - b.combined[i]) < 1e-5F,
            "Adaptive skipping changed the still-active pixels' samples");
}
