// Whole-mesh filters for the surface sculpt: smooth, inflate, scale, sphere,
// random, relax and sharpen, each over every vertex the mask leaves free.
#include "dcc/surface_sculpt.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dcc {
namespace {

Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(Vec3 a) { return std::sqrt(dot(a, a)); }

// Smooth and relax passes at an amount of 1; a fraction of a pass is a
// partial step, so the drag is continuous.
constexpr float kFilterPasses = 20.F;
// How far inflate and sharpen move at an amount of 1, and random at most, as
// fractions of the mesh's half-diagonal.
constexpr float kFilterReach = 0.1F;
constexpr float kRandomReach = 0.02F;

// A fixed pseudo-random value in [-1, 1] per vertex, so random is the same
// every time it is applied to the same mesh.
float vertex_noise(std::uint32_t id) {
    std::uint64_t z = id + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    z ^= z >> 31U;
    return static_cast<float>(z >> 40U) / static_cast<float>(1U << 23U) - 1.F;
}

} // namespace

bool SurfaceSculptSession::begin_filter(MeshFilter filter) {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    FilterState f;
    f.filter = filter;
    const auto capacity = mesh_.vertex_capacity();
    std::vector<std::int32_t> slot(capacity, -1);
    bool any_free = false;
    for (std::uint32_t v = 0; v < static_cast<std::uint32_t>(capacity); ++v) {
        if (!mesh_.vertex_alive(v))
            continue;
        slot[v] = static_cast<std::int32_t>(f.ids.size());
        f.ids.push_back(v);
        f.start.push_back(mesh_.position(v));
        f.normal.push_back(mesh_.normal(v));
        const float freedom = mesh_.vertex_hidden(v)
                                  ? 0.F
                                  : 1.F - std::clamp(mesh_.mask(v), 0.F, 1.F);
        f.freedom.push_back(freedom);
        any_free |= freedom > 0.F;
    }
    if (!any_free)
        return false;
    std::vector<std::uint32_t> neighbours;
    f.ring_begin.reserve(f.ids.size() + 1);
    for (const auto v : f.ids) {
        f.ring_begin.push_back(static_cast<std::uint32_t>(f.ring.size()));
        mesh_.ring(v, neighbours);
        for (const auto n : neighbours)
            f.ring.push_back(static_cast<std::uint32_t>(slot[n]));
    }
    f.ring_begin.push_back(static_cast<std::uint32_t>(f.ring.size()));
    double cx = 0, cy = 0, cz = 0;
    for (const auto p : f.start) {
        cx += p.x;
        cy += p.y;
        cz += p.z;
    }
    const auto count = static_cast<double>(f.start.size());
    f.center = {static_cast<float>(cx / count), static_cast<float>(cy / count),
                static_cast<float>(cz / count)};
    double radius = 0;
    for (const auto p : f.start)
        radius += length(sub(p, f.center));
    f.radius = static_cast<float>(radius / count);
    const auto box = mesh_.bounds();
    f.extent = box ? 0.5F * length(sub(box->second, box->first)) : 1.F;
    filter_ = std::move(f);
    mesh_.begin_edit();
    filter_open_ = true;
    return true;
}

// Jacobi passes toward the ring average, each vertex stepping by its freedom;
// `tangential` keeps only the part of each step across the surface, which
// evens the spacing without changing the shape.
void SurfaceSculptSession::filter_smooth(float amount, bool tangential,
                                         std::vector<Vec3> &next) const {
    const auto &f = filter_;
    next = f.start;
    std::vector<Vec3> scratch(next.size());
    const float passes = std::max(amount, 0.F) * kFilterPasses;
    const auto whole = static_cast<int>(passes);
    const float part = passes - static_cast<float>(whole);
    for (int pass = 0; pass <= whole; ++pass) {
        const float step = 0.5F * (pass == whole ? part : 1.F);
        if (step <= 0.F)
            break;
        detail::parallel_for(
            next.size(), 2048, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) {
                    const auto first = f.ring_begin[i];
                    const auto last = f.ring_begin[i + 1];
                    if (first == last || f.freedom[i] <= 0.F) {
                        scratch[i] = next[i];
                        continue;
                    }
                    Vec3 sum{};
                    for (auto r = first; r < last; ++r)
                        sum = add(sum, next[f.ring[r]]);
                    Vec3 d =
                        sub(mul(sum, 1.F / static_cast<float>(last - first)),
                            next[i]);
                    if (tangential)
                        d = sub(d, mul(f.normal[i], dot(f.normal[i], d)));
                    scratch[i] = add(next[i], mul(d, step * f.freedom[i]));
                }
            });
        next.swap(scratch);
    }
}

