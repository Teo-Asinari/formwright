#include "dcc/voxel_material.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dcc {
namespace {
VoxelCoord brick_key(VoxelCoord c) {
    const auto axis = [](std::int32_t v) { return v / 8 - (v % 8 < 0); };
    return {axis(c.x), axis(c.y), axis(c.z)};
}

std::size_t offset(VoxelCoord c) {
    const auto local = [](std::int32_t v) {
        return static_cast<std::size_t>((v % 8 + 8) % 8);
    };
    return local(c.x) + 8 * local(c.y) + 64 * local(c.z);
}

bool present(const std::array<std::uint8_t, 64> &bits, std::size_t i) {
    return (bits[i / 8] & (1U << (i % 8))) != 0;
}

void write_u32(std::vector<std::uint8_t> &out, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

std::uint32_t read_u32(std::span<const std::uint8_t> bytes,
                       std::size_t &cursor) {
    if (bytes.size() - cursor < 4)
        throw std::invalid_argument("truncated voxel material");
    std::uint32_t value{};
    for (unsigned i = 0; i < 4; ++i)
        value |= static_cast<std::uint32_t>(bytes[cursor++]) << (8 * i);
    return value;
}

void write_pbr(std::vector<std::uint8_t> &out, const VoxelPbr &value) {
    const auto bytes = voxel_pbr_bytes(value);
    out.insert(out.end(), bytes.begin(), bytes.end());
}

// Version 1 stored colour, metallic and roughness (6 bytes); version 2
// 15, up to subsurface; version 3 all 18, with the surface detail.
VoxelPbr read_pbr(std::span<const std::uint8_t> bytes, std::size_t &cursor,
                  std::uint32_t version) {
    const std::size_t size = version >= 3   ? kVoxelPbrBytes
                             : version == 2 ? 15
                                            : 6;
    if (bytes.size() - cursor < size)
        throw std::invalid_argument("truncated voxel material sample");
    auto all = voxel_pbr_bytes(VoxelPbr{});
    for (std::size_t i = 0; i < size; ++i)
        all[i] = bytes[cursor++];
    return voxel_pbr_from(all);
}
} // namespace

std::array<std::uint8_t, kVoxelPbrBytes>
voxel_pbr_bytes(const VoxelPbr &v) noexcept {
    return {v.color[0],
            v.color[1],
            v.color[2],
            v.color[3],
            v.metallic,
            v.roughness,
            v.emission[0],
            v.emission[1],
            v.emission[2],
            v.emission_strength,
            v.subsurface,
            v.subsurface_radius[0],
            v.subsurface_radius[1],
            v.subsurface_radius[2],
            v.subsurface_scale,
            v.detail,
            v.detail_strength,
            v.detail_scale};
}

VoxelPbr
voxel_pbr_from(const std::array<std::uint8_t, kVoxelPbrBytes> &b) noexcept {
    VoxelPbr v;
    v.color = {b[0], b[1], b[2], b[3]};
    v.metallic = b[4];
    v.roughness = b[5];
    v.emission = {b[6], b[7], b[8]};
    v.emission_strength = b[9];
    v.subsurface = b[10];
    v.subsurface_radius = {b[11], b[12], b[13]};
    v.subsurface_scale = b[14];
    v.detail = b[15];
    v.detail_strength = b[16];
    v.detail_scale = b[17];
    return v;
}

const VoxelPbr *SparseVoxelMaterial::sample(VoxelCoord cell) const noexcept {
    const auto it = bricks_.find(brick_key(cell));
    const auto i = offset(cell);
    if (it == bricks_.end() || !present(it->second.present, i))
        return nullptr;
    return &it->second.values[i];
}

std::size_t SparseVoxelMaterial::brick_storage_bytes() const noexcept {
    return bricks_.size() * sizeof(Brick);
}

void SparseVoxelMaterial::set(VoxelCoord cell, const VoxelPbr *value) {
    const auto key = brick_key(cell);
    auto it = bricks_.find(key);
    if (it == bricks_.end()) {
        if (!value)
            return;
        it = bricks_.try_emplace(key).first;
    }
    auto &brick = it->second;
    const auto i = offset(cell);
    const bool old = present(brick.present, i);
    if (old != static_cast<bool>(value)) {
        brick.present[i / 8] ^= static_cast<std::uint8_t>(1U << (i % 8));
        if (value) {
            ++brick.count;
            ++samples_;
        } else {
            --brick.count;
            --samples_;
        }
    }
    if (value)
        brick.values[i] = *value;
    if (brick.count == 0)
        bricks_.erase(it);
}

std::vector<VoxelPbrChange>
SparseVoxelMaterial::dab(const SparseVoxelVolume &volume, Vec3 center,
                         float radius, float penetration, VoxelPbr material) {
    const float size = volume.voxel_size();
    if (!std::isfinite(center.x) || !std::isfinite(center.y) ||
        !std::isfinite(center.z) || !std::isfinite(radius) ||
        !std::isfinite(penetration) || radius <= 0 || penetration < 0 ||
        radius / size > 48)
        throw std::invalid_argument("invalid voxel material dab");
    const auto range = [&](float value, float margin) {
        const double v =
            std::floor((static_cast<double>(value) + margin) / size);
        if (v < std::numeric_limits<std::int32_t>::min() ||
            v > std::numeric_limits<std::int32_t>::max())
            throw std::invalid_argument(
                "voxel material coordinates out of range");
        return static_cast<std::int32_t>(v);
    };
    const VoxelCoord lo{range(center.x, -radius), range(center.y, -radius),
                        range(center.z, -radius)};
    const VoxelCoord hi{range(center.x, radius), range(center.y, radius),
                        range(center.z, radius)};
    // A saturated 1.0 sample has no recoverable distance; do not treat every
    // deep interior sample as if it sat exactly at the band's edge.
    const float max_depth = std::min(penetration / size, kSculptBand - 0.001F);
    std::vector<VoxelPbrChange> changes;
    for (std::int64_t z = lo.z; z <= hi.z; ++z)
        for (std::int64_t y = lo.y; y <= hi.y; ++y)
            for (std::int64_t x = lo.x; x <= hi.x; ++x) {
                const VoxelCoord cell{static_cast<std::int32_t>(x),
                                      static_cast<std::int32_t>(y),
                                      static_cast<std::int32_t>(z)};
                const Vec3 p{(static_cast<float>(x) + 0.5F) * size,
                             (static_cast<float>(y) + 0.5F) * size,
                             (static_cast<float>(z) + 0.5F) * size};
                const float dx = p.x - center.x, dy = p.y - center.y,
                            dz = p.z - center.z;
                if (dx * dx + dy * dy + dz * dz > radius * radius)
                    continue;
                const float density = volume.density(cell);
                if (density < 0.5F ||
                    sculpt_distance_of(density) > max_depth + 0.00001F)
                    continue;
                const auto *old = sample(cell);
                if (old && *old == material)
                    continue;
                changes.push_back(
                    {cell, old ? *old : VoxelPbr{}, material, old != nullptr});
                set(cell, &material);
            }
    return changes;
}

namespace {
std::uint8_t mix_byte(std::uint8_t a, std::uint8_t b, float t) {
    const float value =
        static_cast<float>(a) + (static_cast<float>(b) - a) * t;
    // A convex byte blend is nonnegative. Widen before adding the half so a
    // float just below a tie cannot round up early; truncation then matches
    // lround exactly, without a library call per painted channel.
    return static_cast<std::uint8_t>(static_cast<double>(value) + 0.5);
}
VoxelPbr mix_pbr(const VoxelPbr &a, const VoxelPbr &b, float t,
                 VoxelPbrMask mask) {
    auto from = voxel_pbr_bytes(a);
    const auto to = voxel_pbr_bytes(b);
    for (std::size_t i = 0; i < kVoxelDetailByte; ++i)
        if ((mask >> i) & 1U)
            from[i] = mix_byte(from[i], to[i], t);
    if ((mask & kVoxelPbrDetail) == 0)
        return voxel_pbr_from(from);
    // Detail is a pattern and its depth. The same pattern blends its depth
    // and size; another one takes over once it would be the deeper of the
    // two, so a light stroke fades the old pattern before the new one shows,
    // and "none" (pattern 0) fades detail out.
    auto &pattern = from[kVoxelDetailByte];
    auto &depth = from[kVoxelDetailByte + 1];
    auto &size = from[kVoxelDetailByte + 2];
    const auto new_pattern = to[kVoxelDetailByte];
    const float old_depth = pattern == 0 ? 0.F : static_cast<float>(depth);
    const float new_depth =
        new_pattern == 0 ? 0.F : static_cast<float>(to[kVoxelDetailByte + 1]);
    if (pattern == new_pattern || pattern == 0) {
        size = old_depth > 0.F ? mix_byte(size, to[kVoxelDetailByte + 2], t)
                               : to[kVoxelDetailByte + 2];
        pattern = new_pattern;
        depth = static_cast<std::uint8_t>(
            std::lround(old_depth + (new_depth - old_depth) * t));
    } else if (new_depth * t >= old_depth * (1.F - t)) {
        pattern = new_pattern;
        depth = static_cast<std::uint8_t>(std::lround(new_depth * t));
        size = to[kVoxelDetailByte + 2];
    } else {
        depth = static_cast<std::uint8_t>(std::lround(old_depth * (1.F - t)));
    }
    if (depth == 0)
        pattern = 0;
    return voxel_pbr_from(from);
}
// A coverage callback's weight at a cell's centre, kept to 0..1 (a non-finite
// answer covers nothing).
float cell_coverage(const VoxelPaintCoverage &coverage, VoxelCoord c,
                    float size) {
    const float w = coverage({(static_cast<float>(c.x) + 0.5F) * size,
                              (static_cast<float>(c.y) + 0.5F) * size,
                              (static_cast<float>(c.z) + 0.5F) * size});
    return std::isfinite(w) ? std::clamp(w, 0.F, 1.F) : 0.F;
}
} // namespace

std::vector<VoxelPbrChange> SparseVoxelMaterial::paint_surface(
    const SparseVoxelVolume &volume, Vec3 center, float radius, Vec3 normal,
    VoxelPbr material, float opacity, VoxelPbr base, VoxelPbrMask mask,
    const VoxelPaintCoverage &coverage, const VoxelPaintSource &source) {
    const float size = volume.voxel_size();
    if (!std::isfinite(center.x) || !std::isfinite(center.y) ||
        !std::isfinite(center.z) || !std::isfinite(radius) || radius <= 0.F ||
        radius / size > 64.F || !std::isfinite(normal.x) ||
        !std::isfinite(normal.y) || !std::isfinite(normal.z))
        throw std::invalid_argument("invalid surface paint dab");
    opacity = std::clamp(std::isfinite(opacity) ? opacity : 1.F, 0.F, 1.F);
    if (opacity == 0.F || mask == 0)
        return {};
    const float length = std::hypot(normal.x, normal.y, normal.z);
    const Vec3 n = length > 0.F ? Vec3{normal.x / length, normal.y / length,
                                       normal.z / length}
                                : Vec3{0.F, 1.F, 0.F};
    const auto cell = [&](float at, float margin) {
        const double c = std::floor((static_cast<double>(at) + margin) / size);
        if (c < std::numeric_limits<std::int32_t>::min() ||
            c > std::numeric_limits<std::int32_t>::max())
            throw std::invalid_argument(
                "surface paint coordinates out of range");
        return static_cast<std::int32_t>(c);
    };
    const auto reach = [&](float axis) {
        return radius * std::sqrt(std::max(0.F, 1.F - axis * axis)) +
               (radius + size) * std::abs(axis) + size;
    };
    const auto samples = volume.surface_samples(
        {cell(center.x, -reach(n.x)), cell(center.y, -reach(n.y)),
         cell(center.z, -reach(n.z))},
        {cell(center.x, reach(n.x)), cell(center.y, reach(n.y)),
         cell(center.z, reach(n.z))},
        n);
    std::vector<VoxelPbrChange> changes;
    changes.reserve(samples.size());
    std::optional<VoxelCoord> previous;
    Brick *brick = nullptr;
    for (const auto c : samples) {
        const Vec3 d{(static_cast<float>(c.x) + 0.5F) * size - center.x,
                     (static_cast<float>(c.y) + 0.5F) * size - center.y,
                     (static_cast<float>(c.z) + 0.5F) * size - center.z};
        const float along = d.x * n.x + d.y * n.y + d.z * n.z;
        const float across2 =
            std::max(0.F, d.x * d.x + d.y * d.y + d.z * d.z - along * along);
        if (std::abs(along) > radius + size || across2 >= radius * radius)
            continue;
        const float t = std::sqrt(across2) / radius;
        float amount =
            opacity *
            std::clamp((1.F - t * t * (3.F - 2.F * t)) * 1.5F, 0.F, 1.F);
        if (coverage)
            amount *= cell_coverage(coverage, c, size);
        if (!(amount > 0.F))
            continue;
        const auto key = brick_key(c);
        if (!previous || *previous != key) {
            const auto found = bricks_.find(key);
            brick = found == bricks_.end() ? nullptr : &found->second;
            previous = key;
        }
        const auto i = offset(c);
        const bool had_before = brick && present(brick->present, i);
        const auto from = had_before ? brick->values[i] : base;
        const auto to =
            mix_pbr(from,
                    source ? source({(static_cast<float>(c.x) + 0.5F) * size,
                                     (static_cast<float>(c.y) + 0.5F) * size,
                                     (static_cast<float>(c.z) + 0.5F) * size})
                           : material,
                    amount, mask);
        if (had_before && from == to)
            continue;
        changes.push_back({c, from, to, had_before});
        if (!brick)
            brick = &bricks_.try_emplace(key).first->second;
        if (!had_before) {
            brick->present[i / 8] |= static_cast<std::uint8_t>(1U << (i % 8));
            ++brick->count;
            ++samples_;
        }
        brick->values[i] = to;
    }
    return changes;
}

std::vector<VoxelPbrChange> SparseVoxelMaterial::paint(
    const SparseVoxelVolume &volume, Vec3 center, float radius, Vec3 normal,
    float depth, VoxelPbr material, float opacity, VoxelPbr base,
    VoxelPbrMask mask, const VoxelPaintCoverage &coverage,
    const VoxelPaintSource &source) {
    const float size = volume.voxel_size();
    if (!std::isfinite(center.x) || !std::isfinite(center.y) ||
        !std::isfinite(center.z) || !std::isfinite(radius) ||
        !std::isfinite(depth) || radius <= 0 || depth < 0 ||
        radius / size > 64)
        throw std::invalid_argument("invalid voxel paint dab");
    opacity = std::clamp(std::isfinite(opacity) ? opacity : 1.F, 0.F, 1.F);
    const float n_len = std::sqrt(normal.x * normal.x + normal.y * normal.y +
                                  normal.z * normal.z);
    const Vec3 n = n_len > 0.F ? Vec3{normal.x / n_len, normal.y / n_len,
                                      normal.z / n_len}
                               : Vec3{0.F, 1.F, 0.F};
    const auto cell_of = [&](float v) {
        return static_cast<std::int32_t>(std::floor(v / size));
    };
    // A column along the normal: `radius` across, from `radius` above the
    // tangent plane (curved surface rising into the brush) down to `depth`
    // below it. The falloff is across the column only, so paint soaked deep
    // is as strong as at the surface.
    const float reach = std::max(radius, depth + size) + radius;
    std::vector<VoxelPbrChange> changes;
    const auto occupied = volume.cell_bounds();
    if (!occupied || opacity == 0.F)
        return changes;
    // Project the finite cylinder onto each axis. The old cube was four
    // radii across on every axis, even for a shallow surface stroke. Clip
    // to occupied bricks as well, so empty air above the object is skipped.
    // One cell of slack keeps boundary decisions in the original tests below.
    const auto axis_bounds = [&](float at, float axis, std::int32_t low,
                                 std::int32_t high) {
        const float across =
            radius * std::sqrt(std::max(0.F, 1.F - axis * axis));
        const float a = -(depth + size) * axis, b = radius * axis;
        const auto first =
            std::max({cell_of(at - reach), low,
                      cell_of(at + std::min(a, b) - across - size)});
        const auto last =
            std::min({cell_of(at + reach), high,
                      cell_of(at + std::max(a, b) + across + size)});
        return std::pair{first, last};
    };
    const auto xb =
        axis_bounds(center.x, n.x, occupied->first.x, occupied->second.x);
    const auto yb =
        axis_bounds(center.y, n.y, occupied->first.y, occupied->second.y);
    const auto zb =
        axis_bounds(center.z, n.z, occupied->first.z, occupied->second.z);
    if (xb.first > xb.second || yb.first > yb.second || zb.first > zb.second)
        return changes;
    // Resolve storage once per brick. Keep z/y/x visitation order so returned
    // transactions and overlapping dabs remain byte-identical to cell
    // traversal.
    const VoxelCoord lo = brick_key({xb.first, yb.first, zb.first});
    const VoxelCoord hi = brick_key({xb.second, yb.second, zb.second});
    const auto nx = static_cast<std::size_t>(hi.x - lo.x + 1);
    const auto ny = static_cast<std::size_t>(hi.y - lo.y + 1);
    struct CachedBrick {
        const float *density{};
        Brick *material{};
    };
    const auto nz = static_cast<std::size_t>(hi.z - lo.z + 1);
    // Bound metadata before multiplying dimensions. Public callers can ask
    // for arbitrarily deep columns across very widely separated sparse cells.
    constexpr std::size_t kMaxCachedBricks = 1U << 17U;
    if (nx > kMaxCachedBricks / ny || nx * ny > kMaxCachedBricks / nz)
        throw std::invalid_argument(
            "voxel paint exceeds working brick budget");
    std::vector<CachedBrick> cache(nx * ny * nz);
    const auto index = [&](VoxelCoord key) {
        return static_cast<std::size_t>(key.x - lo.x) +
               nx * (static_cast<std::size_t>(key.y - lo.y) +
                     ny * static_cast<std::size_t>(key.z - lo.z));
    };
    for (int z = lo.z; z <= hi.z; ++z)
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                const VoxelCoord key{x, y, z};
                auto &cached = cache[index(key)];
                cached.density = volume.density_brick(key).data();
                if (const auto found = bricks_.find(key);
                    found != bricks_.end())
                    cached.material = &found->second;
            }
    for (std::int32_t z = zb.first; z <= zb.second; ++z)
        for (std::int32_t y = yb.first; y <= yb.second; ++y)
            for (std::int32_t bx = lo.x; bx <= hi.x; ++bx) {
                const VoxelCoord key = brick_key({bx * 8, y, z});
                auto &cached = cache[index(key)];
                if (!cached.density)
                    continue;
                const auto end = std::min(xb.second, bx * 8 + 7);
                for (std::int32_t x = std::max(xb.first, bx * 8); x <= end;
                     ++x) {
                    const VoxelCoord cell{x, y, z};
                    const Vec3 p{(static_cast<float>(x) + 0.5F) * size,
                                 (static_cast<float>(y) + 0.5F) * size,
                                 (static_cast<float>(z) + 0.5F) * size};
                    const Vec3 d{p.x - center.x, p.y - center.y,
                                 p.z - center.z};
                    const float along = d.x * n.x + d.y * n.y + d.z * n.z;
                    if (-along > depth + size || along > radius)
                        continue;
                    const float across2 =
                        std::max(0.F, d.x * d.x + d.y * d.y + d.z * d.z -
                                          along * along);
                    if (across2 > radius * radius)
                        continue;
                    // Cells just outside the surface still shade the vertices
                    // between them and the inside, so the band's outer half is
                    // painted too.
                    const auto i = offset(cell);
                    if (cached.density[i] <= 0.F)
                        continue;
                    const float t = std::sqrt(across2) / radius;
                    const float falloff = 1.F - t * t * (3.F - 2.F * t);
                    float amount =
                        opacity * std::clamp(falloff * 1.5F, 0.F, 1.F);
                    if (coverage && amount > 0.F)
                        amount *= cell_coverage(coverage, cell, size);
                    if (!(amount > 0.F))
                        continue;
                    const auto *old =
                        cached.material && present(cached.material->present, i)
                            ? &cached.material->values[i]
                            : nullptr;
                    const VoxelPbr from = old ? *old : base;
                    const VoxelPbr to = mix_pbr(
                        from, source ? source(p) : material, amount, mask);
                    if (old && *old == to)
                        continue;
                    changes.push_back({cell, from, to, old != nullptr});
                    if (!cached.material)
                        cached.material =
                            &bricks_.try_emplace(key).first->second;
                    auto &brick = *cached.material;
                    if (!old) {
                        brick.present[i / 8] |=
                            static_cast<std::uint8_t>(1U << (i % 8));
                        ++brick.count;
                        ++samples_;
                    }
                    brick.values[i] = to;
                }
            }
    return changes;
}

