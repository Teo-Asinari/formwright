#pragma once
// From a GPU film to a displayable image without leaving the GPU: the
// edge-aware denoiser, exposure, tone mapping and compositing of
// src/path_trace_display.cpp, as fragment passes over GpuTracer's float
// targets. The live Path Traced view uses it so that a sample no longer
// costs a readback of three float images (130 ms for a 1080p film under
// WSLg) and a CPU filter before it can be seen.
//
// OpenImageDenoise has no GPU form here; that choice keeps the CPU path.
// Every call needs the caller's GL context current and leaves framebuffer 0
// bound with GL_TEXTURE0 active.

#include "gpu_path_trace.hpp"

#include "dcc/path_trace.hpp"

#include <GL/glew.h>

#include <array>
#include <string>

namespace formwright_gpu {

class GpuResolve {
  public:
    GpuResolve() = default;
    GpuResolve(const GpuResolve &) = delete;
    GpuResolve &operator=(const GpuResolve &) = delete;
    ~GpuResolve();

    bool init(std::string &error);

    // Resolves the tracer's film into an RGBA8 texture of the film's size,
    // stored top row first like an uploaded CPU image, and returns it.
    // `display.denoiser` must be off or edge-aware.
    GLuint resolve(const GpuTracer &tracer, const dcc::TraceDisplay &display,
                   dcc::Vec3 background, int viewport_width,
                   int viewport_height);

  private:
    void ensure_targets(std::uint32_t width, std::uint32_t height);
    void release_targets();

    GLuint prepare_{}, variance_{}, atrous_{}, final_{};
    GLuint vao_{}, fbo_{};
    // illumination + variance (ping, pong), guide (normal, depth),
    // albedo + coverage, and the RGBA8 result.
    std::array<GLuint, 2> illumination_{};
    GLuint guide_{}, albedo_{}, output_{};
    std::uint32_t width_{}, height_{};
};

} // namespace formwright_gpu
