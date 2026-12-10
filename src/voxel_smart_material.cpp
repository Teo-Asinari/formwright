#include "dcc/voxel_smart_material.hpp"

#include "dcc/surface_relief.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace dcc {
namespace {

constexpr float kPi = 3.14159265F;

Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 normalize(Vec3 v) {
    const float len = std::sqrt(dot(v, v));
    return len > 1e-12F ? mul(v, 1.F / len) : Vec3{0.F, 0.F, 1.F};
}

using Field = VoxelDensityField;

} // namespace

std::uint8_t VoxelDensityField::raw(int x, int y, int z) const noexcept {
    x -= lo.x;
    y -= lo.y;
    z -= lo.z;
    if (x < 0 || y < 0 || z < 0 || x >= nx || y >= ny || z >= nz)
        return 0;
    return d[static_cast<std::size_t>(x) +
             static_cast<std::size_t>(nx) *
                 (static_cast<std::size_t>(y) +
                  static_cast<std::size_t>(ny) * static_cast<std::size_t>(z))];
}
bool VoxelDensityField::inside(int x, int y, int z) const noexcept {
    return raw(x, y, z) >= 128;
}
bool VoxelDensityField::solid(Vec3 c) const noexcept {
    return inside(static_cast<int>(std::floor(c.x)),
                  static_cast<int>(std::floor(c.y)),
                  static_cast<int>(std::floor(c.z)));
}
float VoxelDensityField::at(Vec3 c) const noexcept {
    const float ux = c.x - 0.5F, uy = c.y - 0.5F, uz = c.z - 0.5F;
    const float fx = std::floor(ux), fy = std::floor(uy), fz = std::floor(uz);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy),
              iz = static_cast<int>(fz);
    const float tx = ux - fx, ty = uy - fy, tz = uz - fz;
    float out = 0.F;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx)
                out += float(raw(ix + dx, iy + dy, iz + dz)) *
                       (dx ? tx : 1.F - tx) * (dy ? ty : 1.F - ty) *
                       (dz ? tz : 1.F - tz);
    return out / 255.F;
}

VoxelDensityField capture_voxel_field(const SparseVoxelVolume &volume,
                                      std::size_t max_cells) {
    Field f;
    f.voxel_size = volume.voxel_size();
    const auto bounds = volume.cell_bounds();
    if (!bounds)
        return f;
    // A margin, so the band's outer cells and short probes stay in range.
    constexpr int kMargin = 2;
    f.lo = {bounds->first.x - kMargin, bounds->first.y - kMargin,
            bounds->first.z - kMargin};
    f.nx = bounds->second.x - bounds->first.x + 1 + 2 * kMargin;
    f.ny = bounds->second.y - bounds->first.y + 1 + 2 * kMargin;
    f.nz = bounds->second.z - bounds->first.z + 1 + 2 * kMargin;
    const auto cells = static_cast<std::size_t>(f.nx) *
                       static_cast<std::size_t>(f.ny) *
                       static_cast<std::size_t>(f.nz);
    if (cells > max_cells)
        throw std::runtime_error(
            "the sculpt is too large for smart materials (" +
            std::to_string(cells / 1'000'000) + "M cells, limit " +
            std::to_string(max_cells / 1'000'000) + "M)");
    f.d.assign(cells, 0);
    std::vector<float> slab;
    constexpr int kSlab = 8;
    for (int z0 = 0; z0 < f.nz; z0 += kSlab) {
        const int nz = std::min(kSlab, f.nz - z0);
        volume.gather({f.lo.x, f.lo.y, f.lo.z + z0}, f.nx, f.ny, nz, slab);
        const auto offset = static_cast<std::size_t>(z0) *
                            static_cast<std::size_t>(f.nx) *
                            static_cast<std::size_t>(f.ny);
        for (std::size_t i = 0; i < slab.size(); ++i)
            f.d[offset + i] = static_cast<std::uint8_t>(
                std::lround(std::clamp(slab[i], 0.F, 1.F) * 255.F));
    }
    return f;
}

namespace {

// A deterministic stream per cell, so the same sculpt measures the same.
struct Random {
    std::uint64_t s;
    float next() {
        s += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = s;
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        z ^= z >> 31U;
        return static_cast<float>(z >> 40U) / static_cast<float>(1U << 24U);
    }
};

// Square image side for `count` cells.
std::uint32_t side_for(std::size_t count) {
    auto side = static_cast<std::uint32_t>(std::ceil(
        std::sqrt(static_cast<double>(std::max<std::size_t>(count, 1)))));
    return std::max<std::uint32_t>(side, 1);
}

// Nodes that read their neighbours' pixels: meaningless over a list of
// voxels, so their input passes through when they read the maps.
bool spatial(const std::string &type) {
    static const std::set<std::string> kinds{
        "blur",       "sharpen",          "warp",      "directional_warp",
        "slope_blur", "edge_detect",      "transform", "normal_from_height",
        "curvature",  "ambient_occlusion"};
    return kinds.contains(type);
}

// Triplanar read of a tiling image at each surface cell: one tile `tile`
// grid units across, each axis' projection weighted by the normal's fourth
// power, as voxel Paint reads a pattern.
GraphImage triplanar(const GraphImage &tile_image, const VoxelSurfaceMaps &s,
                     float tile) {
    const std::uint32_t c = tile_image.channels;
    GraphImage out(s.side, s.side, c, 0.F);
    const float t = tile > 1e-6F ? tile : 1.F;
    const auto wrap = [](float v) { return v - std::floor(v); };
    const std::size_t count = s.cells.size();
    detail::parallel_for(count, 4096, [&](std::size_t b, std::size_t e) {
        for (std::size_t i = b; i < e; ++i) {
            const Vec3 p = s.points[i], n = s.normals[i];
            float wx = n.x * n.x, wy = n.y * n.y, wz = n.z * n.z;
            wx *= wx;
            wy *= wy;
            wz *= wz;
            const float total = std::max(wx + wy + wz, 1e-12F);
            for (std::uint32_t k = 0; k < c; ++k) {
                float v = 0.F;
                if (wx > 0.F)
                    v += wx *
                         tile_image.sample(wrap(p.y / t), wrap(p.z / t), k);
                if (wy > 0.F)
                    v += wy *
                         tile_image.sample(wrap(p.x / t), wrap(p.z / t), k);
                if (wz > 0.F)
                    v += wz *
                         tile_image.sample(wrap(p.x / t), wrap(p.y / t), k);
                out.pixels[i * c + k] = v / total;
            }
        }
    });
    for (std::size_t i = count; i < out.texels(); ++i)
        for (std::uint32_t k = 0; k < c; ++k)
            out.pixels[i * c + k] = count == 0 ? 0.F : out.pixels[k];
    return out;
}

// The surface cells as a mesh of neighbours, for the graph nodes that read
// neighbouring pixels: on voxels they read neighbouring surface cells.
struct SurfaceTopology {
    const VoxelSurfaceMaps *s{};
    float voxel{0.1F};
    std::unordered_map<VoxelCoord, std::uint32_t, ReliefCellHash> index;
    std::vector<std::uint32_t> start, near; // each cell's 26-neighbours
    // Cells by coarse bucket (kBucket cells a side), for the nearest
    // surface cell to any point.
    static constexpr int kBucket = 4;
    std::unordered_map<VoxelCoord, std::vector<std::uint32_t>, ReliefCellHash>
        buckets;
    VoxelCoord low{}, high{}; // the buckets' bounds
    [[nodiscard]] static VoxelCoord bucket_of(VoxelCoord c) {
        const auto down = [](std::int32_t v) {
            return v >= 0 ? v / kBucket : -((-v + kBucket - 1) / kBucket);
        };
        return {down(c.x), down(c.y), down(c.z)};
    }

