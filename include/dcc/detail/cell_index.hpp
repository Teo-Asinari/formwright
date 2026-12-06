#pragma once
// Implementation detail, not API: a map from a voxel cell to a small index. A
// brush dab can touch a hundred thousand cells, and a stroke millions; a
// node-based map spent most of a big brush's time allocating and chasing
// pointers, and a flat hash of cells most of what was left on lookups that
// missed cache in a table of millions.
//
// Cells are paged by the volume's 8^3 bricks: one hash lookup finds a brick's
// page, and the cell is then a direct slot in it. A dab writes cells in runs
// along x, so consecutive cells nearly always share the page last used.
#include "dcc/voxel_sculpt.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dcc::detail {

class CellIndex {
  public:
    static constexpr std::uint32_t npos =
        std::numeric_limits<std::uint32_t>::max();

    void clear() {
        // Pages are kept for the next stroke rather than freed and allocated
        // again; a big stroke's few thousand are a few megabytes.
        for (auto &[key, page] : pages_) {
            page->fill(npos);
            if (spare_.size() < kSparePages)
                spare_.push_back(std::move(page));
        }
        pages_.clear();
        used_ = 0;
        last_ = nullptr;
    }
    [[nodiscard]] std::size_t size() const noexcept { return used_; }
    // The index already held for `cell`, or `next` claimed for it.
    std::pair<std::uint32_t, bool> intern(VoxelCoord cell,
                                          std::uint32_t next) {
        const VoxelCoord key = brick(cell);
        if (last_ == nullptr || !(last_key_ == key)) {
            auto &page = pages_[key];
            if (!page) {
                if (spare_.empty()) {
                    page = std::make_unique<Page>();
                    page->fill(npos);
                } else {
                    page = std::move(spare_.back());
                    spare_.pop_back();
                }
            }
            last_ = page.get();
            last_key_ = key;
        }
        auto &slot = (*last_)[offset(cell)];
        if (slot != npos)
            return {slot, false};
        slot = next;
        ++used_;
        return {next, true};
    }
    [[nodiscard]] std::uint32_t find(VoxelCoord cell) const {
        const auto it = pages_.find(brick(cell));
        return it == pages_.end() ? npos : (*it->second)[offset(cell)];
    }

  private:
    using Page = std::array<std::uint32_t, 512>;
    static constexpr std::size_t kSparePages = 4096;
    // Floor division and remainder by 8 (two's complement, C++20).
    static VoxelCoord brick(VoxelCoord c) noexcept {
        return {c.x >> 3, c.y >> 3, c.z >> 3};
    }
    static std::size_t offset(VoxelCoord c) noexcept {
        return static_cast<std::size_t>(c.x & 7) +
               8 * static_cast<std::size_t>(c.y & 7) +
               64 * static_cast<std::size_t>(c.z & 7);
    }
    struct Hash {
        std::size_t operator()(VoxelCoord c) const noexcept {
            std::uint64_t h =
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) *
                    0x9E3779B97F4A7C15ULL ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.y)) +
                 0x632BE59BD9B4E019ULL) *
                    0xC2B2AE3D27D4EB4FULL ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.z)) +
                 0x9E3779B97F4A7C15ULL) *
                    0x165667B19E3779F9ULL;
            h ^= h >> 29;
            h *= 0xBF58476D1CE4E5B9ULL;
            h ^= h >> 32;
            return static_cast<std::size_t>(h);
        }
    };
    std::unordered_map<VoxelCoord, std::unique_ptr<Page>, Hash> pages_;
    std::vector<std::unique_ptr<Page>> spare_;
    Page *last_ = nullptr;
    VoxelCoord last_key_{};
    std::size_t used_{};
};

} // namespace dcc::detail