std::vector<VoxelPbrChange>
SparseVoxelMaterial::fill(std::span<const VoxelCoord> cells, VoxelPbr material,
                          VoxelPbrMask mask, VoxelPbr base) {
    std::vector<VoxelPbrChange> changes;
    for (const auto cell : cells) {
        const auto *old = sample(cell);
        const VoxelPbr to = mix_pbr(old ? *old : base, material, 1.F, mask);
        if (old && *old == to)
            continue;
        changes.push_back({cell, old ? *old : VoxelPbr{}, to, old != nullptr});
        set(cell, &to);
    }
    return changes;
}

namespace {
// The averaged bytes of up to eight voxels, with the detail pattern -- a
// category -- taken from the voxel that weighs most among those with one,
// its depth averaged over all of them (a voxel without it counting as
// none), and its size that voxel's.
struct Weighed {
    std::array<std::uint8_t, kVoxelPbrBytes> bytes;
    float w;
};
std::array<std::uint8_t, kVoxelPbrBytes>
blend_weighed(std::span<const Weighed> samples, float total) {
    std::array<float, kVoxelPbrBytes> sum{};
    const Weighed *lead = nullptr;
    for (const auto &s : samples) {
        for (std::size_t i = 0; i < kVoxelDetailByte; ++i)
            sum[i] += s.w * static_cast<float>(s.bytes[i]);
        if (s.bytes[kVoxelDetailByte] != 0 &&
            (lead == nullptr || s.w > lead->w))
            lead = &s;
    }
    std::array<std::uint8_t, kVoxelPbrBytes> out{};
    for (std::size_t i = 0; i < kVoxelDetailByte; ++i)
        out[i] = static_cast<std::uint8_t>(
            std::lround(std::clamp(sum[i] / total, 0.F, 255.F)));
    const VoxelPbr none{};
    out[kVoxelDetailByte + 1] = none.detail_strength;
    out[kVoxelDetailByte + 2] = none.detail_scale;
    if (lead != nullptr) {
        float depth = 0.F;
        for (const auto &s : samples)
            if (s.bytes[kVoxelDetailByte] == lead->bytes[kVoxelDetailByte])
                depth +=
                    s.w * static_cast<float>(s.bytes[kVoxelDetailByte + 1]);
        out[kVoxelDetailByte] = lead->bytes[kVoxelDetailByte];
        out[kVoxelDetailByte + 1] = static_cast<std::uint8_t>(
            std::lround(std::clamp(depth / total, 0.F, 255.F)));
        out[kVoxelDetailByte + 2] = lead->bytes[kVoxelDetailByte + 2];
        if (out[kVoxelDetailByte + 1] == 0)
            out[kVoxelDetailByte] = 0;
    }
    return out;
}
} // namespace

