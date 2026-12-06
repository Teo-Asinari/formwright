#include "dcc/surface_relief.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace dcc {
namespace {

constexpr int kK = kReliefTexels;
constexpr int kS = kReliefSide;
constexpr int kP = kReliefPad;
// The two axes each projection lies across: x over (y, z), y over (x, z),
// z over (x, y), as detail_normal lays its patterns.
constexpr std::array<std::array<int, 2>, 3> kPlane{{{1, 2}, {0, 2}, {0, 1}}};

float component(Vec3 v, int axis) {
    return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
}
void set_component(Vec3 &v, int axis, float value) {
    (axis == 0 ? v.x : axis == 1 ? v.y : v.z) = value;
}
std::int32_t coord(VoxelCoord c, int axis) {
    return axis == 0 ? c.x : axis == 1 ? c.y : c.z;
}
void set_coord(VoxelCoord &c, int axis, std::int32_t value) {
    (axis == 0 ? c.x : axis == 1 ? c.y : c.z) = value;
}
std::size_t texel(int axis, int i, int j) {
    return static_cast<std::size_t>(axis) * kReliefAxisTexels +
           static_cast<std::size_t>(j) * kS + static_cast<std::size_t>(i);
}
bool core(int i) { return i >= kP && i < kP + kK; }

std::int16_t to_slope(float slope) {
    const float v = std::round(slope * kReliefSlopeScale);
    return static_cast<std::int16_t>(std::clamp(v, -32767.F, 32767.F));
}
// Slope along u and v at slope texel (gi, gj) of one projection, from the
// heights on either side, in whole slope units.
std::uint32_t slope_word(const ReliefHeights &patch, int axis, int gi,
                         int gj) {
    const int i = gi + 1, j = gj + 1;
    constexpr float kPerQuantum =
        static_cast<float>(kK) / (2.F * kReliefQuanta);
    const float du = static_cast<float>(patch[texel(axis, i + 1, j)] -
                                        patch[texel(axis, i - 1, j)]) *
                     kPerQuantum;
    const float dv = static_cast<float>(patch[texel(axis, i, j + 1)] -
                                        patch[texel(axis, i, j - 1)]) *
                     kPerQuantum;
    return static_cast<std::uint32_t>(
               static_cast<std::uint16_t>(to_slope(du))) |
           static_cast<std::uint32_t>(static_cast<std::uint16_t>(to_slope(dv)))
               << 16U;
}
std::array<float, 2> unpack(std::uint32_t w) {
    return {static_cast<float>(static_cast<std::int16_t>(w & 0xFFFFU)) /
                kReliefSlopeScale,
            static_cast<float>(static_cast<std::int16_t>(w >> 16U)) /
                kReliefSlopeScale};
}

template <class T> void write_le(std::vector<std::uint8_t> &out, T value) {
    const auto at = out.size();
    out.resize(at + sizeof(T));
    std::memcpy(out.data() + at, &value, sizeof(T));
}
template <class T>
T read_le(std::span<const std::uint8_t> bytes, std::size_t &at) {
    if (bytes.size() < at + sizeof(T))
        throw std::invalid_argument("truncated surface relief");
    T value;
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    at += sizeof(T);
    return value;
}
constexpr std::uint32_t kMagic = 0x464C5247U; // "GRLF"
// 1: heights only; 2: each patch then a byte saying whether paint follows.
constexpr std::uint32_t kVersion = 2;

std::uint8_t to_byte(float v) {
    return static_cast<std::uint8_t>(std::clamp(std::round(v), 0.F, 255.F));
}
// Whether a cell's own texels (its core, not the borders copied from its
// neighbours) cover anything.
bool any_coverage(const std::vector<ReliefPaintTexel> &paint) {
    if (paint.empty())
        return false;
    for (int axis = 0; axis < 3; ++axis)
        for (int j = kP; j < kP + kK; ++j)
            for (int i = kP; i < kP + kK; ++i)
                if (paint[texel(axis, i, j)].coverage != 0)
                    return true;
    return false;
}

} // namespace

Vec3 ReliefFrame::point(Vec3 p) const noexcept {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3],
            m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}
Vec3 ReliefFrame::vector(Vec3 v) const noexcept {
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z,
            m[4] * v.x + m[5] * v.y + m[6] * v.z,
            m[8] * v.x + m[9] * v.y + m[10] * v.z};
}
Vec3 ReliefFrame::normal(Vec3 n) const noexcept {
    // Transposed inverse: the inverse's columns as rows.
    const auto inv = inverse();
    const auto &i = inv.m;
    const Vec3 out{i[0] * n.x + i[4] * n.y + i[8] * n.z,
                   i[1] * n.x + i[5] * n.y + i[9] * n.z,
                   i[2] * n.x + i[6] * n.y + i[10] * n.z};
    const float len = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return len > 0.F ? Vec3{out.x / len, out.y / len, out.z / len} : n;
}
ReliefFrame ReliefFrame::inverse() const noexcept {
    const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6],
                g = m[8], h = m[9], k = m[10];
    const float det =
        a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    if (!(std::abs(det) > 1e-30F) || !std::isfinite(det))
        return {};
    const float r = 1.F / det;
    ReliefFrame out;
    auto &o = out.m;
    o[0] = (e * k - f * h) * r;
    o[1] = (c * h - b * k) * r;
    o[2] = (b * f - c * e) * r;
    o[4] = (f * g - d * k) * r;
    o[5] = (a * k - c * g) * r;
    o[6] = (c * d - a * f) * r;
    o[8] = (d * h - e * g) * r;
    o[9] = (b * g - a * h) * r;
    o[10] = (a * e - b * d) * r;
    const Vec3 t{m[3], m[7], m[11]};
    o[3] = -(o[0] * t.x + o[1] * t.y + o[2] * t.z);
    o[7] = -(o[4] * t.x + o[5] * t.y + o[6] * t.z);
    o[11] = -(o[8] * t.x + o[9] * t.y + o[10] * t.z);
    return out;
}
float ReliefFrame::scale() const noexcept {
    const float det = m[0] * (m[5] * m[10] - m[6] * m[9]) -
                      m[1] * (m[4] * m[10] - m[6] * m[8]) +
                      m[2] * (m[4] * m[9] - m[5] * m[8]);
    const float s = std::cbrt(std::abs(det));
    return std::isfinite(s) && s > 0.F ? s : 1.F;
}

