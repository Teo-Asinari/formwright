#include "dcc/voxel_sculpt.hpp"

#include "dcc/detail/cell_index.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <exception>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define FORMWRIGHT_SWEEP_SSE2 1
#endif

namespace dcc {
namespace {
float clamp01(float value) { return std::clamp(value, 0.0F, 1.0F); }
float length(Vec3 value) {
    return std::sqrt(value.x * value.x + value.y * value.y +
                     value.z * value.z);
}
Vec3 subtract(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 lerp(Vec3 a, Vec3 b, float t) {
    return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t),
            std::lerp(a.z, b.z, t)};
}
VoxelCoord cell_for(Vec3 p, float size) {
    return {
        static_cast<std::int32_t>(std::floor(static_cast<double>(p.x) / size)),
        static_cast<std::int32_t>(std::floor(static_cast<double>(p.y) / size)),
        static_cast<std::int32_t>(
            std::floor(static_cast<double>(p.z) / size))};
}
Vec3 center(VoxelCoord c, float s) {
    return {(static_cast<float>(c.x) + 0.5F) * s,
            (static_cast<float>(c.y) + 0.5F) * s,
            (static_cast<float>(c.z) + 0.5F) * s};
}
float weight(float normalized, SculptFalloff falloff) {
    const float x = clamp01(1.0F - normalized);
    if (falloff == SculptFalloff::constant)
        return normalized <= 1.0F ? 1.0F : 0.0F;
    if (falloff == SculptFalloff::linear)
        return x;
    return x * x * (3.0F - 2.0F * x);
}
Vec3 xa_mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float xa_dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 xa_cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 xa_unit(Vec3 a) {
    const float n = length(a);
    return n > 1e-8F ? xa_mul(a, 1.0F / n) : Vec3{};
}
} // namespace

SculptAlpha sculpt_alpha_from_luma(std::uint32_t width, std::uint32_t height,
                                   std::vector<std::uint8_t> luma,
                                   float rotation, float scale,
                                   bool follow_stroke) {
    SculptAlpha alpha;
    alpha.width = width;
    alpha.height = height;
    alpha.luma = std::move(luma);
    alpha.rotation = rotation;
    alpha.scale = scale;
    alpha.follow_stroke = follow_stroke;
    return alpha;
}

SculptAlpha sculpt_alpha_from_rgba8(std::uint32_t width, std::uint32_t height,
                                    std::span<const std::uint8_t> rgba,
                                    float rotation, float scale,
                                    bool follow_stroke) {
    const auto n = static_cast<std::size_t>(width) * height;
    std::vector<std::uint8_t> luma(n, 0);
    const auto available = std::min(n, rgba.size() / 4);
    for (std::size_t i = 0; i < available; ++i) {
        const auto r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2];
        luma[i] =
            static_cast<std::uint8_t>((static_cast<unsigned>(r) + g + b) / 3U);
    }
    return sculpt_alpha_from_luma(width, height, std::move(luma), rotation,
                                  scale, follow_stroke);
}

void sculpt_alpha_axes(Vec3 normal, Vec3 stroke, bool follow_stroke,
                       float rotation, Vec3 &along, Vec3 &across) {
    Vec3 n = xa_unit(normal);
    if (length(n) == 0.0F)
        n = {0.0F, 0.0F, 1.0F};
    Vec3 a{};
    if (follow_stroke)
        a = subtract(stroke, xa_mul(n, xa_dot(stroke, n)));
    if (length(a) < 1e-12F) {
        const Vec3 axis = std::abs(n.x) < 0.9F ? Vec3{1.0F, 0.0F, 0.0F}
                                               : Vec3{0.0F, 1.0F, 0.0F};
        a = subtract(axis, xa_mul(n, xa_dot(axis, n)));
        if (length(a) < 1e-12F)
            a = {0.0F, 1.0F, 0.0F};
    }
    along = xa_unit(a);
    across = xa_unit(xa_cross(n, along));
    if (!(std::abs(rotation) > 1e-8F))
        return;
    const float c = std::cos(rotation), s = std::sin(rotation);
    const Vec3 rot_along{along.x * c + across.x * s,
                         along.y * c + across.y * s,
                         along.z * c + across.z * s};
    const Vec3 rot_across{-along.x * s + across.x * c,
                          -along.y * s + across.y * c,
                          -along.z * s + across.z * c};
    along = rot_along;
    across = rot_across;
}

bool SculptScreenProjection::project(Vec3 world, float &u, float &v) const {
    const float x = world.x, y = world.y, z = world.z;
    const float cw = m[12] * x + m[13] * y + m[14] * z + m[15];
    if (!(cw > 1e-8F) && !(cw < -1e-8F))
        return false;
    const float cx = m[0] * x + m[1] * y + m[2] * z + m[3];
    const float cy = m[4] * x + m[5] * y + m[6] * z + m[7];
    u = cx / cw;
    v = cy / cw;
    return true;
}

SculptScreenProjection sculpt_ortho_xy(float min_x, float max_x, float min_y,
                                       float max_y) {
    SculptScreenProjection p{};
    const float sx = 1.0F / (max_x - min_x);
    const float sy = 1.0F / (max_y - min_y);
    for (float &e : p.m)
        e = 0.0F;
    p.m[0] = sx;
    p.m[3] = -min_x * sx;
    p.m[5] = sy;
    p.m[7] = -min_y * sy;
    p.m[15] = 1.0F;
    return p;
}

SculptStencil sculpt_stencil_from_luma(std::uint32_t width,
                                       std::uint32_t height,
                                       std::vector<std::uint8_t> luma,
                                       float center_x, float center_y,
                                       float scale, float rotation) {
    SculptStencil stencil;
    stencil.width = width;
    stencil.height = height;
    stencil.luma = std::move(luma);
    stencil.center_x = center_x;
    stencil.center_y = center_y;
    stencil.scale = scale;
    stencil.rotation = rotation;
    stencil.visible = true;
    return stencil;
}

float sculpt_stencil_weight(const SculptStencil &stencil, float u, float v) {
    if (!stencil.visible || stencil.empty())
        return 1.0F;
    const float scale = std::isfinite(stencil.scale) && stencil.scale > 1e-6F
                            ? stencil.scale
                            : 0.5F;
    const float dx = u - stencil.center_x;
    const float dy = v - stencil.center_y;
    const float c = std::cos(stencil.rotation), s = std::sin(stencil.rotation);
    const float rx = dx * c + dy * s;
    const float ry = -dx * s + dy * c;
    const float aspect = stencil.height > 0
                             ? static_cast<float>(stencil.width) /
                                   static_cast<float>(stencil.height)
                             : 1.0F;
    const float su = 0.5F + rx / scale;
    const float sv = 0.5F + ry / (scale / aspect);
    if (su < 0.0F || su > 1.0F || sv < 0.0F || sv > 1.0F)
        return 1.0F;
    const float fx = su * static_cast<float>(stencil.width - 1);
    const float fy = sv * static_cast<float>(stencil.height - 1);
    const auto x0 = static_cast<std::uint32_t>(fx);
    const auto y0 = static_cast<std::uint32_t>(fy);
    const auto x1 = std::min(x0 + 1, stencil.width - 1);
    const auto y1 = std::min(y0 + 1, stencil.height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const auto at = [&](std::uint32_t col, std::uint32_t row) {
        return static_cast<float>(
            stencil.luma[static_cast<std::size_t>(row) * stencil.width + col]);
    };
    const float s0 = std::lerp(at(x0, y0), at(x1, y0), tx);
    const float s1 = std::lerp(at(x0, y1), at(x1, y1), tx);
    return std::lerp(s0, s1, ty) * (1.0F / 255.0F);
}

std::optional<float>
sculpt_stencil_sample(const SculptStencil &stencil, Vec3 world,
                      const SculptScreenProjection &screen) {
    if (!stencil.visible || stencil.empty())
        return std::nullopt;
    float u{}, v{};
    if (!screen.project(world, u, v))
        return std::nullopt;
    const float scale = std::isfinite(stencil.scale) && stencil.scale > 1e-6F
                            ? stencil.scale
                            : 0.5F;
    const float dx = u - stencil.center_x;
    const float dy = v - stencil.center_y;
    const float c = std::cos(stencil.rotation), s = std::sin(stencil.rotation);
    const float aspect = stencil.height > 0
                             ? static_cast<float>(stencil.width) /
                                   static_cast<float>(stencil.height)
                             : 1.0F;
    const float su = 0.5F + (dx * c + dy * s) / scale;
    const float sv = 0.5F + (-dx * s + dy * c) / (scale / aspect);
    if (!(su >= 0.0F && su <= 1.0F && sv >= 0.0F && sv <= 1.0F))
        return std::nullopt;
    return sculpt_stencil_weight(stencil, u, v);
}

float sculpt_stencil_weight(const SculptStencil &stencil, Vec3 world,
                            const SculptScreenProjection &screen) {
    if (!stencil.visible || stencil.empty())
        return 1.0F;
    float u{}, v{};
    if (!screen.project(world, u, v))
        return 1.0F;
    return sculpt_stencil_weight(stencil, u, v);
}

float sculpt_noise(Vec3 p) noexcept {
    // Three octaves of trilinearly blended value noise on a hashed lattice.
    const auto hash = [](std::int64_t x, std::int64_t y, std::int64_t z) {
        auto h = static_cast<std::uint64_t>(x) * 0x9E3779B97F4A7C15ULL ^
                 static_cast<std::uint64_t>(y) * 0xC2B2AE3D27D4EB4FULL ^
                 static_cast<std::uint64_t>(z) * 0x165667B19E3779F9ULL;
        h ^= h >> 31U;
        h *= 0xBF58476D1CE4E5B9ULL;
        h ^= h >> 29U;
        return static_cast<float>(h >> 40U) * (1.0F / 16777216.0F);
    };
    const auto octave = [&](float x, float y, float z) {
        const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
        const auto ix = static_cast<std::int64_t>(fx),
                   iy = static_cast<std::int64_t>(fy),
                   iz = static_cast<std::int64_t>(fz);
        const auto ease = [](float t) { return t * t * (3.0F - 2.0F * t); };
        const float tx = ease(x - fx), ty = ease(y - fy), tz = ease(z - fz);
        const auto lerp = [](float a, float b, float t) {
            return a + (b - a) * t;
        };
        float layer[2];
        for (int k = 0; k < 2; ++k) {
            const float a =
                lerp(hash(ix, iy, iz + k), hash(ix + 1, iy, iz + k), tx);
            const float b = lerp(hash(ix, iy + 1, iz + k),
                                 hash(ix + 1, iy + 1, iz + k), tx);
            layer[k] = lerp(a, b, ty);
        }
        return lerp(layer[0], layer[1], tz);
    };
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        return 0.5F;
    float sum = 0.0F, scale = 1.0F, weight = 1.0F, total = 0.0F;
    for (int o = 0; o < 3; ++o) {
        sum += weight * octave(p.x * scale, p.y * scale, p.z * scale);
        total += weight;
        scale *= 2.03F;
        weight *= 0.5F;
    }
    return sum / total;
}

float sculpt_noise_weight(Vec3 p, float amount, float feature) noexcept {
    amount = std::isfinite(amount) ? std::clamp(amount, 0.0F, 1.0F) : 0.0F;
    if (amount <= 0.0F || !(feature > 0.0F))
        return 1.0F;
    const float inv = 1.0F / feature;
    const float n = sculpt_noise({p.x * inv, p.y * inv, p.z * inv});
    // Contrast, so lumps read as lumps rather than a gentle ripple.
    const float t = std::clamp((n - 0.3F) / 0.4F, 0.0F, 1.0F);
    return 1.0F - amount + amount * t * t * (3.0F - 2.0F * t);
}

float sculpt_alpha_weight(const SculptAlpha &alpha, Vec3 offset, Vec3 along,
                          Vec3 across, float radius) {
    if (alpha.empty() || !(radius > 0.0F))
        return 1.0F;
    const float scale =
        std::isfinite(alpha.scale) && alpha.scale > 1e-6F ? alpha.scale : 1.0F;
    const float x = xa_dot(offset, along) / (radius * scale);
    const float y = xa_dot(offset, across) / (radius * scale);
    const float u = 0.5F + 0.5F * x;
    const float v = 0.5F + 0.5F * y;
    if (u < 0.0F || u > 1.0F || v < 0.0F || v > 1.0F)
        return 0.0F;
    const float fx = u * static_cast<float>(alpha.width - 1);
    const float fy = v * static_cast<float>(alpha.height - 1);
    const auto x0 = static_cast<std::uint32_t>(fx);
    const auto y0 = static_cast<std::uint32_t>(fy);
    const auto x1 = std::min(x0 + 1, alpha.width - 1);
    const auto y1 = std::min(y0 + 1, alpha.height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const auto at = [&](std::uint32_t col, std::uint32_t row) {
        return static_cast<float>(
            alpha.luma[static_cast<std::size_t>(row) * alpha.width + col]);
    };
    const float s0 = std::lerp(at(x0, y0), at(x1, y0), tx);
    const float s1 = std::lerp(at(x0, y1), at(x1, y1), tx);
    return std::lerp(s0, s1, ty) * (1.0F / 255.0F);
}

SparseVoxelVolume::SparseVoxelVolume(float voxel_size)
    : voxel_size_(voxel_size) {
    if (!std::isfinite(voxel_size) || voxel_size <= 0.0F)
        throw std::invalid_argument("voxel size must be finite and positive");
}
namespace {
void put_u32(std::vector<std::uint8_t> &out, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
std::uint32_t get_u32(std::span<const std::uint8_t> in, std::size_t &at) {
    if (in.size() - at < 4)
        throw std::invalid_argument("truncated voxel volume");
    std::uint32_t v{};
    for (unsigned i = 0; i < 4; ++i)
        v |= static_cast<std::uint32_t>(in[at++]) << (8 * i);
    return v;
}
} // namespace
std::vector<std::uint8_t> SparseVoxelVolume::encode() const {
    std::vector<VoxelCoord> keys;
    keys.reserve(bricks_.size());
    for (const auto &[key, brick] : bricks_)
        if (brick.active != 0)
            keys.push_back(key);
    std::sort(keys.begin(), keys.end());
    std::vector<std::uint8_t> out;
    out.reserve(12 + keys.size() * (12 + 1024));
    put_u32(out, 1U);
    put_u32(out, std::bit_cast<std::uint32_t>(voxel_size_));
    put_u32(out, static_cast<std::uint32_t>(keys.size()));
    for (const auto key : keys) {
        put_u32(out, std::bit_cast<std::uint32_t>(key.x));
        put_u32(out, std::bit_cast<std::uint32_t>(key.y));
        put_u32(out, std::bit_cast<std::uint32_t>(key.z));
        for (const float d : bricks_.at(key).values) {
            const auto q = static_cast<std::uint16_t>(
                std::lround(std::clamp(d, 0.F, 1.F) * 65535.F));
            out.push_back(static_cast<std::uint8_t>(q));
            out.push_back(static_cast<std::uint8_t>(q >> 8));
        }
    }
    return out;
}
SparseVoxelVolume
SparseVoxelVolume::decode(std::span<const std::uint8_t> bytes) {
    std::size_t at = 0;
    if (get_u32(bytes, at) != 1U)
        throw std::invalid_argument("unsupported voxel volume version");
    const float voxel = std::bit_cast<float>(get_u32(bytes, at));
    SparseVoxelVolume out(voxel);
    const auto count = get_u32(bytes, at);
    if (count > (bytes.size() - at) / (12 + 1024))
        throw std::invalid_argument("invalid voxel volume brick count");
    for (std::uint32_t b = 0; b < count; ++b) {
        const VoxelCoord key{std::bit_cast<std::int32_t>(get_u32(bytes, at)),
                             std::bit_cast<std::int32_t>(get_u32(bytes, at)),
                             std::bit_cast<std::int32_t>(get_u32(bytes, at))};
        Brick brick;
        for (auto &d : brick.values) {
            const auto q = static_cast<std::uint16_t>(
                bytes[at] | (static_cast<unsigned>(bytes[at + 1]) << 8U));
            at += 2;
            d = static_cast<float>(q) / 65535.F;
            if (d > 0.F)
                ++brick.active;
        }
        if (brick.active == 0)
            continue;
        out.active_voxels_ += brick.active;
        if (!out.bricks_.emplace(key, brick).second)
            throw std::invalid_argument("duplicate voxel volume brick");
    }
    if (at != bytes.size())
        throw std::invalid_argument("trailing voxel volume bytes");
    return out;
}
namespace {
// Floor division keeps negative coordinates in the same 8^3 brick convention.
std::int32_t brick_axis(std::int32_t x) { return x / 8 - (x % 8 < 0 ? 1 : 0); }
VoxelCoord brick_for(VoxelCoord c) {
    return {brick_axis(c.x), brick_axis(c.y), brick_axis(c.z)};
}
std::size_t brick_offset(VoxelCoord c) {
    const auto local = [](std::int32_t x) {
        return static_cast<std::size_t>((x % 8 + 8) % 8);
    };
    return local(c.x) + 8 * local(c.y) + 64 * local(c.z);
}
// Floor division in 64 bits, for the neighbours of a sample at the int32
// limits.
std::int32_t brick_axis_wide(std::int64_t x) {
    const std::int64_t b = x >= 0 ? x / 8 : -((-x + 7) / 8);
    return static_cast<std::int32_t>(
        std::clamp<std::int64_t>(b, std::numeric_limits<std::int32_t>::min(),
                                 std::numeric_limits<std::int32_t>::max()));
}
// Extraction reads one sample before a brick and two past its start of the
// next (samples 8k-1 .. 8k+8). These bounds keep that padded block, and the
// 8*key origin, inside int32 instead of leaving the overflow to the extraction
// loop.
constexpr std::int32_t kMinBrick =
    std::numeric_limits<std::int32_t>::min() / 8 + 1;
constexpr std::int32_t kMaxBrick =
    (std::numeric_limits<std::int32_t>::max() - 8) / 8;
} // namespace
std::size_t SparseVoxelVolume::BrickHash::operator()(
    const VoxelCoord &cell) const noexcept {
    auto mix = [](std::int32_t v) {
        return static_cast<std::uint64_t>(static_cast<std::uint32_t>(v));
    };
    std::uint64_t h =
        mix(cell.x) * 0x9E3779B97F4A7C15ULL ^
        (mix(cell.y) + 0x9E3779B97F4A7C15ULL) * 0xC2B2AE3D27D4EB4FULL ^
        (mix(cell.z) + 0xC2B2AE3D27D4EB4FULL) * 0x165667B19E3779F9ULL;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 32;
    return static_cast<std::size_t>(h);
}
float SparseVoxelVolume::density(VoxelCoord cell) const noexcept {
    const auto it = bricks_.find(brick_for(cell));
    return it == bricks_.end() ? 0.0F : it->second.values[brick_offset(cell)];
}
std::span<const float>
SparseVoxelVolume::density_brick(VoxelCoord key) const noexcept {
    const auto it = bricks_.find(key);
    return it == bricks_.end() ? std::span<const float>{}
                               : std::span<const float>{it->second.values};
}
// Bounds follow brick membership. A new brick only widens them, so they are
// widened in place; a removed one invalidates them only when it sat on their
// edge. Scanning every brick again whenever a dab added one was a fifth of a
// big brush's frame.
void SparseVoxelVolume::brick_added(VoxelCoord key) noexcept {
    if (!bounds_ready_)
        return;
    const VoxelCoord lo{key.x * 8, key.y * 8, key.z * 8};
    const VoxelCoord hi{key.x * 8 + 7, key.y * 8 + 7, key.z * 8 + 7};
    if (!bounds_cache_) {
        bounds_cache_ = std::pair{lo, hi};
        return;
    }
    auto &[a, b] = *bounds_cache_;
    a = {std::min(a.x, lo.x), std::min(a.y, lo.y), std::min(a.z, lo.z)};
    b = {std::max(b.x, hi.x), std::max(b.y, hi.y), std::max(b.z, hi.z)};
}
void SparseVoxelVolume::brick_removed(VoxelCoord key) noexcept {
    if (!bounds_ready_ || !bounds_cache_)
        return;
    const auto &[a, b] = *bounds_cache_;
    if (key.x * 8 == a.x || key.y * 8 == a.y || key.z * 8 == a.z ||
        key.x * 8 + 7 == b.x || key.y * 8 + 7 == b.y || key.z * 8 + 7 == b.z)
        bounds_ready_ = false;
}
void SparseVoxelVolume::invalidate_cache() noexcept {
    clear_surface_index();
    bounds_ready_ = false;
    cache_.clear();
    dirty_.clear();
    changed_.clear();
    touched_.reset();
    cache_ready_ = false;
}
void SparseVoxelVolume::touch(VoxelCoord cell) {
    // Nothing to invalidate before the first remesh.
    if (!cache_ready_)
        return;
    // A sample decides the sign of the lattice edges it ends, and the dual
    // vertex of each of the eight cells it is a corner of; the quads using
    // those vertices hang off lattice edges up to one sample away on every
    // axis. So the bricks owning edges that start in [cell-1, cell+1] lose
    // validity: one brick in a brick's interior, up to eight at a corner. A
    // stroke walks one region at a time, so remembering the last range keeps
    // this off the per-sample hot path. Most writes land inside a brick, one
    // cell or more from its faces, where the whole range is that one brick.
    const auto inner = [](std::int32_t v) {
        const auto l = (v % 8 + 8) % 8;
        return l >= 1 && l <= 6;
    };
    VoxelCoord lo, hi;
    if (inner(cell.x) && inner(cell.y) && inner(cell.z)) {
        lo = hi = brick_for(cell);
    } else {
        lo = {brick_axis_wide(static_cast<std::int64_t>(cell.x) - 1),
              brick_axis_wide(static_cast<std::int64_t>(cell.y) - 1),
              brick_axis_wide(static_cast<std::int64_t>(cell.z) - 1)};
        hi = {brick_axis_wide(static_cast<std::int64_t>(cell.x) + 1),
              brick_axis_wide(static_cast<std::int64_t>(cell.y) + 1),
              brick_axis_wide(static_cast<std::int64_t>(cell.z) + 1)};
    }
    if (touched_ && touched_->first == lo && touched_->second == hi)
        return;
    touched_ = std::pair{lo, hi};
    for (auto z = lo.z; z <= hi.z; ++z)
        for (auto y = lo.y; y <= hi.y; ++y)
            for (auto x = lo.x; x <= hi.x; ++x)
                dirty_.insert({x, y, z});
}
void SparseVoxelVolume::set_density(VoxelCoord cell, float value) {
    if (!std::isfinite(value))
        throw std::invalid_argument("density must be finite");
    value = clamp01(value);
    if (value <= 0.00001F)
        value = 0.0F;
    const auto key = brick_for(cell);
    auto it = bricks_.find(key);
    if (it == bricks_.end()) {
        if (value == 0.0F)
            return;
        it = bricks_.try_emplace(key).first;
        brick_added(key);
    }
    auto &brick = it->second;
    auto &old = brick.values[brick_offset(cell)];
    if (old == value)
        return;
    touch(cell);
    if (old == 0.0F && value != 0.0F) {
        ++brick.active;
        ++active_voxels_;
    }
    if (old != 0.0F && value == 0.0F) {
        --brick.active;
        --active_voxels_;
    }
    old = value;
    if (brick.active == 0) {
        bricks_.erase(it);
        brick_removed(key);
    }
}
namespace {
// The 3x3x3 neighbourhood of bricks a write to `cell` dirties (see
// SparseVoxelVolume::touch), as bits (dx + 3 dy + 9 dz), each axis -1..1.
std::uint32_t reach_bits(VoxelCoord cell) noexcept {
    const auto axis = [](std::int32_t v) {
        const auto l = (v % 8 + 8) % 8;
        return 2U | (l == 0 ? 1U : 0U) | (l == 7 ? 4U : 0U);
    };
    const unsigned ax = axis(cell.x), ay = axis(cell.y), az = axis(cell.z);
    if (ax == 2U && ay == 2U && az == 2U)
        return 1U << 13U;
    std::uint32_t bits = 0;
    for (unsigned dz = 0; dz < 3; ++dz)
        if ((az >> dz) & 1U)
            for (unsigned dy = 0; dy < 3; ++dy)
                if ((ay >> dy) & 1U)
                    for (unsigned dx = 0; dx < 3; ++dx)
                        if ((ax >> dx) & 1U)
                            bits |= 1U << (dx + 3 * dy + 9 * dz);
    return bits;
}
} // namespace
// A big dab's writes, a brick layer per task. Writes sorted by z fall into
// runs that each cover one layer of bricks, and no brick is in two layers, so
// layers update their own bricks side by side; only creating and erasing
// bricks -- which changes the map -- is left to this thread. Returns false,
// having changed nothing, when the writes are not in that order.
bool SparseVoxelVolume::set_densities_by_layer(
    std::span<const CellWrite> writes) {
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 1; i < writes.size(); ++i) {
        const auto before = brick_axis(writes[i - 1].cell.z),
                   now = brick_axis(writes[i].cell.z);
        if (now < before)
            return false;
        if (now != before)
            starts.push_back(i);
    }
    starts.push_back(writes.size());
    for (const auto &w : writes)
        if (!std::isfinite(w.density))
            throw std::invalid_argument("density must be finite");
    const auto stored = [](float density) {
        const float value = clamp01(density);
        return value <= 0.00001F ? 0.0F : value;
    };
    const std::size_t layers = starts.size() - 1;
    // 1. Bricks that a non-empty write needs and that do not exist yet.
    std::vector<std::vector<VoxelCoord>> missing(layers);
    detail::parallel_for(layers, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t l = begin; l < end; ++l) {
            VoxelCoord current{};
            bool have = false, found = false;
            for (std::size_t i = starts[l]; i < starts[l + 1]; ++i) {
                const auto key = brick_for(writes[i].cell);
                if (!have || !(key == current)) {
                    current = key;
                    have = true;
                    found = bricks_.find(key) != bricks_.end() ||
                            (!missing[l].empty() && missing[l].back() == key);
                }
                if (!found && stored(writes[i].density) != 0.0F) {
                    missing[l].push_back(key);
                    found = true;
                }
            }
        }
    });
    for (const auto &list : missing)
        for (const auto key : list)
            if (bricks_.try_emplace(key).second)
                brick_added(key);
    // 2. The writes, in their own order within each layer.
    struct Layer {
        long long active = 0;
        std::unordered_map<VoxelCoord, std::uint32_t, BrickHash> reach;
        std::vector<VoxelCoord> emptied;
    };
    std::vector<Layer> out(layers);
    const bool track = cache_ready_;
    detail::parallel_for(layers, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t l = begin; l < end; ++l) {
            auto &layer = out[l];
            VoxelCoord current{};
            bool have = false;
            Brick *brick = nullptr;
            std::uint32_t *mask = nullptr;
            for (std::size_t i = starts[l]; i < starts[l + 1]; ++i) {
                const auto &w = writes[i];
                const auto key = brick_for(w.cell);
                if (!have || !(key == current)) {
                    current = key;
                    have = true;
                    const auto it = bricks_.find(key);
                    brick = it == bricks_.end() ? nullptr : &it->second;
                    mask = track ? &layer.reach[key] : nullptr;
                }
                if (brick == nullptr)
                    continue; // only empty writes to an absent brick
                const float value = stored(w.density);
                auto &old = brick->values[brick_offset(w.cell)];
                if (old == value)
                    continue;
                if (mask != nullptr)
                    *mask |= reach_bits(w.cell);
                if (old == 0.0F && value != 0.0F) {
                    ++brick->active;
                    ++layer.active;
                }
                if (old != 0.0F && value == 0.0F) {
                    --brick->active;
                    --layer.active;
                    if (brick->active == 0)
                        layer.emptied.push_back(key);
                }
                old = value;
            }
        }
    });
    // 3. Counts, emptied bricks and the dirty set, back on this thread.
    for (auto &layer : out) {
        active_voxels_ = static_cast<std::size_t>(
            static_cast<long long>(active_voxels_) + layer.active);
        for (const auto key : layer.emptied) {
            const auto it = bricks_.find(key);
            if (it != bricks_.end() && it->second.active == 0) {
                bricks_.erase(it);
                brick_removed(key);
            }
        }
        if (!layer.reach.empty())
            touched_.reset();
        for (const auto &[key, bits] : layer.reach)
            for (unsigned b = 0; b < 27; ++b)
                if ((bits >> b) & 1U)
                    dirty_.insert(
                        {key.x + static_cast<std::int32_t>(b % 3) - 1,
                         key.y + static_cast<std::int32_t>(b / 3 % 3) - 1,
                         key.z + static_cast<std::int32_t>(b / 9) - 1});
    }
    // A brick made in step 1 that every write then left empty.
    for (const auto &list : missing)
        for (const auto key : list) {
            const auto it = bricks_.find(key);
            if (it != bricks_.end() && it->second.active == 0) {
                bricks_.erase(it);
                brick_removed(key);
            }
        }
    return true;
}
void SparseVoxelVolume::set_densities(std::span<const CellWrite> writes) {
    if (writes.size() >= (std::size_t{1} << 14) &&
        set_densities_by_layer(writes))
        return;
    // Which neighbouring bricks each written brick's cells reach (see
    // touch()), as a 3x3x3 bit mask per brick. A big dab writes a hundred
    // thousand cells in a few hundred bricks; folding the dirty bricks here
    // and adding them to the ordered dirty set once per brick, rather than
    // once per cell on a brick face, was a quarter of the dab.
    std::unordered_map<VoxelCoord, std::uint32_t, BrickHash> reach;
    std::uint32_t *mask = nullptr;
    VoxelCoord current{};
    auto it = bricks_.end();
    bool have_current = false;
    for (const auto &w : writes) {
        if (!std::isfinite(w.density))
            throw std::invalid_argument("density must be finite");
        float value = clamp01(w.density);
        if (value <= 0.00001F)
            value = 0.0F;
        const auto key = brick_for(w.cell);
        if (!have_current || !(key == current)) {
            it = bricks_.find(key);
            current = key;
            have_current = true;
            mask = cache_ready_ ? &reach[key] : nullptr;
        }
        if (it == bricks_.end()) {
            if (value == 0.0F)
                continue;
            it = bricks_.try_emplace(key).first;
            brick_added(key);
        }
        auto &brick = it->second;
        auto &old = brick.values[brick_offset(w.cell)];
        if (old == value)
            continue;
        if (mask != nullptr) {
            const auto axis = [](std::int32_t v) {
                const auto l = (v % 8 + 8) % 8;
                return 2U | (l == 0 ? 1U : 0U) | (l == 7 ? 4U : 0U);
            };
            const unsigned ax = axis(w.cell.x), ay = axis(w.cell.y),
                           az = axis(w.cell.z);
            if (ax == 2U && ay == 2U && az == 2U) {
                *mask |= 1U << 13U;
            } else {
                for (unsigned dz = 0; dz < 3; ++dz)
                    if ((az >> dz) & 1U)
                        for (unsigned dy = 0; dy < 3; ++dy)
                            if ((ay >> dy) & 1U)
                                for (unsigned dx = 0; dx < 3; ++dx)
                                    if ((ax >> dx) & 1U)
                                        *mask |= 1U << (dx + 3 * dy + 9 * dz);
            }
        }
        if (old == 0.0F && value != 0.0F) {
            ++brick.active;
            ++active_voxels_;
        }
        if (old != 0.0F && value == 0.0F) {
            --brick.active;
            --active_voxels_;
        }
        old = value;
        if (brick.active == 0) {
            bricks_.erase(it);
            brick_removed(key);
            it = bricks_.end();
        }
    }
    if (reach.empty())
        return;
    touched_.reset();
    for (const auto &[key, bits] : reach)
        for (unsigned b = 0; b < 27; ++b)
            if ((bits >> b) & 1U)
                dirty_.insert(
                    {key.x + static_cast<std::int32_t>(b % 3) - 1,
                     key.y + static_cast<std::int32_t>(b / 3 % 3) - 1,
                     key.z + static_cast<std::int32_t>(b / 9) - 1});
}
std::size_t SparseVoxelVolume::memory_bytes() const noexcept {
    return bricks_.size() * (sizeof(VoxelCoord) + sizeof(Brick));
}