    explicit SurfaceTopology(const VoxelSurfaceMaps &surface)
        : s(&surface), voxel(surface.voxel_size) {
        const std::size_t count = surface.cells.size();
        index.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
            index.emplace(surface.cells[i], static_cast<std::uint32_t>(i));
        start.reserve(count + 1);
        for (std::size_t i = 0; i < count; ++i) {
            start.push_back(static_cast<std::uint32_t>(near.size()));
            const auto c = surface.cells[i];
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0 && dz == 0)
                            continue;
                        const auto it =
                            index.find({c.x + dx, c.y + dy, c.z + dz});
                        if (it != index.end())
                            near.push_back(it->second);
                    }
        }
        start.push_back(static_cast<std::uint32_t>(near.size()));
        for (std::size_t i = 0; i < count; ++i) {
            const auto key = bucket_of(surface.cells[i]);
            buckets[key].push_back(static_cast<std::uint32_t>(i));
            if (i == 0)
                low = high = key;
            low = {std::min(low.x, key.x), std::min(low.y, key.y),
                   std::min(low.z, key.z)};
            high = {std::max(high.x, key.x), std::max(high.y, key.y),
                    std::max(high.z, key.z)};
        }
    }
    [[nodiscard]] std::size_t count() const { return s->cells.size(); }

    // The surface cell nearest a point in grid units, at any distance:
    // shells of buckets outward until no nearer cell can remain, never past
    // the surface's own bounds.
    [[nodiscard]] std::size_t nearest(Vec3 q, std::size_t fallback) const {
        const VoxelCoord home =
            bucket_of({static_cast<std::int32_t>(std::floor(q.x / voxel)),
                       static_cast<std::int32_t>(std::floor(q.y / voxel)),
                       static_cast<std::int32_t>(std::floor(q.z / voxel))});
        const float side = voxel * static_cast<float>(kBucket);
        const int reach =
            std::max({std::abs(home.x - low.x), std::abs(home.x - high.x),
                      std::abs(home.y - low.y), std::abs(home.y - high.y),
                      std::abs(home.z - low.z), std::abs(home.z - high.z)});
        float best = 1e30F;
        std::size_t pick = fallback;
        const auto visit = [&](int x, int y, int z) {
            const auto it = buckets.find({x, y, z});
            if (it == buckets.end())
                return;
            for (const auto i : it->second) {
                const Vec3 d = sub(s->points[i], q);
                if (dot(d, d) < best) {
                    best = dot(d, d);
                    pick = i;
                }
            }
        };
        for (int r = 0; r <= reach; ++r) {
            // Every cell in shell r is at least (r - 1) buckets away.
            const float gap = static_cast<float>(std::max(0, r - 1)) * side;
            if (best < gap * gap)
                break;
            for (int dz = -r; dz <= r; ++dz)
                for (int dy = -r; dy <= r; ++dy) {
                    const bool face = std::abs(dz) == r || std::abs(dy) == r;
                    for (int dx = -r; dx <= r; dx += face ? 1 : 2 * r) {
                        visit(home.x + dx, home.y + dy, home.z + dz);
                        if (r == 0)
                            break;
                    }
                }
        }
        return pick;
    }

    // An image's value at a point in grid units: trilinear over the surface
    // cells around it, else the nearest within two cells, else cell
    // `fallback`'s own.
    [[nodiscard]] float at(const GraphImage &img, Vec3 q, std::uint32_t c,
                           std::size_t fallback) const {
        const std::uint32_t ch = img.channels;
        const auto value = [&](std::size_t i) {
            return img.pixels[i * ch + std::min(c, ch - 1)];
        };
        const float cx = q.x / voxel - 0.5F, cy = q.y / voxel - 0.5F,
                    cz = q.z / voxel - 0.5F;
        const int x0 = static_cast<int>(std::floor(cx)),
                  y0 = static_cast<int>(std::floor(cy)),
                  z0 = static_cast<int>(std::floor(cz));
        float sum = 0.F, total = 0.F;
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const auto it = index.find({x0 + dx, y0 + dy, z0 + dz});
                    if (it == index.end())
                        continue;
                    const float w =
                        (dx ? cx - float(x0) : 1.F - (cx - float(x0))) *
                            (dy ? cy - float(y0) : 1.F - (cy - float(y0))) *
                            (dz ? cz - float(z0) : 1.F - (cz - float(z0))) +
                        1e-4F;
                    sum += value(it->second) * w;
                    total += w;
                }
        if (total > 0.F)
            return sum / total;
        // Off the surface (a push across a bend, a transformed read): the
        // nearest surface cell.
        return value(nearest(q, fallback));
    }

    // The gradient along the surface of a gray image at cell i, per grid
    // unit: least squares over its neighbours, in the tangent plane.
    [[nodiscard]] Vec3 gradient(const std::vector<float> &f,
                                std::size_t i) const {
        const Vec3 p = s->points[i], n = s->normals[i];
        std::array<float, 9> a{};
        Vec3 b{};
        float spread = 0.F;
        for (auto k = start[i]; k < start[i + 1]; ++k) {
            const auto j = near[k];
            Vec3 d = sub(s->points[j], p);
            d = sub(d, mul(n, dot(d, n))); // onto the tangent plane
            const float df = f[j] - f[i];
            const float dd[3]{d.x, d.y, d.z};
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    a[static_cast<std::size_t>(r * 3 + c)] += dd[r] * dd[c];
            b = add(b, mul(d, df));
            spread += dot(d, d);
        }
        if (spread <= 0.F)
            return {};
        // The normal direction is free: pin it to zero.
        const float nn[3]{n.x, n.y, n.z};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                a[static_cast<std::size_t>(r * 3 + c)] +=
                    spread * nn[r] * nn[c];
        const float det = a[0] * (a[4] * a[8] - a[5] * a[7]) -
                          a[1] * (a[3] * a[8] - a[5] * a[6]) +
                          a[2] * (a[3] * a[7] - a[4] * a[6]);
        if (std::abs(det) < 1e-20F)
            return {};
        const float inv = 1.F / det;
        const std::array<float, 9> m{(a[4] * a[8] - a[5] * a[7]) * inv,
                                     (a[2] * a[7] - a[1] * a[8]) * inv,
                                     (a[1] * a[5] - a[2] * a[4]) * inv,
                                     (a[5] * a[6] - a[3] * a[8]) * inv,
                                     (a[0] * a[8] - a[2] * a[6]) * inv,
                                     (a[2] * a[3] - a[0] * a[5]) * inv,
                                     (a[3] * a[7] - a[4] * a[6]) * inv,
                                     (a[1] * a[6] - a[0] * a[7]) * inv,
                                     (a[0] * a[4] - a[1] * a[3]) * inv};
        const Vec3 g{m[0] * b.x + m[1] * b.y + m[2] * b.z,
                     m[3] * b.x + m[4] * b.y + m[5] * b.z,
                     m[6] * b.x + m[7] * b.y + m[8] * b.z};
        return sub(g, mul(n, dot(g, n)));
    }
};

