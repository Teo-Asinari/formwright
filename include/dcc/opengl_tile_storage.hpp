#pragma once
#include "dcc/tiled_image.hpp"
#include <memory>

namespace dcc {
// Requires a current OpenGL context for every operation and destruction.
// abandon_context() forgets names without GL calls after context loss. The
// logical handles and dimensions remain so restore_context() can recreate
// them.
class OpenGlGpuTileStorage final : public GpuTileStorage {
  public:
    OpenGlGpuTileStorage();
    ~OpenGlGpuTileStorage() override;
    OpenGlGpuTileStorage(const OpenGlGpuTileStorage &) = delete;
    OpenGlGpuTileStorage &operator=(const OpenGlGpuTileStorage &) = delete;
    [[nodiscard]] GpuTileHandle create(std::uint32_t, std::uint32_t) override;
    void destroy(GpuTileHandle) noexcept override;
    void upload(GpuTileHandle, std::span<const std::uint8_t>) override;
    void download(GpuTileHandle, std::span<std::uint8_t>) override;
    void abandon_context() noexcept;
    // Recreates all texture names after the owner has made a fresh context
    // current. Existing logical handles remain valid; callers must upload
    // their CPU copies again through TiledRgbaImage::sync_to_gpu().
    void restore_context();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace dcc