std::vector<std::vector<VoxelCoord>>
SparseVoxelVolume::pieces(float iso) const {
    std::vector<VoxelCoord> inside;
    for (const auto &[key, brick] : bricks_)
        for (int z = 0; z < 8; ++z)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x)
                    if (brick.values[static_cast<std::size_t>(x + 8 * y +
                                                              64 * z)] >= iso)
                        inside.push_back(
                            {key.x * 8 + x, key.y * 8 + y, key.z * 8 + z});
    std::sort(inside.begin(), inside.end());
    const auto pack = [](VoxelCoord c) {
        constexpr std::int64_t bias = 1 << 20;
        return (static_cast<std::uint64_t>(c.x + bias) << 42) |
               (static_cast<std::uint64_t>(c.y + bias) << 21) |
               static_cast<std::uint64_t>(c.z + bias);
    };
    std::unordered_map<std::uint64_t, std::uint32_t> at;
    at.reserve(inside.size());
    for (std::size_t i = 0; i < inside.size(); ++i)
        at.emplace(pack(inside[i]), static_cast<std::uint32_t>(i));
    std::vector<std::uint32_t> parent(inside.size());
    std::iota(parent.begin(), parent.end(), 0U);
    const auto root = [&](std::uint32_t i) {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    };
    for (std::size_t i = 0; i < inside.size(); ++i)
        for (const VoxelCoord step :
             {VoxelCoord{1, 0, 0}, VoxelCoord{0, 1, 0}, VoxelCoord{0, 0, 1}}) {
            const auto it =
                at.find(pack({inside[i].x + step.x, inside[i].y + step.y,
                              inside[i].z + step.z}));
            if (it == at.end())
                continue;
            const auto a = root(static_cast<std::uint32_t>(i)),
                       b = root(it->second);
            if (a != b)
                parent[std::max(a, b)] = std::min(a, b);
        }
    // Roots are each piece's lowest cell (inside is sorted), so pieces come
    // out in a fixed order before the stable sort by size.
    std::unordered_map<std::uint32_t, std::size_t> piece_of;
    std::vector<std::vector<VoxelCoord>> out;
    for (std::size_t i = 0; i < inside.size(); ++i) {
        const auto r = root(static_cast<std::uint32_t>(i));
        const auto [it, inserted] = piece_of.try_emplace(r, out.size());
        if (inserted)
            out.emplace_back();
        out[it->second].push_back(inside[i]);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return a.size() > b.size();
    });
    return out;
}
std::map<VoxelCoord, float> SparseVoxelVolume::cells() const {
    std::map<VoxelCoord, float> result;
    for (const auto &[key, brick] : bricks_)
        for (int z = 0; z < 8; ++z)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const float value = brick.values[static_cast<std::size_t>(
                        x + 8 * y + 64 * z)];
                    if (value != 0.0F)
                        result.emplace(VoxelCoord{key.x * 8 + x, key.y * 8 + y,
                                                  key.z * 8 + z},
                                       value);
                }
    return result;
}
namespace {
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 add3(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 scale3(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
// Closest point on triangle abc to p, by Voronoi region (Ericson, Real-Time
// Collision Detection, 5.1.5). Callers skip degenerate triangles.
Vec3 closest_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = subtract(b, a), ac = subtract(c, a), ap = subtract(p, a);
    const float d1 = dot3(ab, ap), d2 = dot3(ac, ap);
    if (d1 <= 0.0F && d2 <= 0.0F)
        return a;
    const Vec3 bp = subtract(p, b);
    const float d3 = dot3(ab, bp), d4 = dot3(ac, bp);
    if (d3 >= 0.0F && d4 <= d3)
        return b;
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0F && d1 >= 0.0F && d3 <= 0.0F)
        return add3(a, scale3(ab, d1 / (d1 - d3)));
    const Vec3 cp = subtract(p, c);
    const float d5 = dot3(ab, cp), d6 = dot3(ac, cp);
    if (d6 >= 0.0F && d5 <= d6)
        return c;
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0F && d2 >= 0.0F && d6 <= 0.0F)
        return add3(a, scale3(ac, d2 / (d2 - d6)));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0F && d4 - d3 >= 0.0F && d5 - d6 >= 0.0F)
        return add3(
            b, scale3(subtract(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    const float denom = 1.0F / (va + vb + vc);
    return add3(a, add3(scale3(ab, vb * denom), scale3(ac, vc * denom)));
}
float component(Vec3 p, int axis) {
    return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
}
// The fallback for input with no volume at all -- a lone sheet, a single
// triangle: mark the cells its surface passes through, and never invent an
// interior it does not have.
void sample_surface(const Mesh &mesh, SparseVoxelVolume &result,
                    float voxel_size, std::uint64_t max_cells) {
    std::uint64_t samples = 0;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[i]].position,
                   b = mesh.vertices[mesh.indices[i + 1]].position,
                   c = mesh.vertices[mesh.indices[i + 2]].position;
        const double requested =
            std::ceil(static_cast<double>(std::max({length(subtract(a, b)),
                                                    length(subtract(b, c)),
                                                    length(subtract(c, a))})) /
                      voxel_size);
        if (!std::isfinite(requested) || requested > 4000.0)
            throw std::invalid_argument(
                "surface sampling budget exceeded; increase voxel size");
        const int steps = std::max(1, static_cast<int>(requested));
        samples += static_cast<std::uint64_t>(steps + 1) *
                   static_cast<std::uint64_t>(steps + 2) / 2;
        if (samples > max_cells)
            throw std::invalid_argument(
                "surface sampling budget exceeded; increase voxel size");
        for (int u = 0; u <= steps; ++u)
            for (int v = 0; v <= steps - u; ++v) {
                const float fu = static_cast<float>(u) /
                                 static_cast<float>(steps),
                            fv = static_cast<float>(v) /
                                 static_cast<float>(steps);
                result.set_density(
                    cell_for({a.x + (b.x - a.x) * fu + (c.x - a.x) * fv,
                              a.y + (b.y - a.y) * fu + (c.y - a.y) * fv,
                              a.z + (b.z - a.z) * fu + (c.z - a.z) * fv},
                             voxel_size),
                    1.0F);
            }
    }
}
} // namespace
// Solid voxelization that survives real meshes. Inside is decided by rays
// along all three axes, each keeping a winding number -- signed crossings, not
// parity -- and a cell is solid when at least two of the three agree. A closed
// mesh gets the same answer on every axis; a hole, a pole of degenerate
// triangles or a seam of duplicated vertices only misleads the rays that pass
// through it, and those are outvoted. The strict closed-mesh check this
// replaces sent UV spheres, cylinders and tori -- and any scan -- down the
// surface-sampling path, which never fills: they came out one-cell hollow
// shells.
//
// Near the surface the field is the signed distance band the brushes keep,
// from the exact distance to the closest triangle, so the first dab already
// works on real distances instead of a binary 0/1 field.
SparseVoxelVolume SparseVoxelVolume::voxelize(const Mesh &mesh,
                                              float voxel_size) {
    SparseVoxelVolume result(voxel_size);
    if (mesh.indices.size() % 3 != 0)
        throw std::invalid_argument("mesh indices must describe triangles");
    if (mesh.indices.empty())
        return result;
    Vec3 lo{std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max()};
    Vec3 hi{-lo.x, -lo.y, -lo.z};
    for (const auto index : mesh.indices) {
        if (index >= mesh.vertices.size())
            throw std::invalid_argument("mesh index out of range");
        const auto p = mesh.vertices[index].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            throw std::invalid_argument("mesh position must be finite");
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    const auto checked_cell = [&](float v) {
        const double c = std::floor(static_cast<double>(v) / voxel_size);
        if (c < std::numeric_limits<std::int32_t>::min() + 64.0 ||
            c > std::numeric_limits<std::int32_t>::max() - 64.0)
            throw std::invalid_argument("voxel coordinates out of range");
        return static_cast<std::int64_t>(c);
    };
    // The grid reaches a band plus one cell past the mesh, so the outside half
    // of the distance band has room.
    const auto pad = static_cast<std::int64_t>(kSculptBand) + 1;
    const std::array<std::int64_t, 3> first{checked_cell(lo.x) - pad,
                                            checked_cell(lo.y) - pad,
                                            checked_cell(lo.z) - pad};
    const std::array<std::int64_t, 3> last{checked_cell(hi.x) + pad,
                                           checked_cell(hi.y) + pad,
                                           checked_cell(hi.z) + pad};
    const std::array<std::uint64_t, 3> n{
        static_cast<std::uint64_t>(last[0] - first[0] + 1),
        static_cast<std::uint64_t>(last[1] - first[1] + 1),
        static_cast<std::uint64_t>(last[2] - first[2] + 1)};
    // 400 voxels across a cube-shaped bound: sculpture resolution, with room
    // to spare.
    constexpr std::uint64_t max_cells = 64'000'000;
    if (n[0] > max_cells || n[1] > max_cells / n[0] ||
        n[2] > max_cells / (n[0] * n[1]))
        throw std::invalid_argument("voxelization exceeds 64 million bounding "
                                    "cells; increase voxel size");
    const auto index_of = [&](std::int64_t x, std::int64_t y, std::int64_t z) {
        return static_cast<std::size_t>(x - first[0]) +
               static_cast<std::size_t>(n[0]) *
                   (static_cast<std::size_t>(y - first[1]) +
                    static_cast<std::size_t>(n[1]) *
                        static_cast<std::size_t>(z - first[2]));
    };
    struct Triangle {
        Vec3 a, b, c;
    };
    std::vector<Triangle> triangles;
    triangles.reserve(mesh.indices.size() / 3);
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        const Triangle t{mesh.vertices[mesh.indices[i]].position,
                         mesh.vertices[mesh.indices[i + 1]].position,
                         mesh.vertices[mesh.indices[i + 2]].position};
        const Vec3 ab = subtract(t.b, t.a), ac = subtract(t.c, t.a);
        const Vec3 normal{ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z,
                          ab.x * ac.y - ab.y * ac.x};
        if (dot3(normal, normal) > 0.0F)
            triangles.push_back(t); // degenerate ones carry no area
    }
    const std::size_t total = static_cast<std::size_t>(n[0] * n[1] * n[2]);

    // 1. Winding votes, one ray family per axis.
    std::vector<std::uint8_t> votes(total, 0);
    std::uint64_t raster_work = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const int u = (axis + 1) % 3, v = (axis + 2) % 3; // u x v = axis
        const auto nu =
            static_cast<std::size_t>(n[static_cast<std::size_t>(u)]);
        const auto nv =
            static_cast<std::size_t>(n[static_cast<std::size_t>(v)]);
        const std::int64_t fu = first[static_cast<std::size_t>(u)],
                           fv = first[static_cast<std::size_t>(v)];
        std::vector<std::vector<std::pair<double, std::int8_t>>> rows(nu * nv);
        const auto orient = [&](Vec3 p, Vec3 q, double pu, double pv) {
            return (static_cast<double>(component(q, u)) - component(p, u)) *
                       (pv - component(p, v)) -
                   (static_cast<double>(component(q, v)) - component(p, v)) *
                       (pu - component(p, u));
        };
        // Half-open edges hand a shared projected edge to exactly one
        // triangle.
        const auto inclusive = [&](Vec3 p, Vec3 q) {
            return component(q, v) > component(p, v) ||
                   (component(q, v) == component(p, v) &&
                    component(q, u) < component(p, u));
        };
        for (const auto &t : triangles) {
            Vec3 a = t.a, b = t.b, c = t.c;
            double area =
                orient(a, b, component(c, u),
                       component(c, v)); // the normal's `axis` component
            if (area == 0.0)
                continue;
            // Marching along +axis, a face whose normal points along it is an
            // exit.
            const std::int8_t step = area > 0.0 ? -1 : 1;
            if (area < 0.0) {
                std::swap(b, c);
                area = -area;
            }
            const auto cu0 = std::max(
                fu, checked_cell(std::min(
                        {component(a, u), component(b, u), component(c, u)})));
            const auto cu1 = std::min(
                fu + static_cast<std::int64_t>(nu) - 1,
                checked_cell(std::max(
                    {component(a, u), component(b, u), component(c, u)})));
            const auto cv0 = std::max(
                fv, checked_cell(std::min(
                        {component(a, v), component(b, v), component(c, v)})));
            const auto cv1 = std::min(
                fv + static_cast<std::int64_t>(nv) - 1,
                checked_cell(std::max(
                    {component(a, v), component(b, v), component(c, v)})));
            if (cu1 < cu0 || cv1 < cv0)
                continue;
            raster_work += static_cast<std::uint64_t>(cu1 - cu0 + 1) *
                           static_cast<std::uint64_t>(cv1 - cv0 + 1);
            if (raster_work > 300'000'000)
                throw std::invalid_argument(
                    "voxelization raster budget exceeded; simplify mesh or "
                    "increase voxel size");
            for (auto cv = cv0; cv <= cv1; ++cv)
                for (auto cu = cu0; cu <= cu1; ++cu) {
                    const double pu = (static_cast<double>(cu) + 0.5) *
                                      voxel_size,
                                 pv = (static_cast<double>(cv) + 0.5) *
                                      voxel_size;
                    const double wa = orient(b, c, pu, pv),
                                 wb = orient(c, a, pu, pv),
                                 wc = orient(a, b, pu, pv);
                    if ((wa < 0.0 || (wa == 0.0 && !inclusive(b, c))) ||
                        (wb < 0.0 || (wb == 0.0 && !inclusive(c, a))) ||
                        (wc < 0.0 || (wc == 0.0 && !inclusive(a, b))))
                        continue;
                    const double along =
                        (wa * component(a, axis) + wb * component(b, axis) +
                         wc * component(c, axis)) /
                        area;
                    rows[static_cast<std::size_t>(cu - fu) +
                         nu * static_cast<std::size_t>(cv - fv)]
                        .push_back({along, step});
                }
        }
        // Each row votes for its own cells only (a cell lies on one row per
        // axis), so rows run in parallel.
        detail::parallel_for(
            rows.size(), 64, [&](std::size_t row_begin, std::size_t row_end) {
                for (std::size_t r = row_begin; r < row_end; ++r) {
                    auto &crossings = rows[r];
                    if (crossings.empty())
                        continue;
                    std::sort(crossings.begin(), crossings.end());
                    std::array<std::int64_t, 3> cell{};
                    cell[static_cast<std::size_t>(u)] =
                        fu + static_cast<std::int64_t>(r % nu);
                    cell[static_cast<std::size_t>(v)] =
                        fv + static_cast<std::int64_t>(r / nu);
                    int winding = 0;
                    std::size_t k = 0;
                    for (auto ca = first[static_cast<std::size_t>(axis)];
                         ca <= last[static_cast<std::size_t>(axis)]; ++ca) {
                        const double centre =
                            (static_cast<double>(ca) + 0.5) * voxel_size;
                        while (k < crossings.size() &&
                               crossings[k].first < centre)
                            winding += crossings[k++].second;
                        if (winding == 0) {
                            if (k == crossings.size())
                                break;
                            continue;
                        }
                        cell[static_cast<std::size_t>(axis)] = ca;
                        ++votes[index_of(cell[0], cell[1], cell[2])];
                    }
                }
            });
    }

    // 2. Exact distance to the surface, within the band, quantized to a byte.
    // Each cell keeps the smallest distance any triangle gives it. A dense
    // sculpt has many triangles per cell, so most closest-point tests are
    // skipped with a bound: no point of a triangle is nearer than its
    // centroid's distance less its radius. The minimum does not depend on the
    // order triangles are visited in, so slabs of z run in parallel and the
    // result is the same at any thread count.
    constexpr std::uint8_t beyond = 255;
    const float quantum = kSculptBand / 254.0F;
    std::vector<std::uint8_t> near(total, beyond);
    const auto reach = static_cast<std::int64_t>(std::ceil(kSculptBand));
    struct Reach {
        std::array<std::int64_t, 3> c0, c1;
        Vec3 centre;
        float radius; // in voxels
    };
    std::vector<Reach> reaches;
    reaches.reserve(triangles.size());
    std::uint64_t distance_work = 0;
    for (const auto &t : triangles) {
        Reach r{};
        for (int axis = 0; axis < 3; ++axis) {
            const auto s = static_cast<std::size_t>(axis);
            r.c0[s] = std::max(first[s],
                               checked_cell(std::min({component(t.a, axis),
                                                      component(t.b, axis),
                                                      component(t.c, axis)})) -
                                   reach);
            r.c1[s] = std::min(last[s],
                               checked_cell(std::max({component(t.a, axis),
                                                      component(t.b, axis),
                                                      component(t.c, axis)})) +
                                   reach);
        }
        distance_work += static_cast<std::uint64_t>(r.c1[0] - r.c0[0] + 1) *
                         static_cast<std::uint64_t>(r.c1[1] - r.c0[1] + 1) *
                         static_cast<std::uint64_t>(r.c1[2] - r.c0[2] + 1);
        if (distance_work > 600'000'000)
            throw std::invalid_argument(
                "voxelization distance budget exceeded; simplify mesh or "
                "increase voxel size");
        r.centre = {(t.a.x + t.b.x + t.c.x) / 3.0F,
                    (t.a.y + t.b.y + t.c.y) / 3.0F,
                    (t.a.z + t.b.z + t.c.z) / 3.0F};
        r.radius = std::max({length(subtract(t.a, r.centre)),
                             length(subtract(t.b, r.centre)),
                             length(subtract(t.c, r.centre))}) /
                   voxel_size;
        reaches.push_back(r);
    }
    // Rounding in the bound must never skip a triangle that would have won.
    constexpr float slack = 1e-3F;
    // Slabs one cell deep, each with the triangles that reach it, so a
    // worker visits only its own triangles and a small grid still has a
    // slab for every worker. Visit order cannot change a
    // minimum, so neither the binning nor the threads change the result.
    constexpr std::int64_t slab_depth = 1;
    const auto slab_count =
        static_cast<std::size_t>((n[2] + slab_depth - 1) / slab_depth);
    std::vector<std::vector<std::uint32_t>> slabs(slab_count);
    for (std::size_t ti = 0; ti < reaches.size(); ++ti) {
        const auto &r = reaches[ti];
        for (auto slab = (r.c0[2] - first[2]) / slab_depth;
             slab <= (r.c1[2] - first[2]) / slab_depth; ++slab)
            slabs[static_cast<std::size_t>(slab)].push_back(
                static_cast<std::uint32_t>(ti));
    }
    detail::parallel_for(
        slab_count, 1, [&](std::size_t slab_begin, std::size_t slab_end) {
            for (std::size_t slab = slab_begin; slab < slab_end; ++slab) {
                const std::int64_t z_begin =
                    first[2] + static_cast<std::int64_t>(slab) * slab_depth;
                const std::int64_t z_end =
                    std::min(z_begin + slab_depth - 1, last[2]);
                for (const auto ti : slabs[slab]) {
                    const auto &r = reaches[ti];
                    const auto z0 = std::max(r.c0[2], z_begin);
                    const auto z1 = std::min(r.c1[2], z_end);
                    if (z1 < z0)
                        continue;
                    const auto &t = triangles[ti];
                    // The centroid in cells, so the bound needs no root: a
                    // triangle is skipped when even its nearest possible point
                    // is past the band or cannot lower the cell's stored step.
                    const Vec3 c{r.centre.x / voxel_size,
                                 r.centre.y / voxel_size,
                                 r.centre.z / voxel_size};
                    for (auto z = z0; z <= z1; ++z) {
                        const float dz = static_cast<float>(z) + 0.5F - c.z;
                        for (auto y = r.c0[1]; y <= r.c1[1]; ++y) {
                            const float dy =
                                static_cast<float>(y) + 0.5F - c.y;
                            for (auto x = r.c0[0]; x <= r.c1[0]; ++x) {
                                const float dx =
                                    static_cast<float>(x) + 0.5F - c.x;
                                auto &slot = near[index_of(x, y, z)];
                                const float limit =
                                    (slot == beyond
                                         ? kSculptBand
                                         : std::min(kSculptBand,
                                                    (static_cast<float>(slot) +
                                                     1.F) *
                                                        quantum)) +
                                    r.radius + slack;
                                if (dx * dx + dy * dy + dz * dz >=
                                    limit * limit)
                                    continue;
                                const Vec3 p{(static_cast<float>(x) + 0.5F) *
                                                 voxel_size,
                                             (static_cast<float>(y) + 0.5F) *
                                                 voxel_size,
                                             (static_cast<float>(z) + 0.5F) *
                                                 voxel_size};
                                const float d =
                                    length(
                                        subtract(p, closest_on_triangle(
                                                        p, t.a, t.b, t.c))) /
                                    voxel_size;
                                if (!(d < kSculptBand))
                                    continue;
                                slot = std::min(
                                    slot,
                                    static_cast<std::uint8_t>(d / quantum));
                            }
                        }
                    }
                }
            }
        });

    // 3. Write bricks directly: interior 1, exterior 0, the band in between.
    std::size_t inside = 0;
    const VoxelCoord brick_lo =
        brick_for({static_cast<std::int32_t>(first[0]),
                   static_cast<std::int32_t>(first[1]),
                   static_cast<std::int32_t>(first[2])});
    const VoxelCoord brick_hi =
        brick_for({static_cast<std::int32_t>(last[0]),
                   static_cast<std::int32_t>(last[1]),
                   static_cast<std::int32_t>(last[2])});
    // Each layer of bricks is built on its own; they are stored afterwards
    // in the order the serial loop used, so the table is the same.
    struct Layer {
        std::vector<std::pair<VoxelCoord, Brick>> bricks;
        std::size_t inside{};
    };
    std::vector<Layer> layers(
        static_cast<std::size_t>(brick_hi.z - brick_lo.z + 1));
    detail::parallel_for(
        layers.size(), 1, [&](std::size_t layer_begin, std::size_t layer_end) {
            for (std::size_t layer = layer_begin; layer < layer_end; ++layer) {
                const auto bz = brick_lo.z + static_cast<std::int32_t>(layer);
                auto &out = layers[layer];
                for (auto by = brick_lo.y; by <= brick_hi.y; ++by)
                    for (auto bx = brick_lo.x; bx <= brick_hi.x; ++bx) {
                        Brick brick{};
                        for (int lz = 0; lz < 8; ++lz)
                            for (int ly = 0; ly < 8; ++ly)
                                for (int lx = 0; lx < 8; ++lx) {
                                    const std::int64_t
                                        x = std::int64_t{bx} * 8 + lx,
                                        y = std::int64_t{by} * 8 + ly,
                                        z = std::int64_t{bz} * 8 + lz;
                                    if (x < first[0] || x > last[0] ||
                                        y < first[1] || y > last[1] ||
                                        z < first[2] || z > last[2])
                                        continue;
                                    const auto i = index_of(x, y, z);
                                    const bool solid = votes[i] >= 2;
                                    if (solid)
                                        ++out.inside;
                                    float density = solid ? 1.0F : 0.0F;
                                    if (near[i] != beyond) {
                                        const float d =
                                            static_cast<float>(near[i]) *
                                            quantum;
                                        density =
                                            sculpt_density_of(solid ? d : -d);
                                    }
                                    if (density <= 0.00001F)
                                        continue;
                                    brick.values[static_cast<std::size_t>(
                                        lx + 8 * ly + 64 * lz)] = density;
                                    ++brick.active;
                                }
                        if (brick.active != 0)
                            out.bricks.emplace_back(VoxelCoord{bx, by, bz},
                                                    brick);
                    }
            }
        });
    std::size_t stored = 0;
    for (const auto &layer : layers)
        stored += layer.bricks.size();
    result.bricks_.reserve(stored);
    for (auto &layer : layers) {
        inside += layer.inside;
        for (auto &[key, brick] : layer.bricks) {
            result.active_voxels_ += brick.active;
            result.bricks_.emplace(key, brick);
        }
    }
    if (inside == 0) {
        // No volume anywhere: a sheet, not a solid. Keep its surface, invent
        // nothing.
        SparseVoxelVolume sheet(voxel_size);
        sample_surface(mesh, sheet, voxel_size, max_cells);
        return sheet;
    }
    return result;
}
void SparseVoxelVolume::boolean_union(const SparseVoxelVolume &other) {
    if (voxel_size_ != other.voxel_size_)
        throw std::invalid_argument("voxel sizes must match");
    if (this == &other)
        return;
    for (const auto &[key, brick] : other.bricks_)
        for (int z = 0; z < 8; ++z)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const float d = brick.values[static_cast<std::size_t>(
                        x + 8 * y + 64 * z)];
                    if (d == 0.0F)
                        continue;
                    const VoxelCoord c{key.x * 8 + x, key.y * 8 + y,
                                       key.z * 8 + z};
                    set_density(c, std::max(density(c), d));
                }
}
void SparseVoxelVolume::boolean_subtract(const SparseVoxelVolume &other) {
    if (voxel_size_ != other.voxel_size_)
        throw std::invalid_argument("voxel sizes must match");
    if (this == &other) {
        bricks_.clear();
        active_voxels_ = 0;
        invalidate_cache();
        return;
    }
    for (const auto &[key, brick] : other.bricks_)
        for (int z = 0; z < 8; ++z)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const float d = brick.values[static_cast<std::size_t>(
                        x + 8 * y + 64 * z)];
                    if (d == 0.0F)
                        continue;
                    const VoxelCoord c{key.x * 8 + x, key.y * 8 + y,
                                       key.z * 8 + z};
                    set_density(c, std::max(0.0F, density(c) - d));
                }
}
void SparseVoxelVolume::boolean_intersect(const SparseVoxelVolume &other) {
    if (voxel_size_ != other.voxel_size_)
        throw std::invalid_argument("voxel sizes must match");
    if (this == &other)
        return;
    // Unlike union/subtract this edits brick samples in place rather than
    // through set_density, so the incremental cache is dropped wholesale
    // instead.
    invalidate_cache();
    for (auto it = bricks_.begin(); it != bricks_.end();) {
        const auto key = it->first;
        auto &brick = it->second;
        for (int z = 0; z < 8; ++z)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    auto &d = brick.values[static_cast<std::size_t>(x + 8 * y +
                                                                    64 * z)];
                    if (d == 0.0F)
                        continue;
                    d = std::min(d,
                                 other.density({key.x * 8 + x, key.y * 8 + y,
                                                key.z * 8 + z}));
                    if (d == 0.0F) {
                        --brick.active;
                        --active_voxels_;
                    }
                }
        if (brick.active == 0)
            it = bricks_.erase(it);
        else
            ++it;
    }
}
namespace {
// Assembly welds by dual cell: a vertex belongs to exactly one cell, and every
// brick that needs it computes the same bits, so the cell is the whole
// identity.
struct WeldKey {
    std::uint32_t x{}, y{}, z{};
    bool operator==(const WeldKey &) const = default;
};
WeldKey cell_key(VoxelCoord c) {
    return {std::bit_cast<std::uint32_t>(c.x),
            std::bit_cast<std::uint32_t>(c.y),
            std::bit_cast<std::uint32_t>(c.z)};
}
std::size_t weld_hash(const WeldKey &k) noexcept {
    std::uint64_t h =
        ((static_cast<std::uint64_t>(k.x) << 32) | k.y) *
            0x9E3779B97F4A7C15ULL ^
        (static_cast<std::uint64_t>(k.z) + 0xC2B2AE3D27D4EB4FULL) *
            0xBF58476D1CE4E5B9ULL;
    h ^= h >> 29;
    h *= 0x94D049BB133111EBULL;
    h ^= h >> 32;
    return static_cast<std::size_t>(h);
}
// Assembly is three probes per triangle at most, so the weld table is a flat
// linear-probe array rather than a node-based map.
class VertexTable {
  public:
    explicit VertexTable(std::size_t expected) {
        std::size_t capacity = 16;
        while (capacity < expected * 2)
            capacity *= 2;
        slots_.assign(capacity, Slot{});
    }
    // Reports the index already held for `key`, or claims `next` for it.
    std::pair<std::uint32_t, bool> intern(const WeldKey &key,
                                          std::uint32_t next) {
        if (used_ * 4 >= slots_.size() * 3)
            grow();
        auto &slot = probe(slots_, key);
        if (slot.used)
            return {slot.index, false};
        slot = {key, next, true};
        ++used_;
        return {next, true};
    }

