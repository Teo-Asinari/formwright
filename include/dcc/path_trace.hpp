#pragma once
// Offline path tracer over the display snapshot.
//
// It renders what Rendered shading shows -- the same geometry, metallic/
// roughness materials, painted channel maps, lights and procedural sky -- but
// with global illumination, soft environment shadows, random-walk subsurface
// scattering and emissive surfaces. It is CPU only and has no GPU or window
// dependency, so it runs identically in the viewport and in automation.
//
// Ownership: build_trace_scene copies everything it needs out of the
// PreviewScene, so the result is immutable and may be traced from a
// background thread while the viewport keeps editing its own scene.

#include "dcc/cryptomatte.hpp"
#include "dcc/preview_io.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace dcc {

class ColorProcessor;

// The six preview channels, then subsurface, which has no PreviewDraw slot
// and so only arrives through TraceDrawMaps; then the painted subchannels,
// which arrive the same way: emission strength (red, 0..1 of
// kTraceEmissionStrengthRange), subsurface radius (a colour, each component
// a share of the scale) and subsurface scale (red, 0..1 of
// kTraceSubsurfaceScaleRange). Radius times scale is the mean free path;
// with only one of the two painted the other comes from the material's
// radius, split the same way (its largest component is the scale).
inline constexpr std::size_t kTraceChannelCount = 10;
inline constexpr std::size_t kTraceSubsurface = 6;
inline constexpr std::size_t kTraceEmissionStrength = 7;
inline constexpr std::size_t kTraceSubsurfaceRadius = 8;
inline constexpr std::size_t kTraceSubsurfaceScale = 9;
inline constexpr float kTraceEmissionStrengthRange = 10.F;
inline constexpr float kTraceSubsurfaceScaleRange = 1.F;

// Per-draw map replacements, for data the PreviewScene does not carry: a live
// paint session's targets, or a painted subsurface channel. A null entry
// keeps the draw's own map. The pointed-to textures are copied.
struct TraceDrawMaps {
    std::uint32_t draw{};
    std::array<const PreviewTexture *, kTraceChannelCount> maps{};
};

// A probe-frame equirect (see realtime_render.hpp), tightly packed RGB.
struct TraceEnvironment {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<float> rgb;
};

struct TraceSceneInput {
    const PreviewScene *scene{};
    // Column-major object matrices, one per object. Empty means identity.
    std::span<const std::array<float, 16>> object_models;
    // Nonzero hides an object and its children, e.g. a journalled delete.
    // Empty hides nothing beyond each object's own hide_render.
    std::span<const std::uint8_t> object_hidden;
    std::span<const TraceDrawMaps> overrides;
    TraceEnvironment environment;
    // What camera rays that miss everything see, when it is not the
    // environment that lights the scene (a world graph's Light Path tells
    // them apart): empty, or the environment's size.
    TraceEnvironment background;
    // Uniform radiance added to the environment, as Rendered shading's
    // ambient term does.
    Vec3 ambient{};
};

class TraceScene;

// Throws std::invalid_argument for a null scene, out-of-range indices, or
// matrix/hidden spans whose size is neither zero nor the object count.
[[nodiscard]] std::shared_ptr<const TraceScene>
build_trace_scene(const TraceSceneInput &input);

struct TraceSceneStats {
    std::uint32_t triangles{};
    std::uint32_t lights{};
    std::uint32_t textures{};
    Vec3 lo{};
    Vec3 hi{};
};
[[nodiscard]] TraceSceneStats trace_scene_stats(const TraceScene &scene);

struct TraceCamera {
    Vec3 position{0.F, 0.F, 5.F};
    Vec3 forward{0.F, 0.F, -1.F};
    Vec3 up{0.F, 1.F, 0.F};
    float vertical_fov{0.9F}; // full angle, radians
    bool orthographic{};
    float orthographic_half_height{1.F};
    // Depth of field, a thin lens focused on the plane `focus_distance`
    // ahead (scene units); an f-stop of 0 is a pinhole. `unit_meters` is a
    // scene unit's length in metres, which the aperture is measured in.
    float fstop{};
    float focus_distance{10.F};
    float unit_meters{1.F};
    // The aperture's shape (PreviewCamera): round below 3 blades, else a
    // regular polygon turned by `blade_rotation`; `aperture_ratio` divides
    // its width, as Cycles' anamorphic bokeh does.
    std::uint32_t blades{};
    float blade_rotation{};
    float aperture_ratio{1.F};
};

