#pragma once

#include "dcc/voxel_sculpt.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace dcc {

// Experimental spatial material field for voxel sculpting. A missing sample
// inherits the object's material. Samples survive remeshing because their keys
// are voxel coordinates, not extracted vertex or UV indices.
struct VoxelPbr {
    std::array<std::uint8_t, 4> color{255, 255, 255, 255};
    std::uint8_t metallic{};
    std::uint8_t roughness{128};
    // Emission colour (sRGB) and strength (0..255 of 10, as painted
    // emission strength is); subsurface weight, radius colour and scale
    // (0..255 of one scene unit) -- the paint channels' subchannels.
    std::array<std::uint8_t, 3> emission{};
    std::uint8_t emission_strength{};
    std::uint8_t subsurface{};
    std::array<std::uint8_t, 3> subsurface_radius{255, 51, 26};
    std::uint8_t subsurface_scale{13};
    // Surface detail finer than a voxel (dcc/detail_maps.hpp): which
    // pattern (0 none), how deep, and at what size. The pattern is a
    // category, never averaged: where voxels disagree the strongest wins.
    std::uint8_t detail{};
    std::uint8_t detail_strength{128};
    std::uint8_t detail_scale{128};
    auto operator<=>(const VoxelPbr &) const = default;
};
// A VoxelPbr as its 18 bytes, in field order, and back: what blending,
// sampling and storage work over.
inline constexpr std::size_t kVoxelPbrBytes = 18;
inline constexpr std::size_t kVoxelDetailByte = 15;
[[nodiscard]] std::array<std::uint8_t, kVoxelPbrBytes>
voxel_pbr_bytes(const VoxelPbr &value) noexcept;
[[nodiscard]] VoxelPbr
voxel_pbr_from(const std::array<std::uint8_t, kVoxelPbrBytes> &bytes) noexcept;
// Which of those bytes a stroke writes, one bit each: the armed paint
// channels. Base colour is bytes 0-3, metallic 4, roughness 5, emission
// 6-8, its strength 9, subsurface 10, its radius 11-13, its scale 14,
// detail pattern, depth and size 15-17.
using VoxelPbrMask = std::uint32_t;
inline constexpr VoxelPbrMask kVoxelPbrAll = 0x3FFFF;
inline constexpr VoxelPbrMask kVoxelPbrDetail = 0x38000;

// A paint dab's per-cell coverage, 0..1, at a cell centre (the sculpt's
// space): a brush image's footprint or view stencil. Empty is full coverage;
// a cell it gives zero is left exactly as it was.
using VoxelPaintCoverage = std::function<float(Vec3)>;
// A paint dab's material per cell, at a cell centre (the sculpt's space):
// a procedural pattern. Empty paints the dab's one material.
using VoxelPaintSource = std::function<VoxelPbr(Vec3)>;

struct VoxelPbrChange {
    VoxelCoord cell;
    VoxelPbr before;
    VoxelPbr after;
    bool had_before{};
};

class SparseVoxelMaterial {
  public:
    [[nodiscard]] const VoxelPbr *sample(VoxelCoord cell) const noexcept;
    [[nodiscard]] std::size_t sample_count() const noexcept {
        return samples_;
    }
    [[nodiscard]] std::size_t brick_count() const noexcept {
        return bricks_.size();
    }
    [[nodiscard]] std::size_t brick_storage_bytes() const noexcept;
    // Transfer the full painted volume between world-aligned grids. Refining
    // fills the old cells' footprints; coarsening averages their overlap.
    // Unpainted space stays sparse, categorical detail is preserved, and
    // failure leaves this field unchanged. Work is bounded by max_samples.
    [[nodiscard]] SparseVoxelMaterial
    resampled(float from_voxel, float to_voxel,
              std::size_t max_samples = 1'000'000) const;

