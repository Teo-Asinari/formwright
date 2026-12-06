#pragma once

#include "dcc/core.hpp"
#include "dcc/preview_io.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace dcc {

// Visible scene lights in outliner order, transformed to world space. The
// same visibility mode as the meshes applies to lights and their ancestors.
// The list is capped to the real-time shader's eight uniform light slots.
[[nodiscard]] std::vector<PreviewLight> realtime_scene_lights(
    const PreviewScene &scene, bool render_visibility,
    std::span<const std::array<float, 16>> object_models = {},
    std::span<const char> deleted = {});

// CPU side of the real-time PBR viewport: the analytic environment probe, the
// GGX prefilter chain built from it, and the directional shadow fit.
//
// All of it is pure so the parts that decide what the GPU sees can be checked
// without a graphics context. The shader only consumes the results: nine SH
// coefficients, a mip chain, a BRDF table (dcc/ibl.hpp) and one matrix.

// The probe frame is dcc::sh9_project_equirect's frame: row 0 is the +Z pole,
// theta measured from +Z, phi sweeping +X toward +Y. The viewport's world is
// Y-up, so probe +Z is world +Y and probe +Y is world -Z. Keeping the two
// frames explicit is what stops the sky from ending up on its side.
[[nodiscard]] Vec3 world_to_probe(Vec3 world) noexcept;
[[nodiscard]] Vec3 probe_to_world(Vec3 probe) noexcept;

// Direction of an equirect texel centre, in the probe frame.
[[nodiscard]] Vec3 equirect_direction(std::uint32_t x, std::uint32_t y,
                                      std::uint32_t width,
                                      std::uint32_t height) noexcept;

// Analytic studio sky. No .hdr file ships with the repo, so the environment is
// generated: a zenith-to-horizon gradient, a darker ground half that still
// bounces light back up, and one sun disc that gives specular something to
// reflect. Directions are world space (Y up).
struct SkyParams {
    Vec3 zenith{0.11F, 0.18F, 0.34F};
    Vec3 horizon{0.62F, 0.66F, 0.74F};
    Vec3 ground{0.15F, 0.14F, 0.13F};
    Vec3 sun_color{1.0F, 0.95F, 0.86F};
    Vec3 sun_direction{0.38F, 0.72F, 0.58F}; // toward the sun
    float sun_intensity{240.0F};
    float sun_angular_radius{0.075F}; // radians, a soft-edged disc
    float exposure{1.0F};
};

// Tightly packed RGB float equirect, `height` rows of `width` texels, in the
// probe frame described above.
[[nodiscard]] std::vector<float>
build_procedural_env(std::uint32_t width, std::uint32_t height,
                     const SkyParams &params = {});

// Perceptual roughness the prefilter chain assigns to mip `level`. Level 0 is
// the mirror level, the last level is fully rough.
[[nodiscard]] float prefilter_roughness(std::uint32_t level,
                                        std::uint32_t levels) noexcept;

// Bilinear equirect fetch in the probe frame. Longitude wraps, latitude
// clamps.
[[nodiscard]] Vec3 sample_equirect(const float *rgb, std::uint32_t width,
                                   std::uint32_t height,
                                   Vec3 direction) noexcept;

// One GGX-prefiltered mip, importance sampled from the full-resolution source.
// N = V = R is the usual split-sum simplification; it is what makes a single
// equirect chain enough for the specular lobe.
[[nodiscard]] std::vector<float>
prefilter_env_level(const float *rgb, std::uint32_t width,
                    std::uint32_t height, std::uint32_t out_width,
                    std::uint32_t out_height, float roughness,
                    std::uint32_t samples = 64);

// Orthographic light matrix covering a world-space AABB, column-major so it
// can go straight to glUniformMatrix4fv with transpose = GL_FALSE. `direction`
// is the direction the light travels, matching PreviewLight::direction.
struct ShadowFit {
    std::array<float, 16> view_projection{};
    bool valid{};
};
[[nodiscard]] ShadowFit fit_directional_shadow(Vec3 direction, Vec3 lo,
                                               Vec3 hi,
                                               float padding = 0.05F) noexcept;

// What a cached shadow map depends on. The user's real scene is millions of
// triangles, so the map is only re-rendered when one of these actually moves;
// `transform_revision` is bumped whenever matrices or geometry are rebuilt;
// `visibility_hash` also refreshes shadows when an occluder is hidden.
struct ShadowCacheKey {
    Vec3 direction{};
    Vec3 lo{};
    Vec3 hi{};
    std::uint64_t transform_revision{};
    std::uint32_t resolution{};
    std::uint64_t visibility_hash{};
    bool operator==(const ShadowCacheKey &) const noexcept = default;
};
[[nodiscard]] bool shadow_cache_stale(const ShadowCacheKey &cached,
                                      const ShadowCacheKey &current) noexcept;

} // namespace dcc