  private:
    struct Slot {
        WeldKey key{};
        std::uint32_t index{};
        bool used{};
    };
    static Slot &probe(std::vector<Slot> &slots, const WeldKey &key) {
        const std::size_t mask = slots.size() - 1;
        std::size_t i = weld_hash(key) & mask;
        while (slots[i].used && !(slots[i].key == key))
            i = (i + 1) & mask;
        return slots[i];
    }
    void grow() {
        std::vector<Slot> bigger(slots_.size() * 2);
        for (const auto &slot : slots_)
            if (slot.used)
                probe(bigger, slot.key) = slot;
        slots_ = std::move(bigger);
    }
    std::vector<Slot> slots_;
    std::size_t used_{};
};
// The padded sample block a brick reads: samples 8k-1 .. 8k+8 on each axis.
constexpr int kPad = 10;
// The dual cells whose vertices a brick's quads can use: min corners 8k-1 ..
// 8k+7.
constexpr int kCells = 9;
// A cube's twelve lattice edges, each named by its two corners in ascending
// order (corner i sits at offset (i&1, i>>1&1, i>>2&1)).
constexpr std::array<std::array<std::size_t, 2>, 12> kCubeEdges{{{{0, 1}},
                                                                 {{2, 3}},
                                                                 {{4, 5}},
                                                                 {{6, 7}},
                                                                 {{0, 2}},
                                                                 {{1, 3}},
                                                                 {{4, 6}},
                                                                 {{5, 7}},
                                                                 {{0, 4}},
                                                                 {{1, 5}},
                                                                 {{2, 6}},
                                                                 {{3, 7}}}};
} // namespace
// Surface nets. Every dual cell the isosurface passes through gets one vertex,
// at the mean of the crossings on its twelve edges; every lattice edge the
// surface crosses gets one quad, joining the four cells around it. The result
// is a welded mesh of near-regular quads -- a vertex per cell rather than
// marching tetrahedra's six tetrahedra per cube, whose slivers were the "messy
// topology".
//
// A brick owns the lattice edges that start at its samples. The quads around
// them reach one cell back on the two perpendicular axes, so the brick reads a
// padded 10^3 block and computes those neighbouring vertices itself. They are
// a pure function of each cell's eight samples, so the brick next door
// computes the same bits: no seam, and no brick has to wait on another.
SurfaceChunk SparseVoxelVolume::extract_brick(VoxelCoord key,
                                              float iso) const {
    SurfaceChunk out;
    if (key.x < kMinBrick || key.y < kMinBrick || key.z < kMinBrick ||
        key.x > kMaxBrick || key.y > kMaxBrick || key.z > kMaxBrick)
        return out;
    std::array<float, kPad * kPad * kPad> block{};
    for (int bz = -1; bz <= 1; ++bz)
        for (int by = -1; by <= 1; ++by)
            for (int bx = -1; bx <= 1; ++bx) {
                const auto it =
                    bricks_.find({key.x + bx, key.y + by, key.z + bz});
                if (it == bricks_.end())
                    continue;
                const auto &values = it->second.values;
                // The previous brick contributes its last sample, the next
                // brick its first.
                const int x0 = bx < 0 ? 7 : 0, x1 = bx > 0 ? 0 : 7,
                          y0 = by < 0 ? 7 : 0, y1 = by > 0 ? 0 : 7,
                          z0 = bz < 0 ? 7 : 0, z1 = bz > 0 ? 0 : 7;
                for (int z = z0; z <= z1; ++z)
                    for (int y = y0; y <= y1; ++y)
                        for (int x = x0; x <= x1; ++x)
                            block[static_cast<std::size_t>(
                                (8 * bx + x + 1) +
                                kPad * ((8 * by + y + 1) +
                                        kPad * (8 * bz + z + 1)))] =
                                values[static_cast<std::size_t>(x + 8 * y +
                                                                64 * z)];
            }
    bool inside = false, outside = false;
    for (const float v : block) {
        if (v >= iso)
            inside = true;
        else
            outside = true;
    }
    if (!inside || !outside)
        return out;
    const auto sample = [&](int x, int y, int z) {
        return block[static_cast<std::size_t>(x + kPad * (y + kPad * z))];
    };
    const std::int32_t base_x = key.x * 8 - 1, base_y = key.y * 8 - 1,
                       base_z = key.z * 8 - 1;
    std::array<std::int32_t, kCells * kCells * kCells> slot;
    slot.fill(-1);
    const float s = voxel_size_;
    const auto vertex = [&](int cx, int cy, int cz) -> std::uint32_t {
        auto &claimed =
            slot[static_cast<std::size_t>(cx + kCells * (cy + kCells * cz))];
        if (claimed >= 0)
            return static_cast<std::uint32_t>(claimed);
        const VoxelCoord cell{base_x + cx, base_y + cy, base_z + cz};
        std::array<float, 8> d{};
        std::array<Vec3, 8> p{};
        for (std::size_t i = 0; i < 8; ++i) {
            const int ox = static_cast<int>(i & 1U),
                      oy = static_cast<int>((i >> 1U) & 1U),
                      oz = static_cast<int>((i >> 2U) & 1U);
            d[i] = sample(cx + ox, cy + oy, cz + oz);
            p[i] = center({cell.x + ox, cell.y + oy, cell.z + oz}, s);
        }
        Vec3 sum{}, across{};
        int crossings = 0;
        for (const auto &[lo, hi] : kCubeEdges) {
            const bool in_lo = d[lo] >= iso, in_hi = d[hi] >= iso;
            if (in_lo == in_hi)
                continue;
            // Kept off the samples themselves: where a sample sits exactly
            // at the iso value every cell around it put its vertex on that
            // one point, stacking vertices into zero-length edges that a UV
            // unwrap cannot flatten. 5% of a voxel is far below what the
            // vertex average already smooths.
            const float t =
                std::clamp((iso - d[lo]) / (d[hi] - d[lo]), 0.05F, 0.95F);
            const Vec3 c = lerp(p[lo], p[hi], t);
            sum = {sum.x + c.x, sum.y + c.y, sum.z + c.z};
            const Vec3 out_dir =
                in_lo ? subtract(p[hi], p[lo]) : subtract(p[lo], p[hi]);
            across = {across.x + out_dir.x, across.y + out_dir.y,
                      across.z + out_dir.z};
            ++crossings;
        }
        const float inv = 1.0F / static_cast<float>(std::max(crossings, 1));
        const Vec3 position{sum.x * inv, sum.y * inv, sum.z * inv};
        // The normal is the gradient of the trilinear field at the vertex,
        // negated because density rises inward. It depends only on this cell,
        // like the position, so chunks shade seamlessly without a global
        // smoothing pass.
        const float u = (position.x - p[0].x) / s,
                    v = (position.y - p[0].y) / s,
                    w = (position.z - p[0].z) / s;
        const float gx = (1 - v) * (1 - w) * (d[1] - d[0]) +
                         v * (1 - w) * (d[3] - d[2]) +
                         (1 - v) * w * (d[5] - d[4]) + v * w * (d[7] - d[6]);
        const float gy = (1 - u) * (1 - w) * (d[2] - d[0]) +
                         u * (1 - w) * (d[3] - d[1]) +
                         (1 - u) * w * (d[6] - d[4]) + u * w * (d[7] - d[5]);
        const float gz = (1 - u) * (1 - v) * (d[4] - d[0]) +
                         u * (1 - v) * (d[5] - d[1]) +
                         (1 - u) * v * (d[6] - d[2]) + u * v * (d[7] - d[3]);
        Vec3 normal{-gx, -gy, -gz};
        float norm = length(normal);
        // A saddle can cancel the gradient; the summed inside-to-outside edge
        // directions still point off the surface.
        if (!(norm > 1e-12F)) {
            normal = across;
            norm = length(normal);
        }
        if (!(norm > 0.0F)) {
            normal = {0.0F, 0.0F, 1.0F};
            norm = 1.0F;
        }
        if (out.vertices.size() >=
            static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
            throw std::length_error("voxel chunk exceeds index range");
        out.vertices.push_back(
            {position, {normal.x / norm, normal.y / norm, normal.z / norm}});
        out.cells.push_back(cell);
        claimed = static_cast<std::int32_t>(out.vertices.size() - 1);
        return static_cast<std::uint32_t>(claimed);
    };
    // Shape of a triangle, 1 for equilateral and 0 for degenerate: twice-area
    // over the summed squared edges, scaled by 2*sqrt(3).
    const auto shape = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        const Vec3 pa = out.vertices[a].position,
                   pb = out.vertices[b].position,
                   pc = out.vertices[c].position;
        const Vec3 u = subtract(pb, pa), v = subtract(pc, pa),
                   w = subtract(pc, pb);
        const Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z,
                     u.x * v.y - u.y * v.x};
        const float edges = u.x * u.x + u.y * u.y + u.z * u.z + v.x * v.x +
                            v.y * v.y + v.z * v.z + w.x * w.x + w.y * w.y +
                            w.z * w.z;
        return edges > 0.0F ? 3.4641016F * length(n) / edges : 0.0F;
    };
    // For edge axis A take (U, V) cyclically after it, so U x V = A; a quad
    // walked through the cells at (-U-V, -V, 0, -U) around the edge then faces
    // +A.
    constexpr std::array<int, 4> du{-1, 0, 0, -1}, dv{-1, -1, 0, 0};
    for (std::size_t a = 0; a < 3; ++a) {
        const std::size_t ua = (a + 1) % 3, va = (a + 2) % 3;
        for (int ez = 1; ez <= 8; ++ez)
            for (int ey = 1; ey <= 8; ++ey)
                for (int ex = 1; ex <= 8; ++ex) {
                    std::array<int, 3> e{ex, ey, ez};
                    std::array<int, 3> f = e;
                    ++f[a];
                    const bool in_near = sample(e[0], e[1], e[2]) >= iso,
                               in_far = sample(f[0], f[1], f[2]) >= iso;
                    if (in_near == in_far)
                        continue;
                    std::array<std::uint32_t, 4> q{};
                    for (std::size_t k = 0; k < 4; ++k) {
                        std::array<int, 3> c = e;
                        c[ua] += du[k];
                        c[va] += dv[k];
                        q[k] = vertex(c[0], c[1], c[2]);
                    }
                    // Inside at the near end means outward is +A; otherwise
                    // walk the other way.
                    if (!in_near)
                        std::swap(q[1], q[3]);
                    // Split along whichever diagonal leaves the worse half
                    // better shaped. The shorter diagonal is right for flat
                    // quads but folds a bent one into a needle, which is where
                    // the near-degenerate triangles came from.
                    if (std::min(shape(q[0], q[1], q[2]),
                                 shape(q[0], q[2], q[3])) >=
                        std::min(shape(q[0], q[1], q[3]),
                                 shape(q[1], q[2], q[3])))
                        out.indices.insert(
                            out.indices.end(),
                            {q[0], q[1], q[2], q[0], q[2], q[3]});
                    else
                        out.indices.insert(
                            out.indices.end(),
                            {q[0], q[1], q[3], q[1], q[2], q[3]});
                }
    }
    return out;
}
std::map<VoxelCoord, SurfaceChunk>
SparseVoxelVolume::build_all(float iso) const {
    // A brick meshes the edges that start in it, and those read samples up to
    // one brick either side, so any brick next to stored data is a candidate.
    // Empty space between disconnected components is never visited.
    std::set<VoxelCoord> candidates;
    for (const auto &[key, brick] : bricks_) {
        static_cast<void>(brick);
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    candidates.insert({key.x + dx, key.y + dy, key.z + dz});
    }
    const std::vector<VoxelCoord> keys(candidates.begin(), candidates.end());
    std::vector<SurfaceChunk> chunks(keys.size());
    detail::parallel_for(keys.size(), 4,
                         [&](std::size_t begin, std::size_t end) {
                             for (std::size_t i = begin; i < end; ++i)
                                 chunks[i] = extract_brick(keys[i], iso);
                         });
    std::map<VoxelCoord, SurfaceChunk> geometry;
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (!chunks[i].empty())
            geometry.emplace(keys[i], std::move(chunks[i]));
    return geometry;
}
Mesh SparseVoxelVolume::assemble(
    MeshId id, std::string name,
    const std::map<VoxelCoord, SurfaceChunk> &geometry) const {
    Mesh out{id, std::move(name)};
    std::size_t triangles = 0;
    for (const auto &[key, chunk] : geometry) {
        static_cast<void>(key);
        triangles += chunk.indices.size() / 3;
    }
    // A closed quad mesh has about one vertex per two triangles.
    VertexTable welded{triangles / 2 + 1};
    out.indices.reserve(triangles * 3);
    out.vertices.reserve(triangles / 2 + 1);
    // Chunks are visited in key order and triangles in extraction order, so
    // the same samples always yield the same buffers however the volume was
    // built.
    constexpr auto unclaimed = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> global;
    for (const auto &[key, chunk] : geometry) {
        static_cast<void>(key);
        global.assign(chunk.vertices.size(), unclaimed);
        for (const auto corner : chunk.indices) {
            auto &index = global[corner];
            if (index == unclaimed) {
                if (out.vertices.size() >=
                    std::numeric_limits<std::uint32_t>::max())
                    throw std::length_error("voxel mesh exceeds index range");
                const auto [claimed, inserted] = welded.intern(
                    cell_key(chunk.cells[corner]),
                    static_cast<std::uint32_t>(out.vertices.size()));
                if (inserted)
                    out.vertices.push_back(chunk.vertices[corner]);
                index = claimed;
            }
            out.indices.push_back(index);
        }
    }
    return out;
}
void SparseVoxelVolume::refresh(float iso) const {
    if (!cache_ready_ || cache_iso_ != iso) {
        clear_surface_index();
        cache_ = build_all(iso);
        cache_iso_ = iso;
        cache_ready_ = true;
        rebuilt_ = true;
        changed_.clear();
    } else {
        // Bricks extract independently (extraction only reads samples), so
        // they run in parallel; the cache and the change report are updated in
        // key order.
        const std::vector<VoxelCoord> keys(dirty_.begin(), dirty_.end());
        std::vector<SurfaceChunk> fresh(keys.size());
        detail::parallel_for(keys.size(), 1,
                             [&](std::size_t begin, std::size_t end) {
                                 for (std::size_t i = begin; i < end; ++i)
                                     fresh[i] = extract_brick(keys[i], iso);
                             });
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const auto key = keys[i];
            auto &chunk = fresh[i];
            if (chunk.empty()) {
                if (cache_.erase(key) != 0 && !rebuilt_)
                    changed_.insert(key);
            } else {
                cache_[key] = std::move(chunk);
                if (!rebuilt_)
                    changed_.insert(key);
            }
            if (surface_index_ready_)
                update_surface_index(key);
        }
    }
    dirty_.clear();
    touched_.reset();
}
Mesh SparseVoxelVolume::extract_surface(MeshId id, std::string name,
                                        float iso) const {
    if (!std::isfinite(iso) || iso <= 0.0F || iso > 1.0F)
        throw std::invalid_argument("iso must be in (0,1]");
    return assemble(id, std::move(name), build_all(iso));
}
namespace {
// Surface nets joins the two cells either side of a lattice face with one
// quad per crossed edge of that face: two, or four on a face whose diagonal
// corners are inside, where two sheets of surface touch. Four triangles then
// share the edge and the sheets share its end vertices. This pairs the
// triangles round each such edge by angle into two-sided joins, then gives
// every fan of triangles round a vertex its own copy of it, so the result is
// manifold: each edge has two triangles and no vertex pinches two sheets.
void make_manifold(Mesh &mesh) {
    auto &ix = mesh.indices;
    const auto corners = ix.size();
    const auto next = [](std::size_t h) { return h / 3 * 3 + (h + 1) % 3; };
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> along;
    along.reserve(corners);
    const auto key = [](std::uint32_t a, std::uint32_t b) {
        return (static_cast<std::uint64_t>(std::min(a, b)) << 32) |
               std::max(a, b);
    };
    for (std::size_t h = 0; h < corners; ++h)
        along[key(ix[h], ix[next(h)])].push_back(
            static_cast<std::uint32_t>(h));
    std::vector<std::uint32_t> parent(corners);
    std::iota(parent.begin(), parent.end(), 0U);
    const auto root = [&](std::uint32_t i) {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    };
    const auto join = [&](std::uint32_t a, std::uint32_t b) {
        a = root(a);
        b = root(b);
        parent[std::max(a, b)] = std::min(a, b);
    };
    // h runs a->b and g b->a: their corners at a meet, and at b.
    const auto glue = [&](std::uint32_t h, std::uint32_t g) {
        join(h, static_cast<std::uint32_t>(next(g)));
        join(static_cast<std::uint32_t>(next(h)), g);
    };
    bool any = false;
    for (auto &[k, users] : along) {
        if (users.size() == 2) {
            if (ix[users[0]] != ix[users[1]])
                glue(users[0], users[1]);
            continue;
        }
        if (users.size() < 2)
            continue;
        any = true;
        const auto lo = static_cast<std::uint32_t>(k >> 32);
        const auto hi = static_cast<std::uint32_t>(k & 0xFFFFFFFFU);
        const Vec3 from = mesh.vertices[lo].position,
                   to = mesh.vertices[hi].position;
        const Vec3 axis = subtract(to, from);
        const float axis2 = std::max(dot3(axis, axis), 1e-30F);
        const auto across = [&](std::uint32_t h) {
            const Vec3 c = mesh.vertices[ix[next(next(h))]].position;
            const Vec3 w = subtract(c, from);
            const float s = dot3(w, axis) / axis2;
            return Vec3{w.x - s * axis.x, w.y - s * axis.y, w.z - s * axis.z};
        };
        const Vec3 u0 = across(users[0]);
        std::vector<std::pair<float, std::uint32_t>> round;
        for (const auto h : users) {
            const Vec3 w = across(h);
            const Vec3 c{u0.y * w.z - u0.z * w.y, u0.z * w.x - u0.x * w.z,
                         u0.x * w.y - u0.y * w.x};
            round.emplace_back(
                std::atan2(dot3(c, axis) / std::sqrt(axis2), dot3(u0, w)), h);
        }
        std::sort(round.begin(), round.end());
        const auto n = round.size();
        const auto forward = [&](std::uint32_t h) { return ix[h] == lo; };
        for (std::size_t start = 0; start < 2 && n % 2 == 0; ++start) {
            bool ok = true;
            for (std::size_t i = 0; i < n && ok; i += 2)
                ok = forward(round[(start + i) % n].second) !=
                     forward(round[(start + i + 1) % n].second);
            if (!ok)
                continue;
            for (std::size_t i = 0; i < n; i += 2)
                glue(round[(start + i) % n].second,
                     round[(start + i + 1) % n].second);
            break;
        }
    }
    // Fans round each vertex: the first keeps it, any other gets a copy.
    // Pinches without a shared edge (sheets meeting at a point) split too.
    std::vector<std::uint32_t> owner(
        mesh.vertices.size(), std::numeric_limits<std::uint32_t>::max());
    std::unordered_map<std::uint32_t, std::uint32_t> copy_of_fan;
    for (std::size_t h = 0; h < corners; ++h) {
        const auto fan = root(static_cast<std::uint32_t>(h));
        const auto v = ix[h];
        if (owner[v] == std::numeric_limits<std::uint32_t>::max()) {
            owner[v] = fan;
            continue;
        }
        if (owner[v] == fan)
            continue;
        const auto [it, inserted] = copy_of_fan.try_emplace(
            fan, static_cast<std::uint32_t>(mesh.vertices.size()));
        if (inserted) {
            const auto copy = mesh.vertices[v];
            mesh.vertices.push_back(copy);
            any = true;
        }
        ix[h] = it->second;
    }
    static_cast<void>(any);
}
} // namespace