SparseVoxelMaterial
SparseVoxelMaterial::resampled(float from_voxel, float to_voxel,
                               std::size_t max_samples) const {
    if (!std::isfinite(from_voxel) || !std::isfinite(to_voxel) ||
        from_voxel <= 0.F || to_voxel <= 0.F || max_samples == 0)
        throw std::invalid_argument("invalid paint resample grid or budget");
    if (from_voxel == to_voxel) {
        if (sample_count() > max_samples)
            throw std::invalid_argument(
                "paint resample exceeds sample budget");
        return *this;
    }
    // Integer refinement has no overlapping source footprints: every new
    // cell has exactly one owner. Copy directly into material bricks instead
    // of allocating and sorting an accumulator for each individual sample.
    const double ratio = static_cast<double>(from_voxel) / to_voxel;
    if (ratio >= 2.0 && ratio <= 200.0 && ratio == std::floor(ratio)) {
        const auto factor = static_cast<std::int64_t>(ratio);
        const auto copies = static_cast<std::size_t>(factor * factor * factor);
        if (sample_count() > max_samples / copies ||
            sample_count() > 8'000'000 / copies)
            throw std::invalid_argument(
                "paint resample exceeds sample budget");
        SparseVoxelMaterial out;
        each([&](VoxelCoord cell, const VoxelPbr &value) {
            const auto first = [&](std::int32_t axis) {
                const auto start = static_cast<std::int64_t>(axis) * factor;
                if (start < std::numeric_limits<std::int32_t>::min() ||
                    start + factor - 1 >
                        std::numeric_limits<std::int32_t>::max())
                    throw std::invalid_argument(
                        "paint resample coordinates out of range");
                return start;
            };
            const auto x0 = first(cell.x), y0 = first(cell.y),
                       z0 = first(cell.z);
            for (std::int64_t dz = 0; dz < factor; ++dz)
                for (std::int64_t dy = 0; dy < factor; ++dy)
                    for (std::int64_t dx = 0; dx < factor; ++dx)
                        out.put({static_cast<std::int32_t>(x0 + dx),
                                 static_cast<std::int32_t>(y0 + dy),
                                 static_cast<std::int32_t>(z0 + dz)},
                                value);
        });
        return out;
    }
    struct Contribution {
        std::uint16_t cell;
        Weighed sample;
    };
    // Bucket by material brick: a broad fractional resample must not allocate
    // a tree node and a separate vector for every output voxel.
    std::map<VoxelCoord, std::vector<Contribution>> projected;
    VoxelCoord last_key{};
    std::vector<Contribution> *last_bucket = nullptr;
    std::vector<double> wx, wy, wz;
    std::size_t visits = 0;
    constexpr std::size_t max_visits = 8'000'000;
    each([&](VoxelCoord cell, const VoxelPbr &value) {
        const auto range = [&](std::int32_t axis) {
            const double a = static_cast<double>(axis) * from_voxel / to_voxel;
            const double b =
                (static_cast<double>(axis) + 1.0) * from_voxel / to_voxel;
            const double first = std::floor(a), last = std::ceil(b) - 1.0;
            if (first < std::numeric_limits<std::int32_t>::min() ||
                last >= std::numeric_limits<std::int32_t>::max())
                throw std::invalid_argument(
                    "paint resample coordinates out of range");
            return std::pair{static_cast<std::int32_t>(first),
                             static_cast<std::int32_t>(last)};
        };
        const auto xb = range(cell.x), yb = range(cell.y), zb = range(cell.z);
        double work = 1.0;
        for (const auto &bounds : {xb, yb, zb})
            work *= static_cast<double>(bounds.second) - bounds.first + 1.0;
        if (work > static_cast<double>(max_visits - visits))
            throw std::invalid_argument("paint resample exceeds work budget");
        visits += static_cast<std::size_t>(work);
        const auto overlap = [&](std::int32_t source, std::int32_t target) {
            const double a = static_cast<double>(source) * from_voxel;
            const double b = static_cast<double>(target) * to_voxel;
            return std::max(0.0, std::min(a + from_voxel, b + to_voxel) -
                                     std::max(a, b)) /
                   from_voxel;
        };
        const auto weights = [&](std::vector<double> &out, std::int32_t axis,
                                 const auto &bounds) {
            out.resize(
                static_cast<std::size_t>(bounds.second - bounds.first + 1));
            for (auto target = bounds.first; target <= bounds.second; ++target)
                out[static_cast<std::size_t>(target - bounds.first)] =
                    overlap(axis, target);
        };
        weights(wx, cell.x, xb);
        weights(wy, cell.y, yb);
        weights(wz, cell.z, zb);
        const auto bytes = voxel_pbr_bytes(value);
        for (auto z = zb.first; z <= zb.second; ++z)
            for (auto y = yb.first; y <= yb.second; ++y)
                for (auto x = xb.first; x <= xb.second; ++x) {
                    const float weight = static_cast<float>(
                        wx[static_cast<std::size_t>(x - xb.first)] *
                        wy[static_cast<std::size_t>(y - yb.first)] *
                        wz[static_cast<std::size_t>(z - zb.first)]);
                    if (!(weight > 0.F))
                        continue;
                    const VoxelCoord target{x, y, z};
                    const auto key = brick_key(target);
                    if (last_bucket == nullptr || key != last_key) {
                        last_key = key;
                        last_bucket = &projected[key];
                    }
                    last_bucket->push_back(
                        {static_cast<std::uint16_t>(offset(target)),
                         {bytes, weight}});
                }
    });
    SparseVoxelMaterial out;
    std::vector<Weighed> ordered;
    for (const auto &[key, entries] : projected) {
        // A stable, 512-bin grouping is linear in the contributions and
        // keeps the original weighted-sum and detail-selection order.
        std::array<std::size_t, 513> starts{};
        for (const auto &entry : entries)
            ++starts[static_cast<std::size_t>(entry.cell) + 1];
        for (std::size_t i = 1; i < starts.size(); ++i)
            starts[i] += starts[i - 1];
        auto cursor = starts;
        ordered.resize(entries.size());
        for (const auto &entry : entries)
            ordered[cursor[entry.cell]++] = entry.sample;
        Brick brick;
        for (std::size_t cell = 0; cell < 512; ++cell) {
            if (starts[cell] == starts[cell + 1])
                continue;
            const auto samples =
                std::span<const Weighed>{ordered.data() + starts[cell],
                                         starts[cell + 1] - starts[cell]};
            float total = 0.F;
            for (const auto &sample : samples)
                total += sample.w;
            if (out.samples_ >= max_samples)
                throw std::invalid_argument(
                    "paint resample exceeds sample budget");
            brick.values[cell] = voxel_pbr_from(blend_weighed(samples, total));
            brick.present[cell / 8] |=
                static_cast<std::uint8_t>(1U << (cell % 8));
            ++brick.count;
            ++out.samples_;
        }
        out.bricks_.emplace(key, std::move(brick));
    }
    return out;
}