SurfaceRelief::SurfaceRelief(float cell) : cell_(cell) {
    if (!std::isfinite(cell) || !(cell > 0.F))
        throw std::invalid_argument("surface relief cell must be positive");
}

const ReliefPatch *SurfaceRelief::patch(VoxelCoord cell) const {
    const auto found = patches_.find(cell);
    return found == patches_.end() ? nullptr : &found->second;
}

VoxelCoord SurfaceRelief::cell_of(Vec3 p) const noexcept {
    const auto at = [&](float v) {
        const double c = std::floor(static_cast<double>(v) / cell_);
        return static_cast<std::int32_t>(
            std::clamp(c, -2.0e9, 2.0e9)); // far beyond any real sculpt
    };
    return {at(p.x), at(p.y), at(p.z)};
}

float SurfaceRelief::height(VoxelCoord cell, int axis, int i, int j) const {
    const auto *found = patch(cell);
    if (!found || axis < 0 || axis > 2 || i < 0 || i >= kS || j < 0 || j >= kS)
        return 0.F;
    return static_cast<float>(found->height[texel(axis, i, j)]) * cell_ /
           kReliefQuanta;
}

ReliefPaintTexel SurfaceRelief::paint_texel(VoxelCoord cell, int axis, int i,
                                            int j) const {
    const auto *found = patch(cell);
    if (!found || !found->painted() || axis < 0 || axis > 2 || i < 0 ||
        i >= kS || j < 0 || j >= kS)
        return {};
    return found->paint[texel(axis, i, j)];
}

bool SurfaceRelief::painted() const {
    return std::any_of(patches_.begin(), patches_.end(),
                       [](const auto &e) { return e.second.painted(); });
}

void SurfaceRelief::refresh_border(VoxelCoord cell, ReliefPatch &out) const {
    // Each projection's border copies the cores of the cells beside it in
    // that projection's plane. Where there is no such cell, the one beside
    // it a layer up or down the axis (a sloping surface carries on there);
    // where there is neither, no relief: flat zero, so painted relief
    // ending at a cell's edge keeps its step.
    for (int axis = 0; axis < 3; ++axis) {
        const int ua = kPlane[static_cast<std::size_t>(axis)][0];
        const int va = kPlane[static_cast<std::size_t>(axis)][1];
        // The nine cells of the plane around this one, [dv + 1][du + 1].
        std::array<const ReliefPatch *, 9> around{};
        for (int dv = -1; dv <= 1; ++dv)
            for (int du = -1; du <= 1; ++du) {
                if (du == 0 && dv == 0)
                    continue;
                VoxelCoord n = cell;
                set_coord(n, ua, coord(cell, ua) + du);
                set_coord(n, va, coord(cell, va) + dv);
                const auto *found = patch(n);
                for (const int step : {-1, 1}) {
                    if (found)
                        break;
                    VoxelCoord layer = n;
                    set_coord(layer, axis, coord(cell, axis) + step);
                    found = patch(layer);
                }
                around[static_cast<std::size_t>((dv + 1) * 3 + du + 1)] =
                    found;
            }
        for (int j = 0; j < kS; ++j) {
            const int dv = j < kP ? -1 : j >= kP + kK ? 1 : 0;
            for (int i = 0; i < kS; ++i) {
                const int du = i < kP ? -1 : i >= kP + kK ? 1 : 0;
                if (du == 0 && dv == 0)
                    continue;
                const auto *owner =
                    around[static_cast<std::size_t>((dv + 1) * 3 + du + 1)];
                const auto t = texel(axis, i, j);
                const auto from = owner ? texel(axis, i - du * kK, j - dv * kK)
                                        : std::size_t{0};
                out.height[t] = owner ? owner->height[from] : 0;
                if (out.painted())
                    out.paint[t] = owner && owner->painted()
                                       ? owner->paint[from]
                                       : ReliefPaintTexel{};
            }
        }
    }
}

