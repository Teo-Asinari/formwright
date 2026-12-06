#include "dcc/detail_maps.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace dcc {
namespace {

constexpr float kPi = 3.14159265358979323846F;
constexpr std::uint32_t kN = kDetailMapSize;

std::uint32_t mix32(std::uint32_t x) {
    x ^= x >> 16U;
    x *= 0x7FEB352DU;
    x ^= x >> 15U;
    x *= 0x846CA68BU;
    x ^= x >> 16U;
    return x;
}
float hash01(std::uint32_t a, std::uint32_t b, std::uint32_t seed) {
    return static_cast<float>(mix32(a * 0x9E3779B1U ^ mix32(b + seed * 0x85EBCA77U)) >> 8U) *
           (1.F / 16777216.F);
}
float smooth(float t) { return t * t * (3.F - 2.F * t); }

// Value noise on a `period`-cell lattice that wraps, at (x, y) in tiles.
float noise(float x, float y, std::uint32_t period, std::uint32_t seed) {
    const float fx = x * static_cast<float>(period),
                fy = y * static_cast<float>(period);
    const float ix = std::floor(fx), iy = std::floor(fy);
    const float tx = smooth(fx - ix), ty = smooth(fy - iy);
    const auto wrap = [&](float v) {
        const auto p = static_cast<std::int64_t>(period);
        return static_cast<std::uint32_t>(
            ((static_cast<std::int64_t>(v) % p) + p) % p);
    };
    const auto at = [&](float a, float b) {
        return hash01(wrap(a), wrap(b), seed);
    };
    const float a = at(ix, iy), b = at(ix + 1.F, iy), c = at(ix, iy + 1.F),
                d = at(ix + 1.F, iy + 1.F);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
}
float fbm(float x, float y, std::uint32_t period, int octaves,
          std::uint32_t seed) {
    float sum = 0.F, amp = 0.5F, norm = 0.F;
    for (int o = 0; o < octaves; ++o) {
        sum += amp * noise(x, y, period << o, seed + static_cast<std::uint32_t>(o));
        norm += amp;
        amp *= 0.5F;
    }
    return sum / norm;
}

// Distances to the nearest and second nearest of `points`, wrapping.
struct Cells {
    std::vector<std::array<float, 2>> points;
    explicit Cells(std::uint32_t count, std::uint32_t seed) {
        for (std::uint32_t i = 0; i < count; ++i)
            points.push_back({hash01(i, 1, seed), hash01(i, 2, seed)});
    }
    void nearest(float x, float y, float &f1, float &f2) const {
        f1 = f2 = 1e9F;
        for (const auto &p : points) {
            float dx = std::abs(x - p[0]), dy = std::abs(y - p[1]);
            dx = std::min(dx, 1.F - dx);
            dy = std::min(dy, 1.F - dy);
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d < f1) {
                f2 = f1;
                f1 = d;
            } else if (d < f2) {
                f2 = d;
            }
        }
    }
};

using Field = std::vector<float>;

Field make(float (*height)(float, float)) {
    Field f(kN * kN);
    for (std::uint32_t y = 0; y < kN; ++y)
        for (std::uint32_t x = 0; x < kN; ++x)
            f[y * kN + x] = height((static_cast<float>(x) + 0.5F) / kN,
                                   (static_cast<float>(y) + 0.5F) / kN);
    return f;
}

// A stamp of depth `d` and radius `r` texels at (cx, cy), wrapping.
void stamp(Field &f, float cx, float cy, float r, float d) {
    const int reach = static_cast<int>(std::ceil(r * 2.5F));
    for (int dy = -reach; dy <= reach; ++dy)
        for (int dx = -reach; dx <= reach; ++dx) {
            const float px = std::floor(cx) + static_cast<float>(dx),
                        py = std::floor(cy) + static_cast<float>(dy);
            const float ex = px + 0.5F - cx, ey = py + 0.5F - cy;
            const float w = std::exp(-(ex * ex + ey * ey) / (r * r));
            const auto wx = static_cast<std::uint32_t>(
                (static_cast<std::int64_t>(px) % kN + kN) % kN);
            const auto wy = static_cast<std::uint32_t>(
                (static_cast<std::int64_t>(py) % kN + kN) % kN);
            auto &h = f[wy * kN + wx];
            h = std::min(h, 1.F - d * w);
        }
}