std::vector<float> gray_of(const GraphImage &img, std::size_t count) {
    std::vector<float> out(count);
    for (std::size_t i = 0; i < count; ++i)
        out[i] = img.gray() ? img.pixels[i]
                            : 0.2126F * img.pixels[i * img.channels] +
                                  0.7152F * img.pixels[i * img.channels + 1] +
                                  0.0722F * img.pixels[i * img.channels + 2];
    return out;
}

// Averaging over neighbours, pass after pass, until it spreads as the image
// blur of `radius` grid units does (three box passes: a Gaussian of about
// radius / 1.7). A pass spreads a value by about two thirds of a cell
// squared; passes are capped, so a very wide blur is a little narrower.
GraphImage surface_blur(const GraphImage &in, const SurfaceTopology &t,
                        float radius) {
    const float sigma = radius / 1.7F / t.voxel;
    const int passes = std::clamp(
        static_cast<int>(std::lround(1.5F * sigma * sigma)), 0, 400);
    GraphImage out = in;
    if (passes == 0)
        return out;
    const std::uint32_t ch = in.channels;
    const std::size_t count = t.count();
    std::vector<float> next(out.pixels.size());
    for (int pass = 0; pass < passes; ++pass) {
        detail::parallel_for(count, 2048, [&](std::size_t b, std::size_t e) {
            for (std::size_t i = b; i < e; ++i)
                for (std::uint32_t c = 0; c < ch; ++c) {
                    float sum = out.pixels[i * ch + c];
                    for (auto k = t.start[i]; k < t.start[i + 1]; ++k)
                        sum += out.pixels[t.near[k] * ch + c];
                    next[i * ch + c] =
                        sum / float(t.start[i + 1] - t.start[i] + 1);
                }
        });
        std::copy_n(next.begin(), count * ch, out.pixels.begin());
    }
    return out;
}

// Each cell's value read from where `push` moves it, along the surface.
template <class Push>
GraphImage surface_displace(const GraphImage &in, const SurfaceTopology &t,
                            Push &&push) {
    GraphImage out = in;
    const std::uint32_t ch = in.channels;
    detail::parallel_for(t.count(), 1024, [&](std::size_t b, std::size_t e) {
        for (std::size_t i = b; i < e; ++i) {
            const Vec3 q = add(t.s->points[i], push(i));
            for (std::uint32_t c = 0; c < ch; ++c)
                out.pixels[i * ch + c] = t.at(in, q, c, i);
        }
    });
    return out;
}

// The plane a surface with normal `n` is read across, as triplanar reads
// it: the image's u and v as grid axes (0 x, 1 y, 2 z).
void plane_axes(Vec3 n, int &ua, int &va) {
    const float ax = std::abs(n.x), ay = std::abs(n.y), az = std::abs(n.z);
    ua = ax >= ay && ax >= az ? 1 : 0;
    va = ax >= ay && ax >= az ? 2 : (ay >= az ? 2 : 1);
}

// The direction an image angle points on the surface at cell i: in the
// plane the cell's dominant axis projects onto, as triplanar reads it.
Vec3 surface_direction(Vec3 n, float angle) {
    const float ax = std::abs(n.x), ay = std::abs(n.y), az = std::abs(n.z);
    const float u = std::cos(angle), v = std::sin(angle);
    const Vec3 d = ax >= ay && ax >= az   ? Vec3{0.F, u, v}
                   : ay >= ax && ay >= az ? Vec3{u, 0.F, v}
                                          : Vec3{u, v, 0.F};
    return sub(d, mul(n, dot(d, n)));
}