template <class Write>
bool SurfaceRelief::stamp_texels(
    std::span<const VoxelCoord> cells,
    const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
    ReliefRecord &record, Write &&write) {
    std::vector<VoxelCoord> unique(cells.begin(), cells.end());
    std::sort(unique.begin(), unique.end());
    unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
    // A projection the surface faces less than this reads under about 2% of
    // the shading (its weight is the normal's fourth power, normalised).
    constexpr float kFacing = 0.3F;

    // Phase one, in parallel: each cell's new patch, from the map as it
    // stands (read only). Phase two, alone: store them.
    struct Written {
        VoxelCoord cell;
        ReliefPatch patch;
        bool fresh;
    };
    std::vector<std::vector<Written>> blocks;
    std::vector<Written> written;
    // Cells the surface crosses that this stamp left as they were and that
    // hold nothing yet: those beside a written cell take a flat patch, so
    // the step at the written cells' edge shows from outside them too.
    std::vector<VoxelCoord> crossed;
    std::mutex gather;
    detail::parallel_for(
        unique.size(), 32, [&](std::size_t begin, std::size_t end) {
            std::vector<Written> local;
            std::vector<VoxelCoord> local_crossed;
            for (std::size_t k = begin; k < end; ++k) {
                const VoxelCoord c = unique[k];
                const auto surface = plane(c);
                if (!surface)
                    continue;
                Vec3 n = surface->normal;
                const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
                if (!(len > 0.F) || !std::isfinite(len))
                    continue;
                n = {n.x / len, n.y / len, n.z / len};
                const Vec3 p0 = surface->point;
                // Only cells the surface's plane crosses: elsewhere nothing
                // reads them.
                const Vec3 centre{(static_cast<float>(c.x) + 0.5F) * cell_,
                                  (static_cast<float>(c.y) + 0.5F) * cell_,
                                  (static_cast<float>(c.z) + 0.5F) * cell_};
                const float offset = n.x * (centre.x - p0.x) +
                                     n.y * (centre.y - p0.y) +
                                     n.z * (centre.z - p0.z);
                const float half =
                    0.5F * cell_ *
                    (std::abs(n.x) + std::abs(n.y) + std::abs(n.z)) * 1.0001F;
                if (std::abs(offset) > half)
                    continue;
                const auto *existing = patch(c);
                // Copied (or zeroed) only once a texel changes: most cells a
                // dab visits are already where the stamp would put them.
                static const ReliefPatch kFlat{};
                const ReliefPatch &from = existing ? *existing : kFlat;
                std::optional<ReliefPatch> work;
                bool changed = false;
                const auto edit = [&]() -> ReliefPatch & {
                    if (!work)
                        work = from;
                    changed = true;
                    return *work;
                };
                for (int axis = 0; axis < 3; ++axis) {
                    const float na = component(n, axis);
                    if (std::abs(na) < kFacing)
                        continue;
                    const int ua = kPlane[static_cast<std::size_t>(axis)][0];
                    const int va = kPlane[static_cast<std::size_t>(axis)][1];
                    const float lo =
                        (static_cast<float>(coord(c, axis)) - 0.5F) * cell_;
                    const float hi =
                        (static_cast<float>(coord(c, axis)) + 1.5F) * cell_;
                    const float nu = component(n, ua), nv = component(n, va);
                    const float pu = component(p0, ua), pv = component(p0, va),
                                pa = component(p0, axis);
                    for (int j = kP; j < kP + kK; ++j) {
                        const float v =
                            (static_cast<float>(coord(c, va)) +
                             (static_cast<float>(j - kP) + 0.5F) / kK) *
                            cell_;
                        for (int i = kP; i < kP + kK; ++i) {
                            const float u =
                                (static_cast<float>(coord(c, ua)) +
                                 (static_cast<float>(i - kP) + 0.5F) / kK) *
                                cell_;
                            // The texel where it meets the cell's surface,
                            // looking down this axis.
                            const float w = std::clamp(
                                pa + (nu * (pu - u) + nv * (pv - v)) / na, lo,
                                hi);
                            Vec3 q{};
                            set_component(q, ua, u);
                            set_component(q, va, v);
                            set_component(q, axis, w);
                            write(q, texel(axis, i, j), work ? *work : from,
                                  edit);
                        }
                    }
                }
                if (changed && work->painted() && !any_coverage(work->paint))
                    work->paint.clear();
                if (changed && (!existing || *work != *existing))
                    local.push_back(
                        {c, std::move(*work), existing == nullptr});
                else if (!existing)
                    local_crossed.push_back(c);
            }
            if (!local.empty() || !local_crossed.empty()) {
                const std::lock_guard lock(gather);
                if (!local.empty())
                    blocks.push_back(std::move(local));
                crossed.insert(crossed.end(), local_crossed.begin(),
                               local_crossed.end());
            }
        });
    {
        std::size_t total = 0;
        for (const auto &b : blocks)
            total += b.size();
        written.reserve(total + crossed.size());
        for (auto &b : blocks)
            for (auto &w : b)
                written.push_back(std::move(w));
    }
    if (written.empty())
        return false;
    const auto remember = [&](VoxelCoord c) {
        if (record.before.contains(c))
            return;
        const auto *old = patch(c);
        record.before.emplace(c, old ? std::optional<ReliefPatch>(*old)
                                     : std::nullopt);
    };
    patches_.reserve(patches_.size() + written.size());
    for (const auto &w : written) {
        remember(w.cell);
        patches_[w.cell] = w.patch;
        changed_.push_back(w.cell);
    }
    std::unordered_set<VoxelCoord, ReliefCellHash> stamped;
    stamped.reserve(written.size());
    for (const auto &w : written)
        stamped.insert(w.cell);
    const auto beside_written = [&](VoxelCoord c) {
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if ((dx == 0 || dy == 0 || dz == 0) &&
                        (dx != 0 || dy != 0 || dz != 0) &&
                        stamped.contains({c.x + dx, c.y + dy, c.z + dz}))
                        return true;
        return false;
    };
    // Which crossed cells take a flat patch, decided in parallel (reads only).
    std::sort(crossed.begin(), crossed.end());
    std::vector<std::uint8_t> ring(crossed.size(), 0);
    detail::parallel_for(crossed.size(), 256,
                         [&](std::size_t begin, std::size_t end) {
                             for (std::size_t k = begin; k < end; ++k)
                                 ring[k] = !patches_.contains(crossed[k]) &&
                                           beside_written(crossed[k]);
                         });
    for (std::size_t k = 0; k < crossed.size(); ++k)
        if (ring[k] != 0 && !patches_.contains(crossed[k])) {
            const auto c = crossed[k];
            remember(c);
            patches_[c] = ReliefPatch{};
            changed_.push_back(c);
            written.push_back({c, ReliefPatch{}, true});
        }
    // Borders: every written cell's own, and those of the cells beside it in
    // any projection's plane, which border it -- found in parallel.
    std::vector<std::vector<VoxelCoord>> found_blocks;
    std::mutex found_lock;
    detail::parallel_for(
        written.size(), 128, [&](std::size_t begin, std::size_t end) {
            std::vector<VoxelCoord> local;
            local.reserve((end - begin) * 6);
            for (std::size_t k = begin; k < end; ++k) {
                const auto c = written[k].cell;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            // In some axis' plane: an offset is zero.
                            if (dx != 0 && dy != 0 && dz != 0)
                                continue;
                            const VoxelCoord n{c.x + dx, c.y + dy, c.z + dz};
                            if (patches_.contains(n))
                                local.push_back(n);
                        }
            }
            const std::lock_guard lock(found_lock);
            found_blocks.push_back(std::move(local));
        });
    std::vector<VoxelCoord> borders;
    {
        std::size_t total = 0;
        for (const auto &b : found_blocks)
            total += b.size();
        borders.reserve(total);
        for (const auto &b : found_blocks)
            borders.insert(borders.end(), b.begin(), b.end());
    }
    std::sort(borders.begin(), borders.end());
    borders.erase(std::unique(borders.begin(), borders.end()), borders.end());
    // Each border cell's pads from its neighbours' cores, in parallel and in
    // place: a refresh writes only pads and reads only cores, and the map
    // itself does not change meanwhile. Their state before is recorded
    // first (once a stroke).
    for (const auto c : borders)
        remember(c);
    std::vector<ReliefPatch *> slots(borders.size());
    detail::parallel_for(borders.size(), 256,
                         [&](std::size_t begin, std::size_t end) {
                             for (std::size_t k = begin; k < end; ++k)
                                 slots[k] = &patches_.at(borders[k]);
                         });
    // A cell without paint beside one with it takes paint (none of it
    // covering) for its border to hold; and one whose paint covers
    // nothing, beside none, gives it up. Decided in parallel from the map
    // as it stands, then applied alone, before any border is copied.
    std::vector<std::uint8_t> needs(borders.size(), 0);
    detail::parallel_for(
        maybe_painted_ ? borders.size() : 0, 128,
        [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                const auto c = borders[k];
                bool beside = false;
                for (int dz = -1; dz <= 1 && !beside; ++dz)
                    for (int dy = -1; dy <= 1 && !beside; ++dy)
                        for (int dx = -1; dx <= 1 && !beside; ++dx) {
                            if (dx == 0 && dy == 0 && dz == 0)
                                continue;
                            const auto *n =
                                patch({c.x + dx, c.y + dy, c.z + dz});
                            beside = n && any_coverage(n->paint);
                        }
                const bool painted = slots[k]->painted();
                needs[k] =
                    beside && !painted                                     ? 1
                    : !beside && painted && !any_coverage(slots[k]->paint) ? 2
                                                                           : 0;
            }
        });
    std::vector<std::uint8_t> refreshed(borders.size(), 0);
    for (std::size_t k = 0; k < borders.size(); ++k) {
        if (needs[k] == 1)
            slots[k]->paint.assign(kReliefPatchTexels, ReliefPaintTexel{});
        else if (needs[k] == 2)
            slots[k]->paint.clear();
        refreshed[k] = needs[k] != 0;
    }
    detail::parallel_for(
        borders.size(), 64, [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                auto &stored = *slots[k];
                ReliefPatch next = stored;
                refresh_border(borders[k], next);
                // Pads only: other threads are reading this cell's core.
                for (int axis = 0; axis < 3; ++axis)
                    for (int j = 0; j < kS; ++j)
                        for (int i = 0; i < kS; ++i) {
                            if (core(i) && core(j))
                                continue;
                            const auto t = texel(axis, i, j);
                            if (stored.height[t] != next.height[t]) {
                                stored.height[t] = next.height[t];
                                refreshed[k] = 1;
                            }
                            if (stored.painted() &&
                                stored.paint[t] != next.paint[t]) {
                                stored.paint[t] = next.paint[t];
                                refreshed[k] = 1;
                            }
                        }
            }
        });
    for (std::size_t k = 0; k < borders.size(); ++k)
        if (refreshed[k] != 0)
            changed_.push_back(borders[k]);
    ++revision_;
    return true;
}