// Focuses `camera` on `target`: the distance to it along the view, as
// Cycles takes a focus object's. Unchanged for a point at the camera.
void focus_trace_camera(TraceCamera &camera, Vec3 target);
// Where object `object`'s origin is under `model` (its world matrix in the
// viewport; its rest matrix alone when null).
[[nodiscard]] Vec3 preview_object_origin(const PreviewScene &scene,
                                         std::size_t object,
                                         const std::array<float, 16> *model);

// A preview camera, optionally moved by its object's matrix. `unit_meters`
// is the scene's PreviewScene::unit_scale: its imports are in metres.
[[nodiscard]] TraceCamera
trace_camera_from_preview(const PreviewCamera &camera,
                          const std::array<float, 16> *model = nullptr,
                          float unit_meters = 1.F);
// The lens radius in scene units for a frame of `aspect` (width over
// height), as Blender sizes it: a perspective camera's focal length, from a
// 36 mm sensor across the frame's longer side, over twice the f-stop; an
// orthographic camera's is a metre over twice the f-stop. 0 for a pinhole.
[[nodiscard]] float trace_aperture_radius(const TraceCamera &camera,
                                          float aspect);
// A three-quarter view that fits the scene's bounds.
[[nodiscard]] TraceCamera frame_trace_camera(const TraceScene &scene,
                                             float aspect);

struct TraceSettings {
    std::uint32_t width{640};
    std::uint32_t height{360};
    // Optional scene-linear RGB image, top row first, at width/height.
    // Primary misses read this camera-resolution sky; lighting and secondary
    // rays still read the environment. Immutable during a render.
    std::shared_ptr<const TraceEnvironment> camera_background;
    // Scattering events; zero keeps camera emission and direct lighting.
    std::uint32_t max_bounces{8};
    std::uint32_t diffuse_bounces{8}, glossy_bounces{8},
        transmission_bounces{8};
    // Alpha passthroughs are separate from scattering and visibility skips.
    std::uint32_t transparent_bounces{64};
    // Scattering inside volumes that continues the path. 0 (Cycles'
    // default) is single scattering: direct light at each scattering point.
    std::uint32_t volume_bounces{0};
    bool adaptive_sampling{};
    float noise_threshold{0.01F};
    std::uint32_t adaptive_min_samples{64};
    // Scales environment, ambient and emission, as env_exposure does in
    // Rendered shading. Scene lights are not scaled.
    float env_exposure{1.F};
    // Multiplies emissive maps, whose texels stop at 1.
    float emission_strength{1.F};
    // Emissive surfaces are also sampled as lights, as Cycles' Emission
    // Sampling does: each shading point draws one emissive triangle by
    // power. Off, only rays that happen to meet them find their light.
    bool emission_sampling{true};
    // Lights with a position and sampled emitters are chosen one per
    // shading point by the light tree, as Cycles chooses them; off, every
    // light is sampled at every point and emitters by power alone.
    bool light_tree{true};
    // Camera rays that miss show the sky instead of transparency.
    bool show_environment{};
    // Multiplies every material's subsurface radius (Render Settings).
    float subsurface_scale{1.F};
    // Tangent-space slope per unit of height difference across one texel.
    float height_strength{12.F};
    // Largest luminance one indirect sample may add; 0 disables the clamp.
    float indirect_clamp{16.F};
    // How far the Ambient Occlusion pass looks for occluders, scene units
    // (Blender's world AO distance).
    float ao_distance{10.F};
};

// Reject unsupported limits before a render mutates its film or GPU state.
void validate_trace_limits(const TraceSettings &settings);

