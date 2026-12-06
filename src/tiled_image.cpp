#include "dcc/tiled_image.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>
namespace dcc {
namespace {
constexpr std::size_t channels = 4;
std::size_t checked_bytes(std::uint32_t w, std::uint32_t h) {
    const auto p = static_cast<std::size_t>(w) * h;
    if (h && p / h != w)
        throw std::invalid_argument("image dimensions overflow");
    if (p > std::numeric_limits<std::size_t>::max() / channels)
        throw std::invalid_argument("image dimensions overflow");
    return p * channels;
}
void validate(ImageRegion r, std::uint32_t w, std::uint32_t h) {
    if (!r.width || !r.height || r.x >= w || r.y >= h || r.width > w - r.x ||
        r.height > h - r.y)
        throw std::out_of_range("image region is empty or outside the image");
}
} // namespace
struct TiledRgbaImage::Impl {
    struct Tile {
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> pixels;
        GpuTileHandle gpu{};
        bool dirty{};
    };
    std::uint32_t width{}, height{}, tile_size{}, columns{}, rows{};
    std::vector<Tile> tiles;
    std::shared_ptr<GpuTileStorage> backend;
    ImageSyncState state{ImageSyncState::cpu_only};
    void release() noexcept {
        if (backend)
            for (auto &t : tiles)
                if (t.gpu) {
                    backend->destroy(t.gpu);
                    t.gpu = 0;
                }
        backend.reset();
        state = ImageSyncState::cpu_only;
    }
    Tile &tile(std::uint32_t x, std::uint32_t y) {
        return tiles[static_cast<std::size_t>(y) * columns + x];
    }
    const Tile &tile(std::uint32_t x, std::uint32_t y) const {
        return tiles[static_cast<std::size_t>(y) * columns + x];
    }
    void mark(ImageRegion r) {
        const auto lx = (r.x + r.width - 1) / tile_size,
                   ly = (r.y + r.height - 1) / tile_size;
        for (auto y = r.y / tile_size; y <= ly; ++y)
            for (auto x = r.x / tile_size; x <= lx; ++x)
                tile(x, y).dirty = true;
    }
};
TiledRgbaImage::TiledRgbaImage(std::uint32_t w, std::uint32_t h,
                               std::uint32_t ts)
    : impl_(std::make_unique<Impl>()) {
    if (!w || !h || !ts)
        throw std::invalid_argument(
            "image and tile dimensions must be nonzero");
    (void)checked_bytes(w, h);
    impl_->width = w;
    impl_->height = h;
    impl_->tile_size = ts;
    impl_->columns = 1 + (w - 1) / ts;
    impl_->rows = 1 + (h - 1) / ts;
    impl_->tiles.reserve(static_cast<std::size_t>(impl_->columns) *
                         impl_->rows);
    for (std::uint32_t y = 0; y < impl_->rows; ++y)
        for (std::uint32_t x = 0; x < impl_->columns; ++x) {
            const auto tw = std::min(ts, w - x * ts),
                       th = std::min(ts, h - y * ts);
            impl_->tiles.push_back(
                {tw, th, std::vector<std::uint8_t>(checked_bytes(tw, th)), 0,
                 false});
        }
}
TiledRgbaImage::~TiledRgbaImage() {
    if (impl_)
        impl_->release();
}
TiledRgbaImage::TiledRgbaImage(TiledRgbaImage &&) noexcept = default;
TiledRgbaImage &TiledRgbaImage::operator=(TiledRgbaImage &&o) noexcept {
    if (this != &o) {
        if (impl_)
            impl_->release();
        impl_ = std::move(o.impl_);
    }
    return *this;
}
TiledRgbaImage::TiledRgbaImage(const TiledRgbaImage &o)
    : TiledRgbaImage(o.width(), o.height(), o.tile_size()) {
    for (std::uint32_t y = 0; y < impl_->rows; ++y)
        for (std::uint32_t x = 0; x < impl_->columns; ++x)
            impl_->tile(x, y).pixels = o.impl_->tile(x, y).pixels;
}
TiledRgbaImage &TiledRgbaImage::operator=(const TiledRgbaImage &o) {
    if (this != &o) {
        TiledRgbaImage copy{o};
        *this = std::move(copy);
    }
    return *this;
}
std::uint32_t TiledRgbaImage::width() const noexcept { return impl_->width; }
std::uint32_t TiledRgbaImage::height() const noexcept { return impl_->height; }
std::uint32_t TiledRgbaImage::tile_size() const noexcept {
    return impl_->tile_size;
}
std::uint32_t TiledRgbaImage::tile_columns() const noexcept {
    return impl_->columns;
}
std::uint32_t TiledRgbaImage::tile_rows() const noexcept {
    return impl_->rows;
}
ImageSyncState TiledRgbaImage::sync_state() const noexcept {
    return impl_->state;
}
std::vector<ImageTileCoordinate> TiledRgbaImage::dirty_tiles() const {
    std::vector<ImageTileCoordinate> o;
    for (std::uint32_t y = 0; y < impl_->rows; ++y)
        for (std::uint32_t x = 0; x < impl_->columns; ++x)
            if (impl_->tile(x, y).dirty)
                o.push_back({x, y});
    return o;
}
std::vector<std::uint8_t> TiledRgbaImage::read_region(ImageRegion r) const {
    validate(r, impl_->width, impl_->height);
    std::vector<std::uint8_t> o(checked_bytes(r.width, r.height));
    for (std::uint32_t y = 0; y < r.height; ++y)
        for (std::uint32_t x = 0; x < r.width; ++x) {
            const auto gx = r.x + x, gy = r.y + y;
            const auto &t =
                impl_->tile(gx / impl_->tile_size, gy / impl_->tile_size);
            const auto s = (static_cast<std::size_t>(gy % impl_->tile_size) *
                                t.width +
                            gx % impl_->tile_size) *
                           channels,
                       d = (static_cast<std::size_t>(y) * r.width + x) *
                           channels;
            std::copy_n(t.pixels.begin() + static_cast<std::ptrdiff_t>(s),
                        channels, o.begin() + static_cast<std::ptrdiff_t>(d));
        }
    return o;
}
void TiledRgbaImage::write_region(ImageRegion r,
                                  std::span<const std::uint8_t> b) {
    validate(r, impl_->width, impl_->height);
    if (b.size() != checked_bytes(r.width, r.height))
        throw std::invalid_argument("RGBA byte count does not match region");
    if (impl_->state == ImageSyncState::gpu_newer)
        throw std::logic_error(
            "download GPU changes before writing CPU pixels");
    for (std::uint32_t y = 0; y < r.height; ++y)
        for (std::uint32_t x = 0; x < r.width; ++x) {
            const auto gx = r.x + x, gy = r.y + y;
            auto &t =
                impl_->tile(gx / impl_->tile_size, gy / impl_->tile_size);
            const auto d = (static_cast<std::size_t>(gy % impl_->tile_size) *
                                t.width +
                            gx % impl_->tile_size) *
                           channels,
                       s = (static_cast<std::size_t>(y) * r.width + x) *
                           channels;
            std::copy_n(b.begin() + static_cast<std::ptrdiff_t>(s), channels,
                        t.pixels.begin() + static_cast<std::ptrdiff_t>(d));
        }
    impl_->mark(r);
    impl_->state =
        impl_->backend ? ImageSyncState::cpu_newer : ImageSyncState::cpu_only;
}
void TiledRgbaImage::attach_gpu(std::shared_ptr<GpuTileStorage> b) {
    if (!b)
        throw std::invalid_argument("GPU storage is null");
    if (impl_->backend)
        throw std::logic_error("GPU storage already attached");
    impl_->backend = std::move(b);
    try {
        for (auto &t : impl_->tiles)
            t.gpu = impl_->backend->create(t.width, t.height);
    } catch (...) {
        impl_->release();
        throw;
    }
    for (auto &t : impl_->tiles)
        t.dirty = true;
    impl_->state = ImageSyncState::cpu_newer;
}
void TiledRgbaImage::detach_gpu() noexcept {
    impl_->release();
    for (auto &t : impl_->tiles)
        t.dirty = false;
}
void TiledRgbaImage::sync_to_gpu() {
    if (!impl_->backend)
        throw std::logic_error("GPU storage is not attached");
    if (impl_->state == ImageSyncState::gpu_newer)
        throw std::logic_error("cannot overwrite newer GPU pixels");
    for (auto &t : impl_->tiles)
        if (t.dirty) {
            impl_->backend->upload(t.gpu, t.pixels);
            t.dirty = false;
        }
    impl_->state = ImageSyncState::synchronized;
}
void TiledRgbaImage::mark_gpu_modified(ImageRegion r) {
    validate(r, impl_->width, impl_->height);
    if (!impl_->backend)
        throw std::logic_error("GPU storage is not attached");
    if (impl_->state == ImageSyncState::cpu_newer)
        throw std::logic_error(
            "upload CPU changes before modifying GPU pixels");
    impl_->mark(r);
    impl_->state = ImageSyncState::gpu_newer;
}
void TiledRgbaImage::sync_to_cpu() {
    if (!impl_->backend)
        throw std::logic_error("GPU storage is not attached");
    if (impl_->state == ImageSyncState::cpu_newer)
        throw std::logic_error("cannot overwrite newer CPU pixels");
    if (impl_->state == ImageSyncState::gpu_newer)
        for (auto &t : impl_->tiles)
            if (t.dirty) {
                impl_->backend->download(t.gpu, t.pixels);
                t.dirty = false;
            }
    impl_->state = ImageSyncState::synchronized;
}
} // namespace dcc