Mesh SparseVoxelVolume::remesh(MeshId id, std::string name, float iso) const {
    if (!std::isfinite(iso) || iso <= 0.0F || iso > 1.0F)
        throw std::invalid_argument("iso must be in (0,1]");
    refresh(iso);
    auto mesh = assemble(id, std::move(name), cache_);
    make_manifold(mesh);
    return mesh;
}
ChunkChanges SparseVoxelVolume::take_chunk_changes(float iso) const {
    if (!std::isfinite(iso) || iso <= 0.0F || iso > 1.0F)
        throw std::invalid_argument("iso must be in (0,1]");
    refresh(iso);
    ChunkChanges out;
    out.rebuilt = rebuilt_;
    if (rebuilt_) {
        out.keys.reserve(cache_.size());
        for (const auto &[key, chunk] : cache_) {
            static_cast<void>(chunk);
            out.keys.push_back(key);
        }
    } else
        out.keys.assign(changed_.begin(), changed_.end());
    rebuilt_ = false;
    changed_.clear();
    return out;
}
const SurfaceChunk *SparseVoxelVolume::chunk(VoxelCoord key) const {
    const auto it = cache_.find(key);
    return it == cache_.end() ? nullptr : &it->second;
}
void SparseVoxelVolume::gather(VoxelCoord lo, int nx, int ny, int nz,
                               std::vector<float> &out) const {
    thread_local BrickClasses unused;
    gather(lo, nx, ny, nz, out, unused);
}
void SparseVoxelVolume::gather(VoxelCoord lo, int nx, int ny, int nz,
                               std::vector<float> &out,
                               BrickClasses &classes) const {
    if (nx <= 0 || ny <= 0 || nz <= 0)
        throw std::invalid_argument("gather box must be non-empty");
    // Every cell of the box lies in exactly one brick of the range below, and
    // each brick either copies its values or writes zeros, so the box needs
    // no clearing first -- a big brush's is ten megabytes a dab.
    out.resize(static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) *
               static_cast<std::size_t>(nz));
    const VoxelCoord hi{lo.x + nx - 1, lo.y + ny - 1, lo.z + nz - 1};
    const VoxelCoord first = brick_for(lo), last = brick_for(hi);
    classes.first = first;
    classes.nx = last.x - first.x + 1;
    classes.ny = last.y - first.y + 1;
    classes.nz = last.z - first.z + 1;
    classes.of.resize(static_cast<std::size_t>(classes.nx) *
                      static_cast<std::size_t>(classes.ny) *
                      static_cast<std::size_t>(classes.nz));
    const auto class_of = [&](std::int32_t bx, std::int32_t by,
                              std::int32_t bz) -> std::uint8_t & {
        return classes.of[static_cast<std::size_t>(bx - first.x) +
                          static_cast<std::size_t>(classes.nx) *
                              (static_cast<std::size_t>(by - first.y) +
                               static_cast<std::size_t>(classes.ny) *
                                   static_cast<std::size_t>(bz - first.z))];
    };
    // Each brick layer writes its own slab of `out` and only reads bricks, so
    // the layers copy in parallel; a big brush's neighbourhood is a million
    // cells.
    const auto layers = static_cast<std::size_t>(last.z - first.z + 1);
    const bool wide = static_cast<std::size_t>(nx) *
                          static_cast<std::size_t>(ny) *
                          static_cast<std::size_t>(nz) >
                      (1U << 18);
    detail::parallel_for(
        layers, wide ? 1 : layers,
        [&](std::size_t layer_begin, std::size_t layer_end) {
            for (auto bz = first.z + static_cast<std::int32_t>(layer_begin);
                 bz < first.z + static_cast<std::int32_t>(layer_end); ++bz)
                for (auto by = first.y; by <= last.y; ++by)
                    for (auto bx = first.x; bx <= last.x; ++bx) {
                        const auto it = bricks_.find({bx, by, bz});
                        const auto x0 = std::max(lo.x, bx * 8),
                                   x1 = std::min(hi.x, bx * 8 + 7);
                        const auto y0 = std::max(lo.y, by * 8),
                                   y1 = std::min(hi.y, by * 8 + 7);
                        const auto z0 = std::max(lo.z, bz * 8),
                                   z1 = std::min(hi.z, bz * 8 + 7);
                        if (it == bricks_.end()) {
                            for (auto z = z0; z <= z1; ++z)
                                for (auto y = y0; y <= y1; ++y) {
                                    const auto row =
                                        static_cast<std::size_t>(x0 - lo.x) +
                                        static_cast<std::size_t>(nx) *
                                            (static_cast<std::size_t>(y -
                                                                      lo.y) +
                                             static_cast<std::size_t>(ny) *
                                                 static_cast<std::size_t>(
                                                     z - lo.z));
                                    std::fill_n(
                                        out.begin() +
                                            static_cast<std::ptrdiff_t>(row),
                                        x1 - x0 + 1, 0.0F);
                                }
                            class_of(bx, by, bz) = BrickClasses::kEmpty;
                            continue;
                        }
                        const auto &values = it->second.values;
                        bool zeros = true, ones = true;
                        for (auto z = z0; z <= z1; ++z)
                            for (auto y = y0; y <= y1; ++y)
                                for (auto x = x0; x <= x1; ++x) {
                                    const float v =
                                        values[static_cast<std::size_t>(
                                            (x - bx * 8) + 8 * (y - by * 8) +
                                            64 * (z - bz * 8))];
                                    zeros &= v == 0.0F;
                                    ones &= v == 1.0F;
                                    out[static_cast<std::size_t>(x - lo.x) +
                                        static_cast<std::size_t>(nx) *
                                            (static_cast<std::size_t>(y -
                                                                      lo.y) +
                                             static_cast<std::size_t>(ny) *
                                                 static_cast<std::size_t>(
                                                     z - lo.z))] = v;
                                }
                        class_of(bx, by, bz) = zeros  ? BrickClasses::kEmpty
                                               : ones ? BrickClasses::kSolid
                                                      : BrickClasses::kMixed;
                    }
        });
}
std::vector<VoxelCoord> SparseVoxelVolume::chunk_keys(float iso) const {
    if (!std::isfinite(iso) || iso <= 0.0F || iso > 1.0F)
        throw std::invalid_argument("iso must be in (0,1]");
    refresh(iso);
    std::vector<VoxelCoord> keys;
    keys.reserve(cache_.size());
    for (const auto &[key, chunk] : cache_) {
        static_cast<void>(chunk);
        keys.push_back(key);
    }
    return keys;
}
std::optional<std::pair<VoxelCoord, VoxelCoord>>
SparseVoxelVolume::cell_bounds() const {
    if (bounds_ready_)
        return bounds_cache_;
    if (bricks_.empty()) {
        bounds_cache_.reset();
        bounds_ready_ = true;
        return bounds_cache_;
    }
    VoxelCoord lo{std::numeric_limits<std::int32_t>::max(),
                  std::numeric_limits<std::int32_t>::max(),
                  std::numeric_limits<std::int32_t>::max()};
    VoxelCoord hi{std::numeric_limits<std::int32_t>::min(),
                  std::numeric_limits<std::int32_t>::min(),
                  std::numeric_limits<std::int32_t>::min()};
    for (const auto &[key, brick] : bricks_) {
        static_cast<void>(brick);
        lo = {std::min(lo.x, key.x), std::min(lo.y, key.y),
              std::min(lo.z, key.z)};
        hi = {std::max(hi.x, key.x), std::max(hi.y, key.y),
              std::max(hi.z, key.z)};
    }
    bounds_cache_ =
        std::pair{VoxelCoord{lo.x * 8, lo.y * 8, lo.z * 8},
                  VoxelCoord{hi.x * 8 + 7, hi.y * 8 + 7, hi.z * 8 + 7}};
    bounds_ready_ = true;
    return bounds_cache_;
}

