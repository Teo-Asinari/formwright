#pragma once
#include "dcc/color_management.hpp"
#include "dcc/render_output.hpp"
#include <algorithm>
#include <array>

namespace dcc {
struct TraceLimitInfo {
    const char *key, *label;
    std::uint32_t TraceSettings::*member;
    std::uint32_t maximum;
};
inline constexpr std::array<TraceLimitInfo, 5> kTraceLimits{
    {{"total", "Total bounces", &TraceSettings::max_bounces, 64},
     {"diffuse", "Diffuse bounces", &TraceSettings::diffuse_bounces, 64},
     {"glossy", "Glossy bounces", &TraceSettings::glossy_bounces, 64},
     {"transmission", "Transmission bounces",
      &TraceSettings::transmission_bounces, 64},
     {"transparent", "Transparent bounces",
      &TraceSettings::transparent_bounces, 1024}}};
inline void copy_trace_controls(TraceSettings &dest,
                                const TraceSettings &src) {
    for (const auto &limit : kTraceLimits)
        dest.*limit.member = src.*limit.member;
    dest.volume_bounces = src.volume_bounces;
    dest.light_tree = src.light_tree;
    dest.emission_sampling = src.emission_sampling;
    dest.adaptive_sampling = src.adaptive_sampling;
    dest.noise_threshold = src.noise_threshold;
    dest.adaptive_min_samples = src.adaptive_min_samples;
}
inline bool equal_trace_controls(const TraceSettings &a,
                                 const TraceSettings &b) {
    return a.volume_bounces == b.volume_bounces &&
           a.light_tree == b.light_tree &&
           a.emission_sampling == b.emission_sampling &&
           a.adaptive_sampling == b.adaptive_sampling &&
           a.noise_threshold == b.noise_threshold &&
           a.adaptive_min_samples == b.adaptive_min_samples &&
           std::all_of(kTraceLimits.begin(), kTraceLimits.end(),
                       [&](const auto &limit) {
                           return a.*limit.member == b.*limit.member;
                       });
}

// Resolution: Auto=0, divisors 1..4, or an aspect-preserving 1080p cap=5.
struct ViewportTracePreferences {
    TraceToneMap tone_map{TraceToneMap::agx};
    TraceDenoiser denoiser{TraceDenoiser::off};
    float exposure{}, denoise_strength{1.F};
    std::uint32_t samples{10};
    int resolution{5};
    bool gpu{true};
};
void validate_viewport_trace_preferences(const ViewportTracePreferences &);
[[nodiscard]] std::array<std::uint32_t, 2>
viewport_trace_extent(int width, int height, int resolution, int auto_divisor,
                      bool navigating = false);

struct RenderPreferences {
    RenderFormat format{RenderFormat::png8};
    bool transparent{true};
    bool passes{}, cryptomatte{};
    ColorSettings color;
    TraceSettings light_paths;
    ViewportTracePreferences viewport;
};
// Beside the project as <project>.render.json. OCIO paths resolve relative
// to this document; validation of the compiled transform is the caller's.
[[nodiscard]] RenderPreferences
load_render_preferences(const std::filesystem::path &path);
void save_render_preferences(const std::filesystem::path &path,
                             const RenderPreferences &settings);
} // namespace dcc
