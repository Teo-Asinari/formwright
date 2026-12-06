#pragma once

#include "dcc/gpu_paint_session.hpp"

#include <memory>

namespace dcc {

// OpenGL host implementation for the opaque paint resource provider. Native
// names never leave this module; a command context can be added beside it and
// use the same registry without making PaintGpuSession OpenGL-dependent.
class OpenGlPaintResourceProvider final : public PaintGpuResourceProvider {
  public:
    OpenGlPaintResourceProvider();
    ~OpenGlPaintResourceProvider() override;
    OpenGlPaintResourceProvider(const OpenGlPaintResourceProvider &) = delete;
    OpenGlPaintResourceProvider &
    operator=(const OpenGlPaintResourceProvider &) = delete;

    [[nodiscard]] PaintTextureId create_texture(PaintTextureDesc) override;
    void destroy_texture(PaintTextureId) noexcept override;
    [[nodiscard]] PaintFramebufferId
    create_framebuffer(std::span<const PaintTextureId>,
                       PaintTextureId depth_stencil) override;
    void destroy_framebuffer(PaintFramebufferId) noexcept override;
    void readback(PaintTextureId, ImageRegion,
                  std::span<std::uint8_t>) override;
    void upload(PaintTextureId, ImageRegion,
                std::span<const std::uint8_t>) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dcc