std::vector<ReliefChange> SurfaceRelief::stamp(
    std::span<const VoxelCoord> cells,
    const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
    const ReliefStamp &stamp) {
    ReliefRecord record;
    (void)this->stamp(cells, plane, stamp, record);
    return record.changes(*this);
}

bool SurfaceRelief::stamp(
    std::span<const VoxelCoord> cells,
    const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
    const ReliefStamp &stamp, ReliefRecord &record) {
    if (!(cell_ > 0.F) || !stamp.profile || !plane)
        return false;
    const float opacity = std::clamp(
        std::isfinite(stamp.opacity) ? stamp.opacity : 0.F, 0.F, 1.F);
    const float depth = std::isfinite(stamp.depth) ? stamp.depth : 0.F;
    if (opacity == 0.F ||
        (stamp.mode != ReliefStamp::Mode::erase && !(depth > 0.F)))
        return false;
    const float depth_q = std::min(depth / cell_ * kReliefQuanta, 32767.F);
    return stamp_texels(
        cells, plane, record,
        [&](Vec3 q, std::size_t t, const ReliefPatch &current, auto &&edit) {
            const auto read = stamp.profile(q);
            if (!read || !std::isfinite(*read))
                return;
            const std::int16_t old = current.height[t];
            const float now = old;
            float next = now;
            if (stamp.mode == ReliefStamp::Mode::lay) {
                const float w =
                    stamp.weight ? std::clamp(stamp.weight(q), 0.F, 1.F) : 1.F;
                if (!(w > 0.F))
                    return;
                const float target = std::clamp(*read, -1.F, 1.F) * depth_q;
                next = now + opacity * w * (target - now);
                const auto stored = static_cast<std::int16_t>(
                    std::clamp(std::round(next), -32767.F, 32767.F));
                if (stored != old)
                    edit().height[t] = stored;
                return;
            }
            const float profile = std::clamp(*read, 0.F, 1.F);
            switch (stamp.mode) {
            case ReliefStamp::Mode::raise: {
                const float target = profile * depth_q;
                if (profile <= 0.F || target <= now)
                    return;
                next = now + opacity * (target - now);
                break;
            }
            case ReliefStamp::Mode::lower: {
                const float target = -profile * depth_q;
                if (profile <= 0.F || target >= now)
                    return;
                next = now + opacity * (target - now);
                break;
            }
            case ReliefStamp::Mode::erase:
                next = now * (1.F - opacity * profile);
                break;
            case ReliefStamp::Mode::lay:
                break;
            }
            const auto stored = static_cast<std::int16_t>(
                std::clamp(std::round(next), -32767.F, 32767.F));
            if (stored != old)
                edit().height[t] = stored;
        });
}

std::vector<ReliefChange> SurfaceRelief::paint(
    std::span<const VoxelCoord> cells,
    const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
    const ReliefPaintStamp &stamp) {
    ReliefRecord record;
    (void)paint(cells, plane, stamp, record);
    return record.changes(*this);
}