std::vector<SculptSample>
sample_sculpt_stroke(std::span<const SculptSample> points, float spacing) {
    if (!std::isfinite(spacing) || spacing <= 0.0F)
        throw std::invalid_argument(
            "stroke spacing must be finite and positive");
    constexpr std::size_t max_samples = 1'000'000;
    if (points.size() > max_samples)
        throw std::invalid_argument("too many sculpt control points");
    for (const auto &point : points) {
        if (!std::isfinite(point.position.x) ||
            !std::isfinite(point.position.y) ||
            !std::isfinite(point.position.z) || !std::isfinite(point.pressure))
            throw std::invalid_argument("sculpt samples must be finite");
    }
    const auto distance_between = [](Vec3 a, Vec3 b) {
        return std::hypot(static_cast<double>(a.x) - b.x,
                          static_cast<double>(a.y) - b.y,
                          static_cast<double>(a.z) - b.z);
    };
    std::size_t budget = points.size();
    for (std::size_t i = 1; i < points.size(); ++i) {
        const double count = std::floor(
            distance_between(points[i].position, points[i - 1].position) /
            spacing);
        if (count > static_cast<double>(max_samples - budget))
            throw std::invalid_argument(
                "sculpt stroke exceeds one million dabs");
        budget += static_cast<std::size_t>(count);
    }
    // Arc-length resampling: a dab every `spacing` along the polyline,
    // carrying the distance travelled since the last dab across control
    // points. Restarting at every control point, and keeping any control point
    // a quarter-spacing past the last dab, made the dab count follow how
    // densely the input was sampled: a slow, finely sampled stroke laid down
    // up to four times the clay of a fast one with the same brush.
    std::vector<SculptSample> out;
    if (points.empty())
        return out;
    out.reserve(budget);
    out.push_back(points.front());
    double travelled = 0.0; // since the last dab
    for (std::size_t i = 1; i < points.size(); ++i) {
        const double distance =
            distance_between(points[i].position, points[i - 1].position);
        if (!(distance > 0.0))
            continue;
        double t = spacing - travelled;
        while (t <= distance + 1e-9 * distance) {
            const float u = static_cast<float>(std::min(1.0, t / distance));
            out.push_back(
                {lerp(points[i - 1].position, points[i].position, u),
                 std::lerp(points[i - 1].pressure, points[i].pressure, u)});
            t += spacing;
        }
        travelled = distance - (t - spacing);
    }
    // The stroke ends where the input ends, unless a dab already sits nearly
    // there.
    if (distance_between(out.back().position, points.back().position) >
        spacing * 0.25)
        out.push_back(points.back());
    return out;
}
namespace {

// One dab's neighbourhood, as signed distance in voxels: positive inside the
// surface, negative outside, zero on it. The stored field saturates at
// +/-kSculptBand, and voxelize() seeds it binary, so the cube is reconstructed
// per dab rather than read straight out of the volume:
//
//   1. Seed from the stored band, which is exact wherever a brush has been.
//   2. Where a cell is saturated but has a neighbour on the other side of the
//      isovalue, replace it with the interpolated crossing -- for a binary
//      field that is +/-0.5 voxel, the surface lying halfway between cell
//      centres.
//   3. Relax so no two neighbours differ by more than one voxel, which turns
//      those seeds into a distance ramp over the rest of the cube.
//
// Without this every brush is working on a field that is 0 or 1 almost
// everywhere, which is why all but one of them did nothing measurable.
struct DistanceCube {
    int reach{};
    int span{};
    std::vector<float> d;
    std::vector<unsigned char> exact;
    std::vector<std::uint8_t> mark;
    // Which settle round last queued each cell (see build_distance_cube);
    // `epoch` advances per round, so the stamps never need clearing.
    std::vector<std::uint32_t> stamp;
    std::uint32_t epoch{};
    // Per seed tile: 1 where the tile and its ring lie in bricks the gather
    // found uniformly empty or solid, so seeding wrote the tile's constant
    // without reading it and it holds no exact cell.
    std::vector<std::uint8_t> constant_tile;

    [[nodiscard]] std::size_t index(int x, int y, int z) const {
        return (static_cast<std::size_t>(z + reach + 1) *
                    static_cast<std::size_t>(span) +
                static_cast<std::size_t>(y + reach + 1)) *
                   static_cast<std::size_t>(span) +
               static_cast<std::size_t>(x + reach + 1);
    }
    [[nodiscard]] bool inside(int x, int y, int z) const {
        return x >= -reach - 1 && x <= reach + 1 && y >= -reach - 1 &&
               y <= reach + 1 && z >= -reach - 1 && z <= reach + 1;
    }
    [[nodiscard]] float at(int x, int y, int z) const {
        return d[index(x, y, z)];
    }
    float &at(int x, int y, int z) { return d[index(x, y, z)]; }
};

// Trilinear read of the distance cube. Every other brush writes a new distance
// at the cell it is looking at; pinch takes the distance from a little way off
// and puts it here, and the point it reads from does not land on a cell.
float sample_cube(const DistanceCube &cube, float x, float y, float z) {
    const int x0 = static_cast<int>(std::floor(x)),
              y0 = static_cast<int>(std::floor(y)),
              z0 = static_cast<int>(std::floor(z));
    const float fx = x - static_cast<float>(x0),
                fy = y - static_cast<float>(y0),
                fz = z - static_cast<float>(z0);
    float out = 0.0F;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                const float w = (dx ? fx : 1.0F - fx) * (dy ? fy : 1.0F - fy) *
                                (dz ? fz : 1.0F - fz);
                if (w > 0.0F)
                    out += w * cube.at(x0 + dx, y0 + dy, z0 + dz);
            }
    return out;
}