// A neighbour-reading node, run over the surface: `inputs` its ports'
// images (per cell), `tile` one image across in grid units.
GraphImage surface_filter(const GraphNode &node,
                          const std::map<std::string, GraphImage> &inputs,
                          const SurfaceTopology &t, float tile) {
    const auto number = [&](const char *name) {
        return std::get<float>(material_param(node, name));
    };
    const GraphImage &in = inputs.at("input");
    const std::size_t count = t.count();
    const auto port_gray = [&](const char *name) -> std::vector<float> {
        const auto it = inputs.find(name);
        return it == inputs.end() ? std::vector<float>(count, 1.F)
                                  : gray_of(it->second, count);
    };
    const std::string &type = node.type;
    if (type == "blur")
        return surface_blur(in, t, number("radius") * tile);
    if (type == "sharpen") {
        const GraphImage soft = surface_blur(in, t, number("radius") * tile);
        const float amount = number("amount");
        GraphImage out = in;
        for (std::size_t i = 0; i < out.pixels.size(); ++i)
            out.pixels[i] += amount * (in.pixels[i] - soft.pixels[i]);
        return out;
    }
    if (type == "warp") {
        // An image pushes by slope-per-UV times intensity / 100, in UV: on
        // the surface the slope is per grid unit, so a tile squared.
        const auto g = port_gray("gradient");
        const float k = number("intensity") * 0.01F * tile * tile;
        return surface_displace(
            in, t, [&](std::size_t i) { return mul(t.gradient(g, i), k); });
    }
    if (type == "directional_warp") {
        const auto m = port_gray("intensity_map");
        const float a = number("angle") * kPi / 180.F;
        const float k = number("intensity") * tile;
        return surface_displace(in, t, [&](std::size_t i) {
            return mul(surface_direction(t.s->normals[i], a), m[i] * k);
        });
    }
    if (type == "slope_blur") {
        const auto g = port_gray("slope");
        const float reach = number("intensity") * tile;
        const auto samples = static_cast<std::uint32_t>(
            std::clamp(std::lround(number("samples")), 1L, 64L));
        const std::string mode =
            std::get<std::string>(material_param(node, "mode"));
        GraphImage out = in;
        const std::uint32_t ch = in.channels;
        detail::parallel_for(count, 1024, [&](std::size_t b, std::size_t e) {
            for (std::size_t i = b; i < e; ++i) {
                const Vec3 d = normalize(t.gradient(g, i));
                for (std::uint32_t c = 0; c < ch; ++c) {
                    float acc = mode == "min"   ? 1e9F
                                : mode == "max" ? -1e9F
                                                : 0.F;
                    for (std::uint32_t k = 0; k < samples; ++k) {
                        const float step = reach * static_cast<float>(k) /
                                           static_cast<float>(samples);
                        const float v =
                            t.at(in, add(t.s->points[i], mul(d, step)), c, i);
                        acc = mode == "min"   ? std::min(acc, v)
                              : mode == "max" ? std::max(acc, v)
                                              : acc + v;
                    }
                    if (mode == "blur")
                        acc /= static_cast<float>(samples);
                    out.pixels[i * ch + c] = acc;
                }
            }
        });
        return out;
    }
    if (type == "edge_detect") {
        // An image differences over twice `width` of UV: the slope per grid
        // unit times that reach on the surface.
        const auto f = gray_of(in, count);
        const float reach = 2.F * number("width") * tile;
        const float k = number("contrast");
        GraphImage out(in.width, in.height, 1, 0.F);
        for (std::size_t i = 0; i < count; ++i) {
            const Vec3 g = t.gradient(f, i);
            out.pixels[i] =
                std::clamp(std::sqrt(dot(g, g)) * reach * k, 0.F, 1.F);
        }
        return out;
    }
    if (type == "transform") {
        // A cell's place in the tile is its position across the plane its
        // surface faces most, as triplanar reads it. The image node's
        // transform of that place, taken to the repeat of the tile nearest
        // the cell, is a point on that plane: the value read there, from
        // the surface cell nearest it. Exact on faces square to an axis.
        const float tiles = number("tiles");
        const float angle = -number("rotation") * kPi / 180.F;
        const auto list = [&](const char *name) {
            return std::get<std::vector<float>>(material_param(node, name));
        };
        const auto offset = list("offset");
        const auto stretch = list("scale");
        const float ou = offset.empty() ? 0.F : offset[0];
        const float ov = offset.size() < 2 ? 0.F : offset[1];
        const float ku = stretch.empty() ? 1.F : stretch[0];
        const float kv = stretch.size() < 2 ? ku : stretch[1];
        const float t_units = tile > 1e-6F ? tile : 1.F;
        const auto nearest_repeat = [](float d) { return d - std::round(d); };
        return surface_displace(in, t, [&](std::size_t i) {
            const Vec3 p = t.s->points[i], n = t.s->normals[i];
            int ua = 0, va = 1;
            plane_axes(n, ua, va);
            const float pc[3]{p.x, p.y, p.z};
            const float u = pc[ua] / t_units - std::floor(pc[ua] / t_units);
            const float v = pc[va] / t_units - std::floor(pc[va] / t_units);
            const float x = u - 0.5F, y = v - 0.5F;
            const float su =
                (x * std::cos(angle) - y * std::sin(angle)) * tiles * ku +
                0.5F - ou;
            const float sv =
                (x * std::sin(angle) + y * std::cos(angle)) * tiles * kv +
                0.5F - ov;
            float d[3]{0.F, 0.F, 0.F};
            d[ua] = nearest_repeat(su - u) * t_units;
            d[va] = nearest_repeat(sv - v) * t_units;
            return Vec3{d[0], d[1], d[2]};
        });
    }
    if (type == "normal_from_height") {
        // The height's slope along the plane the cell faces, per tile as an
        // image's is per UV, made into the same tangent-space normal.
        const auto f = gray_of(in, count);
        const float k = number("intensity");
        GraphImage out(in.width, in.height, 4, 1.F);
        detail::parallel_for(count, 2048, [&](std::size_t b, std::size_t e) {
            for (std::size_t i = b; i < e; ++i) {
                int ua = 0, va = 1;
                plane_axes(t.s->normals[i], ua, va);
                const Vec3 g = t.gradient(f, i);
                const float gc[3]{g.x, g.y, g.z};
                const float nx = -gc[ua] * tile * k, ny = -gc[va] * tile * k;
                const float len = std::sqrt(nx * nx + ny * ny + 1.F);
                out.pixels[i * 4] = 0.5F + 0.5F * nx / len;
                out.pixels[i * 4 + 1] = 0.5F + 0.5F * ny / len;
                out.pixels[i * 4 + 2] = 0.5F + 0.5F / len;
            }
        });
        return out;
    }
    if (type == "curvature") {
        // The value against its own neighbourhood's average over the
        // surface: a band along every ridge and crease of it.
        GraphImage gray(in.width, in.height, 1, 0.F);
        const auto f = gray_of(in, count);
        std::copy(f.begin(), f.end(), gray.pixels.begin());
        const GraphImage around =
            surface_blur(gray, t, std::max(number("radius") * tile, t.voxel));
        const float k = number("intensity");
        GraphImage out(in.width, in.height, 1, 0.5F);
        for (std::size_t i = 0; i < count; ++i)
            out.pixels[i] = std::clamp(
                0.5F + (gray.pixels[i] - around.pixels[i]) * k, 0.F, 1.F);
        return out;
    }
    if (type == "ambient_occlusion") {
        // Higher values around a cell, twelve ways along the surface at a
        // quarter, half and all of the radius, darken it.
        GraphImage gray(in.width, in.height, 1, 0.F);
        const auto f = gray_of(in, count);
        std::copy(f.begin(), f.end(), gray.pixels.begin());
        const float r = std::max(number("radius") * tile, t.voxel);
        const float k = number("intensity");
        GraphImage out(in.width, in.height, 1, 1.F);
        detail::parallel_for(count, 1024, [&](std::size_t b, std::size_t e) {
            for (std::size_t i = b; i < e; ++i) {
                const Vec3 p = t.s->points[i], n = t.s->normals[i];
                float occlusion = 0.F;
                for (int d = 0; d < 12; ++d) {
                    const Vec3 dir = normalize(surface_direction(
                        n, static_cast<float>(d) * kPi / 6.F));
                    for (const float part : {0.25F, 0.5F, 1.F})
                        occlusion += std::max(
                            0.F, t.at(gray, add(p, mul(dir, r * part)), 0, i) -
                                     f[i]);
                }
                out.pixels[i] =
                    std::clamp(1.F - k * occlusion / 36.F, 0.F, 1.F);
            }
        });
        return out;
    }
    return in;
}