bool SurfaceRelief::paint(
    std::span<const VoxelCoord> cells,
    const std::function<std::optional<ReliefPlane>(VoxelCoord)> &plane,
    const ReliefPaintStamp &stamp, ReliefRecord &record) {
    if (!(cell_ > 0.F) || !stamp.sample || !plane)
        return false;
    const float opacity = std::clamp(
        std::isfinite(stamp.opacity) ? stamp.opacity : 0.F, 0.F, 1.F);
    if (opacity == 0.F)
        return false;
    const bool erase = stamp.mode == ReliefPaintStamp::Mode::erase;
    const bool tint = stamp.mode == ReliefPaintStamp::Mode::tint;
    if (!erase && !tint)
        maybe_painted_ = true;
    return stamp_texels(
        cells, plane, record,
        [&](Vec3 q, std::size_t t, const ReliefPatch &current, auto &&edit) {
            const ReliefPaintTexel old =
                current.painted() ? current.paint[t] : ReliefPaintTexel{};
            if ((erase || tint) && old.coverage == 0)
                return;
            const auto read = stamp.sample(q);
            if (!read || !std::isfinite(read->weight))
                return;
            const float a = opacity * std::clamp(read->weight, 0.F, 1.F);
            if (!(a > 0.F))
                return;
            ReliefPaintTexel next = old;
            const float was = static_cast<float>(old.coverage) / 255.F;
            if (erase) {
                next.coverage = to_byte(was * (1.F - a) * 255.F);
            } else if (tint) {
                const auto shift = [&](std::uint8_t from, std::uint8_t to,
                                       std::uint8_t base, bool armed) {
                    if (!armed)
                        return from;
                    return to_byte(static_cast<float>(from) +
                                   a * (static_cast<float>(to) -
                                        static_cast<float>(base)));
                };
                for (std::size_t k = 0; k < 3; ++k)
                    next.color[k] = shift(old.color[k], read->color[k],
                                          read->base_color[k], stamp.color);
                next.roughness = shift(old.roughness, read->roughness,
                                       read->base_roughness, stamp.roughness);
                next.metallic = shift(old.metallic, read->metallic,
                                      read->base_metallic, stamp.metallic);
            } else {
                // Straight colour laid over straight colour: each armed
                // channel is the coverage-weighted mix of new and old.
                const float now = a + was * (1.F - a);
                const float keep = was * (1.F - a) / now;
                const auto over = [&](std::uint8_t from, std::uint8_t to,
                                      bool armed) {
                    if (old.coverage == 0)
                        return to;
                    if (!armed)
                        return from;
                    return to_byte(static_cast<float>(from) * keep +
                                   static_cast<float>(to) * (1.F - keep));
                };
                for (std::size_t k = 0; k < 3; ++k)
                    next.color[k] =
                        over(old.color[k], read->color[k], stamp.color);
                next.roughness =
                    over(old.roughness, read->roughness, stamp.roughness);
                next.metallic =
                    over(old.metallic, read->metallic, stamp.metallic);
                next.coverage = std::max(to_byte(now * 255.F), old.coverage);
            }
            if (next == old)
                return;
            auto &w = edit();
            if (!w.painted())
                w.paint.assign(kReliefPatchTexels, ReliefPaintTexel{});
            w.paint[t] = next;
        });
}

bool SurfaceRelief::erase_cells(std::span<const VoxelCoord> cells,
                                ReliefRecord &record) {
    const auto remember = [&](VoxelCoord c) {
        if (record.before.contains(c))
            return;
        const auto *old = patch(c);
        record.before.emplace(c, old ? std::optional<ReliefPatch>(*old)
                                     : std::nullopt);
    };
    std::vector<VoxelCoord> gone;
    for (const auto c : cells)
        if (patches_.contains(c)) {
            remember(c);
            patches_.erase(c);
            changed_.push_back(c);
            gone.push_back(c);
        }
    if (gone.empty())
        return false;
    // The neighbours' borders read the removed cores: flat, unpainted now.
    std::vector<VoxelCoord> around;
    for (const auto c : gone)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const VoxelCoord n{c.x + dx, c.y + dy, c.z + dz};
                    if (patches_.contains(n))
                        around.push_back(n);
                }
    std::sort(around.begin(), around.end());
    around.erase(std::unique(around.begin(), around.end()), around.end());
    for (const auto c : around) {
        auto &stored = patches_.at(c);
        ReliefPatch next = stored;
        refresh_border(c, next);
        if (next != stored) {
            remember(c);
            stored = std::move(next);
            changed_.push_back(c);
        }
    }
    ++revision_;
    return true;
}

std::vector<ReliefChange>
ReliefRecord::changes(const SurfaceRelief &relief) const {
    std::vector<ReliefChange> out;
    out.reserve(before.size());
    for (const auto &[c, old] : before) {
        const auto *now = relief.patch(c);
        std::optional<ReliefPatch> after =
            now ? std::optional<ReliefPatch>(*now) : std::nullopt;
        if (after != old)
            out.push_back({c, old, std::move(after)});
    }
    std::sort(out.begin(), out.end(),
              [](const ReliefChange &a, const ReliefChange &b) {
                  return a.cell < b.cell;
              });
    return out;
}

void SurfaceRelief::put(VoxelCoord cell,
                        const std::optional<ReliefPatch> &value) {
    if (value) {
        maybe_painted_ = maybe_painted_ || value->painted();
        patches_[cell] = *value;
    } else
        patches_.erase(cell);
    changed_.push_back(cell);
}

void SurfaceRelief::undo(std::span<const ReliefChange> changes) {
    for (auto it = changes.rbegin(); it != changes.rend(); ++it)
        put(it->cell, it->before);
    if (!changes.empty())
        ++revision_;
}

void SurfaceRelief::redo(std::span<const ReliefChange> changes) {
    for (const auto &change : changes)
        put(change.cell, change.after);
    if (!changes.empty())
        ++revision_;
}

std::vector<VoxelCoord> SurfaceRelief::take_changed() {
    std::sort(changed_.begin(), changed_.end());
    changed_.erase(std::unique(changed_.begin(), changed_.end()),
                   changed_.end());
    return std::exchange(changed_, {});
}