// `field` holds the stored densities of [-reach-2, reach+2] around the dab, as
// gathered by SparseVoxelVolume::gather: the cube plus the ring its seeds
// test.
int field_span(int reach) { return reach * 2 + 5; }
float field_at(const std::vector<float> &field, int reach, int x, int y,
               int z) {
    const auto span = static_cast<std::size_t>(field_span(reach));
    const auto o = static_cast<std::size_t>(reach + 2);
    return field[(static_cast<std::size_t>(x) + o) +
                 span * ((static_cast<std::size_t>(y) + o) +
                         span * (static_cast<std::size_t>(z) + o))];
}
// best[k] = min(best[k], |src[k]| + w0, min(|src[k-1]|, |src[k+1]|) + w1)
// for k in [1, n-1): one row of the distance sweep (build_distance_cube). The
// compiler leaves it scalar, and it is most of a big Smooth dab.
void sweep_row(float *best, const float *src, std::size_t n, float w0,
               float w1) {
    std::size_t k = 1;
#ifdef FORMWRIGHT_SWEEP_SSE2
    const __m128 sign = _mm_set1_ps(-0.0F);
    const __m128 v0 = _mm_set1_ps(w0), v1 = _mm_set1_ps(w1);
    for (; k + 4 < n; k += 4) {
        const __m128 left = _mm_andnot_ps(sign, _mm_loadu_ps(src + k - 1));
        const __m128 mid = _mm_andnot_ps(sign, _mm_loadu_ps(src + k));
        const __m128 right = _mm_andnot_ps(sign, _mm_loadu_ps(src + k + 1));
        const __m128 c = _mm_min_ps(_mm_add_ps(mid, v0),
                                    _mm_add_ps(_mm_min_ps(left, right), v1));
        _mm_storeu_ps(best + k, _mm_min_ps(_mm_loadu_ps(best + k), c));
    }
#endif
    for (; k + 1 < n; ++k)
        best[k] = std::min(best[k], std::min(std::abs(src[k]) + w0,
                                             std::min(std::abs(src[k - 1]),
                                                      std::abs(src[k + 1])) +
                                                 w1));
}
// Past this many voxels of propagation beyond the band, distance is carried
// by raster sweeps instead of relaxation rounds (see build_distance_cube).
constexpr int kSweepHops = 6;
// Which side of the surface a dab may move: building brushes only ever change
// cells outside it, carving ones only inside, smooth and flatten both.
// Distance is carried only where it will be read.
enum Side : unsigned { kOutside = 1U, kInside = 2U, kBothSides = 3U };
double lap(std::chrono::steady_clock::time_point &since);
void build_distance_cube(
    DistanceCube &cube, const std::vector<float> &field, float limit,
    float within2, unsigned sides,
    const SparseVoxelVolume::BrickClasses *classes = nullptr,
    VoxelCoord origin = {}) {
    auto &phases = detail::sculpt_phase_times();
    auto clock = std::chrono::steady_clock::now();
    const int r = cube.reach;
    const auto density_at = [&](int x, int y, int z) {
        return field_at(field, r, x, y, z);
    };
    const auto span = static_cast<std::size_t>(cube.span);
    const std::size_t total = span * span * span;
    cube.exact.resize(total);
    std::atomic<bool> any_exact{false}, inside{false}, outside{false};
    // 1 and 2: seed. A slab of slices reads the gathered field and writes
    // only its own cells, so slabs run in parallel.
    //
    // Most of a big brush's cube is solid or empty space, a band's width or
    // more from the surface: every cell there is saturated and no face
    // neighbour lies across 0.5, so it keeps its own band value and is not
    // exact. A tile whose cells and face neighbours are all saturated on one
    // side is settled from its minimum and maximum alone, without the six
    // neighbour tests per cell. Saturation is monotone in the density on each
    // side of 0.5, so the extremes decide it for the whole tile.
    constexpr int kTileXY = 8, kTileZ = 4;
    const int seed_span = 2 * r + 3;
    const auto saturated = [](float density) {
        return std::abs(sculpt_distance_of(density)) >= kSculptBand - 1e-4F;
    };
    const auto tiles_z =
        static_cast<std::size_t>((seed_span + kTileZ - 1) / kTileZ);
    const auto tiles_xy =
        static_cast<std::size_t>((seed_span + kTileXY - 1) / kTileXY);
    cube.constant_tile.resize(tiles_z * tiles_xy * tiles_xy);
    const auto tile_at = [&](std::size_t tz, int y0, int x0) {
        return (tz * tiles_xy +
                static_cast<std::size_t>(y0 + r + 1) / kTileXY) *
                   tiles_xy +
               static_cast<std::size_t>(x0 + r + 1) / kTileXY;
    };
    // Far from the surface the field is exactly 0 or exactly 1, and the
    // gather knows which bricks are. A box (in cube coordinates) lying in
    // bricks that are all empty or all solid holds that constant everywhere:
    // its class, or kMixed when it may not.
    using Classes = SparseVoxelVolume::BrickClasses;
    const auto box_class = [&](int x0, int y0, int z0, int x1, int y1,
                               int z1) -> std::uint8_t {
        if (classes == nullptr)
            return Classes::kMixed;
        const VoxelCoord a = brick_for(
                             {origin.x + x0, origin.y + y0, origin.z + z0}),
                         b = brick_for(
                             {origin.x + x1, origin.y + y1, origin.z + z1});
        const auto k = classes->at(a);
        if (k == Classes::kMixed)
            return k;
        for (auto bz = a.z; bz <= b.z; ++bz)
            for (auto by = a.y; by <= b.y; ++by)
                for (auto bx = a.x; bx <= b.x; ++bx)
                    if (classes->at({bx, by, bz}) != k)
                        return Classes::kMixed;
        return k;
    };
    // Brushes that read nothing past their ball (within2 finite) skip tiles
    // beyond it, two cells' margin past, so a face neighbour of anything read
    // is always seeded.
    const bool skip_beyond = within2 < std::numeric_limits<float>::max();
    const float skip_beyond2 =
        skip_beyond ? (std::sqrt(within2) + 2.F) * (std::sqrt(within2) + 2.F)
                    : 0.F;
    // Seeding, and when distances will be carried past the band, starting
    // unknown cells at the limit and listing the exact cells as it goes, so
    // no second pass over the cube is needed. Should nothing be carried after
    // all (no surface in the cube), it seeds again plainly.
    bool speculate = limit > kSculptBand;
    std::vector<std::vector<std::uint32_t>> exact_cells(tiles_z);
    const auto seed_all = [&] {
        detail::parallel_for(
            tiles_z, r >= 10 ? 1 : tiles_z,
            [&](std::size_t begin, std::size_t end) {
                bool some_exact = false, some_inside = false,
                     some_outside = false;
                const auto seed_cell = [&](int x, int y, int z,
                                           std::size_t tz) {
                    const float own = density_at(x, y, z);
                    float distance = sculpt_distance_of(own);
                    if (std::abs(distance) >= kSculptBand - 1e-4F) {
                        const float side = own - 0.5F;
                        float nearest = kSculptBand;
                        constexpr int step[6][3]{{-1, 0, 0}, {1, 0, 0},
                                                 {0, -1, 0}, {0, 1, 0},
                                                 {0, 0, -1}, {0, 0, 1}};
                        for (const auto &q : step) {
                            const float other =
                                density_at(x + q[0], y + q[1], z + q[2]);
                            const float across = other - 0.5F;
                            if ((side >= 0.0F) == (across >= 0.0F))
                                continue;
                            const float t =
                                std::abs(side) /
                                std::max(std::abs(side - across), 1e-6F);
                            nearest = std::min(nearest, t);
                        }
                        if (nearest < kSculptBand)
                            distance = (side >= 0.0F ? 1.0F : -1.0F) * nearest;
                    }
                    const auto i = cube.index(x, y, z);
                    const bool exact =
                        std::abs(distance) < kSculptBand - 1e-4F;
                    // Unknown cells start at the limit when distances will be
                    // carried past the band (what the frontier pass used to
                    // set).
                    cube.d[i] =
                        exact || !speculate
                            ? distance
                            : (distance >= 0.0F ? 1.0F : -1.0F) * limit;
                    cube.exact[i] = exact ? 1 : 0;
                    if (exact)
                        exact_cells[tz].push_back(
                            static_cast<std::uint32_t>(i));
                    some_exact |= exact;
                    some_inside |= distance >= 0.F;
                    some_outside |= distance < 0.F;
                };
                for (std::size_t tz = begin; tz < end; ++tz) {
                    const int z0 = -r - 1 + static_cast<int>(tz) * kTileZ;
                    const int z1 = std::min(z0 + kTileZ - 1, r + 1);
                    for (int y0 = -r - 1; y0 <= r + 1; y0 += kTileXY) {
                        const int y1 = std::min(y0 + kTileXY - 1, r + 1);
                        for (int x0 = -r - 1; x0 <= r + 1; x0 += kTileXY) {
                            const int x1 = std::min(x0 + kTileXY - 1, r + 1);
                            // A tile wholly beyond the ball that is all
                            // anything reads (plus a margin for face
                            // neighbours): nothing reads it, so it is neither
                            // seeded nor listed. Marked 2, so the frontier
                            // pass passes it by too.
                            if (skip_beyond) {
                                const auto gap = [](int a, int b) {
                                    return a > 0 ? a : (b < 0 ? -b : 0);
                                };
                                const float gx = float(gap(x0, x1)),
                                            gy = float(gap(y0, y1)),
                                            gz = float(gap(z0, z1));
                                if (gx * gx + gy * gy + gz * gz >
                                    skip_beyond2) {
                                    cube.constant_tile[tile_at(tz, y0, x0)] =
                                        2;
                                    continue;
                                }
                            }
                            // A tile whose cells and ring are all exactly 0 or
                            // all exactly 1: every cell is saturated with no
                            // neighbour across the surface, so each gets the
                            // constant's own distance -- what the reads below
                            // would give it -- without reading anything.
                            const auto k = box_class(x0 - 1, y0 - 1, z0 - 1,
                                                     x1 + 1, y1 + 1, z1 + 1);
                            auto &constant =
                                cube.constant_tile[tile_at(tz, y0, x0)];
                            constant = k != Classes::kMixed ? 1 : 0;
                            if (constant != 0) {
                                float distance = sculpt_distance_of(
                                    k == Classes::kSolid ? 1.0F : 0.0F);
                                if (speculate)
                                    distance =
                                        (distance >= 0.0F ? 1.0F : -1.0F) *
                                        limit;
                                const auto n =
                                    static_cast<std::size_t>(x1 - x0 + 1);
                                for (int z = z0; z <= z1; ++z)
                                    for (int y = y0; y <= y1; ++y) {
                                        const auto row = cube.index(x0, y, z);
                                        std::fill_n(
                                            cube.d.begin() +
                                                static_cast<std::ptrdiff_t>(
                                                    row),
                                            n, distance);
                                        std::fill_n(
                                            cube.exact.begin() +
                                                static_cast<std::ptrdiff_t>(
                                                    row),
                                            n, 0);
                                    }
                                if (k == Classes::kSolid)
                                    some_inside = true;
                                else
                                    some_outside = true;
                                continue;
                            }
                            // The tile and its one-cell ring; the gathered
                            // field reaches a cell past the cube on every
                            // side.
                            float lo_v = 2.0F, hi_v = -1.0F;
                            for (int z = z0 - 1; z <= z1 + 1; ++z)
                                for (int y = y0 - 1; y <= y1 + 1; ++y)
                                    for (int x = x0 - 1; x <= x1 + 1; ++x) {
                                        const float v = density_at(x, y, z);
                                        lo_v = std::min(lo_v, v);
                                        hi_v = std::max(hi_v, v);
                                    }
                            const bool uniform =
                                (hi_v - 0.5F < 0.0F && saturated(hi_v)) ||
                                (lo_v - 0.5F >= 0.0F && saturated(lo_v));
                            if (!uniform) {
                                for (int z = z0; z <= z1; ++z)
                                    for (int y = y0; y <= y1; ++y)
                                        for (int x = x0; x <= x1; ++x)
                                            seed_cell(x, y, z, tz);
                                continue;
                            }
                            for (int z = z0; z <= z1; ++z)
                                for (int y = y0; y <= y1; ++y) {
                                    const auto row = cube.index(x0, y, z);
                                    for (int x = x0; x <= x1; ++x) {
                                        float distance = sculpt_distance_of(
                                            density_at(x, y, z));
                                        if (speculate)
                                            distance =
                                                (distance >= 0.0F ? 1.0F
                                                                  : -1.0F) *
                                                limit;
                                        cube.d[row + static_cast<std::size_t>(
                                                         x - x0)] = distance;
                                        cube.exact[row +
                                                   static_cast<std::size_t>(
                                                       x - x0)] = 0;
                                    }
                                }
                            if (lo_v - 0.5F >= 0.0F)
                                some_inside = true;
                            else
                                some_outside = true;
                        }
                    }
                }
                if (some_exact)
                    any_exact = true;
                if (some_inside)
                    inside = true;
                if (some_outside)
                    outside = true;
            });
    };
    for (;;) {
        for (auto &list : exact_cells)
            list.clear();
        any_exact = false;
        inside = false;
        outside = false;
        seed_all();
        if (!speculate || (any_exact && inside && outside))
            break;
        speculate = false;
    }
    phases.seed_ms += lap(clock);
    if (!any_exact || !inside || !outside || limit <= kSculptBand)
        return;
    const int lo = -r - 1, hi = r + 1;
    const auto reachable = [&](int x, int y, int z) {
        return static_cast<float>(x * x + y * y + z * z) <= within2;
    };
    const auto wanted = [&](float d) {
        return (d >= 0.0F ? kInside : kOutside) & sides;
    };
    const auto coords = [&](std::size_t i) {
        return std::array<int, 3>{static_cast<int>(i % span) + lo,
                                  static_cast<int>((i / span) % span) + lo,
                                  static_cast<int>(i / (span * span)) + lo};
    };
    struct Step {
        int dx, dy, dz;
        float w;
    };
    static const std::vector<Step> steps = [] {
        std::vector<Step> out;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int n = dx * dx + dy * dy + dz * dz;
                    if (n != 0)
                        out.push_back(
                            {dx, dy, dz, std::sqrt(static_cast<float>(n))});
                }
        return out;
    }();
    // The same steps as linear offsets, for cells away from the cube's border,
    // where no neighbour needs a bounds check.
    std::array<std::ptrdiff_t, 26> offsets{};
    for (std::size_t k = 0; k < steps.size(); ++k)
        offsets[k] = steps[k].dx +
                     static_cast<std::ptrdiff_t>(span) *
                         (steps[k].dy +
                          static_cast<std::ptrdiff_t>(span) * steps[k].dz);
    const auto interior = [&](int x, int y, int z) {
        return x > lo && x < hi && y > lo && y < hi && z > lo && z < hi;
    };
    const auto offset = [](std::uint32_t i, std::ptrdiff_t by) {
        return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(i) + by);
    };
    // The band's edge -- exact cells with an unknown neighbour on a side that
    // matters -- is the first frontier. Seeding listed the exact cells (and
    // started the unknown ones at the limit); each seed slab's list, sorted,
    // keeps the frontier in the cube's own order.
    std::vector<std::vector<std::uint32_t>> lists(exact_cells.size());
    detail::parallel_for(
        exact_cells.size(), r >= 10 ? 1 : exact_cells.size(),
        [&](std::size_t begin, std::size_t end) {
            for (std::size_t tz = begin; tz < end; ++tz) {
                auto &cells = exact_cells[tz];
                std::sort(cells.begin(), cells.end());
                auto &out = lists[tz];
                out.clear();
                for (const auto i : cells) {
                    const auto [x, y, z] = coords(i);
                    if (!reachable(x, y, z))
                        continue;
                    constexpr int face[6][3]{{-1, 0, 0}, {1, 0, 0},
                                             {0, -1, 0}, {0, 1, 0},
                                             {0, 0, -1}, {0, 0, 1}};
                    for (const auto &q : face) {
                        const int nx = x + q[0], ny = y + q[1], nz = z + q[2];
                        if (nx < lo || nx > hi || ny < lo || ny > hi ||
                            nz < lo || nz > hi)
                            continue;
                        const auto j = cube.index(nx, ny, nz);
                        if (!cube.exact[j] && wanted(cube.d[j])) {
                            out.push_back(i);
                            break;
                        }
                    }
                }
            }
        });
    std::vector<std::uint32_t> frontier, region;
    for (const auto &slice : lists)
        frontier.insert(frontier.end(), slice.begin(), slice.end());
    phases.frontier_ms += lap(clock);
    // Far propagation -- Smooth's, which needs true distances half its radius
    // out on both sides across its whole cube -- is a chamfer distance
    // transform in two raster sweeps over the same 26-neighbour stencil: the
    // forward sweep carries distance along every step that points forward in
    // memory order, the backward sweep along the rest. A shortest stencil
    // path through open cells can be taken as all its forward steps and then
    // all its backward ones, so the sweeps find it exactly; only a path that
    // has to turn back round a fixed cell is missed, and that leaves the
    // cell a little further than the relaxation below would. The relaxation
    // needed one round per voxel of reach over most of the cube -- two
    // hundred milliseconds a dab for a 48-voxel smooth; the sweeps cost two.
    if (static_cast<int>(std::ceil(limit - kSculptBand)) + 1 > kSweepHops) {
        // Row at a time: the twelve neighbours in rows already swept are
        // independent along the row, so they are taken for the whole row
        // first, and only the one along the row itself is carried cell to
        // cell. The minimum is the same whichever order it is taken in.
        const auto n = static_cast<std::size_t>(span);
        // One row of a sweep. Forward, a row reads the row before it in its
        // slice and three rows of the slice before; backward, the mirror.
        const auto sweep_one = [&](int direction, int y, int z,
                                   std::vector<float> &best,
                                   std::vector<unsigned char> &open) {
            best.resize(n);
            open.resize(n);
            float *row = &cube.d[cube.index(lo, y, z)];
            const unsigned char *exact_row = &cube.exact[cube.index(lo, y, z)];
            bool any = false;
            for (std::size_t k = 0; k < n; ++k) {
                const int x = lo + static_cast<int>(k);
                open[k] = !exact_row[k] && wanted(row[k]) && reachable(x, y, z)
                              ? 1
                              : 0;
                any |= open[k] != 0;
                best[k] = std::abs(row[k]);
            }
            if (!any)
                return;
            const int rows[4][2]{{-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
            for (const auto &q : rows) {
                const int sy = y + q[0] * direction, sz = z + q[1] * direction;
                if (sy < lo || sy > hi || sz < lo || sz > hi)
                    continue;
                const float *src = &cube.d[cube.index(lo, sy, sz)];
                const int base = q[0] * q[0] + q[1] * q[1];
                const float w0 = std::sqrt(static_cast<float>(base)),
                            w1 = std::sqrt(static_cast<float>(base + 1));
                best[0] = std::min(best[0], std::min(std::abs(src[0]) + w0,
                                                     std::abs(src[1]) + w1));
                sweep_row(best.data(), src, n, w0, w1);
                best[n - 1] =
                    std::min(best[n - 1], std::min(std::abs(src[n - 1]) + w0,
                                                   std::abs(src[n - 2]) + w1));
            }
            // Along the row, in the sweep's direction.
            const auto settle = [&](std::size_t k, std::size_t prev,
                                    bool has_prev) {
                if (!open[k])
                    return;
                float v = best[k];
                if (has_prev)
                    v = std::min(v, std::abs(row[prev]) + 1.0F);
                v = std::min(v, limit);
                if (v < std::abs(row[k]))
                    row[k] = (row[k] >= 0.0F ? 1.0F : -1.0F) * v;
            };
            if (direction > 0)
                for (std::size_t k = 0; k < n; ++k)
                    settle(k, k - 1, k > 0);
            else
                for (std::size_t k = n; k-- > 0;)
                    settle(k, k + 1, k + 1 < n);
        };
        // Rows whose y + 2z (counted from the sweep's start) are equal read
        // none of each other -- every row a row reads lies one to three
        // wavefronts back -- and the same holds for square tiles of rows:
        // tile (ty, tz) reads only tiles (ty - 1, tz) and (ty - 1 .. ty + 1,
        // tz - 1). Each tile-wavefront's tiles run in parallel, each tile's
        // rows in their own wavefront order, so a sweep is some fifty
        // hand-offs to other threads rather than one per row wavefront --
        // three hundred for a 48-voxel Smooth, which cost more than the
        // rows. The result is the same as sweeping one row at a time.
        constexpr int kTile = 6;
        const int m = cube.span - 1;
        const int tiles = (cube.span + kTile - 1) / kTile;
        const int tm = tiles - 1;
        const auto sweep = [&](int direction) {
            for (int t = 0; t <= 3 * tm; ++t) {
                const int zmin = std::max(0, (t - tm + 1) / 2);
                const int zmax = std::min(tm, t / 2);
                if (zmax < zmin)
                    continue;
                const auto count = static_cast<std::size_t>(zmax - zmin + 1);
                detail::parallel_for(
                    count, r >= 20 ? 1 : count,
                    [&](std::size_t begin, std::size_t end) {
                        thread_local std::vector<float> best;
                        thread_local std::vector<unsigned char> open;
                        for (std::size_t c = begin; c < end; ++c) {
                            const int tz = zmin + static_cast<int>(c);
                            const int ty = t - 2 * tz;
                            const int y0 = ty * kTile, z0 = tz * kTile;
                            const int y1 = std::min(y0 + kTile - 1, m);
                            const int z1 = std::min(z0 + kTile - 1, m);
                            // The tile's rows, wavefront by wavefront.
                            for (int w = y0 + 2 * z0; w <= y1 + 2 * z1; ++w)
                                for (int zi = z0; zi <= z1; ++zi) {
                                    const int yi = w - 2 * zi;
                                    if (yi < y0 || yi > y1)
                                        continue;
                                    sweep_one(
                                        direction,
                                        direction > 0 ? lo + yi : hi - yi,
                                        direction > 0 ? lo + zi : hi - zi,
                                        best, open);
                                }
                        }
                    });
            }
        };
        sweep(1);
        sweep(-1);
        phases.sweep_ms += lap(clock);
        return;
    }
    // Work is split into fixed chunks of cells, never by thread, so which
    // chunk gathers which cell does not depend on how many threads there are.
    constexpr std::size_t kChunk = 512;
    const bool wide = r >= 10;
    const auto chunks_of = [&](std::size_t n) {
        return (n + kChunk - 1) / kChunk;
    };
    // 1. The region to settle: unknown cells on a wanted side, inside the
    // ball, within `hops` steps of the band's edge -- grown one step per pass.
    // Marks are left all clear between dabs: only the region's cells are ever
    // set, and they are cleared again on the way out, which is far less than
    // the cube a big brush would otherwise clear every dab.
    if (cube.mark.size() != total)
        cube.mark.assign(total, 0);
    struct ClearMarks {
        DistanceCube &cube;
        const std::vector<std::uint32_t> &region, &frontier;
        const int pending = std::uncaught_exceptions();
        ~ClearMarks() {
            if (std::uncaught_exceptions() != pending) {
                std::fill(cube.mark.begin(), cube.mark.end(), 0);
                return;
            }
            for (const auto i : region)
                cube.mark[i] = 0;
            for (const auto i : frontier)
                cube.mark[i] = 0;
        }
    } clear_marks{cube, region, frontier};
    const int hops = static_cast<int>(std::ceil(limit - kSculptBand)) + 1;
    // One synchronous relaxation over `cells`: each takes the best of its
    // neighbours as they stand, and all results are written afterwards, so the
    // outcome depends on neither order nor thread count. Reports whether any
    // cell improved, and with `changed`, which cells did, in chunk order.
    std::vector<float> relaxed;
    std::vector<std::vector<std::uint32_t>> changed_by_chunk;
    const auto relax = [&](const std::vector<std::uint32_t> &cells,
                           std::vector<std::uint32_t> *changed = nullptr) {
        relaxed.resize(cells.size());
        std::atomic<bool> improved{false};
        const std::size_t chunks = chunks_of(cells.size());
        if (changed != nullptr) {
            changed->clear();
            changed_by_chunk.resize(chunks);
            for (auto &list : changed_by_chunk)
                list.clear();
        }
        detail::parallel_for(
            chunks, wide ? 1 : chunks,
            [&](std::size_t begin, std::size_t end) {
                bool any = false;
                for (std::size_t c = begin; c < end; ++c)
                    for (std::size_t k = c * kChunk;
                         k < std::min(cells.size(), (c + 1) * kChunk); ++k) {
                        const auto i = cells[k];
                        const auto [x, y, z] = coords(i);
                        const float own = std::abs(cube.d[i]);
                        float best = own;
                        if (interior(x, y, z)) {
                            for (std::size_t n = 0; n < steps.size(); ++n)
                                best = std::min(
                                    best,
                                    std::abs(cube.d[offset(i, offsets[n])]) +
                                        steps[n].w);
                        } else {
                            for (const auto &step : steps) {
                                const int nx = x + step.dx, ny = y + step.dy,
                                          nz = z + step.dz;
                                if (nx < lo || nx > hi || ny < lo || ny > hi ||
                                    nz < lo || nz > hi)
                                    continue;
                                best = std::min(
                                    best,
                                    std::abs(cube.d[cube.index(nx, ny, nz)]) +
                                        step.w);
                            }
                        }
                        best = std::min(best, limit);
                        if (best < own) {
                            any = true;
                            if (changed != nullptr)
                                changed_by_chunk[c].push_back(i);
                        }
                        relaxed[k] = best;
                    }
                if (any)
                    improved = true;
            });
        if (!improved)
            return false;
        if (changed != nullptr)
            for (std::size_t c = 0; c < chunks; ++c)
                changed->insert(changed->end(), changed_by_chunk[c].begin(),
                                changed_by_chunk[c].end());
        detail::parallel_for(cells.size(), wide ? kChunk : cells.size(),
                             [&](std::size_t begin, std::size_t end) {
                                 for (std::size_t k = begin; k < end; ++k) {
                                     float &d = cube.d[cells[k]];
                                     d = (d >= 0.0F ? 1.0F : -1.0F) *
                                         relaxed[k];
                                 }
                             });
        return true;
    };
    std::vector<std::vector<std::uint32_t>> grown;
    for (int h = 0; h < hops && !frontier.empty(); ++h) {
        const std::size_t chunks = chunks_of(frontier.size());
        grown.assign(chunks, {});
        detail::parallel_for(
            chunks, wide ? 1 : chunks,
            [&](std::size_t begin, std::size_t end) {
                for (std::size_t c = begin; c < end; ++c)
                    for (std::size_t k = c * kChunk;
                         k < std::min(frontier.size(), (c + 1) * kChunk);
                         ++k) {
                        const auto from = frontier[k];
                        const auto [x, y, z] = coords(from);
                        const bool inside_cube = interior(x, y, z);
                        for (std::size_t n = 0; n < steps.size(); ++n) {
                            const auto &step = steps[n];
                            const int nx = x + step.dx, ny = y + step.dy,
                                      nz = z + step.dz;
                            if (!inside_cube &&
                                (nx < lo || nx > hi || ny < lo || ny > hi ||
                                 nz < lo || nz > hi))
                                continue;
                            if (!reachable(nx, ny, nz))
                                continue;
                            const auto j = inside_cube
                                               ? offset(from, offsets[n])
                                               : cube.index(nx, ny, nz);
                            if (cube.exact[j] || !wanted(cube.d[j]))
                                continue;
                            // A plain look first: most neighbours were claimed
                            // long ago, and the atomic claim is only needed to
                            // settle a race for a fresh one.
                            std::atomic_ref<std::uint8_t> claim(cube.mark[j]);
                            if (claim.load(std::memory_order_relaxed) != 0 ||
                                claim.exchange(1) != 0)
                                continue;
                            grown[c].push_back(static_cast<std::uint32_t>(j));
                        }
                    }
            });
        frontier.clear();
        for (const auto &g : grown)
            frontier.insert(frontier.end(), g.begin(), g.end());
        // A new layer starts from the layers already reached -- nearly its
        // final distance -- so the rounds below only correct what that misses.
        (void)relax(frontier);
        region.insert(region.end(), frontier.begin(), frontier.end());
    }
    // 2. Settle the whole region with synchronous rounds until nothing
    // improves. A path of n steps is exact after n rounds; seeding each layer
    // as it grew leaves them little to do.
    //
    // After the first round, a round need only visit the region's cells
    // beside one the last round improved: any other cell's neighbours stand
    // as they did when it last took their best, so visiting it again changes
    // nothing. The rounds and their arithmetic are those of relaxing the
    // whole region, and so is the result -- but Smooth's region is most of
    // its cube, and repeating whole-region rounds cost hundreds of
    // milliseconds a dab at large radii.
    phases.grow_ms += lap(clock);
    phases.region_cells += region.size();
    struct SettleLap {
        double &into;
        std::chrono::steady_clock::time_point &since;
        ~SettleLap() { into += lap(since); }
    } settle_lap{phases.settle_ms, clock};
    std::vector<std::uint32_t> changed, active;
    if (region.empty() || !relax(region, &changed))
        return;
    if (cube.stamp.size() != total) {
        cube.stamp.assign(total, 0U);
        cube.epoch = 0U;
    }
    for (int round = 1; round < hops + 2 && !changed.empty(); ++round) {
        if (++cube.epoch == 0U) {
            std::fill(cube.stamp.begin(), cube.stamp.end(), 0U);
            cube.epoch = 1U;
        }
        active.clear();
        for (const auto from : changed) {
            const auto [x, y, z] = coords(from);
            const bool inside_cube = interior(x, y, z);
            for (std::size_t n = 0; n < steps.size(); ++n) {
                const auto &step = steps[n];
                const int nx = x + step.dx, ny = y + step.dy, nz = z + step.dz;
                if (!inside_cube && (nx < lo || nx > hi || ny < lo ||
                                     ny > hi || nz < lo || nz > hi))
                    continue;
                const auto j = inside_cube ? offset(from, offsets[n])
                                           : cube.index(nx, ny, nz);
                if (cube.mark[j] == 0U || cube.stamp[j] == cube.epoch)
                    continue;
                cube.stamp[j] = cube.epoch;
                active.push_back(static_cast<std::uint32_t>(j));
            }
        }
        if (active.empty() || !relax(active, &changed))
            break;
    }
}

// Separable box blur of the cube, half-width `half` cells, edges clamped. A
// box passes linear fields through unchanged, so a flat surface stays exactly
// where it is and only curvature is smoothed away.
void blur_cube(const DistanceCube &cube, int half, std::vector<float> &out) {
    const auto n = static_cast<std::size_t>(cube.span);
    const float inv = 1.F / static_cast<float>(2 * half + 1);
    const auto clamp_index = [&](std::ptrdiff_t i) {
        return static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(
            i, 0, static_cast<std::ptrdiff_t>(n) - 1));
    };
    // This thread's spare buffer, by reference: the workers below must
    // write this one, not their own thread's.
    thread_local std::vector<float> spare_buffer;
    auto &spare = spare_buffer;
    out.resize(n * n * n);
    spare.resize(n * n * n);
    // Along x, line by line.
    detail::parallel_for(n * n, cube.reach >= 10 ? 64 : n * n,
                         [&](std::size_t begin, std::size_t end) {
                             for (std::size_t row = begin; row < end; ++row) {
                                 const float *line = cube.d.data() + row * n;
                                 float *dst = spare.data() + row * n;
                                 float sum = 0.F;
                                 for (int k = -half; k <= half; ++k)
                                     sum += line[clamp_index(k)];
                                 for (std::size_t i = 0; i < n; ++i) {
                                     dst[i] = sum * inv;
                                     const auto ip =
                                         static_cast<std::ptrdiff_t>(i);
                                     sum += line[clamp_index(ip + half + 1)] -
                                            line[clamp_index(ip - half)];
                                 }
                             }
                         });
    // Along y and then z, a whole row of x at a time: the running sums of a
    // row are themselves a row, so every read and write runs along memory,
    // where the axis's own stride would jump a row or a slice each step.
    const auto along = [&](const std::vector<float> &from,
                           std::vector<float> &to, std::size_t step,
                           std::size_t outer_step) {
        detail::parallel_for(
            n, cube.reach >= 10 ? 2 : n,
            [&](std::size_t begin, std::size_t end) {
                std::vector<float> sum(n);
                for (std::size_t o = begin; o < end; ++o) {
                    const std::size_t base = o * outer_step;
                    const auto row = [&](std::ptrdiff_t i) {
                        return from.data() + base + clamp_index(i) * step;
                    };
                    std::fill(sum.begin(), sum.end(), 0.F);
                    for (int k = -half; k <= half; ++k) {
                        const float *r = row(k);
                        for (std::size_t x = 0; x < n; ++x)
                            sum[x] += r[x];
                    }
                    for (std::size_t i = 0; i < n; ++i) {
                        float *dst = to.data() + base + i * step;
                        for (std::size_t x = 0; x < n; ++x)
                            dst[x] = sum[x] * inv;
                        const auto ip = static_cast<std::ptrdiff_t>(i);
                        const float *add = row(ip + half + 1);
                        const float *drop = row(ip - half);
                        for (std::size_t x = 0; x < n; ++x)
                            sum[x] += add[x] - drop[x];
                    }
                }
            });
    };
    along(spare, out, n, n * n); // y: within each z slice
    along(out, spare, n * n, n); // z: within each y row of slices
    out.swap(spare);
}

