#include "dcc/path_trace.hpp"
#include <algorithm>
#include <cmath>

namespace dcc {
void advance_trace_sampling(TraceSampling &state, std::size_t pixels) {
    if (state.counts.empty()) {
        state.counts.assign(pixels, 0);
        state.active.assign(pixels, 1);
        state.stable.assign(pixels, 0);
        state.previous.assign(pixels, {});
        state.active_pixels = static_cast<std::uint32_t>(pixels);
    }
    for (std::size_t i = 0; i < pixels; ++i)
        if (state.active[i])
            ++state.counts[i];
}

namespace {
bool settled(const TraceSampling &state, const TraceFilm &film,
             const TraceSettings &settings, std::size_t i) {
    const auto count = state.counts[i];
    if (count < settings.adaptive_min_samples)
        return false;
    const double inv = 1.0 / count;
    const auto *c = &film.rgba[i * 4];
    const double lum = (0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]) * inv;
    const double square = film.features[i * kTraceFeatureCount + 7] * inv;
    const double tolerance =
        settings.noise_threshold * std::max(0.1, std::abs(lum));
    const double error =
        std::sqrt(std::max(square - lum * lum, 0.0) / (count - 1));
    const double alpha = std::clamp(c[3] * inv, 0.0, 1.0);
    const double coverage_error = std::sqrt(alpha * (1 - alpha) / (count - 1));
    if (!std::isfinite(error) || error > tolerance ||
        coverage_error > settings.noise_threshold)
        return false;
    // Luminance alone can miss changes of hue at equal brightness. Also
    // compare the latest eight-sample batch with the running RGB estimate.
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const double mean = c[channel] * inv;
        const double batch = (c[channel] - state.previous[i][channel]) / 8.0;
        const double drift = std::abs(batch - mean) * std::sqrt(8.0 / count);
        if (!std::isfinite(drift) ||
            drift > settings.noise_threshold * std::max(0.1, std::abs(mean)))
            return false;
    }
    return true;
}

bool neighbours_settled(std::span<const std::uint8_t> candidates,
                        std::uint32_t width, std::uint32_t height,
                        std::size_t i) {
    const int x = static_cast<int>(i % width), y = static_cast<int>(i / width);
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int qx = x + dx, qy = y + dy;
            if (qx >= 0 && qy >= 0 && qx < static_cast<int>(width) &&
                qy < static_cast<int>(height) &&
                !candidates[static_cast<std::size_t>(qy) * width +
                            static_cast<std::size_t>(qx)])
                return false;
        }
    return true;
}
} // namespace

void check_trace_sampling(TraceSampling &state, const TraceFilm &film,
                          const TraceSettings &settings) {
    if (film.samples % 8 != 0 || state.counts.empty() ||
        film.samples + 8 < settings.adaptive_min_samples)
        return;
    std::vector<std::uint8_t> candidates(state.counts.size());
    for (std::size_t i = 0; i < candidates.size(); ++i)
        candidates[i] = !state.active[i] || settled(state, film, settings, i);
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (!state.active[i])
            continue;
        state.stable[i] =
            neighbours_settled(candidates, film.width, film.height, i)
                ? static_cast<std::uint8_t>(state.stable[i] + 1)
                : 0;
        if (state.stable[i] >= 2) {
            state.active[i] = 0;
            --state.active_pixels;
        }
        std::copy_n(&film.rgba[i * 4], 4, state.previous[i].begin());
    }
}
} // namespace dcc