namespace {
// The one tile `point` reads, packed as the renderers pack it, so the CPU
// reads exactly what they do.
ReliefPack one_tile_pack(const SurfaceRelief &relief, VoxelCoord cell,
                         const ReliefPatch &patch) {
    ReliefPack pack;
    auto words = relief_tile_words(patch);
    if (patch.painted())
        words[kReliefSlopeWords] =
            static_cast<std::uint32_t>(kReliefTileWords);
    pack.tiles.assign(words.begin(), words.end());
    if (patch.painted()) {
        const auto paint = relief_paint_words(patch);
        pack.tiles.insert(pack.tiles.end(), paint.begin(), paint.end());
    }
    std::uint32_t mask = 0;
    const std::pair<VoxelCoord, std::uint32_t> one{cell, 0};
    const auto entries = relief_table_entries({&one, 1}, mask);
    pack.table = {1, 5, mask, 0, std::bit_cast<std::uint32_t>(relief.cell())};
    pack.table.insert(pack.table.end(), entries.begin(), entries.end());
    return pack;
}
} // namespace

Vec3 SurfaceRelief::bend(Vec3 point, Vec3 normal) const {
    if (patches_.empty())
        return normal;
    const auto cell = cell_of(point);
    const auto *found = patch(cell);
    if (!found)
        return normal;
    return ReliefSampler(one_tile_pack(*this, cell, *found))
        .bend(1, point, normal);
}

ReliefPaintRead SurfaceRelief::paint_at(Vec3 point, Vec3 normal) const {
    const auto cell = cell_of(point);
    const auto *found = patch(cell);
    if (!found || !found->painted())
        return {};
    return ReliefSampler(one_tile_pack(*this, cell, *found))
        .paint(1, point, normal);
}

std::vector<std::uint8_t> SurfaceRelief::encode() const {
    std::vector<std::uint8_t> out;
    out.reserve(24 + patches_.size() * (13 + kReliefPatchTexels * 2));
    write_le(out, kMagic);
    write_le(out, kVersion);
    write_le(out, cell_);
    write_le(out, static_cast<std::uint32_t>(kReliefTexels));
    write_le(out, static_cast<std::uint32_t>(kReliefPad));
    write_le(out, static_cast<std::uint64_t>(patches_.size()));
    std::vector<VoxelCoord> order;
    order.reserve(patches_.size());
    for (const auto &entry : patches_)
        order.push_back(entry.first);
    std::sort(order.begin(), order.end());
    for (const auto c : order) {
        const auto &patch = patches_.at(c);
        write_le(out, c.x);
        write_le(out, c.y);
        write_le(out, c.z);
        auto at = out.size();
        out.resize(at + sizeof(patch.height));
        std::memcpy(out.data() + at, patch.height.data(),
                    sizeof(patch.height));
        out.push_back(patch.painted() ? 1 : 0);
        if (patch.painted())
            for (const auto &t : patch.paint) {
                out.insert(out.end(), t.color.begin(), t.color.end());
                out.push_back(t.coverage);
                out.push_back(t.roughness);
                out.push_back(t.metallic);
            }
    }
    return out;
}

SurfaceRelief SurfaceRelief::decode(std::span<const std::uint8_t> bytes) {
    std::size_t at = 0;
    if (read_le<std::uint32_t>(bytes, at) != kMagic)
        throw std::invalid_argument("not a surface relief");
    const auto version = read_le<std::uint32_t>(bytes, at);
    if (version != 1 && version != kVersion)
        throw std::invalid_argument("unsupported surface relief version");
    const auto cell = read_le<float>(bytes, at);
    if (read_le<std::uint32_t>(bytes, at) != kReliefTexels ||
        read_le<std::uint32_t>(bytes, at) != kReliefPad)
        throw std::invalid_argument("unsupported surface relief layout");
    const auto count = read_le<std::uint64_t>(bytes, at);
    // The smallest a patch can take: version 1's fixed size, or version 2's
    // with no paint.
    const std::size_t entry = 12 + sizeof(ReliefHeights) + (version > 1);
    constexpr std::size_t kPaintBytes = kReliefPatchTexels * 6;
    if (count > (bytes.size() - at) / entry ||
        (version == 1 && bytes.size() - at != count * entry))
        throw std::invalid_argument("surface relief size mismatch");
    SurfaceRelief out(cell);
    for (std::uint64_t k = 0; k < count; ++k) {
        VoxelCoord c{read_le<std::int32_t>(bytes, at),
                     read_le<std::int32_t>(bytes, at),
                     read_le<std::int32_t>(bytes, at)};
        ReliefPatch patch;
        if (bytes.size() - at < sizeof(patch.height))
            throw std::invalid_argument("truncated surface relief");
        std::memcpy(patch.height.data(), bytes.data() + at,
                    sizeof(patch.height));
        at += sizeof(patch.height);
        if (version > 1) {
            const auto painted = read_le<std::uint8_t>(bytes, at);
            if (painted > 1)
                throw std::invalid_argument("malformed surface relief paint");
            if (painted == 1) {
                if (bytes.size() - at < kPaintBytes)
                    throw std::invalid_argument("truncated surface relief");
                patch.paint.resize(kReliefPatchTexels);
                for (auto &t : patch.paint) {
                    const auto *b = bytes.data() + at;
                    t = {{b[0], b[1], b[2]}, b[3], b[4], b[5]};
                    at += 6;
                }
            }
        }
        out.maybe_painted_ = out.maybe_painted_ || patch.painted();
        if (!out.patches_.emplace(c, std::move(patch)).second)
            throw std::invalid_argument("duplicate surface relief cell");
    }
    if (at != bytes.size())
        throw std::invalid_argument("surface relief size mismatch");
    return out;
}

std::array<std::uint32_t, kReliefTileWords>
relief_tile_words(const ReliefPatch &patch) {
    std::array<std::uint32_t, kReliefTileWords> out{};
    std::size_t k = 0;
    for (int axis = 0; axis < 3; ++axis)
        for (int gj = 0; gj < kReliefSlopeSide; ++gj)
            for (int gi = 0; gi < kReliefSlopeSide; ++gi)
                out[k++] = slope_word(patch.height, axis, gi, gj);
    out[kReliefSlopeWords] = kReliefNoTile;
    return out;
}