// One cell a dab decided to change, before the write.
struct DabWrite {
    int x, y, z;
    float next, encoded, stored;
};

// Outward unit normal at the dab centre, from the gradient of the
// reconstructed distance. Distance increases inward, so the outward normal is
// the negated gradient. Falls back to +Y where the field is flat, which only
// happens when the dab is nowhere near a surface and the plane brushes have
// nothing to fit anyway.
// Smooth's blur at half resolution, for big brushes. Smooth needs true
// distances half its radius out on both sides, across its whole cube, to
// blur; at full resolution that is a raster sweep and a blur over every
// cell of the cube, most of a big smooth's time. A blur that wide is
// smooth on the scale of two voxels, so the far field is found and blurred
// on a grid of half the resolution -- an eighth of the cells -- and read
// back trilinearly. The distances near the surface, which the dab moves,
// stay at full resolution.
constexpr int kCoarseBlurHalf = 12; // full-resolution blur half-widths from
struct CoarseBlur {
    DistanceCube cube;
    std::vector<float> field, blurred;
    int fine_reach{};

    // From the gathered fine field (field_span(reach) a side): each coarse
    // cell the mean of the 2x2x2 fine cells it covers, its distance halved
    // into coarse voxels; saturated cells stay saturated, for propagation
    // to settle.
    void build(const std::vector<float> &fine, int reach, int blur_half,
               float near_limit) {
        fine_reach = reach;
        const int rc = (reach + 1) / 2;
        const auto span = static_cast<std::size_t>(2 * rc + 3);
        if (cube.reach != rc || cube.d.size() != span * span * span) {
            cube = DistanceCube{};
            cube.reach = rc;
            cube.span = 2 * rc + 3;
            cube.d.resize(span * span * span);
        }
        const int fs = field_span(rc);
        const auto side = static_cast<std::size_t>(fs);
        field.resize(side * side * side);
        const auto clamp_fine = [&](int v) {
            return std::clamp(v, -reach - 2, reach + 2);
        };
        detail::parallel_for(
            static_cast<std::size_t>(fs), 2,
            [&](std::size_t begin, std::size_t end) {
                for (std::size_t zi = begin; zi < end; ++zi) {
                    const int z = static_cast<int>(zi) - rc - 2;
                    for (int y = -rc - 2; y <= rc + 2; ++y)
                        for (int x = -rc - 2; x <= rc + 2; ++x) {
                            float sum = 0.F;
                            for (int dz = 0; dz < 2; ++dz)
                                for (int dy = 0; dy < 2; ++dy)
                                    for (int dx = 0; dx < 2; ++dx)
                                        sum +=
                                            field_at(fine, reach,
                                                     clamp_fine(2 * x + dx),
                                                     clamp_fine(2 * y + dy),
                                                     clamp_fine(2 * z + dz));
                            const float mean = sum * 0.125F;
                            float density = mean;
                            if (mean > 1e-6F && mean < 1.F - 1e-6F)
                                density = sculpt_density_of(
                                    sculpt_distance_of(mean) * 0.5F);
                            field[(static_cast<std::size_t>(x + rc + 2)) +
                                  static_cast<std::size_t>(fs) *
                                      (static_cast<std::size_t>(y + rc + 2) +
                                       static_cast<std::size_t>(fs) *
                                           static_cast<std::size_t>(
                                               z + rc + 2))] = density;
                        }
                }
            });
        const int half = std::max(1, (blur_half + 1) / 2);
        const float limit =
            std::min((near_limit + static_cast<float>(blur_half)) * 0.5F + 2.F,
                     static_cast<float>(rc + 2));
        build_distance_cube(cube, field, limit,
                            std::numeric_limits<float>::max(), kBothSides);
        blur_cube(cube, half, blurred);
    }

    // The blurred distance at a fine cell, in fine voxels.
    [[nodiscard]] float at(int x, int y, int z) const {
        const int rc = cube.reach;
        const auto coord = [&](int v, int &i, float &t) {
            const float c = (static_cast<float>(v) + 0.5F) * 0.5F - 0.5F;
            const float f = std::floor(c);
            i = std::clamp(static_cast<int>(f), -rc - 1, rc);
            t = std::clamp(c - static_cast<float>(i), 0.F, 1.F);
        };
        int ix{}, iy{}, iz{};
        float tx{}, ty{}, tz{};
        coord(x, ix, tx);
        coord(y, iy, ty);
        coord(z, iz, tz);
        float out = 0.F;
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx)
                    out += blurred[cube.index(ix + dx, iy + dy, iz + dz)] *
                           (dx ? tx : 1.F - tx) * (dy ? ty : 1.F - ty) *
                           (dz ? tz : 1.F - tz);
        return 2.F * out;
    }
};

Vec3 dab_normal(const DistanceCube &cube) {
    const Vec3 gradient{cube.at(1, 0, 0) - cube.at(-1, 0, 0),
                        cube.at(0, 1, 0) - cube.at(0, -1, 0),
                        cube.at(0, 0, 1) - cube.at(0, 0, -1)};
    const float len = length(gradient);
    if (!(len > 1e-6F))
        return {0.0F, 1.0F, 0.0F};
    return {-gradient.x / len, -gradient.y / len, -gradient.z / len};
}

} // namespace

#ifdef FORMWRIGHT_SCULPT_PROBE
namespace detail {
std::vector<float> sculpt_distance_probe(const std::vector<float> &field,
                                         int reach, float limit) {
    if (reach < 1 || reach > 64 || !std::isfinite(limit) || limit < 3.F)
        throw std::invalid_argument("invalid distance probe");
    const auto span = static_cast<std::size_t>(2 * reach + 5);
    if (field.size() != span * span * span)
        throw std::invalid_argument("invalid distance probe field");
    thread_local DistanceCube cube;
    if (cube.reach != reach) {
        cube = {};
        cube.reach = reach;
        cube.span = 2 * reach + 3;
        cube.d.resize(static_cast<std::size_t>(cube.span) *
                      static_cast<std::size_t>(cube.span) *
                      static_cast<std::size_t>(cube.span));
    }
    build_distance_cube(cube, field, limit, std::numeric_limits<float>::max(),
                        kBothSides);
    return cube.d;
}
} // namespace detail
#endif

namespace detail {
SculptPhaseTimes &sculpt_phase_times() noexcept {
    thread_local SculptPhaseTimes times;
    return times;
}
namespace {
std::atomic<bool> constant_tiles{true};
}
void set_sculpt_constant_tiles(bool on) noexcept { constant_tiles = on; }
std::atomic<bool> coarse_smooth{true};
void set_sculpt_coarse_smooth(bool on) noexcept { coarse_smooth = on; }
} // namespace detail

namespace {
// Milliseconds since `since`, and `since` moved to now.
double lap(std::chrono::steady_clock::time_point &since) {
    const auto now = std::chrono::steady_clock::now();
    const double ms =
        std::chrono::duration<double, std::milli>(now - since).count();
    since = now;
    return ms;
}
} // namespace