VoxelPbr SparseVoxelMaterial::at(Vec3 point, float voxel_size,
                                 VoxelPbr base) const {
    const float ux = point.x / voxel_size - 0.5F,
                uy = point.y / voxel_size - 0.5F,
                uz = point.z / voxel_size - 0.5F;
    const float fx = std::floor(ux), fy = std::floor(uy), fz = std::floor(uz);
    const auto ix = static_cast<std::int32_t>(fx),
               iy = static_cast<std::int32_t>(fy),
               iz = static_cast<std::int32_t>(fz);
    const float tx = ux - fx, ty = uy - fy, tz = uz - fz;
    std::array<Weighed, 8> samples{};
    std::size_t n = 0;
    const auto base_bytes = voxel_pbr_bytes(base);
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                const float w = (dx ? tx : 1.F - tx) * (dy ? ty : 1.F - ty) *
                                (dz ? tz : 1.F - tz);
                const auto *s = sample({ix + dx, iy + dy, iz + dz});
                samples[n++] = {s ? voxel_pbr_bytes(*s) : base_bytes, w};
            }
    return voxel_pbr_from(blend_weighed({samples.data(), n}, 1.F));
}

SparseVoxelMaterial::Blend
SparseVoxelMaterial::painted_blend(Vec3 point, float voxel_size) const {
    const auto painted = painted_at(point, voxel_size);
    if (!painted)
        return {};
    const float ux = point.x / voxel_size - 0.5F,
                uy = point.y / voxel_size - 0.5F,
                uz = point.z / voxel_size - 0.5F;
    const float fx = std::floor(ux), fy = std::floor(uy), fz = std::floor(uz);
    const auto ix = static_cast<std::int32_t>(fx),
               iy = static_cast<std::int32_t>(fy),
               iz = static_cast<std::int32_t>(fz);
    const float tx = ux - fx, ty = uy - fy, tz = uz - fz;
    float weight = 0.F;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx)
                if (sample({ix + dx, iy + dy, iz + dz}) != nullptr)
                    weight += (dx ? tx : 1.F - tx) * (dy ? ty : 1.F - ty) *
                              (dz ? tz : 1.F - tz);
    return {*painted, std::clamp(weight, 0.F, 1.F)};
}