std::array<std::uint32_t, kReliefPaintWords>
relief_paint_words(const ReliefPatch &patch) {
    std::array<std::uint32_t, kReliefPaintWords> out{};
    if (!patch.painted())
        return out;
    std::size_t k = 0;
    for (int axis = 0; axis < 3; ++axis)
        for (int gj = 0; gj < kReliefSlopeSide; ++gj)
            for (int gi = 0; gi < kReliefSlopeSide; ++gi) {
                const auto &t = patch.paint[texel(axis, gi + 1, gj + 1)];
                out[k++] = static_cast<std::uint32_t>(t.color[0]) |
                           static_cast<std::uint32_t>(t.color[1]) << 8U |
                           static_cast<std::uint32_t>(t.color[2]) << 16U |
                           static_cast<std::uint32_t>(t.coverage) << 24U;
                out[k++] = static_cast<std::uint32_t>(t.roughness) |
                           static_cast<std::uint32_t>(t.metallic) << 8U;
            }
    return out;
}

std::uint32_t relief_hash(VoxelCoord c) noexcept {
    return static_cast<std::uint32_t>(c.x) * 73856093U ^
           static_cast<std::uint32_t>(c.y) * 19349663U ^
           static_cast<std::uint32_t>(c.z) * 83492791U;
}

std::vector<std::uint32_t> relief_table_entries(
    std::span<const std::pair<VoxelCoord, std::uint32_t>> tiles,
    std::uint32_t &mask) {
    std::uint32_t capacity = 4;
    while (capacity < tiles.size() * 2)
        capacity *= 2;
    mask = capacity - 1;
    std::vector<std::uint32_t> out(static_cast<std::size_t>(capacity) * 4, 0);
    for (std::uint32_t e = 0; e < capacity; ++e)
        out[e * 4 + 3] = kReliefNoTile;
    for (const auto &[c, tile] : tiles) {
        std::uint32_t slot = relief_hash(c) & mask;
        while (out[slot * 4 + 3] != kReliefNoTile)
            slot = (slot + 1) & mask;
        out[slot * 4] = static_cast<std::uint32_t>(c.x);
        out[slot * 4 + 1] = static_cast<std::uint32_t>(c.y);
        out[slot * 4 + 2] = static_cast<std::uint32_t>(c.z);
        out[slot * 4 + 3] = tile;
    }
    return out;
}

ReliefPack pack_reliefs(std::span<const SurfaceRelief *const> layers) {
    ReliefPack pack;
    if (layers.empty())
        return pack;
    pack.table.assign(1 + layers.size() * 4, 0);
    pack.table[0] = static_cast<std::uint32_t>(layers.size());
    for (std::size_t l = 0; l < layers.size(); ++l) {
        const auto *relief = layers[l];
        std::vector<std::pair<VoxelCoord, std::uint32_t>> tiles;
        const auto first_tile = pack.tiles.size();
        if (relief)
            relief->each([&](VoxelCoord c, const ReliefPatch &patch) {
                const auto offset =
                    static_cast<std::uint32_t>(pack.tiles.size() - first_tile);
                tiles.emplace_back(c, offset);
                auto words = relief_tile_words(patch);
                if (patch.painted())
                    words[kReliefSlopeWords] =
                        offset + static_cast<std::uint32_t>(kReliefTileWords);
                pack.tiles.insert(pack.tiles.end(), words.begin(),
                                  words.end());
                if (patch.painted()) {
                    const auto paint = relief_paint_words(patch);
                    pack.tiles.insert(pack.tiles.end(), paint.begin(),
                                      paint.end());
                }
            });
        std::uint32_t mask = 0;
        const auto entries = relief_table_entries(tiles, mask);
        auto *header = &pack.table[1 + l * 4];
        header[0] = static_cast<std::uint32_t>(pack.table.size());
        header[1] = mask;
        header[2] = static_cast<std::uint32_t>(first_tile);
        header[3] =
            std::bit_cast<std::uint32_t>(relief ? relief->cell() : 0.F);
        pack.table.insert(pack.table.end(), entries.begin(), entries.end());
    }
    return pack;
}

namespace {
// Where `p` reads layer `layer`'s tile: the tile's first word in `tiles` and
// the fraction of the cell. False where the layer holds no tile there.
bool find_tile(const ReliefPack &pack, std::uint32_t layer, Vec3 p,
               std::size_t &base, std::size_t &tile0, Vec3 &f) {
    const auto &t = pack.table;
    if (layer == 0 || t.empty() || layer > t[0])
        return false;
    const std::size_t h = 1 + 4 * static_cast<std::size_t>(layer - 1);
    const std::uint32_t toff = t[h], mask = t[h + 1];
    tile0 = t[h + 2];
    const float cell = std::bit_cast<float>(t[h + 3]);
    if (!(cell > 0.F))
        return false;
    const Vec3 q{p.x / cell, p.y / cell, p.z / cell};
    const Vec3 fl{std::floor(q.x), std::floor(q.y), std::floor(q.z)};
    if (!std::isfinite(fl.x) || !std::isfinite(fl.y) || !std::isfinite(fl.z))
        return false;
    const VoxelCoord c{static_cast<std::int32_t>(fl.x),
                       static_cast<std::int32_t>(fl.y),
                       static_cast<std::int32_t>(fl.z)};
    f = {q.x - fl.x, q.y - fl.y, q.z - fl.z};
    std::uint32_t slot = relief_hash(c) & mask;
    std::uint32_t tile = kReliefNoTile;
    for (std::uint32_t k = 0; k <= mask; ++k) {
        const std::size_t e = toff + static_cast<std::size_t>(slot) * 4;
        if (e + 3 >= t.size() || t[e + 3] == kReliefNoTile)
            break;
        if (static_cast<std::int32_t>(t[e]) == c.x &&
            static_cast<std::int32_t>(t[e + 1]) == c.y &&
            static_cast<std::int32_t>(t[e + 2]) == c.z) {
            tile = t[e + 3];
            break;
        }
        slot = (slot + 1) & mask;
    }
    if (tile == kReliefNoTile)
        return false;
    base = tile0 + tile;
    return base + kReliefTileWords <= pack.tiles.size();
}

// The triplanar weights: the normal's fourth powers, normalised.
Vec3 triplanar(Vec3 n) {
    float wx = n.x * n.x, wy = n.y * n.y, wz = n.z * n.z;
    wx *= wx;
    wy *= wy;
    wz *= wz;
    const float total = std::max(wx + wy + wz, 1e-12F);
    return {wx / total, wy / total, wz / total};
}

// Bilinear corners of the packed grid at fraction (fu, fv): the first
// texel's index within a projection and the weights along u and v.
struct Corners {
    std::size_t i0;
    float tx, ty;
};
Corners corners(float fu, float fv) {
    const float x = fu * static_cast<float>(kK) + 0.5F;
    const float y = fv * static_cast<float>(kK) + 0.5F;
    const float lx = std::clamp(std::floor(x), 0.F, float(kK));
    const float ly = std::clamp(std::floor(y), 0.F, float(kK));
    return {static_cast<std::size_t>(ly) * kReliefSlopeSide +
                static_cast<std::size_t>(lx),
            x - lx, y - ly};
}
constexpr std::size_t kAxisTexels = kReliefSlopeWords / 3;
} // namespace