SculptTransaction apply_sculpt_stroke(SparseVoxelVolume &volume,
                                      std::span<const SculptSample> controls,
                                      const SculptBrush &brush,
                                      const SculptStencil *stencil,
                                      const SculptScreenProjection *screen,
                                      Vec3 lead_in) {
    if (!std::isfinite(brush.radius) || brush.radius <= 0.0F ||
        !std::isfinite(brush.strength) || brush.strength < 0.0F ||
        !std::isfinite(brush.spacing) || brush.spacing <= 0.0F)
        throw std::invalid_argument("invalid sculpt brush");
    const double requested_reach =
        std::ceil(static_cast<double>(brush.radius) / volume.voxel_size());
    if (requested_reach > 125.0)
        throw std::invalid_argument("sculpt brush exceeds voxel work budget; "
                                    "reduce radius or increase voxel size");
    const int reach = static_cast<int>(requested_reach);
    const auto samples =
        sample_sculpt_stroke(controls, brush.radius * brush.spacing);
    const auto diameter = static_cast<std::uint64_t>(reach * 2 + 1);
    // Every combination of the enabled mirror axes, as axis bits (1 x, 2 y,
    // 4 z), the stroke itself first. Numbering copies 0..n-1 and reading
    // their bits as axes mirrored nothing with Y or Z alone: copy 1 carried
    // only the X bit.
    const unsigned enabled_axes = (brush.symmetry_x ? 1U : 0U) |
                                  (brush.symmetry_y ? 2U : 0U) |
                                  (brush.symmetry_z ? 4U : 0U);
    std::vector<unsigned> mirrors;
    for (unsigned bits = 0; bits < 8U; ++bits)
        if ((bits & ~enabled_axes) == 0U)
            mirrors.push_back(bits);
    const auto symmetry_copies = static_cast<unsigned>(mirrors.size());
    const auto &frame = brush.symmetry_frame;
    const auto per_sample = diameter * diameter * diameter * symmetry_copies;
    if (samples.size() > 16'000'000 / per_sample)
        throw std::invalid_argument(
            "sculpt stroke exceeds 16 million voxel visits");
    // The reconstruction cube is one ring wider than the brush on every side.
    const auto span = static_cast<std::uint64_t>(reach) * 2 + 3;
    if (span * span * span > 8'000'000ULL)
        throw std::invalid_argument("sculpt brush exceeds voxel work budget; "
                                    "reduce radius or increase voxel size");
    // Validate every generated/mirrored dab before the first edit, leaving
    // room for the reconstruction ring as well as the brush cube itself.
    for (const auto &raw : samples)
        for (const unsigned bits : mirrors) {
            const auto valid_axis = [&](double value) {
                const double cell = std::floor(value / volume.voxel_size());
                return cell >= static_cast<double>(
                                   std::numeric_limits<std::int32_t>::min()) +
                                   reach + 2 &&
                       cell <= static_cast<double>(
                                   std::numeric_limits<std::int32_t>::max()) -
                                   reach - 2;
            };
            const Vec3 at = frame.mirror_point(raw.position, bits);
            if (!valid_axis(at.x) || !valid_axis(at.y) || !valid_axis(at.z))
                throw std::invalid_argument(
                    "sculpt sample coordinates out of range");
        }
    // Every cell the stroke touches, once, in the order first touched: its
    // value before the stroke and after the last dab to write it. A big dab
    // writes a hundred thousand cells, so the index is a flat hash, and the
    // record is the transaction itself -- no lookups afterwards, no sort.
    detail::CellIndex seen;
    const bool single_copy = samples.size() * symmetry_copies == 1;
    std::vector<VoxelChange> touched;
    const float voxel = volume.voxel_size();
    // The working buffers outlive the stroke: a big brush's cube and field
    // are tens of megabytes, and allocating and clearing them afresh for
    // every dab was a tenth of it. Every cell of the cube is seeded before it
    // is read, so a reused one needs no clearing. A cube past a few million
    // cells is let go at the end, so one huge brush does not hold on to
    // hundreds of megabytes.
    struct Scratch {
        DistanceCube cube;
        std::vector<float> field, blurred;
        CoarseBlur coarse;
        std::vector<std::vector<DabWrite>> writes;
        std::vector<SparseVoxelVolume::CellWrite> batch;
        SparseVoxelVolume::BrickClasses classes;
    };
    thread_local Scratch scratch;
    struct Release {
        Scratch &s;
        ~Release() {
            if (s.cube.d.size() > (std::size_t{1} << 22))
                s = Scratch{};
        }
    } release{scratch};
    auto &cube = scratch.cube;
    auto &field = scratch.field;
    auto &blurred = scratch.blurred;
    auto &coarse = scratch.coarse;
    auto &writes = scratch.writes;
    auto &batch = scratch.batch;
    auto &classes = scratch.classes;
    const auto cube_cells = static_cast<std::size_t>(reach * 2 + 3) *
                            static_cast<std::size_t>(reach * 2 + 3) *
                            static_cast<std::size_t>(reach * 2 + 3);
    if (cube.reach != reach || cube.d.size() != cube_cells) {
        cube = DistanceCube{};
        cube.reach = reach;
        cube.span = reach * 2 + 3;
        cube.d.resize(cube_cells);
    }
    const int fspan = field_span(reach);
    Vec3 previous_sample{};
    Vec3 sample_stroke{};
    bool have_previous_sample = false;

    for (const auto &raw : samples)
        for (const unsigned bits : mirrors) {
            auto sample = raw;
            sample.position = frame.mirror_point(raw.position, bits);
            if (bits == 0U) {
                sample_stroke = have_previous_sample
                                    ? subtract(raw.position, previous_sample)
                                    : lead_in;
                previous_sample = raw.position;
                have_previous_sample = true;
            }
            const auto origin = cell_for(sample.position, voxel);
            const float pressure = clamp01(sample.pressure);
            if (!(pressure > 0.0F))
                continue;
            // The pen's response curve: a gamma above 1 wants a firmer press
            // for the same effect, below 1 a lighter one.
            const float press =
                std::pow(pressure, std::max(brush.pressure_gamma, 0.05F));
            // Pressure may also size the dab, from a fifth of the radius up to
            // all of it.
            const float radius = brush.pressure_size
                                     ? brush.radius * (0.2F + 0.8F * press)
                                     : brush.radius;
            // Strength is displacement per stroke, not per dab: one pass at
            // strength s moves the surface kSculptStrokeGain * s radii at the
            // stroke's centre line, whatever the spacing, voxel size or
            // falloff. A point on the line lies under about 2/spacing dabs,
            // weighted by the falloff's mean along a diameter (1/2 for linear
            // and smoothstep, 1 for constant), so each dab carries spacing /
            // (2 * mean) of the pass. Per-dab strength -- what this used to be
            // -- raised two thirds of a radius in one default stroke, and left
            // pressure almost nothing to do before the brush ball saturated
            // it. Spaced wider than that, dabs barely overlap, so each one
            // is the whole pass at its own centre: share stops at 1.
            const float mean =
                brush.falloff == SculptFalloff::constant ? 1.0F : 0.5F;
            const float share = std::min(brush.spacing / (2.0F * mean), 1.0F);
            // A height stamp is laid once, whole: its advance is the depth
            // white raises the surface, strength times the radius.
            const float advance = brush.mode == SculptBrushMode::height_stamp
                                      ? brush.strength * press * radius / voxel
                                      : kSculptStrokeGain * brush.strength *
                                            press * radius * share /
                                            voxel; // voxels, at the centre
            // Smooth and flatten relax toward a target instead of travelling:
            // this is the fraction of the way one dab goes, from the same
            // per-stroke share. Tuned on the flat-slab ridge
            // (dcc_sculpt_tuning): one default pass takes a clear bite out of
            // a ridge without erasing it.
            constexpr float kRelaxGain = 3.0F;
            const float rate = std::clamp(
                kRelaxGain * brush.strength * press * share, 0.0F, 1.0F);
            if (!(advance > 0.0F))
                continue;
            auto &phases = detail::sculpt_phase_times();
            auto clock = std::chrono::steady_clock::now();
            ++phases.dabs;
            phases.cube_cells += cube_cells;
            // One read of the neighbourhood per dab. Mirrored copies
            // re-gather, so a copy that overlaps the last one sees what it
            // wrote.
            volume.gather({origin.x - reach - 2, origin.y - reach - 2,
                           origin.z - reach - 2},
                          fspan, fspan, fspan, field, classes);
            phases.gather_ms += lap(clock);
            // Far enough out to see every cell this dab can move, and no
            // further. Smooth blurs the field over half the radius, so it
            // needs true distances that far out as well.
            const int blur = brush.mode == SculptBrushMode::smooth
                                 ? std::max(1, static_cast<int>(std::lround(
                                                   radius / voxel / 2.0F)))
                                 : 0;
            // Building and carving brushes move a cell at most `advance` a dab
            // (add, inflate, clay and subtract all step by advance*falloff),
            // so distances past band+advance, plus a voxel for the stencil's
            // rounding, are never read.
            // A wide smooth blurs at half resolution (CoarseBlur): the full
            // resolution cube then needs distances only a little past what
            // a dab moves.
            const bool coarse_blur =
                blur >= kCoarseBlurHalf && detail::coarse_smooth.load();
            // Smooth moves a cell part of the way to the blurred field, a
            // fraction of a voxel a dab where the band is, so a cell past
            // the band stays past it this dab: the band's own distances are
            // all the full-resolution cube needs.
            const float near_limit = kSculptBand;
            const float limit =
                std::min(coarse_blur ? near_limit
                                     : kSculptBand + advance + 1.0F +
                                           static_cast<float>(blur),
                         static_cast<float>(reach + 2));
            // Nothing reads past the brush ball and its one-cell ring --
            // except clay strips, whose footprint is a box, and smooth, whose
            // blur reads the cube.
            const float within2 =
                (brush.mode == SculptBrushMode::clay_strips ||
                 brush.mode == SculptBrushMode::pinch ||
                 brush.mode == SculptBrushMode::height_stamp ||
                 (blur > 0 && !coarse_blur))
                    ? std::numeric_limits<float>::max()
                    : static_cast<float>((reach + 2) * (reach + 2));
            // Inverting a brush swaps which side of the surface it pushes
            // toward, and the distance cube only has to be exact on that side,
            // so the side it is built for flips with it.
            const bool adds_mode =
                brush.mode == SculptBrushMode::add ||
                brush.mode == SculptBrushMode::inflate ||
                brush.mode == SculptBrushMode::clay_add ||
                brush.mode == SculptBrushMode::clay_strips ||
                brush.mode == SculptBrushMode::fill ||
                brush.mode == SculptBrushMode::height_stamp;
            const bool carves_mode = brush.mode == SculptBrushMode::subtract ||
                                     brush.mode == SculptBrushMode::crease ||
                                     brush.mode == SculptBrushMode::scrape;
            const bool builds_here = brush.invert ? carves_mode : adds_mode;
            const bool carves_here = brush.invert ? adds_mode : carves_mode;
            build_distance_cube(
                cube, field, limit, within2,
                builds_here   ? kOutside
                : carves_here ? kInside
                              : kBothSides,
                detail::constant_tiles.load() ? &classes : nullptr, origin);
            phases.distance_ms += lap(clock);
            if (coarse_blur)
                coarse.build(field, reach, blur, near_limit);
            else if (blur > 0)
                blur_cube(cube, blur, blurred);
            phases.blur_ms += lap(clock);

            // Plane brushes need a surface to work against: the dab centre
            // with the field's own normal there. Blender fits a plane to the
            // whole brush area; the centre is already a point on the surface
            // the pointer chose, which is the same plane to within the
            // curvature under one brush.
            const Vec3 normal = dab_normal(cube);
            // Each row's reach across the brush ball: a cell further from
            // the cube's centre than the radius and a voxel and a half (the
            // dab centre lies within a voxel of it) has no footprint inside
            // the radius. Clay strips' box footprint takes whole rows when
            // deciding.
            const float ball_v = radius / voxel + 1.5F;
            const auto ball_x = [ball2 = ball_v * ball_v, reach](int y,
                                                                 int z) {
                const float left = ball2 - static_cast<float>(y * y + z * z);
                return left <= 0.F
                           ? -1
                           : std::min(reach, static_cast<int>(
                                                 std::floor(std::sqrt(left))));
            };
            // A height stamp's footprint is the alpha's square, which reaches
            // past the ball at its corners.
            const bool box_rows = brush.mode == SculptBrushMode::clay_strips ||
                                  brush.mode == SculptBrushMode::height_stamp;
            const auto decide_x = [&](int y, int z) {
                return box_rows ? reach : ball_x(y, z);
            };
            const Vec3 stroke_dir = frame.mirror_vector(sample_stroke, bits);
            Vec3 alpha_along{}, alpha_across{};
            sculpt_alpha_axes(normal, stroke_dir, brush.alpha.follow_stroke,
                              brush.alpha.rotation, alpha_along, alpha_across);
            const bool builds = brush.invert ? carves_mode : adds_mode;
            const bool carves = brush.invert ? adds_mode : carves_mode;
            const bool plane_brush =
                brush.mode == SculptBrushMode::flatten ||
                brush.mode == SculptBrushMode::clay_add ||
                brush.mode == SculptBrushMode::clay_strips ||
                brush.mode == SculptBrushMode::scrape ||
                brush.mode == SculptBrushMode::fill;
            // Clay deposits toward a plane lifted off the surface, which is
            // what makes it build up rather than level off. Inverted clay
            // digs: the plane it works toward sits below the surface by the
            // same lift it would otherwise sit above it.
            const float lift_sign = brush.invert ? -1.0F : 1.0F;
            const float plane_lift = (brush.mode == SculptBrushMode::flatten ||
                                      brush.mode == SculptBrushMode::scrape ||
                                      brush.mode == SculptBrushMode::fill)
                                         ? 0.0F
                                     : brush.mode == SculptBrushMode::clay_add
                                         ? lift_sign * 0.35F * radius / voxel
                                         : lift_sign * 0.25F * radius / voxel;
            // Height of the plane along `normal`, relative to the dab centre:
            // the falloff-weighted mean of where the surface actually sits
            // under the brush.
            //
            // Fitting it to the area rather than pinning it through the dab
            // centre is what makes flatten work at all. On any convex surface
            // the centre is the high point, so a plane through it lies above
            // every other surface point under the brush and flatten can only
            // ever shave the peak -- which is exactly what it did: 0.04 voxels
            // of movement at the rim over twenty dabs. An area plane cuts what
            // stands above it and fills what falls below it, which is the
            // brush people expect and what Blender's area plane does.
            float plane_height = 0.0F;
            if (plane_brush) {
                float weight_sum = 0.0F, height_sum = 0.0F;
                const auto slices = static_cast<std::size_t>(2 * reach + 1);
                std::vector<float> weights(slices, 0.0F),
                    heights(slices, 0.0F);
                detail::parallel_for(
                    slices, reach >= 10 ? 2 : slices,
                    [&](std::size_t begin, std::size_t end) {
                        for (std::size_t zi = begin; zi < end; ++zi) {
                            const int z = static_cast<int>(zi) - reach;
                            float slice_weight = 0.0F, slice_height = 0.0F;
                            for (int y = -reach; y <= reach; ++y)
                                for (int x = -ball_x(y, z); x <= ball_x(y, z);
                                     ++x) {
                                    const float band = cube.at(x, y, z);
                                    if (std::abs(band) > 1.0F)
                                        continue; // only cells straddling the
                                                  // surface
                                    const VoxelCoord c{origin.x + x,
                                                       origin.y + y,
                                                       origin.z + z};
                                    const Vec3 off = subtract(center(c, voxel),
                                                              sample.position);
                                    const float radial = length(off);
                                    if (radial > radius)
                                        continue;
                                    const float w =
                                        weight(radial / radius, brush.falloff);
                                    if (!(w > 0.0F))
                                        continue;
                                    // The surface near this cell lies `band`
                                    // voxels along the outward normal.
                                    slice_height += w * ((off.x * normal.x +
                                                          off.y * normal.y +
                                                          off.z * normal.z) +
                                                         band * voxel);
                                    slice_weight += w;
                                }
                            weights[zi] = slice_weight;
                            heights[zi] = slice_height;
                        }
                    });
                for (std::size_t zi = 0; zi < slices; ++zi) {
                    weight_sum += weights[zi];
                    height_sum += heights[zi];
                }
                if (weight_sum > 0.0F)
                    plane_height = height_sum / weight_sum;
            }
            phases.plane_ms += lap(clock);

            // Each slice decides its cells independently -- a cell reads only
            // its own old value, the plane, and for smooth the separate
            // blurred copy -- so deciding runs in parallel, and the writes
            // then follow in the serial order.
            const auto slices = static_cast<std::size_t>(2 * reach + 1);
            if (writes.size() < slices)
                writes.resize(slices);
            detail::parallel_for(
                slices, reach >= 10 ? 2 : slices,
                [&](std::size_t begin, std::size_t end) {
                    for (std::size_t zi = begin; zi < end; ++zi) {
                        auto &out = writes[zi];
                        out.clear();
                        const int z = static_cast<int>(zi) - reach;
                        for (int y = -reach; y <= reach; ++y)
                            for (int x = -decide_x(y, z); x <= decide_x(y, z);
                                 ++x) {
                                const float old = cube.at(x, y, z);
                                // A wide smooth leaves cells past the band
                                // where they are (see near_limit).
                                if (coarse_blur &&
                                    std::abs(old) >= kSculptBand - 1e-4F)
                                    continue;
                                // Cells this dab cannot move: saturated on the
                                // side the brush pushes toward, or further out
                                // than a whole dab of travel reaches.
                                if (builds && (old >= kSculptBand ||
                                               old + advance <= -kSculptBand))
                                    continue;
                                if (carves && old <= -kSculptBand)
                                    continue;
                                const VoxelCoord c{origin.x + x, origin.y + y,
                                                   origin.z + z};
                                const Vec3 centre = center(c, voxel);
                                const Vec3 offset =
                                    subtract(centre, sample.position);
                                const float distance = length(offset);
                                // Clay strips has a boxy footprint, as it does
                                // everywhere else it exists: that flat-edged
                                // deposit is the whole point of the brush, and
                                // a round falloff makes it indistinguishable
                                // from inflate -- which is exactly what it
                                // was, the two sharing one line of arithmetic.
                                const float footprint =
                                    brush.mode == SculptBrushMode::clay_strips
                                        ? std::max({std::abs(offset.x),
                                                    std::abs(offset.y),
                                                    std::abs(offset.z)})
                                        : distance;
                                const bool stamp =
                                    brush.mode ==
                                    SculptBrushMode::height_stamp;
                                if (!stamp && footprint > radius)
                                    continue;
                                float fall = 1.0F;
                                if (stamp) {
                                    // The image is the height itself, read
                                    // across the dab plane whatever the depth:
                                    // no radial falloff on top of it. Without
                                    // an image, a dome of the falloff.
                                    const float up = offset.x * normal.x +
                                                     offset.y * normal.y +
                                                     offset.z * normal.z;
                                    const Vec3 flat{offset.x - normal.x * up,
                                                    offset.y - normal.y * up,
                                                    offset.z - normal.z * up};
                                    const float across = length(flat);
                                    fall = !brush.alpha.empty()
                                               ? sculpt_alpha_weight(
                                                     brush.alpha, flat,
                                                     alpha_along, alpha_across,
                                                     radius)
                                           : across > radius
                                               ? 0.0F
                                               : weight(across / radius,
                                                        brush.falloff);
                                } else {
                                    fall = weight(footprint / radius,
                                                  brush.falloff);
                                    if (brush.mode == SculptBrushMode::crease)
                                        fall *= fall * fall; // creases are
                                                             // narrow
                                    fall *= sculpt_alpha_weight(
                                        brush.alpha, offset, alpha_along,
                                        alpha_across, radius);
                                }
                                if (stencil && screen)
                                    fall *= sculpt_stencil_weight(
                                        *stencil, centre, *screen);
                                if (!(fall > 0.0F))
                                    continue;

                                const float ball =
                                    (radius - distance) /
                                    voxel; // signed distance to the brush ball
                                const float step = advance * fall;
                                float next = old;
                                // Each brush and its inverse, which is the
                                // same arithmetic with the surface pushed the
                                // other way. Ctrl holds the inversion for one
                                // stroke; V keeps it until it is pressed
                                // again.
                                const bool flip = brush.invert;
                                switch (brush.mode) {
                                case SculptBrushMode::add:
                                    // Union with the ball, approached at
                                    // `step` a dab. The field is a distance in
                                    // voxels, so the surface moves exactly
                                    // `step`. Bounded by the ball, so holding
                                    // still converges rather than running
                                    // away. Inverted, it is subtract:
                                    // difference with the ball instead.
                                    if (!flip) {
                                        if (ball > old)
                                            next = std::min(ball, old + step);
                                    } else if (-ball < old)
                                        next = std::max(-ball, old - step);
                                    break;
                                case SculptBrushMode::subtract:
                                    // The mirror of add: difference with the
                                    // ball, receding at `step` a dab. It used
                                    // to empty the whole ball in one dab
                                    // whatever the strength or pressure -- one
                                    // stroke dug straight through a slab.
                                    if (!flip) {
                                        if (-ball < old)
                                            next = std::max(-ball, old - step);
                                    } else if (ball > old)
                                        next = std::min(ball, old + step);
                                    break;
                                case SculptBrushMode::inflate:
                                    // No ball bound: pushes the surface along
                                    // itself, or pulls it in.
                                    next = flip ? old - step : old + step;
                                    break;
                                case SculptBrushMode::height_stamp:
                                    // The field is a distance in voxels, so
                                    // adding the height moves the surface out
                                    // by exactly that along its own normal:
                                    // a displacement, laid once a press.
                                    next = flip ? old - step : old + step;
                                    break;
                                case SculptBrushMode::crease:
                                    // A narrow subtract, or inverted a narrow
                                    // ridge. Unbounded, it deepened on every
                                    // pass until it cut through what it was
                                    // drawn on.
                                    if (!flip) {
                                        if (-ball < old)
                                            next = std::max(-ball, old - step);
                                    } else if (ball > old)
                                        next = std::min(ball, old + step);
                                    break;
                                case SculptBrushMode::smooth: {
                                    // Toward the field blurred over half the
                                    // radius. A six-neighbour average moves a
                                    // surface by its curvature times a voxel
                                    // squared -- nothing measurable on any
                                    // feature wider than a few voxels, which
                                    // is what smooth used to do to a ridge.
                                    const float toward =
                                        (coarse_blur
                                             ? coarse.at(x, y, z)
                                             : blurred[cube.index(x, y, z)]) -
                                        old;
                                    // Inverted it sharpens, which is the one
                                    // direction that can run away: each pass
                                    // amplifies what the last one left, so a
                                    // dab may move a cell no further than a
                                    // dab of the building brushes would.
                                    const float move =
                                        (flip ? -toward : toward) * fall *
                                        rate;
                                    next = old +
                                           (flip ? std::clamp(move, -advance,
                                                              advance)
                                                 : move);
                                    break;
                                }
                                case SculptBrushMode::pinch: {
                                    // The surface moves sideways, toward the
                                    // axis the dab's normal makes through its
                                    // centre. Nothing here can push it that
                                    // way directly -- the field is a distance
                                    // along the normal -- so instead each cell
                                    // takes the distance from a point further
                                    // out, which is the same thing as drawing
                                    // the surface in. Inverted, it reads from
                                    // inside and the surface spreads.
                                    const float along = offset.x * normal.x +
                                                        offset.y * normal.y +
                                                        offset.z * normal.z;
                                    const Vec3 tangent{
                                        offset.x - normal.x * along,
                                        offset.y - normal.y * along,
                                        offset.z - normal.z * along};
                                    const float spread =
                                        std::sqrt(tangent.x * tangent.x +
                                                  tangent.y * tangent.y +
                                                  tangent.z * tangent.z);
                                    // On the axis itself there is no direction
                                    // to pull from.
                                    if (!(spread > 1e-6F))
                                        break;
                                    const float reach_voxels =
                                        (flip ? -step : step);
                                    const float ux = tangent.x / spread *
                                                     reach_voxels,
                                                uy = tangent.y / spread *
                                                     reach_voxels,
                                                uz = tangent.z / spread *
                                                     reach_voxels;
                                    const float sx =
                                                    static_cast<float>(x) + ux,
                                                sy =
                                                    static_cast<float>(y) + uy,
                                                sz =
                                                    static_cast<float>(z) + uz;
                                    // The read straddles two cells on each
                                    // axis, so both have to be in.
                                    if (!cube.inside(
                                            static_cast<int>(std::floor(sx)),
                                            static_cast<int>(std::floor(sy)),
                                            static_cast<int>(
                                                std::floor(sz))) ||
                                        !cube.inside(
                                            static_cast<int>(std::floor(sx)) +
                                                1,
                                            static_cast<int>(std::floor(sy)) +
                                                1,
                                            static_cast<int>(std::floor(sz)) +
                                                1))
                                        break;
                                    // Bounded like sharpening is: each pass
                                    // works on what the last one left, and
                                    // without a bound the two feed each other.
                                    next =
                                        old + std::clamp(sample_cube(cube, sx,
                                                                     sy, sz) -
                                                             old,
                                                         -advance, advance);
                                    break;
                                }
                                default: {
                                    if (!plane_brush)
                                        break;
                                    // Distance from the plane through the dab
                                    // centre, positive on the inside, in
                                    // voxels -- then lifted for the clay
                                    // brushes.
                                    const float plane =
                                        -((offset.x * normal.x +
                                           offset.y * normal.y +
                                           offset.z * normal.z) -
                                          plane_height) /
                                            voxel +
                                        plane_lift;
                                    if (brush.mode ==
                                        SculptBrushMode::flatten) {
                                        // Inverted, flatten pushes away from
                                        // its plane instead of toward it, so
                                        // what stands proud grows and what is
                                        // hollow deepens.
                                        const float toward = plane - old;
                                        const float move =
                                            (flip ? -toward : toward) * fall *
                                            rate;
                                        next =
                                            old +
                                            (flip ? std::clamp(move, -advance,
                                                               advance)
                                                  : move);
                                    } else if (brush.mode ==
                                                       SculptBrushMode::scrape
                                                   ? flip
                                                   : !flip) {
                                        // Clay and fill only add, and never
                                        // past the plane fitted under the dab,
                                        // so a hollow fills and then further
                                        // passes do steadily less -- measured,
                                        // fill gains 0.20 radii over its first
                                        // five passes and 0.04 over the next
                                        // six, where add would go on climbing.
                                        // The plane is refitted each dab, so
                                        // it decelerates rather than stopping
                                        // dead. Scrape is the same arithmetic
                                        // with the direction reversed, which
                                        // is what makes the two invert into
                                        // each other exactly.
                                        if (plane > old)
                                            next = std::min(plane, old + step);
                                    } else {
                                        // And the other way: down to the
                                        // plane, never past it.
                                        if (plane < old)
                                            next = std::max(plane, old - step);
                                    }
                                    break;
                                }
                                }
                                if (next == old)
                                    continue;
                                next = std::clamp(next, -kSculptBand,
                                                  kSculptBand);
                                const float encoded = sculpt_density_of(next);
                                const float stored =
                                    field_at(field, reach, x, y, z);
                                if (encoded == stored)
                                    continue;
                                out.push_back(
                                    {x, y, z, next, encoded, stored});
                            }
                    }
                });
            phases.decide_ms += lap(clock);
            // Each slice's writes go to their own stretch of the batch, so
            // slices are copied in parallel, in the same order as one after
            // another.
            std::vector<std::size_t> starts(slices + 1, 0);
            for (std::size_t zi = 0; zi < slices; ++zi)
                starts[zi + 1] = starts[zi] + writes[zi].size();
            const std::size_t count = starts[slices];
            batch.resize(count);
            const std::size_t first_touched = touched.size();
            if (single_copy)
                touched.resize(first_touched + count);
            detail::parallel_for(
                slices, count > 4096 ? 2 : slices,
                [&](std::size_t begin, std::size_t end) {
                    for (std::size_t zi = begin; zi < end; ++zi) {
                        std::size_t k = starts[zi];
                        for (const auto &w : writes[zi]) {
                            const VoxelCoord c{origin.x + w.x, origin.y + w.y,
                                               origin.z + w.z};
                            if (single_copy)
                                // One dab, no mirror: every write is a
                                // distinct cell. What set_density will
                                // actually store is the write, or nothing
                                // when it is all but empty.
                                touched[first_touched + k] = {
                                    c, w.stored,
                                    w.encoded <= 0.00001F ? 0.0F : w.encoded};
                            batch[k] = {c, w.encoded};
                            cube.at(w.x, w.y, w.z) = w.next;
                            ++k;
                        }
                    }
                });
            if (!single_copy)
                for (const auto &w : batch) {
                    const float stored_after =
                        w.density <= 0.00001F ? 0.0F : w.density;
                    const auto [slot, fresh] = seen.intern(
                        w.cell, static_cast<std::uint32_t>(touched.size()));
                    if (fresh)
                        touched.push_back(
                            {w.cell,
                             field_at(field, reach, w.cell.x - origin.x,
                                      w.cell.y - origin.y,
                                      w.cell.z - origin.z),
                             stored_after});
                    else
                        touched[slot].after = stored_after;
                }
            volume.set_densities(batch);
            phases.writes += batch.size();
            phases.write_ms += lap(clock);
        }
    SculptTransaction tx;
    tx.changes.reserve(touched.size());
    for (const auto &change : touched)
        if (change.after != change.before)
            tx.changes.push_back(change);
    return tx;
}

VoxelSculptHistory::VoxelSculptHistory(SparseVoxelVolume volume,
                                       std::filesystem::path journal)
    : volume_(std::move(volume)), journal_(std::move(journal)) {}
void VoxelSculptHistory::apply_changes(const SculptTransaction &tx,
                                       bool forward) {
    for (const auto &c : tx.changes)
        volume_.set_density(c.cell, forward ? c.after : c.before);
}
void VoxelSculptHistory::append_journal(const SculptTransaction &tx) const {
    if (journal_.empty())
        return;
    std::ofstream out(journal_, std::ios::app);
    if (!out)
        throw std::runtime_error("cannot open sculpt journal");
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    out << "TX " << tx.changes.size() << '\n';
    for (const auto &c : tx.changes)
        out << c.cell.x << ' ' << c.cell.y << ' ' << c.cell.z << ' '
            << c.before << ' ' << c.after << '\n';
    out.flush();
    if (!out)
        throw std::runtime_error("cannot write sculpt journal");
}
void VoxelSculptHistory::commit(std::span<const SculptSample> points,
                                const SculptBrush &brush) {
    auto tx = apply_sculpt_stroke(volume_, points, brush);
    if (tx.changes.empty())
        return;
    try {
        append_journal(tx);
    } catch (...) {
        apply_changes(tx, false);
        throw;
    }
    undo_.push_back(std::move(tx));
    redo_.clear();
}
bool VoxelSculptHistory::undo() {
    if (undo_.empty())
        return false;
    SculptTransaction inverse = undo_.back();
    for (auto &c : inverse.changes)
        std::swap(c.before, c.after);
    append_journal(inverse);
    apply_changes(undo_.back(), false);
    redo_.push_back(std::move(undo_.back()));
    undo_.pop_back();
    return true;
}
bool VoxelSculptHistory::redo() {
    if (redo_.empty())
        return false;
    append_journal(redo_.back());
    apply_changes(redo_.back(), true);
    undo_.push_back(std::move(redo_.back()));
    redo_.pop_back();
    return true;
}
Mesh VoxelSculptHistory::remesh(MeshId id, std::string name) const {
    return volume_.remesh(id, std::move(name));
}
VoxelSculptHistory
VoxelSculptHistory::recover(float voxel_size,
                            const std::filesystem::path &path) {
    VoxelSculptHistory result{SparseVoxelVolume(voxel_size), path};
    std::ifstream in(path);
    std::string tag;
    std::size_t count{};
    while (in >> tag >> count) {
        if (tag != "TX")
            break;
        SculptTransaction tx;
        for (std::size_t i = 0; i < count; ++i) {
            VoxelChange c;
            if (!(in >> c.cell.x >> c.cell.y >> c.cell.z >> c.before >>
                  c.after)) {
                tx.changes.clear();
                break;
            }
            tx.changes.push_back(c);
        }
        if (tx.changes.size() != count)
            break;
        result.apply_changes(tx, true);
    }
    return result;
}
} // namespace dcc
