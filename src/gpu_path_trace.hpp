#pragma once
// The path tracer on the GPU: the same integrator as dcc/path_trace.hpp,
// ported to one OpenGL 3.3 fragment shader that reads the scene from buffer
// textures (trace::pack_gpu_scene) and adds one sample per pixel per pass
// into float render targets. Reading those back gives an ordinary TraceFilm,
// so tone mapping and both denoisers apply to it unchanged.
//
// OpenGL 3.3 rather than compute shaders because the Linux build runs under
// WSLg, whose driver stops at 4.2. Every call needs the caller's GL context
// current, and each leaves framebuffer 0 bound with GL_TEXTURE0 active.

#include "dcc/path_trace.hpp"
#include "gpu_trace_upload.hpp"

#include <GL/glew.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace formwright_gpu {

// The film's float images: radiance, albedo, normal, then the seven pass
// images (TraceFilm::aovs' groups) when a film has passes.
inline constexpr std::size_t kFilmImages = 10;
inline constexpr std::size_t kFilmBaseImages = 3;

struct TraceUploadStats {
    std::uint64_t table_uploads{};
    std::uint64_t acceleration_builds{};
    std::uint64_t acceleration_reuses{};
};

class VkTracer;
class GpuAdaptive;

class GpuTracer {
  public:
    GpuTracer();
    GpuTracer(const GpuTracer &) = delete;
    GpuTracer &operator=(const GpuTracer &) = delete;
    ~GpuTracer();

    // Starts the hardware tracer, or compiles the OpenGL walk where there is
    // none. False, with the reason in `error`, when neither can run; the
    // caller falls back to the CPU tracer. Without `hardware` the OpenGL
    // walk traces even where Vulkan could. The walk is compiled only when it
    // traces: its driver compile can take minutes after an update.
    bool init(std::string &error, bool hardware = true,
              bool asynchronous = false);
    [[nodiscard]] bool initializing() const { return initializing_; }
    // Starts the hardware tracer's pipeline building in the background, and
    // nothing else: no OpenGL walk, which compiles on the calling thread. A
    // later init() picks it up. For a session to have the tracer ready
    // before it is first asked for.
    void prewarm();
    // The hardware tracer's pipeline is still compiling in the background;
    // destroying the tracer would wait for it.
    [[nodiscard]] bool building() const;
    // Where the hardware tracer keeps its compiled pipeline between
    // sessions (VkTracer::set_pipeline_cache).
    static void set_pipeline_cache(std::filesystem::path path);
    // Seconds the hardware tracer took to get ready; -1 without one.
    [[nodiscard]] double startup_seconds() const;
    [[nodiscard]] bool initialized() const { return ready_; }
    // Tracing on ray-tracing hardware (src/vk_path_trace.cpp) rather than
    // the OpenGL BVH walk, and why not when it is not.
    [[nodiscard]] bool hardware() const { return vk_ != nullptr; }
    [[nodiscard]] bool asynchronous_hardware() const;
    [[nodiscard]] const std::string &hardware_note() const {
        return hardware_note_;
    }

    // Replaces the scene. The accumulated film is cleared.
    void upload(const dcc::TraceScene &scene);
    [[nodiscard]] bool has_scene() const { return has_scene_; }
    [[nodiscard]] TraceUploadStats upload_stats() const;
    // The last scene's textures were halved to fit the GPU's buffer limit.
    [[nodiscard]] bool textures_reduced() const { return textures_reduced_; }