    // One spherical dab writes color, metallic, and roughness together.
    // Interior samples are limited by penetration and by the density band's
    // measurable depth. Returned changes are an undo record in coordinate
    // order.
    [[nodiscard]] std::vector<VoxelPbrChange>
    dab(const SparseVoxelVolume &volume, Vec3 center, float radius,
        float penetration, VoxelPbr material);
    // A paint dab: every inside cell in the column `radius` across around
    // the line through `center` along `normal` (pointing out), no deeper
    // than `depth` below the tangent plane, moves toward `material` by
    // `opacity` times a falloff across the column. Unlike `dab` this reaches
    // below the density band, so paint soaked in deep is there to be carved
    // down to. A cell with no sample starts from `base`, the object's own
    // material.
    [[nodiscard]] std::vector<VoxelPbrChange>
    paint(const SparseVoxelVolume &volume, Vec3 center, float radius,
          Vec3 normal, float depth, VoxelPbr material, float opacity,
          VoxelPbr base, VoxelPbrMask mask = kVoxelPbrAll,
          const VoxelPaintCoverage &coverage = {},
          const VoxelPaintSource &source = {});
    // Only samples supporting the extracted surface, including its outside
    // interpolation neighbours. Thickness is independent of brush radius;
    // interior paint from earlier deep strokes is left intact.
    [[nodiscard]] std::vector<VoxelPbrChange>
    paint_surface(const SparseVoxelVolume &volume, Vec3 center, float radius,
                  Vec3 normal, VoxelPbr material, float opacity, VoxelPbr base,
                  VoxelPbrMask mask = kVoxelPbrAll,
                  const VoxelPaintCoverage &coverage = {},
                  const VoxelPaintSource &source = {});
    // Writes `material` into exactly these cells (clay laid down by a brush
    // carries the brush's material).
    [[nodiscard]] std::vector<VoxelPbrChange>
    // Bytes outside `mask` keep the cell's own value, or `base` for a cell
    // with none.
    fill(std::span<const VoxelCoord> cells, VoxelPbr material,
         VoxelPbrMask mask = kVoxelPbrAll, VoxelPbr base = {});
    // The material at a point: trilinear over the eight cell centres around
    // it, a cell with no sample reading as `base`.
    [[nodiscard]] VoxelPbr at(Vec3 point, float voxel_size,
                              VoxelPbr base) const;
    [[nodiscard]] bool empty() const noexcept { return samples_ == 0; }
    // The paint at a point, from the painted samples among the eight around
    // it only (their weights renormalised), or nothing where none of them
    // is painted. What a bake transfers.
    [[nodiscard]] std::optional<VoxelPbr> painted_at(Vec3 point,
                                                     float voxel_size) const;
    // The paint at `point` over the painted cells around it alone, and how
    // much of the trilinear neighbourhood they make up (0 none, 1 all):
    // what a mesh carries away from the voxels, to blend over its own
    // material where the paint ends.
    struct Blend {
        VoxelPbr value{};
        float weight{};
    };
    [[nodiscard]] Blend painted_blend(Vec3 point, float voxel_size) const;
    // Every sample, in no particular order; and one written directly.
    template <class F> void each(F &&visit) const {
        for (const auto &[key, brick] : bricks_)
            for (std::size_t i = 0; i < 512; ++i)
                if ((brick.present[i / 8] & (1U << (i % 8))) != 0)
                    visit(
                        VoxelCoord{
                            key.x * 8 + static_cast<std::int32_t>(i % 8),
                            key.y * 8 + static_cast<std::int32_t>(i / 8 % 8),
                            key.z * 8 + static_cast<std::int32_t>(i / 64)},
                        brick.values[i]);
    }
    void put(VoxelCoord cell, const VoxelPbr &value) { set(cell, &value); }
    void undo(std::span<const VoxelPbrChange> changes);
    void redo(std::span<const VoxelPbrChange> changes);

    // Versioned, deterministic brick bitmap plus occupied samples. Suitable
    // for an opaque Project::volumes payload during the spike.
    [[nodiscard]] std::vector<std::uint8_t> encode() const;
    [[nodiscard]] static SparseVoxelMaterial
    decode(std::span<const std::uint8_t> bytes);

  private:
    struct Brick {
        std::array<VoxelPbr, 512> values{};
        std::array<std::uint8_t, 64> present{};
        std::size_t count{};
    };
    void set(VoxelCoord cell, const VoxelPbr *value);
    std::map<VoxelCoord, Brick> bricks_;
    std::size_t samples_{};
};

} // namespace dcc
