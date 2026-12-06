#include "dcc/sculpt_shapes.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

namespace dcc {
namespace {
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float len(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 normalized(Vec3 a) {
    const float l = len(a);
    return l > 0.F ? Vec3{a.x / l, a.y / l, a.z / l} : Vec3{0, 1, 0};
}
float len2(float x, float y) { return std::sqrt(x * x + y * y); }

// Visits every cell whose centre lies within `radius` (plus the band) of the
// box [lo, hi], hands the evaluator the cell centre, and writes the union --
// or, subtracting, the difference -- of the stored distance and the shape's.
// Polynomial smooth maximum and minimum: equal to max and min once a and b
// are k apart, rounded within that.
float smooth_max(float a, float b, float k) {
    if (!(k > 0.F))
        return std::max(a, b);
    const float h = std::max(k - std::abs(a - b), 0.F) / k;
    return std::max(a, b) + h * h * k * 0.25F;
}
float smooth_min(float a, float b, float k) {
    if (!(k > 0.F))
        return std::min(a, b);
    const float h = std::max(k - std::abs(a - b), 0.F) / k;
    return std::min(a, b) - h * h * k * 0.25F;
}

template <class Distance>
SculptTransaction write_shape(SparseVoxelVolume &volume, Vec3 lo, Vec3 hi,
                              bool subtract, Distance &&distance,
                              TubeBlend *blend = nullptr) {
    const float voxel = volume.voxel_size();
    const float fillet = blend ? std::clamp(blend->fillet, 0.F, 2.5F) : 0.F;
    // The band, and with a blend the fillet beyond it.
    const float pad = (kSculptBand + 1.0F + fillet) * voxel;
    const auto cell = [&](float v) {
        const double c = std::floor(static_cast<double>(v) / voxel);
        if (!std::isfinite(c) ||
            c < std::numeric_limits<std::int32_t>::min() + 16.0 ||
            c > std::numeric_limits<std::int32_t>::max() - 16.0)
            throw std::invalid_argument(
                "shape lies outside the voxel coordinate range");
        return static_cast<std::int32_t>(c);
    };
    const VoxelCoord c0{cell(lo.x - pad), cell(lo.y - pad), cell(lo.z - pad)};
    const VoxelCoord c1{cell(hi.x + pad), cell(hi.y + pad), cell(hi.z + pad)};
    const auto nx = static_cast<std::uint64_t>(
                   static_cast<std::int64_t>(c1.x) - c0.x + 1),
               ny = static_cast<std::uint64_t>(
                   static_cast<std::int64_t>(c1.y) - c0.y + 1),
               nz = static_cast<std::uint64_t>(
                   static_cast<std::int64_t>(c1.z) - c0.z + 1);
    if (nx > 32'000'000ULL / ny || nx * ny > 32'000'000ULL / nz)
        throw std::invalid_argument("shape exceeds 32 million cells; make it "
                                    "smaller or the voxels larger");
    std::vector<float> old;
    volume.gather(c0, static_cast<int>(nx), static_cast<int>(ny),
                  static_cast<int>(nz), old);
    std::vector<float> evaluated = old;
    // With a blend: the stroke's own distance at each cell this changed
    // (NaN where it did not), stored once the parallel part is done.
    std::vector<float> own(blend ? old.size() : 0,
                           std::numeric_limits<float>::quiet_NaN());
    // Evaluate independently, then commit in bounded batches. Sparse brick
    // mutation stays serial and retains exactly the normal density encoding.
    detail::parallel_for(
        static_cast<std::size_t>(nz),
        std::max<std::size_t>(1, 32768 / (nx * ny)),
        [&](std::size_t begin, std::size_t end) {
            for (std::size_t z = begin; z < end; ++z)
                for (std::size_t y = 0; y < ny; ++y)
                    for (std::size_t x = 0; x < nx; ++x) {
                        const auto i = (z * ny + y) * nx + x;
                        const Vec3 p{
                            (static_cast<float>(c0.x +
                                                static_cast<std::int32_t>(x)) +
                             0.5F) *
                                voxel,
                            (static_cast<float>(c0.y +
                                                static_cast<std::int32_t>(y)) +
                             0.5F) *
                                voxel,
                            (static_cast<float>(c0.z +
                                                static_cast<std::int32_t>(z)) +
                             0.5F) *
                                voxel};
                        const float before = sculpt_distance_of(old[i]);
                        // Fully occupied/empty cells cannot change under
                        // union/difference.
                        if ((!subtract && old[i] == 1.F) ||
                            (subtract && old[i] == 0.F))
                            continue;
                        const float inside = -distance(p) / voxel;
                        float after = subtract ? std::min(before, -inside)
                                               : std::max(before, inside);
                        if (blend) {
                            // Too far out to reach the band or the fillet:
                            // the stroke's shape is unchanged here.
                            if (inside <= -(kSculptBand + fillet))
                                continue;
                            const VoxelCoord c{
                                c0.x + static_cast<std::int32_t>(x),
                                c0.y + static_cast<std::int32_t>(y),
                                c0.z + static_cast<std::int32_t>(z)};
                            float shape = inside;
                            if (const auto it = blend->shape.find(c);
                                it != blend->shape.end()) {
                                if (it->second >= inside)
                                    continue;
                            }
                            own[i] = shape;
                            const auto earlier = blend->before
                                                     ? blend->before(c)
                                                     : std::optional<float>{};
                            const float clay =
                                earlier ? sculpt_distance_of(*earlier)
                                        : before;
                            after = subtract ? smooth_min(clay, -shape, fillet)
                                             : smooth_max(clay, shape, fillet);
                            // Never take back what the clay or the stroke
                            // already holds.
                            after = subtract ? std::min(after, before)
                                             : std::max(after, before);
                        }
                        if (after == before)
                            continue;
                        float encoded = sculpt_density_of(after);
                        if (encoded <= 0.00001F)
                            encoded = 0.F;
                        evaluated[i] = encoded;
                    }
        });
    SculptTransaction tx;
    std::vector<SparseVoxelVolume::CellWrite> writes;
    writes.reserve(4096);
    std::size_t i = 0;
    for (auto z = c0.z; z <= c1.z; ++z)
        for (auto y = c0.y; y <= c1.y; ++y)
            for (auto x = c0.x; x <= c1.x; ++x, ++i) {
                if (evaluated[i] == old[i])
                    continue;
                const VoxelCoord coordinate{x, y, z};
                const float after = evaluated[i];
                tx.changes.push_back({coordinate, old[i], after});
                writes.push_back({coordinate, after});
                if (writes.size() == 4096) {
                    volume.set_densities(writes);
                    writes.clear();
                }
            }
    volume.set_densities(writes);
    if (blend) {
        std::size_t k = 0;
        for (auto z = c0.z; z <= c1.z; ++z)
            for (auto y = c0.y; y <= c1.y; ++y)
                for (auto x = c0.x; x <= c1.x; ++x, ++k)
                    if (!std::isnan(own[k]))
                        blend->shape[{x, y, z}] = own[k];
    }
    return tx;
}
// Signed distances, in voxels and positive inside, known exactly within
// `band` and saturated beyond it, carried outward: each saturated cell
// takes the nearest exact one's distance plus the way there (chamfer
// weights 1, sqrt 2, sqrt 3), never less than the band. Cells no exact one
// reaches stay at +-1e6.
void extend_distances(std::vector<float> &d, std::size_t nx, std::size_t ny,
                      std::size_t nz, float band) {
    constexpr float kFar = 1e6F;
    std::vector<float> m(d.size());
    std::vector<std::uint8_t> open(d.size());
    for (std::size_t i = 0; i < d.size(); ++i) {
        open[i] = std::abs(d[i]) >= band * 0.9999F;
        m[i] = open[i] ? kFar : std::abs(d[i]);
    }
    const auto at = [&](std::size_t x, std::size_t y, std::size_t z) {
        return (z * ny + y) * nx + x;
    };
    // The 13 neighbours that come before a cell in x, y, z order.
    struct Step {
        int dx, dy, dz;
        float w;
    };
    std::vector<Step> before;
    for (int dz = -1; dz <= 0; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (dz == 0 && (dy > 0 || (dy == 0 && dx >= 0)))
                    continue;
                const int n = std::abs(dx) + std::abs(dy) + std::abs(dz);
                before.push_back({dx, dy, dz,
                                  n == 1   ? 1.F
                                  : n == 2 ? 1.41421356F
                                           : 1.73205081F});
            }
    const auto relax = [&](std::size_t x, std::size_t y, std::size_t z,
                           int sign) {
        const auto i = at(x, y, z);
        if (!open[i])
            return;
        float best = m[i];
        for (const auto &s : before) {
            const auto ox = static_cast<std::int64_t>(x) + sign * s.dx;
            const auto oy = static_cast<std::int64_t>(y) + sign * s.dy;
            const auto oz = static_cast<std::int64_t>(z) + sign * s.dz;
            if (ox < 0 || oy < 0 || oz < 0 ||
                ox >= static_cast<std::int64_t>(nx) ||
                oy >= static_cast<std::int64_t>(ny) ||
                oz >= static_cast<std::int64_t>(nz))
                continue;
            const auto j =
                at(static_cast<std::size_t>(ox), static_cast<std::size_t>(oy),
                   static_cast<std::size_t>(oz));
            // Only through cells on the same side of the surface.
            if ((d[j] > 0.F) != (d[i] > 0.F))
                continue;
            best = std::min(best, m[j] + s.w);
        }
        m[i] = best;
    };
    for (std::size_t z = 0; z < nz; ++z)
        for (std::size_t y = 0; y < ny; ++y)
            for (std::size_t x = 0; x < nx; ++x)
                relax(x, y, z, 1);
    for (std::size_t z = nz; z-- > 0;)
        for (std::size_t y = ny; y-- > 0;)
            for (std::size_t x = nx; x-- > 0;)
                relax(x, y, z, -1);
    for (std::size_t i = 0; i < d.size(); ++i)
        if (open[i])
            d[i] = std::copysign(std::max(m[i], band), d[i]);
}

// A shape joined to the clay with a fillet of `fillet` voxels, however
// wide: both distances are carried past the band they are stored in
// (`shape_band` voxels for the shape's own; a primitive's are exact), then
// met with a smooth maximum (a smooth minimum, carving).
template <class Distance>
SculptTransaction write_blended(SparseVoxelVolume &volume, Vec3 lo, Vec3 hi,
                                bool subtract, float fillet, float shape_band,
                                Distance &&distance) {
    const float voxel = volume.voxel_size();
    // A fillet reaches 1.25 of its size from the crease.
    const float pad = (kSculptBand + 1.0F + 1.25F * fillet) * voxel;
    const auto cell = [&](float v) {
        const double c = std::floor(static_cast<double>(v) / voxel);
        if (!std::isfinite(c) ||
            c < std::numeric_limits<std::int32_t>::min() + 16.0 ||
            c > std::numeric_limits<std::int32_t>::max() - 16.0)
            throw std::invalid_argument(
                "shape lies outside the voxel coordinate range");
        return static_cast<std::int32_t>(c);
    };
    const VoxelCoord c0{cell(lo.x - pad), cell(lo.y - pad), cell(lo.z - pad)};
    const VoxelCoord c1{cell(hi.x + pad), cell(hi.y + pad), cell(hi.z + pad)};
    const auto nx = static_cast<std::uint64_t>(
                   static_cast<std::int64_t>(c1.x) - c0.x + 1),
               ny = static_cast<std::uint64_t>(
                   static_cast<std::int64_t>(c1.y) - c0.y + 1),
               nz = static_cast<std::uint64_t>(
                   static_cast<std::int64_t>(c1.z) - c0.z + 1);
    if (nx > 32'000'000ULL / ny || nx * ny > 32'000'000ULL / nz)
        throw std::invalid_argument("shape exceeds 32 million cells; make it "
                                    "smaller, its blend narrower or the "
                                    "voxels larger");
    std::vector<float> old;
    volume.gather(c0, static_cast<int>(nx), static_cast<int>(ny),
                  static_cast<int>(nz), old);
    std::vector<float> clay(old.size()), shape(old.size());
    detail::parallel_for(
        static_cast<std::size_t>(nz),
        std::max<std::size_t>(1, 32768 / (nx * ny)),
        [&](std::size_t begin, std::size_t end) {
            for (std::size_t z = begin; z < end; ++z)
                for (std::size_t y = 0; y < ny; ++y)
                    for (std::size_t x = 0; x < nx; ++x) {
                        const auto i = (z * ny + y) * nx + x;
                        const Vec3 p{
                            (static_cast<float>(c0.x +
                                                static_cast<std::int32_t>(x)) +
                             0.5F) *
                                voxel,
                            (static_cast<float>(c0.y +
                                                static_cast<std::int32_t>(y)) +
                             0.5F) *
                                voxel,
                            (static_cast<float>(c0.z +
                                                static_cast<std::int32_t>(z)) +
                             0.5F) *
                                voxel};
                        clay[i] = sculpt_distance_of(old[i]);
                        shape[i] = -distance(p) / voxel;
                    }
        });
    // Both sides are carried: a join reads the clay's outside, a carve its
    // inside.
    extend_distances(clay, nx, ny, nz, kSculptBand);
    if (std::isfinite(shape_band))
        extend_distances(shape, nx, ny, nz, shape_band);
    SculptTransaction tx;
    std::vector<SparseVoxelVolume::CellWrite> writes;
    writes.reserve(4096);
    std::size_t i = 0;
    for (auto z = c0.z; z <= c1.z; ++z)
        for (auto y = c0.y; y <= c1.y; ++y)
            for (auto x = c0.x; x <= c1.x; ++x, ++i) {
                if ((!subtract && old[i] == 1.F) ||
                    (subtract && old[i] == 0.F))
                    continue;
                const float before = sculpt_distance_of(old[i]);
                const float after =
                    subtract ? std::min(before,
                                        smooth_min(clay[i], -shape[i], fillet))
                             : std::max(before,
                                        smooth_max(clay[i], shape[i], fillet));
                if (after == before)
                    continue;
                float encoded = sculpt_density_of(after);
                if (encoded <= 0.00001F)
                    encoded = 0.F;
                if (encoded == old[i])
                    continue;
                const VoxelCoord coordinate{x, y, z};
                tx.changes.push_back({coordinate, old[i], encoded});
                writes.push_back({coordinate, encoded});
                if (writes.size() == 4096) {
                    volume.set_densities(writes);
                    writes.clear();
                }
            }
    volume.set_densities(writes);
    return tx;
}
} // namespace

std::shared_ptr<const VoxelStamp>
capture_voxel_stamp(const SparseVoxelVolume &volume) {
    if (volume.active_voxel_count() > 1'000'000)
        throw std::invalid_argument(
            "stamp exceeds one million samples; remesh coarser first");
    if (volume.active_brick_count() > 60'000)
        throw std::invalid_argument(
            "stamp is too sparse to store; capture a smaller shape");
    // Use the on-disk density precision immediately, so a stamp's output is
    // identical before and after restarting. This also drops mesh caches.
    auto result = std::make_shared<VoxelStamp>();
    result->volume = SparseVoxelVolume::decode(volume.encode());
    Vec3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};
    const float voxel = volume.voxel_size();
    for (const auto &[c, density] : result->volume.cells()) {
        if (density < 0.5F)
            continue;
        const Vec3 p{(static_cast<float>(c.x) + 0.5F) * voxel,
                     (static_cast<float>(c.y) + 0.5F) * voxel,
                     (static_cast<float>(c.z) + 0.5F) * voxel};
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    if (!std::isfinite(lo.x))
        throw std::invalid_argument("stamp needs a solid voxel surface");
    result->center = {(lo.x + hi.x) * 0.5F, (lo.y + hi.y) * 0.5F,
                      (lo.z + hi.z) * 0.5F};
    result->half_size =
        0.5F * (std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}) + voxel);
    result->below = result->center.y - lo.y + 0.5F * voxel;
    return result;
}

float stamp_distance(StampShape shape, Vec3 p, Vec3 e) {
    switch (shape) {
    case StampShape::sphere: {
        // A sphere's radius is x alone unless all three are given.
        if (!(e.y > 0.F && e.z > 0.F) || (e.x == e.y && e.y == e.z))
            return len(p) - e.x;
        // An ellipsoid once its axes differ: Quilez's bound, which is the
        // exact distance when they agree.
        const float k0 = len({p.x / e.x, p.y / e.y, p.z / e.z});
        const float k1 =
            len({p.x / (e.x * e.x), p.y / (e.y * e.y), p.z / (e.z * e.z)});
        return k1 > 1e-12F ? k0 * (k0 - 1.F) / k1 : -std::min({e.x, e.y, e.z});
    }
    case StampShape::box: {
        const Vec3 q{std::abs(p.x) - e.x, std::abs(p.y) - e.y,
                     std::abs(p.z) - e.z};
        return len({std::max(q.x, 0.F), std::max(q.y, 0.F),
                    std::max(q.z, 0.F)}) +
               std::min(std::max({q.x, q.y, q.z}), 0.F);
    }
    case StampShape::cylinder: {
        const float dx = len2(p.x, p.z) - e.x, dy = std::abs(p.y) - e.y;
        return len2(std::max(dx, 0.F), std::max(dy, 0.F)) +
               std::min(std::max(dx, dy), 0.F);
    }
    case StampShape::cone: {
        // Capped cone, radius e.x at y = -e.y narrowing to a point at y = +e.y
        // (Quilez's exact form).
        const float h = e.y, r1 = e.x, r2 = 0.F;
        const float qx = len2(p.x, p.z), qy = p.y;
        const float cax = qx - std::min(qx, qy < 0.F ? r1 : r2),
                    cay = std::abs(qy) - h;
        const float k2x = r2 - r1, k2y = 2.F * h;
        const float t = std::clamp(((r2 - qx) * k2x + (h - qy) * k2y) /
                                       (k2x * k2x + k2y * k2y),
                                   0.F, 1.F);
        const float cbx = qx - r2 + k2x * t, cby = qy - h + k2y * t;
        const float s = (cbx < 0.F && cay < 0.F) ? -1.F : 1.F;
        return s * std::sqrt(
                       std::min(cax * cax + cay * cay, cbx * cbx + cby * cby));
    }
    case StampShape::torus:
        return len2(len2(p.x, p.z) - e.x, p.y) - e.y;
    }
    return std::numeric_limits<float>::max();
}

float stamp_angle_toward(Vec3 normal, Vec3 direction) {
    // orient_stamp's own unturned frame, x0 and z0 across the normal.
    const Vec3 y = normalized(normal);
    const Vec3 reference =
        std::abs(y.x) < 0.9F ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    const float along = dot(reference, y);
    const Vec3 x0 =
        normalized({reference.x - y.x * along, reference.y - y.y * along,
                    reference.z - y.z * along});
    const Vec3 z0 = cross(x0, y);
    const float u = dot(direction, x0), v = dot(direction, z0);
    if (!std::isfinite(u) || !std::isfinite(v) ||
        !(std::abs(u) + std::abs(v) > 1e-12F))
        return 0.F;
    return std::atan2(v, u);
}

ShapeStamp orient_stamp(StampShape shape, Vec3 center, Vec3 normal, float size,
                        float angle, bool subtract) {
    ShapeStamp s;
    s.shape = shape;
    s.center = center;
    s.subtract = subtract;
    const Vec3 y = normalized(normal);
    const Vec3 reference =
        std::abs(y.x) < 0.9F ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    const float along = dot(reference, y);
    const Vec3 x0 =
        normalized({reference.x - y.x * along, reference.y - y.y * along,
                    reference.z - y.z * along});
    const Vec3 z0 = cross(x0, y);
    const float c = std::cos(angle), sn = std::sin(angle);
    s.axis_x = {x0.x * c + z0.x * sn, x0.y * c + z0.y * sn,
                x0.z * c + z0.z * sn};
    s.axis_y = y;
    s.axis_z = cross(s.axis_x, y);
    const float r = std::max(size, 0.F) * 0.5F;
    switch (shape) {
    case StampShape::sphere:
        s.extent = {r, r, r};
        break;
    case StampShape::box:
        s.extent = {r, r, r};
        break;
    case StampShape::cylinder:
        s.extent = {r, r, r};
        break;
    case StampShape::cone:
        s.extent = {r, r, r};
        // Its base on the surface and its point out along the normal, not
        // centred on the surface with the wide half buried. Sunk a tenth of
        // its height, so the rim still meets a gently curved surface.
        s.center = {center.x + y.x * r * 0.8F, center.y + y.y * r * 0.8F,
                    center.z + y.z * r * 0.8F};
        break;
    case StampShape::torus:
        s.extent = {r * 0.75F, r * 0.25F, 0.F};
        break;
    }
    return s;
}

float stamp_reach(const ShapeStamp &s) noexcept {
    const Vec3 e = s.extent;
    if (!s.source && s.shape == StampShape::torus)
        return e.x + e.y;
    return std::max({e.x, e.y, e.z});
}

SculptTransaction apply_stamp(SparseVoxelVolume &volume, const ShapeStamp &s) {
    const Vec3 e = s.extent;
    if (!std::isfinite(e.x) || !std::isfinite(e.y) || !std::isfinite(e.z) ||
        e.x < 0.F || e.y < 0.F || e.z < 0.F)
        throw std::invalid_argument(
            "stamp extent must be finite and non-negative");
    // Project the primitive's local bounds onto each world axis. A sphere
    // enclosing a cube visits over five times its actual bounding volume.
    Vec3 local = e;
    if (s.source) {
        if (!(e.x > 0.F && e.y > 0.F && e.z > 0.F) ||
            !(s.source->half_size > 0.F))
            throw std::invalid_argument("voxel stamp needs positive extents");
        local = e;
    } else if (s.shape == StampShape::torus)
        local = {e.x + e.y, e.y, e.x + e.y};
    else if (s.shape != StampShape::box)
        local = {e.x, e.y, e.x};
    Vec3 bound{
        std::abs(s.axis_x.x) * local.x + std::abs(s.axis_y.x) * local.y +
            std::abs(s.axis_z.x) * local.z,
        std::abs(s.axis_x.y) * local.x + std::abs(s.axis_y.y) * local.y +
            std::abs(s.axis_z.y) * local.z,
        std::abs(s.axis_x.z) * local.x + std::abs(s.axis_y.z) * local.y +
            std::abs(s.axis_z.z) * local.z};
    if (!s.source && s.shape == StampShape::sphere &&
        !(e.y > 0.F && e.z > 0.F)) {
        bound = {e.x, e.x, e.x};
    } else if (!s.source && s.shape == StampShape::sphere) {
        // An ellipsoid's own box: the reach along each world axis.
        const auto reach = [&](float ax, float ay, float az) {
            return std::sqrt(ax * ax * e.x * e.x + ay * ay * e.y * e.y +
                             az * az * e.z * e.z);
        };
        bound = {reach(s.axis_x.x, s.axis_y.x, s.axis_z.x),
                 reach(s.axis_x.y, s.axis_y.y, s.axis_z.y),
                 reach(s.axis_x.z, s.axis_y.z, s.axis_z.z)};
    }
    const Vec3 lo{s.center.x - bound.x, s.center.y - bound.y,
                  s.center.z - bound.z};
    const Vec3 hi{s.center.x + bound.x, s.center.y + bound.y,
                  s.center.z + bound.z};
    const auto distance = [&](Vec3 p) {
        const Vec3 d = sub(p, s.center);
        if (s.source) {
            const auto &source = *s.source;
            const float voxel = source.volume.voxel_size();
            const Vec3 q{
                (source.center.x + dot(d, s.axis_x) / e.x * source.half_size) /
                        voxel -
                    0.5F,
                (source.center.y + dot(d, s.axis_y) / e.y * source.half_size) /
                        voxel -
                    0.5F,
                (source.center.z + dot(d, s.axis_z) / e.z * source.half_size) /
                        voxel -
                    0.5F};
            const auto valid = [](float v) {
                return std::isfinite(v) &&
                       double(v) > double(INT32_MIN) + 2.0 &&
                       double(v) < double(INT32_MAX) - 2.0;
            };
            // Saturated, as the band's own edge reads.
            if (!valid(q.x) || !valid(q.y) || !valid(q.z))
                return voxel * kSculptBand * std::min({e.x, e.y, e.z}) /
                       source.half_size;
            const VoxelCoord c{static_cast<std::int32_t>(std::floor(q.x)),
                               static_cast<std::int32_t>(std::floor(q.y)),
                               static_cast<std::int32_t>(std::floor(q.z))};
            const Vec3 f{q.x - float(c.x), q.y - float(c.y), q.z - float(c.z)};
            float density = 0.F;
            for (int z = 0; z < 2; ++z)
                for (int y = 0; y < 2; ++y)
                    for (int x = 0; x < 2; ++x)
                        density += source.volume.density(
                                       {c.x + x, c.y + y, c.z + z}) *
                                   (x ? f.x : 1.F - f.x) *
                                   (y ? f.y : 1.F - f.y) *
                                   (z ? f.z : 1.F - f.z);
            return -sculpt_distance_of(density) * voxel *
                   std::min({e.x, e.y, e.z}) / source.half_size;
        }
        return stamp_distance(
            s.shape, {dot(d, s.axis_x), dot(d, s.axis_y), dot(d, s.axis_z)},
            e);
    };
    // The blend in voxels: a fraction of the stamp's largest half-extent,
    // held to what a stroke can afford to visit.
    const float voxel = volume.voxel_size();
    const float largest = std::max({e.x, e.y, e.z});
    const float blend =
        std::isfinite(s.blend) ? std::clamp(s.blend, 0.F, 1.F) : 0.F;
    const float fillet = std::min(blend * largest / voxel, 48.F);
    if (!(fillet >= 0.25F))
        return write_shape(volume, lo, hi, s.subtract, distance);
    // A saved stamp's distance is exact only within its own band, scaled
    // as the stamp is; a primitive's is exact everywhere.
    const float shape_band =
        s.source ? kSculptBand * s.source->volume.voxel_size() *
                       std::min({e.x, e.y, e.z}) / s.source->half_size / voxel
                 : std::numeric_limits<float>::infinity();
    return write_blended(volume, lo, hi, s.subtract, fillet, shape_band,
                         distance);
}

SculptTransaction apply_tube(SparseVoxelVolume &volume, Vec3 a, float ra,
                             Vec3 b, float rb, bool subtract,
                             TubeBlend *blend) {
    if (!(ra >= 0.F) || !(rb >= 0.F) || !std::isfinite(ra) ||
        !std::isfinite(rb))
        throw std::invalid_argument(
            "tube radius must be finite and non-negative");
    const float r = std::max(ra, rb);
    const Vec3 lo{std::min(a.x, b.x) - r, std::min(a.y, b.y) - r,
                  std::min(a.z, b.z) - r};
    const Vec3 hi{std::max(a.x, b.x) + r, std::max(a.y, b.y) + r,
                  std::max(a.z, b.z) + r};
    const Vec3 ab = sub(b, a);
    const float ab2 = dot(ab, ab);
    const float distance = std::sqrt(ab2);
    const float dr = rb - ra;
    return write_shape(
        volume, lo, hi, subtract,
        [&](Vec3 p) {
            // The envelope of the segment's spheres (a round cone). Projecting
            // onto the centreline is only correct for a constant-radius tube:
            // with taper the closest sphere lies toward the wider end. A
            // sphere containing the other endpoint contains the entire
            // segment.
            if (!(distance > std::abs(dr)))
                return ra >= rb ? len(sub(p, a)) - ra : len(sub(p, b)) - rb;
            const Vec3 ap = sub(p, a);
            const float axial = dot(ap, ab) / distance;
            if (dr == 0.F) {
                // Constant thickness is the normal tube stroke: its projection
                // needs neither the taper's radial distance nor its square
                // root.
                const float t = std::clamp(axial / distance, 0.F, 1.F);
                const Vec3 closest{a.x + ab.x * t, a.y + ab.y * t,
                                   a.z + ab.z * t};
                return len(sub(p, closest)) - ra;
            }
            const float radial2 = std::max(0.F, dot(ap, ap) - axial * axial);
            const float slope = dr / distance;
            const float t = std::clamp(
                (axial + slope * std::sqrt(radial2 / (1.F - slope * slope))) /
                    distance,
                0.F, 1.F);
            const Vec3 closest{a.x + ab.x * t, a.y + ab.y * t, a.z + ab.z * t};
            return len(sub(p, closest)) - (ra + (rb - ra) * t);
        },
        blend);
}

} // namespace dcc
