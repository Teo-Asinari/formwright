#pragma once
// The GPU tracer on ray-tracing hardware: Vulkan ray queries against a
// hardware acceleration structure, in a compute shader that runs the OpenGL
// tracer's integrator (src/shaders/path_trace_rq.comp). The three float
// images it accumulates into are allocated by Vulkan and imported into
// OpenGL (GL_EXT_memory_object_win32), so the GL resolve, readback and
// display read them as ordinary textures.
//
// Windows only, and only where the GL context's own GPU has ray queries;
// GpuTracer falls back to its OpenGL walk everywhere else. Calls need the
// caller's GL context current.

#include "gpu_path_trace.hpp"
#include "path_trace_internal.hpp"

#include <GL/glew.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace formwright_gpu {

// std140, mirrored by the Params block in path_trace_rq.comp.
struct VkTraceParams {
    float cam_pos[3];
    float half_w;
    float cam_fwd[3];
    float half_h;
    float cam_right[3];
    float env_total;
    float cam_up[3];
    float epsilon;
    float sss_scale;
    float aperture;
    float focus;
    float env_exposure;
    std::int32_t size[2];
    std::int32_t triangle_count;
    std::int32_t light_count;
    std::int32_t env_w;
    std::int32_t env_h;
    std::int32_t ortho;
    std::uint32_t sample;
    std::int32_t max_bounces;
    float emission_strength;
    float height_strength;
    float indirect_clamp;
    std::int32_t show_env;
    std::int32_t env_bg; // the background's texels follow the environment's
    std::int32_t has_alpha;
    std::int32_t passes; // the pass images are bound and written
    float ao_distance;
    std::int32_t camera_bg;
    float pad[2];
    std::int32_t diffuse_bounces, glossy_bounces, transmission_bounces,
        transparent_bounces;
    std::uint32_t visibility_flags, adaptive;
    std::int32_t emitter_count;
    std::uint32_t visibility_pad;
    // The light tree in the light table; tree_nodes 0 when it is off.
    std::int32_t tree_base, tree_nodes;
    std::int32_t has_volume, volume_bounces;
    // The aperture's shape: blades (0 round), rotation, 1 / ratio.
    float blades, blade_rotation, inv_ratio;
    // Samples per pixel this dispatch, from `sample` on; 0 reads as 1.
    std::uint32_t batch;
};

static_assert(sizeof(VkTraceParams) == 224);
static_assert(offsetof(VkTraceParams, diffuse_bounces) == 160);
static_assert(offsetof(VkTraceParams, visibility_flags) == 176);

class VkTracer {
  public:
    // Null, with the reason in `error`, when there is no Vulkan, no ray
    // queries on the GL context's GPU, or no way to share memory with GL.
    static std::unique_ptr<VkTracer> create(std::string &error,
                                            bool asynchronous = false);
    bool ready(std::string &error);
    // The pipeline is still being built in the background.
    [[nodiscard]] bool building() const;
    // Where the compiled pipeline is kept between sessions. The driver's
    // compile of the tracer takes minutes; with this it is paid once per
    // driver and shader, not every launch. Empty keeps nothing.
    static void set_pipeline_cache(std::filesystem::path path);
    // Seconds the pipeline took to build, once ready(); -1 before.
    [[nodiscard]] double pipeline_seconds() const;
    ~VkTracer();
    VkTracer(const VkTracer &) = delete;
    VkTracer &operator=(const VkTracer &) = delete;

    [[nodiscard]] const std::string &device_name() const;
    // Texels the texture table can hold (a storage buffer's range).
    [[nodiscard]] std::size_t max_texels() const;

    // Builds the acceleration structure over the scene's triangles and
    // uploads the pack's shading tables. Throws on failure.
    void upload(const dcc::TraceScene &scene,
                const dcc::trace::GpuScenePack &pack);
    [[nodiscard]] TraceUploadStats upload_stats() const;
    // The accumulation images at this size, as GL textures (radiance,
    // albedo, normal, then with `passes` the pass images; 0 for each
    // missing). They stay valid until the next resize.
    std::array<GLuint, kFilmImages> resize(std::uint32_t width,
                                           std::uint32_t height, bool passes);
    // Dispatch into shared images. External semaphores order GL/Vulkan
    // access where supported; the fallback waits for both APIs on the CPU.
    void dispatch(const VkTraceParams &params);
    [[nodiscard]] bool asynchronous_interop() const;
    // Most recent completed GPU milliseconds/sample. Wait only to establish
    // the first estimate after a film reset; subsequent reads never wait.
    double sample_milliseconds(bool wait = false);
    void environment(std::span<const std::uint32_t> data);
    void sampling_mask(std::span<const std::uint32_t> stopped_at);
    // Copy the GL R32UI convergence mask into shared storage on the GPU.
    void sampling_mask_gpu(GLuint texture, std::uint32_t width,
                           std::uint32_t height);
    // Zeroes the images from the Vulkan side. A GL clear of shared memory
    // can be a fast clear in compression metadata Vulkan never reads, which
    // left old samples under new ones.
    void clear();

  private:
    VkTracer();
    struct State;
    std::unique_ptr<State> s_;
};

} // namespace formwright_gpu
