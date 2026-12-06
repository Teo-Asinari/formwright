#include "dcc/tiled_image.hpp"
#include <algorithm>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>
using namespace dcc;
void require(bool v, const char *m) {
    if (!v)
        throw std::runtime_error(m);
}
template <class E, class F> void rejects(F f, const char *m) {
    try {
        f();
    } catch (const E &) {
        return;
    }
    throw std::runtime_error(m);
}
struct FakeGpu final : GpuTileStorage {
    GpuTileHandle next{1};
    std::map<GpuTileHandle, std::vector<std::uint8_t>> data;
    std::vector<GpuTileHandle> uploads, downloads, destroys;
    GpuTileHandle create(std::uint32_t w, std::uint32_t h) override {
        auto id = next++;
        data[id].resize(static_cast<std::size_t>(w) * h * 4);
        return id;
    }
    void destroy(GpuTileHandle id) noexcept override {
        destroys.push_back(id);
        data.erase(id);
    }
    void upload(GpuTileHandle id, std::span<const std::uint8_t> b) override {
        data.at(id).assign(b.begin(), b.end());
        uploads.push_back(id);
    }
    void download(GpuTileHandle id, std::span<std::uint8_t> b) override {
        std::ranges::copy(data.at(id), b.begin());
        downloads.push_back(id);
    }
};
int main() {
    TiledRgbaImage image{5, 3, 2};
    require(image.tile_columns() == 3 && image.tile_rows() == 2,
            "edge tile layout incorrect");
    require(image.sync_state() == ImageSyncState::cpu_only,
            "initial state incorrect");
    const std::vector<std::uint8_t> red(3 * 2 * 4, 17);
    image.write_region({1, 1, 3, 2}, red);
    require(image.read_region({1, 1, 3, 2}) == red,
            "cross-tile round trip failed");
    const std::vector<ImageTileCoordinate> expected{
        {0, 0}, {1, 0}, {0, 1}, {1, 1}};
    require(image.dirty_tiles() == expected, "dirty order incorrect");
    auto gpu = std::make_shared<FakeGpu>();
    image.attach_gpu(gpu);
    require(gpu->data.size() == 6 &&
                image.sync_state() == ImageSyncState::cpu_newer,
            "attachment incorrect");
    image.sync_to_gpu();
    require(gpu->uploads == std::vector<GpuTileHandle>({1, 2, 3, 4, 5, 6}),
            "upload order incorrect");
    gpu->uploads.clear();
    const std::vector<std::uint8_t> pixel{1, 2, 3, 4};
    image.write_region({4, 2, 1, 1}, pixel);
    require(image.dirty_tiles() == std::vector<ImageTileCoordinate>({{2, 1}}),
            "dirty tile incorrect");
    image.sync_to_gpu();
    require(gpu->uploads == std::vector<GpuTileHandle>({6}),
            "clean tiles uploaded");
    std::ranges::fill(gpu->data.at(1), std::uint8_t{91});
    image.mark_gpu_modified({0, 0, 1, 1});
    rejects<std::logic_error>([&] { image.write_region({0, 0, 1, 1}, pixel); },
                              "conflict accepted");
    image.sync_to_cpu();
    require(gpu->downloads == std::vector<GpuTileHandle>({1}),
            "wrong download");
    require(image.read_region({0, 0, 1, 1}) ==
                std::vector<std::uint8_t>({91, 91, 91, 91}),
            "download missing");
    rejects<std::invalid_argument>([] { TiledRgbaImage bad{0, 1}; },
                                   "zero accepted");
    rejects<std::out_of_range>([&] { (void)image.read_region({4, 2, 2, 1}); },
                               "range accepted");
    rejects<std::invalid_argument>(
        [&] {
            image.write_region({0, 0, 1, 1}, std::vector<std::uint8_t>{1});
        },
        "byte count accepted");
    rejects<std::logic_error>([&] { image.attach_gpu(gpu); },
                              "duplicate attach accepted");
    image.detach_gpu();
    require(image.sync_state() == ImageSyncState::cpu_only &&
                gpu->destroys.size() == 6,
            "detach ownership incorrect");
    {
        TiledRgbaImage owned{2, 2};
        owned.attach_gpu(gpu);
        TiledRgbaImage moved{std::move(owned)};
    }
    require(gpu->destroys.size() == 7, "move ownership incorrect");
}