// `graph` split for voxels: the part before any map is read rendered as
// tiles and handed in as inputs named `prefix` + node id (added to `maps`),
// the rest kept to run per cell.
MaterialGraph for_voxels(const MaterialGraph &graph, const std::string &prefix,
                         float tile, const VoxelSurfaceMaps &surface,
                         std::uint32_t tile_size, GraphInputs &maps,
                         std::map<std::string, GraphImage> *raw = nullptr,
                         const SurfaceTopology *topology = nullptr) {
    std::map<std::string, bool> reads_maps;
    const std::function<bool(const std::string &)> depends =
        [&](const std::string &id) -> bool {
        if (const auto it = reads_maps.find(id); it != reads_maps.end())
            return it->second;
        reads_maps[id] = false; // a cycle cannot recurse forever
        const auto *node = graph.find(id);
        bool out = node != nullptr && node->type == "input";
        if (node != nullptr)
            for (const auto &[port, source] : node->inputs)
                out = depends(source) || out;
        reads_maps[id] = out;
        return out;
    };
    // What the outputs need: map-reading nodes and the map-free nodes
    // they (or the outputs) read directly, which become tiles.
    std::set<std::string> keep, tiles;
    const std::function<void(const std::string &)> visit =
        [&](const std::string &id) {
            if (keep.contains(id) || tiles.contains(id))
                return;
            if (!depends(id)) {
                tiles.insert(id);
                return;
            }
            keep.insert(id);
            if (const auto *node = graph.find(id))
                for (const auto &[port, source] : node->inputs)
                    visit(source);
        };
    for (const auto &[name, id] : graph.outputs)
        visit(id);
    if (!tiles.empty()) {
        MaterialGraph render = graph;
        render.outputs.clear();
        for (const auto &id : tiles)
            render.output(prefix + id, id);
        const auto size = std::clamp<std::uint32_t>(
            std::min(graph.size, tile_size), 32, 1024);
        const auto images = render_material_graph(render, size, {});
        for (const auto &id : tiles)
            if (const auto it = images.find(prefix + id); it != images.end()) {
                maps[prefix + id] = triplanar(it->second, surface, tile);
                if (raw != nullptr)
                    (*raw)[id] = it->second;
            }
    }
    MaterialGraph out;
    out.name = graph.name;
    out.size = surface.side;
    for (const auto &node : graph.nodes) {
        if (tiles.contains(node.id)) {
            out.add("input", {{"name", prefix + node.id}, {"default", 0.5F}},
                    {}, node.id);
        } else if (keep.contains(node.id)) {
            if (spatial(node.type) && node.inputs.contains("input"))
                out.add("levels", {}, {{"input", node.inputs.at("input")}},
                        node.id);
            else
                out.nodes.push_back(node);
        }
    }
    out.outputs = graph.outputs;
    if (topology == nullptr)
        return out;
    // The neighbour-reading nodes past a map read, run over the surface in
    // the graph's order of dependence: each one's inputs rendered per cell
    // (earlier ones already done), filtered, and handed back as an input.
    std::vector<std::string> order;
    std::set<std::string> placed;
    const std::function<void(const std::string &)> place =
        [&](const std::string &id) {
            if (placed.contains(id) || !keep.contains(id))
                return;
            placed.insert(id);
            if (const auto *node = graph.find(id))
                for (const auto &[port, source] : node->inputs)
                    place(source);
            order.push_back(id);
        };
    for (const auto &[name, id] : graph.outputs)
        place(id);
    for (const auto &id : order) {
        const auto *node = graph.find(id);
        if (node == nullptr || !spatial(node->type) ||
            !node->inputs.contains("input"))
            continue;
        std::map<std::string, GraphImage> ports;
        for (const auto &[port, source] : node->inputs)
            ports[port] =
                render_material_node(out, source, surface.side, maps);
        auto filtered = surface_filter(*node, ports, *topology, tile);
        const std::string name = prefix + "surface_" + id;
        maps[name] = std::move(filtered);
        for (auto &n : out.nodes)
            if (n.id == id) {
                n.type = "input";
                n.params = {{"name", name}, {"default", 0.5F}};
                n.inputs.clear();
            }
    }
    return out;
}

} // namespace

VoxelSurfaceMaps measure_voxel_surface(const SparseVoxelVolume &volume,
                                       const VoxelSmartOptions &options) {
    return measure_voxel_surface(
        capture_voxel_field(volume, options.max_cells), options);
}