std::optional<VoxelPbr>
SparseVoxelMaterial::painted_at(Vec3 point, float voxel_size) const {
    const float ux = point.x / voxel_size - 0.5F,
                uy = point.y / voxel_size - 0.5F,
                uz = point.z / voxel_size - 0.5F;
    const float fx = std::floor(ux), fy = std::floor(uy), fz = std::floor(uz);
    const auto ix = static_cast<std::int32_t>(fx),
               iy = static_cast<std::int32_t>(fy),
               iz = static_cast<std::int32_t>(fz);
    const float tx = ux - fx, ty = uy - fy, tz = uz - fz;
    std::array<Weighed, 8> samples{};
    std::size_t n = 0;
    float total = 0.F;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                const auto *s = sample({ix + dx, iy + dy, iz + dz});
                if (s == nullptr)
                    continue;
                const float w = std::max(1e-4F, (dx ? tx : 1.F - tx) *
                                                    (dy ? ty : 1.F - ty) *
                                                    (dz ? tz : 1.F - tz));
                total += w;
                samples[n++] = {voxel_pbr_bytes(*s), w};
            }
    if (!(total > 0.F))
        return std::nullopt;
    return voxel_pbr_from(blend_weighed({samples.data(), n}, total));
}

void SparseVoxelMaterial::undo(std::span<const VoxelPbrChange> changes) {
    for (const auto &change : changes)
        set(change.cell, change.had_before ? &change.before : nullptr);
}