// Linear radiance sums and coverage, top row first, four floats per pixel,
// plus the sums the denoiser is guided by: first-hit albedo (3), shading
// normal (3), hit distance (1) and squared luminance (1) per pixel.
inline constexpr std::size_t kTraceFeatureCount = 8;
// The render passes Blender's compositor is given, summed per pixel when a
// film is made with them (kTraceAovCount floats, seven RGBA groups):
// emission and AO; diffuse direct and the object index; diffuse indirect
// and the material index; glossy direct; glossy indirect; diffuse colour;
// glossy colour. Light is split at the first hit, diffuse being the
// diffuse, sheen and subsurface lobes and glossy the specular, coat and
// transmission ones; the indices are the first sample's alone.
inline constexpr std::size_t kTraceAovCount = 28;
struct TraceSampling {
    // Empty for uniform sampling. Counts and masks use the film's row order.
    std::vector<std::uint32_t> counts, active;
    std::vector<std::uint8_t> stable;
    std::vector<std::array<float, 4>> previous;
    std::uint32_t active_pixels{};
};
struct TraceFilm {
    std::uint32_t width{};
    std::uint32_t height{};
    // Completed passes; use trace_pixel_samples for actual pixel counts.
    std::uint32_t samples{};
    std::vector<float> rgba;
    std::vector<float> features;
    // Empty, or kTraceAovCount floats per pixel.
    std::vector<float> aovs;
    CryptoAccumulator crypto;
    TraceSampling sampling;
};

[[nodiscard]] inline std::uint32_t trace_pixel_samples(const TraceFilm &film,
                                                       std::size_t pixel) {
    return film.sampling.counts.empty() ? film.samples
                                        : film.sampling.counts[pixel];
}
[[nodiscard]] inline bool trace_sampling_done(const TraceFilm &film) {
    return !film.sampling.counts.empty() && film.sampling.active_pixels == 0;
}
// Shared CPU/GPU adaptive scheduler; called only after a completed pass.
void advance_trace_sampling(TraceSampling &state, std::size_t pixels);
void check_trace_sampling(TraceSampling &state, const TraceFilm &film,
                          const TraceSettings &settings);

void enable_trace_crypto(TraceFilm &film, const TraceScene &scene);

// `passes` adds the aovs, which cost memory and a little time per sample.
[[nodiscard]] TraceFilm make_trace_film(std::uint32_t width,
                                        std::uint32_t height,
                                        bool passes = false);

// Adds one sample per active pixel. The pass is seeded by film.samples, so the
// same scene, camera, settings and sample count reproduce the same film
// whatever the thread count. Returns false, leaving the film untouched, when
// `cancel` becomes true mid-pass. Throws std::invalid_argument when the film
// does not match the settings' size.
bool trace_sample_pass(const TraceScene &scene, const TraceCamera &camera,
                       const TraceSettings &settings, TraceFilm &film,
                       const std::atomic<bool> *cancel = nullptr);

// How a film becomes display pixels. Applied when resolving, so changing it
// never restarts a render.
enum class TraceToneMap : std::uint8_t {
    standard, // gamma 2.2 and clip, exactly what the viewport shows
    filmic,   // ACES filmic fit (Narkowicz 2015): rolls highlights off
    agx,      // AgX (Sobotka), Blender's default view transform
};
enum class TraceDenoiser : std::uint8_t {
    off,
    // Edge-avoiding a-trous wavelet filter (Dammertz et al. 2010, with
    // SVGF-style variance guidance) over the albedo-demodulated image. It
    // weakens by itself as samples accumulate and the variance falls.
    edge_aware,
    // Intel OpenImageDenoise's RT filter, loaded at run time. Falls back to
    // edge_aware where the library cannot be opened. Ignores strength.
    oidn,
};
struct TraceDisplay {
    TraceToneMap tone_map{TraceToneMap::standard};
    float exposure{}; // stops, applied before the tone map
    TraceDenoiser denoiser{TraceDenoiser::off};
    float denoise_strength{1.F}; // scales the luminance tolerance, > 0
    // The Mist pass: 0 at `mist_start` from the camera, 1 at `mist_start +
    // mist_depth` and beyond, quadratic between, as Blender's defaults.
    float mist_start{5.F};
    float mist_depth{25.F};
    // Compiled OCIO display/view/look; null uses the built-in tone map.
    std::shared_ptr<const ColorProcessor> color_processor{};
};
[[nodiscard]] const char *trace_tone_map_name(TraceToneMap tone_map);
[[nodiscard]] const char *trace_denoiser_name(TraceDenoiser denoiser);