Vec3 ReliefSampler::bend(std::uint32_t layer, Vec3 p, Vec3 n) const {
    std::size_t base = 0, tile0 = 0;
    Vec3 f{};
    if (!find_tile(pack_, layer, p, base, tile0, f))
        return n;
    const auto slope = [&](std::size_t at, float fu, float fv) {
        const auto k = corners(fu, fv);
        const std::size_t i0 = at + k.i0;
        const auto a = unpack(pack_.tiles[i0]);
        const auto b = unpack(pack_.tiles[i0 + 1]);
        const auto c2 = unpack(pack_.tiles[i0 + kReliefSlopeSide]);
        const auto d = unpack(pack_.tiles[i0 + kReliefSlopeSide + 1]);
        std::array<float, 2> out{};
        for (std::size_t j = 0; j < 2; ++j) {
            const float top = a[j] + (b[j] - a[j]) * k.tx;
            const float bottom = c2[j] + (d[j] - c2[j]) * k.tx;
            out[j] = top + (bottom - top) * k.ty;
        }
        return out;
    };
    const Vec3 w = triplanar(n);
    Vec3 g{};
    auto d = slope(base, f.y, f.z);
    g.y += w.x * d[0];
    g.z += w.x * d[1];
    d = slope(base + kAxisTexels, f.x, f.z);
    g.x += w.y * d[0];
    g.z += w.y * d[1];
    d = slope(base + 2 * kAxisTexels, f.x, f.y);
    g.x += w.z * d[0];
    g.y += w.z * d[1];
    const float along = g.x * n.x + g.y * n.y + g.z * n.z;
    g = {g.x - along * n.x, g.y - along * n.y, g.z - along * n.z};
    const Vec3 out{n.x - g.x, n.y - g.y, n.z - g.z};
    const float len = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return len > 0.F ? Vec3{out.x / len, out.y / len, out.z / len} : n;
}

ReliefPaintRead ReliefSampler::paint(std::uint32_t layer, Vec3 p,
                                     Vec3 n) const {
    std::size_t base = 0, tile0 = 0;
    Vec3 f{};
    if (!find_tile(pack_, layer, p, base, tile0, f))
        return {};
    const std::uint32_t link = pack_.tiles[base + kReliefSlopeWords];
    if (link == kReliefNoTile)
        return {};
    const std::size_t block = tile0 + link;
    if (block + kReliefPaintWords > pack_.tiles.size())
        return {};
    // Every texel weighed by its projection, its bilinear share and its own
    // coverage: colour is straight, so uncovered texels lend it nothing.
    const Vec3 w = triplanar(n);
    float sum[5]{};
    float covered = 0.F;
    const auto axis = [&](std::size_t a, float weight, float fu, float fv) {
        if (!(weight > 0.F))
            return;
        const auto k = corners(fu, fv);
        const std::size_t at = block + 2 * (a * kAxisTexels + k.i0);
        const std::pair<std::size_t, float> taps[4]{
            {at, (1.F - k.tx) * (1.F - k.ty)},
            {at + 2, k.tx * (1.F - k.ty)},
            {at + 2 * kReliefSlopeSide, (1.F - k.tx) * k.ty},
            {at + 2 * kReliefSlopeSide + 2, k.tx * k.ty}};
        for (const auto &[i, b] : taps) {
            const std::uint32_t c = pack_.tiles[i], m = pack_.tiles[i + 1];
            const float cw = weight * b * static_cast<float>(c >> 24U) / 255.F;
            if (!(cw > 0.F))
                continue;
            sum[0] += cw * static_cast<float>(c & 0xFFU);
            sum[1] += cw * static_cast<float>((c >> 8U) & 0xFFU);
            sum[2] += cw * static_cast<float>((c >> 16U) & 0xFFU);
            sum[3] += cw * static_cast<float>(m & 0xFFU);
            sum[4] += cw * static_cast<float>((m >> 8U) & 0xFFU);
            covered += cw;
        }
    };
    axis(0, w.x, f.y, f.z);
    axis(1, w.y, f.x, f.z);
    axis(2, w.z, f.x, f.y);
    if (!(covered > 0.F))
        return {};
    const float scale = 1.F / (covered * 255.F);
    return {{sum[0] * scale, sum[1] * scale, sum[2] * scale},
            sum[3] * scale,
            sum[4] * scale,
            std::min(covered, 1.F)};
}

std::string relief_glsl(const std::string &table, const std::string &tile) {
    return "uint relief_t(uint i) { return " + table +
           "; }\n"
           "uint relief_w(uint i) { return " +
           tile + "; }\n" +
           std::string(
#include "surface_relief_glsl.inc"
           );
}

} // namespace dcc