void SparseVoxelMaterial::redo(std::span<const VoxelPbrChange> changes) {
    for (const auto &change : changes)
        set(change.cell, &change.after);
}

std::vector<std::uint8_t> SparseVoxelMaterial::encode() const {
    if (bricks_.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("too many material bricks");
    std::vector<std::uint8_t> out;
    write_u32(out, 3);
    write_u32(out, static_cast<std::uint32_t>(bricks_.size()));
    for (const auto &[key, brick] : bricks_) {
        write_u32(out, std::bit_cast<std::uint32_t>(key.x));
        write_u32(out, std::bit_cast<std::uint32_t>(key.y));
        write_u32(out, std::bit_cast<std::uint32_t>(key.z));
        out.insert(out.end(), brick.present.begin(), brick.present.end());
        for (std::size_t i = 0; i < 512; ++i)
            if (present(brick.present, i))
                write_pbr(out, brick.values[i]);
    }
    return out;
}

SparseVoxelMaterial
SparseVoxelMaterial::decode(std::span<const std::uint8_t> bytes) {
    std::size_t cursor{};
    const auto version = read_u32(bytes, cursor);
    if (version < 1 || version > 3)
        throw std::invalid_argument("unsupported voxel material version");
    const auto count = read_u32(bytes, cursor);
    if (count > (bytes.size() - cursor) / 76)
        throw std::invalid_argument("invalid voxel material brick count");
    SparseVoxelMaterial result;
    for (std::uint32_t n = 0; n < count; ++n) {
        VoxelCoord key{std::bit_cast<std::int32_t>(read_u32(bytes, cursor)),
                       std::bit_cast<std::int32_t>(read_u32(bytes, cursor)),
                       std::bit_cast<std::int32_t>(read_u32(bytes, cursor))};
        Brick brick;
        if (bytes.size() - cursor < brick.present.size())
            throw std::invalid_argument("truncated voxel material bitmap");
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(cursor),
                    brick.present.size(), brick.present.begin());
        cursor += brick.present.size();
        for (std::size_t i = 0; i < 512; ++i)
            if (present(brick.present, i)) {
                brick.values[i] = read_pbr(bytes, cursor, version);
                ++brick.count;
            }
        if (brick.count == 0 || !result.bricks_.emplace(key, brick).second)
            throw std::invalid_argument(
                "duplicate or empty voxel material brick");
        result.samples_ += brick.count;
    }
    if (cursor != bytes.size())
        throw std::invalid_argument("trailing voxel material bytes");
    return result;
}

} // namespace dcc
