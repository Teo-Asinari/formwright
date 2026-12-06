#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace dcc {
namespace {
std::array<std::int32_t, 3> axes(VoxelCoord c) { return {c.x, c.y, c.z}; }

std::int32_t brick_axis(std::int32_t c) { return c / 8 - (c % 8 < 0); }

class SampleSet {
  public:
    void add(VoxelCoord c) {
        const VoxelCoord key{brick_axis(c.x), brick_axis(c.y),
                             brick_axis(c.z)};
        if (!last_ || key != key_) {
            last_ = &bricks_[key];
            key_ = key;
        }
        const auto local = [](std::int32_t n) { return (n % 8 + 8) % 8; };
        const int i = local(c.x) + 8 * local(c.y) + 64 * local(c.z);
        const std::uint64_t bit = std::uint64_t{1} << (i % 64);
        if (((*last_)[static_cast<std::size_t>(i / 64)] & bit) == 0) {
            (*last_)[static_cast<std::size_t>(i / 64)] |= bit;
            ++count_;
        }
    }

    std::vector<VoxelCoord> cells() const {
        std::vector<VoxelCoord> out;
        out.reserve(count_);
        for (const auto &[key, mask] : bricks_)
            for (std::size_t word = 0; word < mask.size(); ++word) {
                auto bits = mask[word];
                while (bits != 0) {
                    const int i =
                        static_cast<int>(word * 64) + std::countr_zero(bits);
                    out.push_back({key.x * 8 + i % 8, key.y * 8 + (i / 8) % 8,
                                   key.z * 8 + i / 64});
                    bits &= bits - 1;
                }
            }
        return out;
    }

  private:
    using Mask = std::array<std::uint64_t, 8>;
    std::map<VoxelCoord, Mask> bricks_;
    VoxelCoord key_{};
    Mask *last_{};
    std::size_t count_{};
};

struct SurfaceQuery {
    VoxelCoord lo, hi;
    Vec3 toward;
};

bool visible_sample(VoxelCoord c, std::span<const Vec3> normals,
                    const SurfaceQuery &query) {
    const auto [lo, hi, toward] = query;
    if (c.x < lo.x || c.x > hi.x || c.y < lo.y || c.y > hi.y || c.z < lo.z ||
        c.z > hi.z)
        return false;
    if (toward.x == 0.F && toward.y == 0.F && toward.z == 0.F)
        return true;
    return std::any_of(normals.begin(), normals.end(), [&](Vec3 n) {
        return n.x * toward.x + n.y * toward.y + n.z * toward.z > 0.F;
    });
}
} // namespace

void SparseVoxelVolume::clear_surface_index() const {
    surface_index_ready_ = false;
    surface_samples_.clear();
    for (auto &columns : surface_columns_)
        columns.clear();
}

void SparseVoxelVolume::update_surface_index(VoxelCoord key) const {
    const auto chunk = cache_.find(key);
    const bool exists = surface_samples_.contains(key);
    const bool present = chunk != cache_.end();
    if (exists != present) {
        const auto k = axes(key);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            auto &columns = surface_columns_[axis];
            const auto column =
                std::pair{k[(axis + 1) % 3], k[(axis + 2) % 3]};
            if (present) {
                columns[column].insert(k[axis]);
            } else if (auto it = columns.find(column); it != columns.end()) {
                it->second.erase(k[axis]);
                if (it->second.empty())
                    columns.erase(it);
            }
        }
    }
    if (!present) {
        surface_samples_.erase(key);
        return;
    }
    auto &samples = surface_samples_[key];
    samples.cells.clear();
    samples.normals.clear();
}