bool SurfaceSculptSession::update_filter(float amount) {
    if (!filter_open_ || !std::isfinite(amount))
        return false;
    amount = std::clamp(amount, -1.F, 1.F);
    const auto &f = filter_;
    const std::size_t n = f.ids.size();
    std::vector<Vec3> next(n);
    // The ring average of each start position: what smooth moves toward and
    // what sharpen moves away from.
    const auto laplacian = [&](std::size_t i) {
        const auto first = f.ring_begin[i];
        const auto last = f.ring_begin[i + 1];
        if (first == last)
            return Vec3{};
        Vec3 sum{};
        for (auto r = first; r < last; ++r)
            sum = add(sum, f.start[f.ring[r]]);
        return sub(f.start[i],
                   mul(sum, 1.F / static_cast<float>(last - first)));
    };
    const float reach = kFilterReach * f.extent;
    switch (f.filter) {
    case MeshFilter::smooth:
        if (amount >= 0.F) {
            filter_smooth(amount, false, next);
        } else {
            // Unsharp: away from the ring average, which enhances detail.
            for (std::size_t i = 0; i < n; ++i)
                next[i] = add(f.start[i],
                              mul(laplacian(i), -amount * 2.F * f.freedom[i]));
        }
        break;
    case MeshFilter::relax:
        filter_smooth(amount, true, next);
        break;
    case MeshFilter::inflate:
        for (std::size_t i = 0; i < n; ++i)
            next[i] = add(f.start[i],
                          mul(f.normal[i], amount * reach * f.freedom[i]));
        break;
    case MeshFilter::scale:
        for (std::size_t i = 0; i < n; ++i)
            next[i] = add(f.start[i], mul(sub(f.start[i], f.center),
                                          amount * f.freedom[i]));
        break;
    case MeshFilter::sphere:
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3 out = sub(f.start[i], f.center);
            const float distance = length(out);
            if (!(distance > 0.F)) {
                next[i] = f.start[i];
                continue;
            }
            const Vec3 target = add(f.center, mul(out, f.radius / distance));
            next[i] = add(f.start[i],
                          mul(sub(target, f.start[i]), amount * f.freedom[i]));
        }
        break;
    case MeshFilter::random:
        for (std::size_t i = 0; i < n; ++i)
            next[i] =
                add(f.start[i], mul(f.normal[i], vertex_noise(f.ids[i]) *
                                                     amount * kRandomReach *
                                                     f.extent * f.freedom[i]));
        break;
    case MeshFilter::sharpen:
        // Along the normal only: ridges rise and creases deepen by their own
        // curvature. Negative flattens them, at most onto the plane of the
        // ring -- further would overshoot into the opposite bump.
        {
            const float gain = amount > 0.F ? 4.F * amount : amount;
            for (std::size_t i = 0; i < n; ++i) {
                const float curvature = dot(f.normal[i], laplacian(i));
                next[i] = add(f.start[i], mul(f.normal[i], curvature * gain *
                                                               f.freedom[i]));
            }
        }
        break;
    }
    std::vector<std::uint32_t> ids;
    std::vector<Vec3> moved;
    for (std::size_t i = 0; i < n; ++i) {
        if (!(next[i] == mesh_.position(f.ids[i]))) {
            ids.push_back(f.ids[i]);
            moved.push_back(next[i]);
        }
    }
    if (ids.empty())
        return false;
    guard_moves(ids, moved);
    mesh_.move_vertices(ids, moved);
    last_effect_ = {ids.size(), 0.F, {}};
    ++revision_;
    return true;
}

bool SurfaceSculptSession::finish_filter(bool keep) {
    if (!filter_open_)
        return false;
    filter_open_ = false;
    filter_ = {};
    auto edit = mesh_.end_edit();
    if (edit.empty())
        return false;
    if (keep) {
        push_record(std::move(edit));
    } else {
        mesh_.apply_edit(edit, false);
        ++revision_;
    }
    return true;
}

bool SurfaceSculptSession::apply_filter(MeshFilter filter, float amount) {
    if (!begin_filter(filter))
        return false;
    static_cast<void>(update_filter(amount));
    return finish_filter(true);
}

} // namespace dcc