    // Clears the film, resizing it when needed. With `passes` it records
    // Blender's passes too (TraceFilm::aovs).
    void reset(std::uint32_t width, std::uint32_t height, bool passes = false,
               bool cryptomatte = false);
    // Adds one sample per pixel. `viewport_width/height` is the drawable
    // size to restore afterwards.
    void pass(const dcc::TraceCamera &camera,
              const dcc::TraceSettings &settings, int viewport_width,
              int viewport_height);
    // Up to `count` samples per pixel. On ray-tracing hardware they go in
    // one dispatch, summed on the GPU before they reach the film. Adaptive
    // batches stop at convergence-check boundaries. Cryptomatte and the
    // OpenGL walk take one pass at a time. Returns how many it took.
    std::uint32_t passes(const dcc::TraceCamera &camera,
                         const dcc::TraceSettings &settings,
                         int viewport_width, int viewport_height,
                         std::uint32_t count);
    // Takes samples until `limit` or the frame budget is spent, at least one.
    // Hardware timestamps estimate queued GPU work on the asynchronous path;
    // the blocking fallback measures elapsed time. Returns how many it took.
    std::uint32_t passes_within(const dcc::TraceCamera &camera,
                                const dcc::TraceSettings &settings,
                                int viewport_width, int viewport_height,
                                std::uint32_t limit, double budget_ms);
    [[nodiscard]] std::uint32_t samples() const { return samples_; }
    [[nodiscard]] bool sampling_done() const {
        return gpu_sampling_
                   ? gpu_active_pixels_ == 0
                   : !sampling_.counts.empty() && sampling_.active_pixels == 0;
    }
    [[nodiscard]] GLuint sampling_texture() const;
    [[nodiscard]] bool adaptive() const { return adaptive_; }
    [[nodiscard]] std::uint32_t width() const { return width_; }
    [[nodiscard]] std::uint32_t height() const { return height_; }
    // The float film: radiance and coverage, albedo and distance, normal
    // and squared luminance, each summed over samples, bottom row first.
    [[nodiscard]] std::array<GLuint, kFilmBaseImages> targets() const {
        return {targets_[0], targets_[1], targets_[2]};
    }

    // The accumulated film, top row first.
    [[nodiscard]] dcc::TraceFilm read_film(bool include_passes = true) const;

  private:
    struct Table {
        GLuint buffer{};
        GLuint texture{};
        GLenum format{};
        UploadSnapshot snapshot;
    };
    TraceUploadStats upload_stats_;
    void upload_table(Table &table, GLenum format, const void *data,
                      std::size_t bytes);
    void bind_tables() const;
    void set_uniforms(const dcc::TraceCamera &camera,
                      const dcc::TraceSettings &settings) const;
    void release_targets();
    void collect_crypto();
    dcc::CryptoAccumulator crypto_;
    dcc::TraceSampling sampling_;
    GLuint sampling_texture_{};
    bool adaptive_{};
    std::unique_ptr<GpuAdaptive> gpu_sampling_;
    std::uint32_t gpu_active_pixels_{};
    void update_sampling(const dcc::TraceSettings &settings);
    void upload_sampling_mask();

    GLuint program_{};
    bool ready_{};
    bool initializing_{};
    // Compiles and links the OpenGL walk; false, with `error`, if it fails.
    bool build_program(std::string &error);
    GLuint vao_{};
    // nodes, triangles, shading, materials, texture table, texels, lights,
    // environment, marginal cdf, row cdf
    std::array<Table, 11> tables_{};
    GLuint fbo_{};
    // The OpenGL tracer's second draw, of the colour passes (targets 8, 9).
    GLuint color_fbo_{};
    // 0 for each film image the film does not have.
    std::array<GLuint, kFilmImages> targets_{};
    bool passes_{};
    std::uint32_t hidden_ray_flags_{};
    std::uint32_t width_{}, height_{}, samples_{};
    std::uint32_t node_count_{}, light_count_{}, emitter_count_{};
    std::uint32_t tree_base_{}, tree_nodes_{};
    std::uint32_t env_width_{}, env_height_{};
    float env_total_{}, epsilon_{};
    bool env_background_{};
    std::vector<std::uint32_t> environment_data_;
    std::shared_ptr<const dcc::TraceEnvironment> camera_background_;
    int camera_background_offset_{}; // texel offset + 1; 0 disables it
    void update_camera_background(const dcc::TraceSettings &settings);
    bool has_alpha_{}, has_volume_{};
    bool has_scene_{};
    bool textures_reduced_{};
    // The hardware tracer, when this GPU has one; the film textures are
    // then its images, owned by it.
    std::unique_ptr<VkTracer> vk_;
    std::string hardware_note_;
    void pass_hardware(const dcc::TraceCamera &camera,
                       const dcc::TraceSettings &settings,
                       std::uint32_t batch = 1);
};

} // namespace formwright_gpu
