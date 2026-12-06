#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <vector>
namespace dcc {
struct ImageRegion {
    std::uint32_t x{}, y{}, width{}, height{};
    auto operator<=>(const ImageRegion &) const = default;
};
struct ImageTileCoordinate {
    std::uint32_t x{}, y{};
    auto operator<=>(const ImageTileCoordinate &) const = default;
};
using GpuTileHandle = std::uint64_t;
class GpuTileStorage {
  public:
    virtual ~GpuTileStorage() = default;
    [[nodiscard]] virtual GpuTileHandle create(std::uint32_t,
                                               std::uint32_t) = 0;
    virtual void destroy(GpuTileHandle) noexcept = 0;
    virtual void upload(GpuTileHandle, std::span<const std::uint8_t>) = 0;
    virtual void download(GpuTileHandle, std::span<std::uint8_t>) = 0;
};
enum class ImageSyncState : std::uint8_t {
    cpu_only,
    synchronized,
    cpu_newer,
    gpu_newer
};
// Owns CPU pixels. GPU allocations are backend-owned and released by this
// image.
class TiledRgbaImage {
  public:
    TiledRgbaImage(std::uint32_t width, std::uint32_t height,
                   std::uint32_t tile_size = 64);
    ~TiledRgbaImage();
    // Copies preserve CPU pixels but intentionally do not alias GPU resources.
    TiledRgbaImage(const TiledRgbaImage &);
    TiledRgbaImage &operator=(const TiledRgbaImage &);
    TiledRgbaImage(TiledRgbaImage &&) noexcept;
    TiledRgbaImage &operator=(TiledRgbaImage &&) noexcept;
    [[nodiscard]] std::uint32_t width() const noexcept;
    [[nodiscard]] std::uint32_t height() const noexcept;
    [[nodiscard]] std::uint32_t tile_size() const noexcept;
    [[nodiscard]] std::uint32_t tile_columns() const noexcept;
    [[nodiscard]] std::uint32_t tile_rows() const noexcept;
    [[nodiscard]] ImageSyncState sync_state() const noexcept;
    [[nodiscard]] std::vector<ImageTileCoordinate> dirty_tiles() const;
    [[nodiscard]] std::vector<std::uint8_t> read_region(ImageRegion) const;
    void write_region(ImageRegion, std::span<const std::uint8_t>);
    void attach_gpu(std::shared_ptr<GpuTileStorage>);
    void detach_gpu() noexcept;
    void sync_to_gpu();
    void mark_gpu_modified(ImageRegion);
    void sync_to_cpu();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace dcc
