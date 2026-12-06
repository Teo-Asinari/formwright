#pragma once

#include "dcc/evaluation_graph.hpp"
#include "dcc/realtime_render.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dcc {

// Deterministic, shaded offline render of a pinned SceneSnapshot.
//
// This is the shaded reference, used by `formwright_cli --render`. The small
// flat preview behind the `render.get` protocol method is a separate module,
// dcc/headless_render.hpp, and is unchanged by this one.
//
// WHAT "DETERMINISTIC HEADLESS OUTPUT" MEANS HERE
//
// One `SceneSnapshot` plus one `HeadlessRenderSettings` produce one byte
// sequence. The same pair renders to the same bytes across repeated runs of
// the same binary, across any `threads` value, and regardless of the order in
// which worker tasks happen to finish. That is the property the tests assert,
// and it is the only one claimed: a different compiler, optimisation level,
// libm or CPU architecture may round differently, so the bytes are NOT a
// cross-platform golden value. `content_hash` is therefore a regression guard
// within a build, not a portable identity.
//
// HOW IT IS PINNED
//
//   * Geometry order. Objects come from `Scene::objects()`, a std::map, so
//     they are visited in ObjectId order; triangles follow index order inside
//     a mesh. No unordered container participates in the render.
//   * Reduction order. There is none. Every pixel is computed from scratch by
//     exactly one task and written to its own slot, so no float is ever
//     accumulated across threads. Changing `threads` changes which core runs
//     a row band, never the arithmetic in it.
//   * Work decomposition. Tasks are whole row bands, so two threads never
//     write into the same output row.
//   * Hit selection. The nearest hit is chosen with a strict `<`, over a BVH
//     whose build order is a total order on (centroid, triangle index), so an
//     exact tie always resolves to the same triangle.
//   * Precomputation. The environment probe, prefilter chain and BRDF table
//     are built single-threaded before any worker starts.
//
// The shading mirrors the viewport's GLSL (src/viewport.cpp: SH irradiance,
// split-sum GGX with the prefiltered chain and the baked BRDF table, Schlick
// Fresnel, height-correlated Smith, gamma 2.2 encode) rather than inventing a
// second shading model. It is a CPU reference: there is no acceleration beyond
// one BVH and no sampling beyond a fixed supersample grid.

// A pinhole camera. `fov_y` is the vertical field of view in radians.
struct RenderCamera {
    Vec3 position{3.2F, 2.4F, 4.2F};
    Vec3 target{};
    Vec3 up{0.F, 1.F, 0.F};
    float fov_y{0.7F};
};

// dcc::Material carries only an ID and a name, so shading parameters cannot be
// read out of the scene. They come from the settings instead: one default plus
// optional per-material overrides.
struct RenderMaterial {
    Vec3 base_color{0.72F, 0.70F, 0.66F};
    float roughness{0.35F};
    float metallic{0.F};
};

// One analytic directional light. `direction` is the direction the light
// travels, matching PreviewLight::direction and fit_directional_shadow.
struct RenderLight {
    Vec3 direction{-0.38F, -0.72F, -0.58F};
    Vec3 color{1.F, 0.96F, 0.90F};
    float intensity{3.2F};
    bool casts_shadow{true};
};

struct HeadlessRenderSettings {
    std::uint32_t width{192};
    std::uint32_t height{128};
    // NxN fixed grid inside each pixel. No jitter: a stochastic sample
    // position would have to be seeded per pixel to stay deterministic, and a
    // fixed grid is enough for a reference image.
    std::uint32_t supersample{2};
    // 0 asks for one worker per hardware thread. The value cannot change the
    // rendered bytes; it only changes how long they take.
    std::uint32_t threads{0};
    std::uint32_t rows_per_task{8};
    // The environment is generated, not loaded: no .hdr ships with the repo.
    // The default sky has its sun disc switched off because the analytic light
    // below already carries the key, and counting it twice would blow out the
    // specular.
    SkyParams sky{.sun_intensity = 0.F};
    std::uint32_t env_width{128};
    std::uint32_t env_height{64};
    std::uint32_t env_levels{5};
    std::uint32_t prefilter_samples{32};
    std::uint32_t brdf_size{32};
    std::uint32_t brdf_samples{128};
    std::vector<RenderLight> lights{RenderLight{}};
    RenderMaterial material{};
    // Keyed by MaterialId::value, so iteration order is the ID order.
    std::map<std::uint64_t, RenderMaterial> material_overrides{};
    // Framed from the scene bounds when absent.
    std::optional<RenderCamera> camera{};
    // A matte floor under the scene bounds, so a cast shadow has somewhere to
    // land. Off leaves the background showing through.
    bool ground_plane{true};
    RenderMaterial ground{Vec3{0.42F, 0.43F, 0.45F}, 0.75F, 0.F};
    float exposure{1.F}; // scales the analytic lights, as the viewport does
    float env_exposure{
        1.F}; // scales the image-based term, as the viewport does
};

struct HeadlessImage {
    std::uint32_t width{};
    std::uint32_t height{};
    // Tightly packed 8-bit sRGB RGBA, row 0 at the top.
    std::vector<std::uint8_t> rgba{};
    // FNV-1a over width, height and every pixel byte. This is the value the
    // determinism tests and the CLI compare.
    std::uint64_t content_hash{};
    // Provenance of the snapshot the pixels came from.
    std::uint64_t revision{};
    std::uint64_t scene_hash{};
    [[nodiscard]] bool empty() const noexcept { return rgba.empty(); }
};

// Renders `snapshot` with `settings`. `cancelled` may be null; when it is not,
// it is polled once per row band and a set flag abandons the render, which
// returns an image whose `rgba` is empty. A cancelled render makes no
// determinism promise because it produces no pixels.
[[nodiscard]] HeadlessImage
render_headless(const SceneSnapshot &snapshot,
                const HeadlessRenderSettings &settings,
                const std::atomic_bool *cancelled = nullptr);

// Where a graph-scheduled render puts its result. Shared with the worker, so
// the caller still owns it after cancelling.
struct HeadlessRenderOutput {
    HeadlessImage image{};
    // False while the job is in flight and after a cancellation. `image` is
    // only meaningful once this is true.
    bool complete{};
};

// Schedules `render_headless` against the graph's CURRENT snapshot, pinned for
// the job's whole lifetime: a `publish` after this call cannot change what the
// render sees. Cancellation is checked inside the render loop, not only before
// it starts, so a long render abandons promptly.
//
// The returned job must be waited on (or destroyed, which waits) before the
// output is read.
[[nodiscard]] std::pair<EvaluationJob, std::shared_ptr<HeadlessRenderOutput>>
schedule_headless_render(const EvaluationGraph &graph,
                         const HeadlessRenderSettings &settings);

// Binary PPM (P6). Chosen because it needs no dependency and has no metadata
// that could vary between runs -- a PNG's chunk layout would have to be pinned
// too. Alpha is dropped; the render is opaque.
[[nodiscard]] std::string encode_ppm(const HeadlessImage &image);
void write_ppm(const std::filesystem::path &path, const HeadlessImage &image);

// Lowercase 16-digit hex, the form the CLI prints.
[[nodiscard]] std::string hex_hash(std::uint64_t value);

} // namespace dcc