// Whether OpenImageDenoise could be opened: FORMWRIGHT_OIDN_LIBRARY in the
// environment, then the configured path, then the platform default name.
[[nodiscard]] bool trace_oidn_available();

// Maps one linear value to display-encoded [0, 1] under `tone_map`.
[[nodiscard]] Vec3 trace_tone_map(Vec3 linear, TraceToneMap tone_map);

// Scene-linear premultiplied input to display-encoded straight RGBA. No
// 8-bit intermediate, background flattening, or alpha loss. Used by both
// preview encoding and 16-bit PNG export; EXR bypasses this transform.
[[nodiscard]] std::vector<float>
encode_trace_display_float(std::span<const float> linear,
                           const TraceDisplay &display);

// The film's average linear RGBA, denoised. Top row first.
[[nodiscard]] std::vector<float> denoise_trace_film(const TraceFilm &film,
                                                    float strength);
// The same through OpenImageDenoise; empty when it is unavailable or fails.
[[nodiscard]] std::optional<std::vector<float>>
denoise_trace_film_oidn(const TraceFilm &film);

// Averages the film, optionally denoises it, applies exposure and the tone
// map, and composites uncovered pixels over `background` (a display colour).
// RGBA8, top row first. The two-argument form is the viewport's own
// encoding: standard tone map, no denoiser.
[[nodiscard]] std::vector<std::uint8_t>
resolve_trace_film(const TraceFilm &film, Vec3 background,
                   const TraceDisplay &display);
[[nodiscard]] std::vector<std::uint8_t>
resolve_trace_film(const TraceFilm &film, Vec3 background);

// The film's render passes, linear and averaged, RGBA top row first with
// coverage in alpha: the combined image, denoised as `display` asks; the
// first hit's albedo and its shading normal (-1..1); and its distance from
// the camera, in R, G and B alike. Colour is premultiplied by coverage.
//
// From a film with aovs, Blender's passes too, empty otherwise: emission;
// diffuse and glossy light, direct and indirect, each divided by its colour
// pass as Cycles divides them, so (direct + indirect) * colour is the
// light; the colours; AO (1 unoccluded); mist (0..1, 1 where nothing was
// hit); and the object and material index (the object's place in the scene
// plus one, the material's in PreviewScene::materials plus one, 0 for
// none), whose alpha is 1.
struct TracePasses {
    std::uint32_t width{}, height{};
    std::vector<float> combined, albedo, normal, depth;
    std::vector<float> emission, diffuse_direct, diffuse_indirect,
        diffuse_color, glossy_direct, glossy_indirect, glossy_color, ao, mist,
        object_index, material_index;
    std::vector<CryptoLayer> crypto;
};
[[nodiscard]] TracePasses trace_film_passes(const TraceFilm &film,
                                            const TraceDisplay &display);

enum class TracePass : std::uint8_t { combined, albedo, normal, depth };
inline constexpr int kTracePassCount = 4;
[[nodiscard]] const char *trace_pass_name(TracePass pass);

// How a linear, premultiplied image is shown: exposure and the tone map,
// then laid over `background` (a display colour). RGBA8, top row first.
[[nodiscard]] std::vector<std::uint8_t>
encode_trace_display(const std::vector<float> &linear, Vec3 background,
                     const TraceDisplay &display);
// One pass as display pixels. Combined is tone mapped as `display` says;
// albedo is shown as a colour, unexposed; the normal maps -1..1 to 0..1;
// depth runs from white at the nearest covered pixel to black at the
// farthest.
[[nodiscard]] std::vector<std::uint8_t>
show_trace_pass(const TracePasses &passes, TracePass pass, Vec3 background,
                const TraceDisplay &display);

} // namespace dcc