const SparseVoxelVolume::SurfaceSamples &
SparseVoxelVolume::surface_footprints(VoxelCoord key) const {
    auto &out = surface_samples_.at(key);
    if (!out.cells.empty())
        return out;
    struct SampleNormal {
        VoxelCoord cell;
        Vec3 normal;
    };
    const auto &vertices = cache_.at(key).vertices;
    std::vector<SampleNormal> all;
    all.reserve(vertices.size() * 8);
    // Cache each unique interpolation sample and the normals of the vertices
    // using it. Keep outside samples: binary fields need them for shading.
    for (const auto &v : vertices) {
        const auto cell = [&](float p) {
            return static_cast<std::int32_t>(
                std::floor(p / voxel_size_ - 0.5F));
        };
        const VoxelCoord base{cell(v.position.x), cell(v.position.y),
                              cell(v.position.z)};
        for (int z = 0; z < 2; ++z)
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 2; ++x)
                    all.push_back(
                        {{base.x + x, base.y + y, base.z + z}, v.normal});
    }
    std::sort(all.begin(), all.end(),
              [](const auto &a, const auto &b) { return a.cell < b.cell; });
    for (const auto &sample : all) {
        if (out.cells.empty() || out.cells.back().cell != sample.cell)
            out.cells.push_back(
                {sample.cell, static_cast<std::uint32_t>(out.normals.size()),
                 0});
        auto &entry = out.cells.back();
        const auto first = out.normals.begin() + entry.first;
        if (std::find(first, out.normals.end(), sample.normal) ==
            out.normals.end()) {
            out.normals.push_back(sample.normal);
            ++entry.count;
        }
    }
    return out;
}

std::vector<VoxelCoord> SparseVoxelVolume::surface_samples(VoxelCoord lo,
                                                           VoxelCoord hi,
                                                           Vec3 toward) const {
    if (lo.x > hi.x || lo.y > hi.y || lo.z > hi.z)
        return {};
    refresh(0.5F);
    if (!surface_index_ready_) {
        for (const auto &[key, chunk] : cache_) {
            static_cast<void>(chunk);
            update_surface_index(key);
        }
        surface_index_ready_ = true;
    }
    const SurfaceQuery query{lo, hi, toward};
    SampleSet out;
    for (const auto key : surface_sample_keys(lo, hi)) {
        const auto &samples = surface_footprints(key);
        const std::span<const Vec3> normals(samples.normals);
        for (const auto &sample : samples.cells)
            if (visible_sample(sample.cell,
                               normals.subspan(sample.first, sample.count),
                               query))
                out.add(sample.cell);
    }
    return out.cells();
}

std::vector<VoxelCoord>
SparseVoxelVolume::surface_sample_keys(VoxelCoord lo, VoxelCoord hi) const {
    const auto low = axes(lo), high = axes(hi);
    std::array<std::int32_t, 3> first{}, last{};
    std::size_t axis = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        // Extraction includes a one-cell halo on chunk boundaries.
        first[i] = brick_axis(low[i]) - 1;
        last[i] = brick_axis(high[i]) + 1;
        if (std::int64_t{high[i]} - low[i] >
            std::int64_t{high[axis]} - low[axis])
            axis = i;
    }
    const auto a = (axis + 1) % 3, b = (axis + 2) % 3;
    const auto &columns = surface_columns_[axis];
    std::vector<VoxelCoord> out;
    // Skip absent columns too: even a box spanning widely separated pieces
    // only walks indexed surface columns, never the space between them.
    auto column = columns.lower_bound({first[a], first[b]});
    while (column != columns.end() && column->first.first <= last[a]) {
        const auto [u, v] = column->first;
        if (v < first[b]) {
            column = columns.lower_bound({u, first[b]});
            continue;
        }
        if (v > last[b]) {
            column = columns.lower_bound({u + 1, first[b]});
            continue;
        }
        for (auto it = column->second.lower_bound(first[axis]);
             it != column->second.end() && *it <= last[axis]; ++it) {
            std::array<std::int32_t, 3> k{};
            k[axis] = *it;
            k[a] = u;
            k[b] = v;
            out.push_back({k[0], k[1], k[2]});
        }
        ++column;
    }
    return out;
}
} // namespace dcc
