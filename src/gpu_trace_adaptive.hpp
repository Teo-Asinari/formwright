#pragma once
#include "dcc/path_trace.hpp"
#include <GL/glew.h>
#include <array>
#include <cstdint>
#include <vector>

namespace formwright_gpu {
// GL 3.3 convergence passes shared by the OpenGL and Vulkan tracers. Only
// the active-pixel counter crosses to the CPU during convergence checks.
class GpuAdaptive {
  public:
    GpuAdaptive() = default;
    GpuAdaptive(const GpuAdaptive &) = delete;
    GpuAdaptive &operator=(const GpuAdaptive &) = delete;
    ~GpuAdaptive();
    void reset(std::uint32_t width, std::uint32_t height);
    std::uint32_t check(GLuint color, GLuint normal, std::uint32_t samples,
                        const dcc::TraceSettings &settings);
    [[nodiscard]] GLuint mask() const { return masks_[current_]; }
    [[nodiscard]] std::vector<std::uint32_t> stopped_at() const;

  private:
    GLuint program_{}, vao_{}, fbo_{}, query_{}, candidates_{};
    std::array<GLuint, 2> masks_{}, previous_{};
    std::uint32_t width_{}, height_{};
    std::size_t current_{};
};
} // namespace formwright_gpu