VoxelSurfaceMaps measure_voxel_surface(const VoxelDensityField &f,
                                       const VoxelSmartOptions &options) {
    VoxelSurfaceMaps s;
    if (f.d.empty())
        return s;
    // Cells that support the surface: one with any of its 26 neighbours on
    // the other side of the isosurface.
    for (int z = 1; z < f.nz - 1; ++z)
        for (int y = 1; y < f.ny - 1; ++y)
            for (int x = 1; x < f.nx - 1; ++x) {
                const int cx = x + f.lo.x, cy = y + f.lo.y, cz = z + f.lo.z;
                const bool in = f.inside(cx, cy, cz);
                bool edge = false;
                for (int dz = -1; dz <= 1 && !edge; ++dz)
                    for (int dy = -1; dy <= 1 && !edge; ++dy)
                        for (int dx = -1; dx <= 1 && !edge; ++dx)
                            edge = f.inside(cx + dx, cy + dy, cz + dz) != in;
                if (edge)
                    s.cells.push_back({cx, cy, cz});
            }
    const std::size_t count = s.cells.size();
    if (count == 0)
        return s;
    const float voxel = f.voxel_size;
    VoxelCoord lo = s.cells.front(), hi = s.cells.front();
    for (const auto &c : s.cells) {
        lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
        hi = {std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
    }
    const Vec3 span{float(hi.x - lo.x + 1), float(hi.y - lo.y + 1),
                    float(hi.z - lo.z + 1)};
    s.extent = std::max({span.x, span.y, span.z}) * voxel;
    s.voxel_size = voxel;
    // The bake's reach, against the diagonal, in cells.
    const float diagonal = std::sqrt(dot(span, span));
    const float ao_reach = std::max(3.F, 0.1F * diagonal);
    const float radius = std::max(1.5F, 0.03F * diagonal);
    const float through_reach = std::max(4.F, 0.25F * diagonal);
    constexpr std::uint32_t kAoRays = 32, kCurvatureRays = 12,
                            kThicknessRays = 12;

    s.side = side_for(count);
    s.points.resize(count);
    s.normals.resize(count);
    auto &curvature = s.maps["curvature"] =
        GraphImage(s.side, s.side, 1, 0.5F);
    auto &occlusion = s.maps["ambient_occlusion"] =
        GraphImage(s.side, s.side, 1, 1.F);
    auto &thickness = s.maps["thickness"] = GraphImage(s.side, s.side, 1, 0.F);
    auto &world = s.maps["world_normal"] = GraphImage(s.side, s.side, 4, 1.F);
    auto &position = s.maps["position"] = GraphImage(s.side, s.side, 4, 1.F);

    detail::parallel_for(count, 256, [&](std::size_t b, std::size_t e) {
        for (std::size_t i = b; i < e; ++i) {
            const auto cell = s.cells[i];
            const Vec3 c{float(cell.x) + 0.5F, float(cell.y) + 0.5F,
                         float(cell.z) + 0.5F};
            // Outward: down the density's gradient, over a cell and a half.
            constexpr float h = 1.5F;
            const Vec3 grad{
                f.at({c.x + h, c.y, c.z}) - f.at({c.x - h, c.y, c.z}),
                f.at({c.x, c.y + h, c.z}) - f.at({c.x, c.y - h, c.z}),
                f.at({c.x, c.y, c.z + h}) - f.at({c.x, c.y, c.z - h})};
            const float slope = std::sqrt(dot(grad, grad)) / (2.F * h);
            const Vec3 n = normalize(mul(grad, -1.F));
            // The surface point nearest the cell: where the field crosses
            // the isosurface along the normal, between the samples either
            // side (a hard 0/1 field's gradient alone overshoots by a cell).
            float step = 0.F;
            {
                float best = 1e9F;
                float prev_t = -2.F, prev_v = f.at(add(c, mul(n, prev_t)));
                for (float t = -1.75F; t <= 2.F; t += 0.25F) {
                    const float v = f.at(add(c, mul(n, t)));
                    if ((prev_v - 0.5F) * (v - 0.5F) <= 0.F && prev_v != v) {
                        const float cross =
                            prev_t + (prev_v - 0.5F) / (prev_v - v) * 0.25F;
                        if (std::abs(cross) < std::abs(best))
                            best = cross;
                    }
                    prev_t = t;
                    prev_v = v;
                }
                if (best < 1e8F)
                    step = best;
                else if (slope > 1e-4F)
                    step = std::clamp((f.at(c) - 0.5F) / slope, -1.5F, 1.5F);
            }
            const Vec3 surface = add(c, mul(n, step));
            const Vec3 t =
                normalize(cross(std::abs(n.x) < 0.9F ? Vec3{1.F, 0.F, 0.F}
                                                     : Vec3{0.F, 1.F, 0.F},
                                n));
            const Vec3 bt = cross(n, t);
            Random rng{
                static_cast<std::uint64_t>(cell.x) * std::uint64_t{73856093} ^
                static_cast<std::uint64_t>(cell.y) * std::uint64_t{19349663} ^
                static_cast<std::uint64_t>(cell.z) * std::uint64_t{83492791}};

            // Occlusion: cosine-weighted rays from just off the surface.
            std::uint32_t blocked = 0;
            const Vec3 lift = add(surface, mul(n, 1.5F));
            for (std::uint32_t r = 0; r < kAoRays; ++r) {
                const float u1 = rng.next(), u2 = rng.next();
                const float rad = std::sqrt(u1), phi = 2.F * kPi * u2;
                const Vec3 dir =
                    normalize(add(add(mul(t, rad * std::cos(phi)),
                                      mul(bt, rad * std::sin(phi))),
                                  mul(n, std::sqrt(std::max(0.F, 1.F - u1)))));
                for (float d = 1.F; d <= ao_reach; d += 1.F)
                    if (f.solid(add(lift, mul(dir, d)))) {
                        ++blocked;
                        break;
                    }
            }
            occlusion.pixels[i] =
                1.F - float(blocked) / static_cast<float>(kAoRays);

            // Curvature: how far the surface a radius around drops below
            // (convex) or rises above (concave) the tangent plane.
            const float spin = rng.next() * 2.F * kPi;
            float rise = 0.F;
            for (std::uint32_t r = 0; r < kCurvatureRays; ++r) {
                const float a = spin + 2.F * kPi * static_cast<float>(r) /
                                           static_cast<float>(kCurvatureRays);
                const Vec3 start = add(add(surface, mul(n, radius)),
                                       add(mul(t, std::cos(a) * radius),
                                           mul(bt, std::sin(a) * radius)));
                float found = -2.F * radius;
                float previous = f.at(start);
                if (previous >= 0.5F) {
                    found = radius; // the surface rises past the probe
                } else {
                    for (float d = 0.5F; d <= radius * 3.F; d += 0.5F) {
                        const float v = f.at(sub(start, mul(n, d)));
                        if (v >= 0.5F) {
                            // Between the last two samples, linearly.
                            const float back = (v - 0.5F) /
                                               std::max(v - previous, 1e-4F) *
                                               0.5F;
                            found = radius - (d - back);
                            break;
                        }
                        previous = v;
                    }
                }
                rise += found;
            }
            curvature.pixels[i] = std::clamp(
                0.5F - 0.5F * rise /
                           (static_cast<float>(kCurvatureRays) * radius),
                0.F, 1.F);

            // Thickness: the mean distance through the solid behind.
            float through = 0.F;
            const Vec3 sink = sub(surface, mul(n, 1.5F));
            for (std::uint32_t r = 0; r < kThicknessRays; ++r) {
                const float u1 = rng.next(), u2 = rng.next();
                const float rad = std::sqrt(u1), phi = 2.F * kPi * u2;
                const Vec3 dir = normalize(
                    add(add(mul(t, rad * std::cos(phi)),
                            mul(bt, rad * std::sin(phi))),
                        mul(n, -std::sqrt(std::max(0.F, 1.F - u1)))));
                float d = 1.F;
                for (; d < through_reach; d += 1.F)
                    if (!f.solid(add(sink, mul(dir, d))))
                        break;
                through += std::min(d, through_reach);
            }
            thickness.pixels[i] = std::clamp(
                through / (static_cast<float>(kThicknessRays) * through_reach),
                0.F, 1.F);

            const Vec3 wn = normalize(options.frame.world_vector(n));
            world.pixels[i * 4] = 0.5F + 0.5F * wn.x;
            world.pixels[i * 4 + 1] = 0.5F + 0.5F * wn.y;
            world.pixels[i * 4 + 2] = 0.5F + 0.5F * wn.z;
            const auto along = [](float v, float from, float width) {
                return width > 1e-6F ? std::clamp((v - from) / width, 0.F, 1.F)
                                     : 0.5F;
            };
            position.pixels[i * 4] = along(c.x, float(lo.x), span.x);
            position.pixels[i * 4 + 1] = along(c.y, float(lo.y), span.y);
            position.pixels[i * 4 + 2] = along(c.z, float(lo.z), span.z);
            s.points[i] = mul(c, voxel);
            s.normals[i] = n;
        }
    });
    // Texels past the last cell repeat the first.
    for (auto &[name, image] : s.maps)
        for (std::size_t i = count; i < image.texels(); ++i)
            for (std::uint32_t k = 0; k < image.channels; ++k)
                image.pixels[i * image.channels + k] = image.pixels[k];
    return s;
}

namespace {

// A layer whose fill has height, as relief reads it.
struct HeightLayer {
    std::vector<float> alpha;    // per surface cell: opacity times mask
    GraphImage tile;             // the height tile, when it reads no map
    float tile_units{1.F};       // one tile across, grid units
    std::vector<float> per_cell; // else the height per surface cell
    float mean{0.5F};
    float scale{1.F}; // its depth against the material's
};

struct ReliefSource {
    std::vector<Vec3> points, normals;
    std::unordered_map<VoxelCoord, std::uint32_t, ReliefCellHash> index;
    std::vector<HeightLayer> layers;
    float voxel{0.1F};

    [[nodiscard]] float tile_height(const HeightLayer &l, Vec3 p,
                                    Vec3 n) const {
        const float t = l.tile_units > 1e-6F ? l.tile_units : 1.F;
        const auto wrap = [](float v) { return v - std::floor(v); };
        float wx = n.x * n.x, wy = n.y * n.y, wz = n.z * n.z;
        wx *= wx;
        wy *= wy;
        wz *= wz;
        const float total = std::max(wx + wy + wz, 1e-12F);
        float v = 0.F;
        if (wx > 0.F)
            v += wx * l.tile.sample(wrap(p.y / t), wrap(p.z / t), 0);
        if (wy > 0.F)
            v += wy * l.tile.sample(wrap(p.x / t), wrap(p.z / t), 0);
        if (wz > 0.F)
            v += wz * l.tile.sample(wrap(p.x / t), wrap(p.y / t), 0);
        return v / total;
    }

    // The signed target (-1..1 of the material's depth) and the height
    // layers' cover at a point in grid units, from the surface cells
    // around it, weighted by nearness.
    [[nodiscard]] std::optional<std::pair<float, float>> at(Vec3 p) const {
        const float cx = p.x / voxel - 0.5F, cy = p.y / voxel - 0.5F,
                    cz = p.z / voxel - 0.5F;
        const int x0 = static_cast<int>(std::floor(cx)),
                  y0 = static_cast<int>(std::floor(cy)),
                  z0 = static_cast<int>(std::floor(cz));
        std::array<std::pair<std::uint32_t, float>, 8> near{};
        std::size_t found = 0;
        float total = 0.F;
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const auto it = index.find({x0 + dx, y0 + dy, z0 + dz});
                    if (it == index.end())
                        continue;
                    const float w =
                        (dx ? cx - float(x0) : 1.F - (cx - float(x0))) *
                            (dy ? cy - float(y0) : 1.F - (cy - float(y0))) *
                            (dz ? cz - float(z0) : 1.F - (cz - float(z0))) +
                        1e-4F;
                    near[found++] = {it->second, w};
                    total += w;
                }
        if (found == 0)
            return std::nullopt;
        Vec3 n{};
        for (std::size_t k = 0; k < found; ++k)
            n = add(n, mul(normals[near[k].first], near[k].second));
        n = normalize(n);
        float target = 0.F, cover = 0.F;
        for (const auto &l : layers) {
            float a = 0.F, h = 0.F;
            for (std::size_t k = 0; k < found; ++k) {
                a += l.alpha[near[k].first] * near[k].second;
                if (!l.per_cell.empty())
                    h += l.per_cell[near[k].first] * near[k].second;
            }
            a /= total;
            h = l.per_cell.empty() ? tile_height(l, p, n) : h / total;
            const float signed_h = (h - l.mean) * 2.F * l.scale;
            target += (signed_h - target) * a;
            cover += (1.F - cover) * a;
        }
        return std::pair{std::clamp(target, -1.F, 1.F), cover};
    }
};

} // namespace