Field hammered() {
    static const Cells cells(48, 11);
    return make([](float x, float y) {
        float f1{}, f2{};
        cells.nearest(x, y, f1, f2);
        // Each blow a shallow dish, its rim where two dishes meet.
        const float r = std::max(f2, 1e-4F);
        const float t = std::clamp(f1 / r, 0.F, 1.F);
        return 0.35F + 0.65F * t * t + 0.05F * fbm(x, y, 16, 3, 3);
    });
}
Field leather() {
    static const Cells cells(220, 23);
    return make([](float x, float y) {
        float f1{}, f2{};
        cells.nearest(x, y, f1, f2);
        // Pebbled grain: domed cells, creased where they meet.
        const float crease = std::clamp((f2 - f1) / 0.012F, 0.F, 1.F);
        const float dome = 1.F - std::clamp(f1 / 0.045F, 0.F, 1.F) * 0.4F;
        return smooth(crease) * dome * (0.85F + 0.15F * fbm(x, y, 32, 3, 5));
    });
}
Field scratches() {
    Field f(kN * kN, 1.F);
    for (std::uint32_t i = 0; i < 140; ++i) {
        const float x0 = hash01(i, 1, 41) * kN, y0 = hash01(i, 2, 41) * kN;
        const float angle = 0.35F + hash01(i, 3, 41) * 0.5F +
                            (hash01(i, 4, 41) < 0.3F ? kPi * 0.5F : 0.F);
        const float length = 20.F + hash01(i, 5, 41) * 110.F;
        const float depth = 0.3F + hash01(i, 6, 41) * 0.7F;
        for (float s = 0.F; s < length; s += 0.5F)
            stamp(f, x0 + std::cos(angle) * s, y0 + std::sin(angle) * s,
                  0.7F + 0.4F * hash01(i, 7, 41),
                  depth * std::sin(kPi * s / length));
    }
    return f;
}
Field weave() {
    return make([](float x, float y) {
        constexpr float kThreads = 16.F;
        const float fx = x * kThreads, fy = y * kThreads;
        const float cx = std::floor(fx), cy = std::floor(fy);
        const float across_warp = std::sin(kPi * (fx - cx));
        const float across_weft = std::sin(kPi * (fy - cy));
        // Each thread rises over one crossing and dips under the next.
        const float warp_rise =
            0.5F + 0.5F * std::cos(kPi * (fy + std::fmod(cx, 2.F)));
        const float weft_rise =
            0.5F + 0.5F * std::cos(kPi * (fx + std::fmod(cy, 2.F) + 1.F));
        return std::max(across_warp * (0.45F + 0.55F * warp_rise),
                        across_weft * (0.45F + 0.55F * weft_rise));
    });
}
Field pores() {
    Field f = make([](float x, float y) {
        return 0.9F + 0.1F * fbm(x, y, 32, 3, 61);
    });
    for (std::uint32_t i = 0; i < 900; ++i)
        stamp(f, hash01(i, 1, 59) * kN, hash01(i, 2, 59) * kN,
              0.8F + hash01(i, 3, 59) * 1.4F, 0.4F + hash01(i, 4, 59) * 0.5F);
    return f;
}
Field stone() {
    return make([](float x, float y) {
        const float base = fbm(x, y, 4, 6, 71);
        const float ridge = 1.F - std::abs(fbm(x, y, 8, 4, 73) * 2.F - 1.F);
        return 0.7F * base + 0.3F * ridge * ridge;
    });
}

std::vector<std::uint8_t> to_bytes(const Field &f) {
    const auto [lo, hi] = std::minmax_element(f.begin(), f.end());
    const float span = std::max(*hi - *lo, 1e-6F);
    std::vector<std::uint8_t> out(f.size());
    for (std::size_t i = 0; i < f.size(); ++i)
        out[i] = static_cast<std::uint8_t>(
            std::lround((f[i] - *lo) / span * 255.F));
    return out;
}

const std::array<std::vector<std::uint8_t>, kDetailPatterns> &maps() {
    static const std::array<std::vector<std::uint8_t>, kDetailPatterns> all{
        to_bytes(hammered()), to_bytes(leather()), to_bytes(scratches()),
        to_bytes(weave()),    to_bytes(pores()),   to_bytes(stone())};
    return all;
}

float height_at(std::span<const std::uint8_t> h, float u, float v) {
    const float fx = u * kN - 0.5F, fy = v * kN - 0.5F;
    const float ix = std::floor(fx), iy = std::floor(fy);
    const float tx = fx - ix, ty = fy - iy;
    const auto wrap = [](float c) {
        return static_cast<std::uint32_t>(
            (static_cast<std::int64_t>(c) % kN + kN) % kN);
    };
    const auto at = [&](float a, float b) {
        return static_cast<float>(h[wrap(b) * kN + wrap(a)]) * (1.F / 255.F);
    };
    const float a = at(ix, iy), b = at(ix + 1.F, iy), c = at(ix, iy + 1.F),
                d = at(ix + 1.F, iy + 1.F);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
}

} // namespace

std::string_view detail_pattern_name(std::uint8_t pattern) {
    static constexpr std::array<std::string_view, kDetailPatterns + 1> kNames{
        "None", "Hammered", "Leather", "Scratches", "Weave", "Pores", "Stone"};
    return pattern <= kDetailPatterns ? kNames[pattern] : kNames[0];
}

std::span<const std::uint8_t> detail_heights(std::uint8_t pattern) {
    if (pattern == 0 || pattern > kDetailPatterns)
        return {};
    return maps()[pattern - 1U];
}

float detail_tile(std::uint8_t size) {
    return 0.002F * std::exp2(static_cast<float>(size) / 24.F);
}

float detail_slope(std::uint8_t depth) {
    return static_cast<float>(depth) * (1.F / 255.F) * kDetailSlopeScale /
           16.F;
}

Vec3 detail_normal(std::uint8_t pattern, std::uint8_t depth, std::uint8_t size,
                   Vec3 p, Vec3 n) {
    const auto h = detail_heights(pattern);
    if (h.empty() || depth == 0)
        return n;
    const float tile = detail_tile(size);
    const float k = detail_slope(depth);
    constexpr float e = 1.F / kN;
    // The height's slope per tile along u and v of one projection.
    const auto grad = [&](float u, float v, float &du, float &dv) {
        du = (height_at(h, u + e, v) - height_at(h, u - e, v)) / (2.F * e);
        dv = (height_at(h, u, v + e) - height_at(h, u, v - e)) / (2.F * e);
    };
    float wx = n.x * n.x, wy = n.y * n.y, wz = n.z * n.z;
    wx *= wx;
    wy *= wy;
    wz *= wz;
    const float total = std::max(wx + wy + wz, 1e-12F);
    wx /= total;
    wy /= total;
    wz /= total;
    Vec3 g{};
    float du{}, dv{};
    grad(p.y / tile, p.z / tile, du, dv);
    g.y += wx * du;
    g.z += wx * dv;
    grad(p.x / tile, p.z / tile, du, dv);
    g.x += wy * du;
    g.z += wy * dv;
    grad(p.x / tile, p.y / tile, du, dv);
    g.x += wz * du;
    g.y += wz * dv;
    // Along the surface only: the normal's own component of the gradient
    // says nothing about how the surface tilts.
    const float along = g.x * n.x + g.y * n.y + g.z * n.z;
    g = {g.x - along * n.x, g.y - along * n.y, g.z - along * n.z};
    Vec3 out{n.x - k * g.x, n.y - k * g.y, n.z - k * g.z};
    const float len = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return len > 0.F ? Vec3{out.x / len, out.y / len, out.z / len} : n;
}

} // namespace dcc