VoxelSmartLaying
lay_smart_material_on_voxels(const SmartMaterial &material,
                             const VoxelSurfaceMaps &surface,
                             const VoxelSmartOptions &options) {
    VoxelSmartLaying out;
    if (surface.cells.empty())
        return out;
    GraphInputs maps = surface.maps;
    SmartMaterial voxels = material;
    const SurfaceTopology topology(surface);
    // Per layer, the height tile when the fill's height reads no map.
    std::vector<std::optional<GraphImage>> height_tiles(voxels.layers.size());
    std::vector<float> tile_units(voxels.layers.size(), surface.extent);
    for (std::size_t l = 0; l < voxels.layers.size(); ++l) {
        auto &layer = voxels.layers[l];
        const std::string tag = "voxel_" + std::to_string(l) + "_";
        if (layer.fill) {
            const float scale =
                layer.fill_scale > 1e-3F ? layer.fill_scale : 1.F;
            tile_units[l] = surface.extent / scale;
            std::map<std::string, GraphImage> raw;
            // The height output's node, by id: the graph is rebuilt below.
            std::string height_id;
            if (const auto it = layer.fill->outputs.find("height");
                it != layer.fill->outputs.end())
                height_id = it->second;
            layer.fill =
                for_voxels(*layer.fill, tag + "fill_", tile_units[l], surface,
                           options.tile_size, maps, &raw, &topology);
            if (!height_id.empty())
                if (const auto it = raw.find(height_id); it != raw.end())
                    height_tiles[l] = it->second;
            layer.fill_scale = 1.F;
            layer.fill_projection = FillProjection::uv;
        }
        if (layer.mask)
            for (std::size_t e = 0; e < layer.mask->effects.size(); ++e) {
                auto &effect = layer.mask->effects[e];
                if (effect.generator)
                    effect.generator =
                        for_voxels(*effect.generator,
                                   tag + "mask_" + std::to_string(e) + "_",
                                   surface.extent, surface, options.tile_size,
                                   maps, nullptr, &topology);
            }
    }
    const auto channels =
        render_smart_material_channels(voxels, surface.side, maps);
    const auto &color = channels.at("base_color");
    const auto &rough = channels.at("roughness");
    const auto &metal = channels.at("metallic");
    const auto byte = [](float v) {
        return static_cast<std::uint8_t>(
            std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
    };
    const std::size_t count = surface.cells.size();
    out.cells.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        VoxelPbr value;
        for (std::size_t k = 0; k < 3; ++k)
            value.color[k] = byte(color.pixels[i * 4 + k]);
        value.color[3] = 255;
        value.roughness = byte(rough.pixels[i]);
        value.metallic = byte(metal.pixels[i]);
        out.cells.emplace_back(surface.cells[i], value);
    }

    // The fills' height, as relief: each layer with a height output, masked
    // as its colour is.
    auto source = std::make_shared<ReliefSource>();
    for (std::size_t l = 0; l < voxels.layers.size(); ++l) {
        const auto &layer = voxels.layers[l];
        if (!layer.fill || !layer.fill->outputs.contains("height"))
            continue;
        HeightLayer h;
        const GraphImage mask =
            layer.mask ? evaluate_mask_stack(*layer.mask, surface.side, maps)
                       : GraphImage(surface.side, surface.side, 1, 1.F);
        h.alpha.resize(count);
        for (std::size_t i = 0; i < count; ++i)
            h.alpha[i] = std::clamp(layer.opacity * mask.pixels[i], 0.F, 1.F);
        h.tile_units = tile_units[l];
        h.scale = tile_units[l] / std::max(surface.extent, 1e-6F);
        double sum = 0.0;
        if (height_tiles[l]) {
            h.tile = *height_tiles[l];
            for (std::size_t t = 0; t < h.tile.texels(); ++t)
                sum += h.tile.pixels[t * h.tile.channels];
            h.mean = static_cast<float>(
                sum / std::max<double>(1.0, double(h.tile.texels())));
        } else {
            const auto images =
                render_material_graph(*layer.fill, surface.side, maps);
            const auto &img = images.at("height");
            h.per_cell.resize(count);
            for (std::size_t i = 0; i < count; ++i) {
                h.per_cell[i] = img.pixels[i * img.channels];
                sum += h.per_cell[i];
            }
            h.mean = static_cast<float>(sum / double(count));
        }
        source->layers.push_back(std::move(h));
    }
    if (!source->layers.empty()) {
        source->points = surface.points;
        source->normals = surface.normals;
        source->voxel = surface.voxel_size;
        source->index.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
            source->index.emplace(surface.cells[i],
                                  static_cast<std::uint32_t>(i));
        out.relief = [source](Vec3 p) { return source->at(p); };
        // As a pattern's: a twenty-fifth of a tile deep.
        out.relief_depth = 0.04F * surface.extent;
    }
    std::sort(out.cells.begin(), out.cells.end(),
              [](const auto &x, const auto &y) { return x.first < y.first; });
    return out;
}

std::vector<std::pair<VoxelCoord, VoxelPbr>>
apply_smart_material_to_voxels(const SmartMaterial &material,
                               const VoxelSurfaceMaps &surface,
                               const SparseVoxelMaterial &paint, VoxelPbr base,
                               const VoxelSmartOptions &options) {
    auto laid = lay_smart_material_on_voxels(material, surface, options);
    for (auto &[cell, value] : laid.cells) {
        const auto *had = paint.sample(cell);
        VoxelPbr kept = had != nullptr ? *had : base;
        kept.color = value.color;
        kept.roughness = value.roughness;
        kept.metallic = value.metallic;
        value = kept;
    }
    return std::move(laid.cells);
}

std::vector<std::pair<VoxelCoord, VoxelPbr>>
apply_smart_material_to_voxels(const SmartMaterial &material,
                               const SparseVoxelVolume &volume,
                               const SparseVoxelMaterial &paint, VoxelPbr base,
                               const VoxelSmartOptions &options) {
    return apply_smart_material_to_voxels(
        material, measure_voxel_surface(volume, options), paint, base,
        options);
}

} // namespace dcc
