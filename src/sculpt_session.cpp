#include "dcc/sculpt_session.hpp"
#include "parallel_for.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace dcc {
namespace {
bool is_world(const SymmetryFrame &f) noexcept {
    const SymmetryFrame world;
    const auto same = [](Vec3 a, Vec3 b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    };
    return same(f.origin, world.origin) && same(f.axes[0], world.axes[0]) &&
           same(f.axes[1], world.axes[1]) && same(f.axes[2], world.axes[2]);
}
// Rows of an affine map (`rows` of 4, row-major) taken from the world to
// the grid: each row's linear part times the frame's axes, its offset
// moved by the frame's origin.
void compose_rows(const float *from, float *to, int rows,
                  const SymmetryFrame &f) noexcept {
    for (int r = 0; r < rows; ++r) {
        const float *row = from + r * 4;
        for (int c = 0; c < 3; ++c) {
            const Vec3 &axis = f.axes[static_cast<std::size_t>(c)];
            to[r * 4 + c] =
                row[0] * axis.x + row[1] * axis.y + row[2] * axis.z;
        }
        to[r * 4 + 3] = row[3] + row[0] * f.origin.x + row[1] * f.origin.y +
                        row[2] * f.origin.z;
    }
}
} // namespace

SculptSession::SculptSession()
    : SculptSession(SparseVoxelVolume{kSculptVoxelSize}) {
    // Written as the signed-distance band the brushes keep. A density that
    // ramps 0..1 across one voxel reads to them as six times the distance it
    // is, so a gentle dab barely moved it.
    const float step = volume_.voxel_size();
    for (int z = -10; z <= 10; ++z)
        for (int y = -10; y <= 10; ++y)
            for (int x = -10; x <= 10; ++x) {
                const float radius =
                    step *
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                if (const float density =
                        sculpt_density_of((0.45F - radius) / step);
                    density > 0.F)
                    volume_.set_density({x, y, z}, density);
            }
}
SculptSession::SculptSession(SparseVoxelVolume volume)
    : volume_(std::move(volume)) {}
void SculptSession::set_frame(const SymmetryFrame &frame) {
    frame_ = frame;
    compose_rows(relief_world_.m.data(), relief_frame_.m.data(), 3, frame_);
    relief_unframe_ = relief_frame_.inverse();
    refresh_screen();
    // A stroke's carried positions are in the old grid's terms.
    previous_.reset();
    paint_last_.reset();
    tube_last_.reset();
}
SymmetryFrame SculptSession::local_frame(const SymmetryFrame &f) const {
    SymmetryFrame out;
    out.origin = frame_.local_point(f.origin);
    for (std::size_t i = 0; i < 3; ++i)
        out.axes[i] = frame_.local_vector(f.axes[i]);
    return out;
}
SculptBrush SculptSession::local_brush(SculptBrush brush) const {
    brush.symmetry_frame = local_frame(brush.symmetry_frame);
    return brush;
}
void SculptSession::refresh_screen() {
    if (screen_world_ == nullptr) {
        screen_ = nullptr;
        return;
    }
    if (is_world(frame_)) {
        screen_ = screen_world_;
        return;
    }
    compose_rows(screen_world_->m, screen_local_.m, 4, frame_);
    screen_ = &screen_local_;
}
void SculptSession::set_stencil(const SculptStencil *stencil,
                                const SculptScreenProjection *screen) {
    stencil_ = stencil;
    screen_world_ = screen;
    refresh_screen();
}
void SculptSession::set_mask_sampler(std::function<float(Vec3)> sampler) {
    mask_sampler_ = std::move(sampler);
}
const VoxelChange *SculptSession::stroke_change(VoxelCoord cell) const {
    const auto slot = stroke_index_.find(cell);
    return slot == detail::CellIndex::npos ? nullptr : &stroke_[slot];
}
void SculptSession::begin() {
    if (open_)
        return;
    open_ = true;
    dabs_ = 0;
    previous_.reset();
    travelled_ = 0.F;
    tube_last_.reset();
    tube_blend_.shape.clear();
    paint_last_.reset();
    stroke_.clear();
    stroke_index_.clear();
    stroke_material_.clear();
    stroke_material_index_.clear();
    stroke_relief_.before.clear();
    grab_.reset();
}

std::optional<Vec3> SculptSession::stroke_point(Vec3 origin, Vec3 direction,
                                                float brush_radius) {
    const float len =
        std::sqrt(direction.x * direction.x + direction.y * direction.y +
                  direction.z * direction.z);
    if (!(len > 0.F))
        return std::nullopt;
    const Vec3 unit{direction.x / len, direction.y / len, direction.z / len};
    static_cast<void>(brush_radius);
    // Raycast the density before this stroke. New clay cannot pull the next
    // dab toward the camera, even under pointer jitter or orthographic motion.
    const auto found = hit_surface(frame_.local_point(origin),
                                   frame_.local_vector(unit), open_);
    if (!found)
        return std::nullopt;
    return frame_.world_point(*found);
}
bool SculptSession::dab(Vec3 p, SculptBrush brush, float pressure) {
    if (!open_ || dabs_ >= kSculptStrokeDabs || !std::isfinite(p.x) ||
        !std::isfinite(p.y) || !std::isfinite(p.z))
        return false;
    const auto entered = std::chrono::steady_clock::now();
    p = frame_.local_point(p);
    brush = local_brush(brush);
    refresh_screen();
    brush.radius = std::clamp(brush.radius, brush_min(), brush_max());
    // No workspace wall: the sculpt grows wherever the brush takes it. (A
    // fixed two-unit box used to stop strokes dead at its wall, and put any
    // object beyond it out of reach entirely.) A dab is refused only when it
    // could not touch anything -- further from the content than its radius
    // plus the band -- which only a caller error produces, since strokes
    // raycast onto the surface.
    const auto bounds = volume_.cell_bounds();
    if (!bounds)
        return false;
    const float voxel = volume_.voxel_size();
    const float margin = brush.radius + (kSculptBand + 2.0F) * voxel;
    const auto beyond = [&](float v, std::int32_t lo, std::int32_t hi) {
        return v < static_cast<float>(lo) * voxel - margin ||
               v > static_cast<float>(hi + 1) * voxel + margin;
    };
    if (beyond(p.x, bounds->first.x, bounds->second.x) ||
        beyond(p.y, bounds->first.y, bounds->second.y) ||
        beyond(p.z, bounds->first.z, bounds->second.z))
        return false;
    brush.strength = std::clamp(brush.strength, 0.01F, 1.0F);
    brush.spacing = std::clamp(brush.spacing, 0.01F, kSculptMaxSpacing);
    const float press =
        std::clamp(std::isfinite(pressure) ? pressure : 1.0F, 0.0F, 1.0F);
    const float spacing = brush.radius * brush.spacing;
    // Dabs sit every `spacing` along the pointer's path, carrying the distance
    // travelled since the last one, with pressure interpolated between events.
    // One dab per pointer event -- what this did -- left a fast stroke as a
    // row of beads and a slow, finely sampled one heavier than the brush
    // meant.
    std::vector<SculptSample> dabs;
    Vec3 heading{};
    // A height stamp is one dab a press: a second would stack its height on
    // the first.
    if (previous_ && brush.mode == SculptBrushMode::height_stamp)
        return false;
    if (!previous_) {
        dabs.push_back({p, press});
        travelled_ = 0.F;
    } else {
        const Vec3 from = *previous_;
        const float dx = p.x - from.x, dy = p.y - from.y, dz = p.z - from.z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        heading = {dx, dy, dz};
        float t = spacing - travelled_;
        while (t <= distance && dabs_ + dabs.size() < kSculptStrokeDabs) {
            const float u = t / distance;
            dabs.push_back(
                {{from.x + dx * u, from.y + dy * u, from.z + dz * u},
                 std::lerp(previous_pressure_, press, u)});
            t += spacing;
        }
        travelled_ = distance - (t - spacing);
    }
    previous_ = p;
    previous_pressure_ = press;
    if (dabs.empty())
        return false;
    auto &phases = detail::sculpt_phase_times();
    auto clock = std::chrono::steady_clock::now();
    phases.prologue_ms +=
        std::chrono::duration<double, std::milli>(clock - entered).count();
    const auto lap = [&clock] {
        const auto now = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(now - clock).count();
        clock = now;
        return ms;
    };
    auto tx =
        apply_sculpt_stroke(volume_, dabs, brush, stencil_, screen_, heading);
    phases.stroke_ms += lap();
    apply_mask(tx);
    phases.mask_ms += lap();
    carry_clay(tx);
    phases.clay_ms += lap();
    merge_into_stroke(tx);
    shed_relief(tx, stroke_relief_);
    phases.merge_ms += lap();
    note_effect(tx);
    phases.note_ms += lap();
    dabs_ += dabs.size();
    if (!tx.changes.empty())
        ++revision_;
    return !tx.changes.empty();
}
void SculptSession::shed_relief(const SculptTransaction &tx,
                                ReliefRecord &record) {
    if (relief_.empty() || tx.changes.empty())
        return;
    constexpr float kMoved = 0.75F; // voxels the surface may move and keep
    constexpr float kNear = 1.5F;   // voxels from the surface that count
    const float voxel = volume_.voxel_size();
    const float cell = relief_.cell();
    std::vector<VoxelCoord> cells;
    for (const auto &change : tx.changes) {
        const auto *first = stroke_change(change.cell);
        const float d0 =
            sculpt_distance_of(first ? first->before : change.before);
        const float d1 = sculpt_distance_of(change.after);
        if (std::abs(d1 - d0) <= kMoved ||
            std::min(std::abs(d0), std::abs(d1)) > kNear)
            continue;
        const Vec3 centre{(static_cast<float>(change.cell.x) + 0.5F) * voxel,
                          (static_cast<float>(change.cell.y) + 0.5F) * voxel,
                          (static_cast<float>(change.cell.z) + 0.5F) * voxel};
        const Vec3 local = relief_frame_.point(centre);
        // The relief cells a voxel overlaps: its own on an aligned grid,
        // up to eight otherwise.
        const auto low =
            relief_.cell_of({local.x - 0.49F * cell, local.y - 0.49F * cell,
                             local.z - 0.49F * cell});
        const auto high =
            relief_.cell_of({local.x + 0.49F * cell, local.y + 0.49F * cell,
                             local.z + 0.49F * cell});
        for (auto z = low.z; z <= high.z; ++z)
            for (auto y = low.y; y <= high.y; ++y)
                for (auto x = low.x; x <= high.x; ++x)
                    cells.push_back({x, y, z});
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    if (relief_.erase_cells(cells, record))
        ++relief_revision_;
}
void SculptSession::apply_mask(SculptTransaction &tx) {
    const auto unchanged = [](const VoxelChange &change) {
        return change.before == change.after;
    };
    if (!mask_sampler_) {
        std::erase_if(tx.changes, unchanged);
        return;
    }
    const float voxel = volume_.voxel_size();
    for (auto &change : tx.changes) {
        const Vec3 point{(static_cast<float>(change.cell.x) + 0.5F) * voxel,
                         (static_cast<float>(change.cell.y) + 0.5F) * voxel,
                         (static_cast<float>(change.cell.z) + 0.5F) * voxel};
        const float mask =
            std::clamp(mask_sampler_(frame_.world_point(point)), 0.F, 1.F);
        change.after = std::lerp(change.after, change.before, mask);
        volume_.set_density(change.cell, change.after);
    }
    std::erase_if(tx.changes, unchanged);
}
void SculptSession::note_effect(const SculptTransaction &tx) {
    if (tx.changes.empty())
        return;
    Effect effect;
    effect.cells = tx.changes.size();
    for (const auto &c : tx.changes)
        effect.peak =
            std::max(effect.peak, std::abs(sculpt_distance_of(c.after) -
                                           sculpt_distance_of(c.before)));
    effect.peak *= volume_.voxel_size();
    last_effect_ = effect;
}
Vec3 SculptSession::surface_normal(Vec3 p) const {
    return frame_.world_vector(grid_normal(frame_.local_point(p), open_));
}
Vec3 SculptSession::grid_normal(Vec3 p, bool original) const {
    const float h = volume_.voxel_size() * 0.5F;
    const float gx = sample({p.x + h, p.y, p.z}, original) -
                     sample({p.x - h, p.y, p.z}, original);
    const float gy = sample({p.x, p.y + h, p.z}, original) -
                     sample({p.x, p.y - h, p.z}, original);
    const float gz = sample({p.x, p.y, p.z + h}, original) -
                     sample({p.x, p.y, p.z - h}, original);
    const float len = std::sqrt(gx * gx + gy * gy + gz * gz);
    if (!(len > 0.F))
        return {0.F, 1.F, 0.F};
    return {-gx / len, -gy / len, -gz / len}; // density rises inward
}
void SculptSession::merge_into_stroke(const SculptTransaction &tx) {
    auto &index = stroke_index_;
    for (const auto &change : tx.changes) {
        const auto [slot, fresh] = index.intern(
            change.cell, static_cast<std::uint32_t>(stroke_.size()));
        if (fresh)
            stroke_.push_back(change);
        else
            stroke_[slot].after = change.after;
    }
}
namespace {
// Every combination of the brush's enabled mirror axes (1 x, 2 y, 4 z), the
// unmirrored copy first.
std::vector<unsigned> mirror_copies(const SculptBrush *symmetry) {
    const unsigned enabled = symmetry == nullptr
                                 ? 0U
                                 : (symmetry->symmetry_x ? 1U : 0U) |
                                       (symmetry->symmetry_y ? 2U : 0U) |
                                       (symmetry->symmetry_z ? 4U : 0U);
    std::vector<unsigned> out;
    for (unsigned bits = 0; bits < 8U; ++bits)
        if ((bits & ~enabled) == 0U)
            out.push_back(bits);
    return out;
}
// Folds `next` into `into`: a cell keeps its first before and last after.
void merge_changes(SculptTransaction &into, const SculptTransaction &next) {
    if (into.changes.empty()) {
        into = next;
        return;
    }
    std::map<VoxelCoord, std::size_t> at;
    for (std::size_t i = 0; i < into.changes.size(); ++i)
        at.emplace(into.changes[i].cell, i);
    for (const auto &change : next.changes)
        if (const auto it = at.find(change.cell); it != at.end())
            into.changes[it->second].after = change.after;
        else {
            at.emplace(change.cell, into.changes.size());
            into.changes.push_back(change);
        }
}
} // namespace

SculptTransaction SculptSession::write_stamp(const ShapeStamp &placed,
                                             const SculptBrush *mirrored) {
    ShapeStamp stamp = placed;
    stamp.center = frame_.local_point(placed.center);
    stamp.axis_x = frame_.local_vector(placed.axis_x);
    stamp.axis_y = frame_.local_vector(placed.axis_y);
    stamp.axis_z = frame_.local_vector(placed.axis_z);
    std::optional<SculptBrush> local;
    if (mirrored != nullptr)
        local = local_brush(*mirrored);
    const SculptBrush *symmetry = local ? &*local : nullptr;
    SculptTransaction combined;
    try {
        for (const unsigned bits : mirror_copies(symmetry)) {
            ShapeStamp copy = stamp;
            if (bits != 0U) {
                const auto &frame = symmetry->symmetry_frame;
                copy.center = frame.mirror_point(stamp.center, bits);
                copy.axis_x = frame.mirror_vector(stamp.axis_x, bits);
                copy.axis_y = frame.mirror_vector(stamp.axis_y, bits);
                copy.axis_z = frame.mirror_vector(stamp.axis_z, bits);
            }
            merge_changes(combined, apply_stamp(volume_, copy));
        }
    } catch (...) {
        apply(combined, false);
        throw;
    }
    return combined;
}
bool SculptSession::stamp_in_stroke(const ShapeStamp &placed,
                                    const SculptBrush *mirrored) {
    if (!open_)
        return false;
    auto tx = write_stamp(placed, mirrored);
    apply_mask(tx);
    carry_clay(tx);
    merge_into_stroke(tx);
    shed_relief(tx, stroke_relief_);
    note_effect(tx);
    if (!tx.changes.empty())
        ++revision_;
    return !tx.changes.empty();
}
bool SculptSession::stamp_preview(const ShapeStamp &placed,
                                  const SculptBrush *mirrored) {
    if (open_)
        return false;
    if (stamp_) {
        apply_material(stamp_material_, false);
        stamp_material_.clear();
        apply(*stamp_, false);
        stamp_.reset();
    }
    stamp_ = write_stamp(placed, mirrored);
    apply_mask(*stamp_);
    stroke_material_.clear();
    stroke_material_index_.clear();
    carry_clay(*stamp_);
    stamp_material_ = std::move(stroke_material_);
    stroke_material_.clear();
    stroke_material_index_.clear();
    note_effect(*stamp_);
    ++revision_;
    return !stamp_->changes.empty();
}
bool SculptSession::height_stamp_preview(Vec3 at, SculptBrush brush,
                                         float pressure) {
    if (open_ || !std::isfinite(at.x) || !std::isfinite(at.y) ||
        !std::isfinite(at.z))
        return false;
    if (stamp_) {
        apply_material(stamp_material_, false);
        stamp_material_.clear();
        apply(*stamp_, false);
        stamp_.reset();
    }
    at = frame_.local_point(at);
    brush = local_brush(brush);
    refresh_screen();
    brush.mode = SculptBrushMode::height_stamp;
    brush.radius = std::clamp(brush.radius, brush_min(), brush_max());
    brush.strength = std::clamp(brush.strength, 0.01F, 1.0F);
    brush.spacing = std::clamp(brush.spacing, 0.01F, kSculptMaxSpacing);
    brush.alpha.follow_stroke = false;
    const SculptSample sample{
        at, std::clamp(std::isfinite(pressure) ? pressure : 1.0F, 0.0F, 1.0F)};
    stamp_ = apply_sculpt_stroke(volume_, std::span(&sample, 1), brush,
                                 stencil_, screen_);
    apply_mask(*stamp_);
    stroke_material_.clear();
    stroke_material_index_.clear();
    carry_clay(*stamp_);
    stamp_material_ = std::move(stroke_material_);
    stroke_material_.clear();
    stroke_material_index_.clear();
    note_effect(*stamp_);
    ++revision_;
    return !stamp_->changes.empty();
}
bool SculptSession::stamp_commit() {
    if (!stamp_)
        return false;
    auto tx = std::move(*stamp_);
    stamp_.reset();
    if (tx.changes.empty())
        return false;
    // The relief the stamp's clay moved off, cleared in the same record.
    ReliefRecord shed;
    shed_relief(tx, shed);
    push_record(std::move(tx), std::move(stamp_material_),
                shed.changes(relief_));
    stamp_material_.clear();
    return true;
}
void SculptSession::stamp_cancel() {
    if (!stamp_)
        return;
    apply_material(stamp_material_, false);
    stamp_material_.clear();
    apply(*stamp_, false);
    stamp_.reset();
}
float SculptSession::tube_radius(Vec3 point, float radius,
                                 float pressure) const {
    if (!std::isfinite(radius) || !(radius > 0.F) || !std::isfinite(point.x) ||
        !std::isfinite(point.y) || !std::isfinite(point.z))
        return 0.F;
    point = frame_.local_point(point);
    // Pressure reaches all the way down, to the thinnest brush the voxels
    // resolve: lifting the pen draws the tube out to a point.
    float r = std::max(
        brush_min(),
        std::clamp(radius, brush_min(), brush_max()) *
            std::clamp(std::isfinite(pressure) ? pressure : 1.F, 0.F, 1.F));
    if (open_ && tube_last_) {
        const auto &[from, previous_radius] = *tube_last_;
        const float travel =
            std::hypot(point.x - from.x, point.y - from.y, point.z - from.z);
        // Swelling stays gradual, so a jittery pen does not leave beads. A
        // tip narrows at half the distance it moves: a 60 degree point. Any
        // faster and each end sphere would sit inside the last, so the tip
        // would never get out of the cap it is meant to replace.
        r = std::clamp(r, previous_radius - 0.5F * travel,
                       previous_radius + 0.35F * travel);
    }
    return r;
}
bool SculptSession::tube_to(Vec3 at, float radius, bool subtract,
                            float pressure, const SculptBrush *mirrored) {
    if (!open_)
        return false;
    // tube_radius takes the world point; the rest works in the grid.
    const float r = tube_radius(at, radius, pressure);
    const Vec3 point = frame_.local_point(at);
    std::optional<SculptBrush> local;
    if (mirrored != nullptr)
        local = local_brush(*mirrored);
    const SculptBrush *symmetry = local ? &*local : nullptr;
    if (!(r > 0.F))
        return false;
    const auto from = tube_last_.value_or(std::pair{point, r});
    // Short hops only cost time: the capsule they add is already inside the
    // tube.
    const float dx = point.x - from.first.x, dy = point.y - from.first.y,
                dz = point.z - from.first.z;
    if (tube_last_ && dx * dx + dy * dy + dz * dz < 0.04F * r * r)
        return false;
    SculptTransaction tx;
    // A fillet about a third of the tube's radius, within what the band
    // holds; thin tubes keep at least a voxel of it.
    const float voxel = volume_.voxel_size();
    tube_blend_.fillet = std::clamp(0.35F * r / voxel, 1.F, 2.5F);
    // Set each time: a session may have moved since the last segment.
    tube_blend_.before = [this](VoxelCoord cell) -> std::optional<float> {
        const auto *change = stroke_change(cell);
        return change ? std::optional<float>(change->before) : std::nullopt;
    };
    for (const unsigned bits : mirror_copies(symmetry)) {
        const auto *frame = bits != 0U ? &symmetry->symmetry_frame : nullptr;
        merge_changes(
            tx, apply_tube(volume_,
                           frame ? frame->mirror_point(from.first, bits)
                                 : from.first,
                           from.second,
                           frame ? frame->mirror_point(point, bits) : point, r,
                           subtract, &tube_blend_));
    }
    apply_mask(tx);
    carry_clay(tx);
    tube_last_ = std::pair{point, r};
    merge_into_stroke(tx);
    shed_relief(tx, stroke_relief_);
    note_effect(tx);
    if (!tx.changes.empty())
        ++revision_;
    return !tx.changes.empty();
}
bool SculptSession::grab_begin(Vec3 anchor, float radius,
                               const SculptBrush *symmetry) {
    if (!open_ || !std::isfinite(anchor.x) || !std::isfinite(anchor.y) ||
        !std::isfinite(anchor.z) || !(radius > 0.F))
        return false;
    Grab grab;
    grab.anchor = frame_.local_point(anchor);
    grab.radius = std::clamp(radius, brush_min(), brush_max());
    if (symmetry != nullptr) {
        const auto local = local_brush(*symmetry);
        grab.frame = local.symmetry_frame;
        grab.bits = mirror_copies(&local);
    } else {
        grab.bits = {0U};
    }
    grab_ = std::move(grab);
    return true;
}

namespace {
// One mirror copy of a grab: where it took hold and how far it pulls.
struct GrabCopy {
    Vec3 anchor{}, pull{};
};
float grab_weight(Vec3 p, Vec3 centre, float radius) noexcept {
    const float dx = p.x - centre.x, dy = p.y - centre.y, dz = p.z - centre.z;
    const float r2 = dx * dx + dy * dy + dz * dz;
    if (r2 >= radius * radius)
        return 0.F;
    const float t = 1.F - std::sqrt(r2) / radius;
    return t * t * (3.F - 2.F * t);
}
// Distance from p to the segment a..a+d.
float segment_distance(Vec3 p, Vec3 a, Vec3 d) noexcept {
    const float dd = d.x * d.x + d.y * d.y + d.z * d.z;
    float t = 0.F;
    if (dd > 0.F)
        t = std::clamp(
            ((p.x - a.x) * d.x + (p.y - a.y) * d.y + (p.z - a.z) * d.z) / dd,
            0.F, 1.F);
    const float x = p.x - (a.x + d.x * t), y = p.y - (a.y + d.y * t),
                z = p.z - (a.z + d.z * t);
    return std::sqrt(x * x + y * y + z * z);
}
} // namespace

bool SculptSession::grab_to(Vec3 at) {
    if (!open_ || !grab_ || !std::isfinite(at.x) || !std::isfinite(at.y) ||
        !std::isfinite(at.z))
        return false;
    auto &grab = *grab_;
    const float radius = grab.radius;
    const float voxel = volume_.voxel_size();
    const Vec3 target = frame_.local_point(at);
    Vec3 pull{target.x - grab.anchor.x, target.y - grab.anchor.y,
              target.z - grab.anchor.z};
    const float length =
        std::sqrt(pull.x * pull.x + pull.y * pull.y + pull.z * pull.z);
    if (length > kGrabReach * radius) {
        const float k = kGrabReach * radius / length;
        pull = {pull.x * k, pull.y * k, pull.z * k};
    }
    // Each step pulls at most 0.4 radii, where the smoothstep's steepest
    // slope (1.5 / radius) leaves the step's inverse a contraction: one
    // source point per cell, found by fixed-point iteration.
    const int steps = std::max(
        1, static_cast<int>(std::ceil(std::min(length, kGrabReach * radius) /
                                      (0.4F * radius))));
    std::vector<GrabCopy> copies;
    for (const unsigned bits : grab.bits) {
        GrabCopy copy{grab.frame.mirror_point(grab.anchor, bits),
                      grab.frame.mirror_vector(pull, bits)};
        // A copy that lands on another (an anchor on the mirror plane,
        // pulled along it) would pull twice.
        const bool twin = std::ranges::any_of(copies, [&](const GrabCopy &c) {
            const auto near = [](Vec3 a, Vec3 b) {
                return std::abs(a.x - b.x) + std::abs(a.y - b.y) +
                           std::abs(a.z - b.z) <
                       1e-5F;
            };
            return near(c.anchor, copy.anchor) && near(c.pull, copy.pull);
        });
        if (!twin)
            copies.push_back(copy);
    }
    // The cells this pull reaches, and every cell an earlier pull wrote.
    const auto cell_floor = [voxel](float v) {
        return static_cast<std::int32_t>(std::floor(v / voxel)) - 2;
    };
    const auto cell_ceil = [voxel](float v) {
        return static_cast<std::int32_t>(std::ceil(v / voxel)) + 2;
    };
    VoxelCoord lo{std::numeric_limits<std::int32_t>::max(),
                  std::numeric_limits<std::int32_t>::max(),
                  std::numeric_limits<std::int32_t>::max()};
    VoxelCoord hi{std::numeric_limits<std::int32_t>::min(),
                  std::numeric_limits<std::int32_t>::min(),
                  std::numeric_limits<std::int32_t>::min()};
    for (const auto &c : copies) {
        const Vec3 end{c.anchor.x + c.pull.x, c.anchor.y + c.pull.y,
                       c.anchor.z + c.pull.z};
        lo.x =
            std::min(lo.x, cell_floor(std::min(c.anchor.x, end.x) - radius));
        lo.y =
            std::min(lo.y, cell_floor(std::min(c.anchor.y, end.y) - radius));
        lo.z =
            std::min(lo.z, cell_floor(std::min(c.anchor.z, end.z) - radius));
        hi.x = std::max(hi.x, cell_ceil(std::max(c.anchor.x, end.x) + radius));
        hi.y = std::max(hi.y, cell_ceil(std::max(c.anchor.y, end.y) + radius));
        hi.z = std::max(hi.z, cell_ceil(std::max(c.anchor.z, end.z) + radius));
    }
    if (grab.written) {
        lo = {std::min(lo.x, grab.lo.x), std::min(lo.y, grab.lo.y),
              std::min(lo.z, grab.lo.z)};
        hi = {std::max(hi.x, grab.hi.x), std::max(hi.y, grab.hi.y),
              std::max(hi.z, grab.hi.z)};
    }
    const int nx = hi.x - lo.x + 1, ny = hi.y - lo.y + 1, nz = hi.z - lo.z + 1;
    constexpr std::size_t kGrabCellLimit = 24'000'000;
    if (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) *
            static_cast<std::size_t>(nz) >
        kGrabCellLimit)
        return false;
    // The field now, and as it was before the stroke, over the box.
    std::vector<float> now;
    volume_.gather(lo, nx, ny, nz, now);
    std::vector<float> before = now;
    const auto index = [&](std::int32_t x, std::int32_t y, std::int32_t z) {
        return static_cast<std::size_t>(x - lo.x) +
               static_cast<std::size_t>(nx) *
                   (static_cast<std::size_t>(y - lo.y) +
                    static_cast<std::size_t>(ny) *
                        static_cast<std::size_t>(z - lo.z));
    };
    const auto inside = [&](VoxelCoord c) {
        return c.x >= lo.x && c.y >= lo.y && c.z >= lo.z && c.x <= hi.x &&
               c.y <= hi.y && c.z <= hi.z;
    };
    for (const auto &change : stroke_)
        if (inside(change.cell))
            before[index(change.cell.x, change.cell.y, change.cell.z)] =
                change.before;
    const auto original = [&](VoxelCoord c) {
        return inside(c) ? before[index(c.x, c.y, c.z)]
                         : (stroke_change(c) ? stroke_change(c)->before
                                             : volume_.density(c));
    };
    const auto trilinear = [&](Vec3 p) {
        const float ux = p.x / voxel - 0.5F, uy = p.y / voxel - 0.5F,
                    uz = p.z / voxel - 0.5F;
        const float fx = std::floor(ux), fy = std::floor(uy),
                    fz = std::floor(uz);
        const auto ix = static_cast<std::int32_t>(fx),
                   iy = static_cast<std::int32_t>(fy),
                   iz = static_cast<std::int32_t>(fz);
        const float tx = ux - fx, ty = uy - fy, tz = uz - fz;
        float out = 0.F;
        // The box holds every source with two cells to spare; reading it
        // directly skips the bounds test per corner.
        if (ix >= lo.x && iy >= lo.y && iz >= lo.z && ix < hi.x && iy < hi.y &&
            iz < hi.z) {
            const std::size_t cell = index(ix, iy, iz);
            const std::size_t sy = static_cast<std::size_t>(nx),
                              sz = sy * static_cast<std::size_t>(ny);
            const float c00 = std::lerp(before[cell], before[cell + 1], tx);
            const float c10 =
                std::lerp(before[cell + sy], before[cell + sy + 1], tx);
            const float c01 =
                std::lerp(before[cell + sz], before[cell + sz + 1], tx);
            const float c11 = std::lerp(before[cell + sy + sz],
                                        before[cell + sy + sz + 1], tx);
            return std::lerp(std::lerp(c00, c10, ty), std::lerp(c01, c11, ty),
                             tz);
        }
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx)
                    out += original({ix + dx, iy + dy, iz + dz}) *
                           (dx ? tx : 1.F - tx) * (dy ? ty : 1.F - ty) *
                           (dz ? tz : 1.F - tz);
        return out;
    };
    const float inv_steps = 1.F / static_cast<float>(steps);
    const float reach_step =
        radius + std::min(length, kGrabReach * radius) * inv_steps;
    // Where the clay now at `p` came from: the steps' inverses, last first.
    const auto source = [&](Vec3 p) {
        Vec3 x = p;
        for (int s = steps; s >= 1; --s) {
            const float from = static_cast<float>(s - 1) * inv_steps;
            const auto shift = [&](Vec3 q) {
                Vec3 u{};
                for (const auto &c : copies) {
                    const Vec3 centre{c.anchor.x + c.pull.x * from,
                                      c.anchor.y + c.pull.y * from,
                                      c.anchor.z + c.pull.z * from};
                    const float w = grab_weight(q, centre, radius) * inv_steps;
                    u = {u.x + c.pull.x * w, u.y + c.pull.y * w,
                         u.z + c.pull.z * w};
                }
                return u;
            };
            // A step moves nothing further than a radius and its own
            // length from where it pulls.
            bool near = false;
            for (const auto &c : copies) {
                const Vec3 centre{c.anchor.x + c.pull.x * from,
                                  c.anchor.y + c.pull.y * from,
                                  c.anchor.z + c.pull.z * from};
                const float dx = x.x - centre.x, dy = x.y - centre.y,
                            dz = x.z - centre.z;
                near = near ||
                       dx * dx + dy * dy + dz * dz < reach_step * reach_step;
            }
            if (!near)
                continue;
            // Solve x + u(x) = y by Newton's method: the step's Jacobian is
            // the identity plus each copy's pull times its weight's
            // gradient, so three iterations land within a hundredth of a
            // voxel where a fixed-point iteration contracting by 0.6 a time
            // needed twenty.
            const Vec3 y = x;
            x = {y.x - shift(y).x, y.y - shift(y).y, y.z - shift(y).z};
            for (int i = 0; i < 4; ++i) {
                Vec3 u{};
                // J = I + sum(pull * grad w^T) / steps. One copy at a point
                // (nearly always) makes it rank one, inverted in closed form
                // (Sherman-Morrison); more fall back to Cramer's rule.
                std::array<float, 9> j{1.F, 0.F, 0.F, 0.F, 1.F,
                                       0.F, 0.F, 0.F, 1.F};
                int active = 0;
                Vec3 one_a{}, one_g{};
                for (const auto &c : copies) {
                    const Vec3 centre{c.anchor.x + c.pull.x * from,
                                      c.anchor.y + c.pull.y * from,
                                      c.anchor.z + c.pull.z * from};
                    const Vec3 off{x.x - centre.x, x.y - centre.y,
                                   x.z - centre.z};
                    const float rho2 =
                        off.x * off.x + off.y * off.y + off.z * off.z;
                    if (rho2 >= radius * radius)
                        continue;
                    const float rho = std::sqrt(rho2);
                    const float t = 1.F - rho / radius;
                    const float w = t * t * (3.F - 2.F * t) * inv_steps;
                    u = {u.x + c.pull.x * w, u.y + c.pull.y * w,
                         u.z + c.pull.z * w};
                    if (rho < 1e-12F)
                        continue;
                    // dw/drho = -6 t (1 - t) / radius, along off / rho.
                    const float g =
                        -6.F * t * (1.F - t) / radius / rho * inv_steps;
                    const Vec3 grad{off.x * g, off.y * g, off.z * g};
                    ++active;
                    one_a = c.pull;
                    one_g = grad;
                    const std::array<float, 3> a{c.pull.x, c.pull.y, c.pull.z};
                    const std::array<float, 3> b{grad.x, grad.y, grad.z};
                    for (int r = 0; r < 3; ++r)
                        for (int q = 0; q < 3; ++q)
                            j[static_cast<std::size_t>(r * 3 + q)] +=
                                a[static_cast<std::size_t>(r)] *
                                b[static_cast<std::size_t>(q)];
                }
                const Vec3 res{x.x + u.x - y.x, x.y + u.y - y.y,
                               x.z + u.z - y.z};
                Vec3 dx = res;
                if (active == 1) {
                    const float denom = 1.F + one_g.x * one_a.x +
                                        one_g.y * one_a.y + one_g.z * one_a.z;
                    if (!(std::abs(denom) > 1e-6F))
                        break;
                    const float k =
                        (one_g.x * res.x + one_g.y * res.y + one_g.z * res.z) /
                        denom;
                    dx = {res.x - one_a.x * k, res.y - one_a.y * k,
                          res.z - one_a.z * k};
                } else if (active > 1) {
                    const float det = j[0] * (j[4] * j[8] - j[5] * j[7]) -
                                      j[1] * (j[3] * j[8] - j[5] * j[6]) +
                                      j[2] * (j[3] * j[7] - j[4] * j[6]);
                    if (!(std::abs(det) > 1e-6F))
                        break;
                    const auto solve = [&](int col) {
                        std::array<float, 9> m = j;
                        m[static_cast<std::size_t>(col)] = res.x;
                        m[static_cast<std::size_t>(3 + col)] = res.y;
                        m[static_cast<std::size_t>(6 + col)] = res.z;
                        return (m[0] * (m[4] * m[8] - m[5] * m[7]) -
                                m[1] * (m[3] * m[8] - m[5] * m[6]) +
                                m[2] * (m[3] * m[7] - m[4] * m[6])) /
                               det;
                    };
                    dx = {solve(0), solve(1), solve(2)};
                }
                x = {x.x - dx.x, x.y - dx.y, x.z - dx.z};
                if (std::abs(dx.x) + std::abs(dx.y) + std::abs(dx.z) <
                    1e-3F * voxel)
                    break;
            }
        }
        return x;
    };
    const bool painted = !material_.empty() || !stroke_material_.empty();
    const auto reached = [&](Vec3 p, float margin) {
        for (const auto &c : copies)
            if (segment_distance(p, c.anchor, c.pull) < radius + margin)
                return true;
        return false;
    };
    // The pull-back is smooth over the radius, so it is found exactly on a
    // lattice every few cells and interpolated between: a cell costs
    // eight lattice reads instead of a fixed-point solve per step.
    // Nodes sit at whole multiples of kStride in the grid, not off the
    // box, so a pull reads the same lattice whatever box earlier pulls left:
    // the result still depends only on where the pointer is.
    // A sixth of the radius apart, up to four cells: small grabs are solved
    // at every cell.
    const int kStride =
        std::clamp(static_cast<int>(radius / voxel / 6.F), 1, 4);
    const auto stride = static_cast<float>(kStride);
    const auto snap = [kStride](std::int32_t v) {
        return (v >= 0 ? v / kStride : -((-v + kStride - 1) / kStride)) *
               kStride;
    };
    const VoxelCoord base{snap(lo.x), snap(lo.y), snap(lo.z)};
    const int lx = (hi.x - base.x) / kStride + 2,
              ly = (hi.y - base.y) / kStride + 2,
              lz = (hi.z - base.z) / kStride + 2;
    std::vector<Vec3> lattice(static_cast<std::size_t>(lx) *
                              static_cast<std::size_t>(ly) *
                              static_cast<std::size_t>(lz));
    const auto lattice_at = [&](int i, int j, int k) -> Vec3 & {
        return lattice[static_cast<std::size_t>(i) +
                       static_cast<std::size_t>(lx) *
                           (static_cast<std::size_t>(j) +
                            static_cast<std::size_t>(ly) *
                                static_cast<std::size_t>(k))];
    };
    const float lattice_margin = 2.F * stride * voxel;
    detail::parallel_for(
        static_cast<std::size_t>(lz), 1,
        [&](std::size_t k_begin, std::size_t k_end) {
            for (auto k = static_cast<int>(k_begin);
                 k < static_cast<int>(k_end); ++k)
                for (int j = 0; j < ly; ++j)
                    for (int i = 0; i < lx; ++i) {
                        const Vec3 p{
                            (static_cast<float>(base.x + i * kStride) + 0.5F) *
                                voxel,
                            (static_cast<float>(base.y + j * kStride) + 0.5F) *
                                voxel,
                            (static_cast<float>(base.z + k * kStride) + 0.5F) *
                                voxel};
                        Vec3 back{};
                        if (reached(p, lattice_margin)) {
                            const Vec3 from = source(p);
                            back = {from.x - p.x, from.y - p.y, from.z - p.z};
                        }
                        lattice_at(i, j, k) = back;
                    }
        });
    // How far linear reads of the lattice stray inside each of its cells:
    // an exact solve at the cell's centre against the mean of its corners,
    // which is where a smooth field's interpolation error peaks.
    std::vector<float> bend(lattice.size(), 0.F);
    // Each 8^3 brick of the box as the clay was before the stroke: all air
    // (0), all clay (1) or mixed (2). A lattice cell whose clay all comes
    // from bricks of one kind takes that value whole, with no per-cell read.
    const auto brick_of = [](std::int32_t v) {
        return v >= 0 ? v / 8 : -((-v + 7) / 8);
    };
    const VoxelCoord blo{brick_of(lo.x), brick_of(lo.y), brick_of(lo.z)};
    const VoxelCoord bhi{brick_of(hi.x), brick_of(hi.y), brick_of(hi.z)};
    const int bnx = bhi.x - blo.x + 1, bny = bhi.y - blo.y + 1,
              bnz = bhi.z - blo.z + 1;
    std::vector<std::uint8_t> kinds(static_cast<std::size_t>(bnx) *
                                        static_cast<std::size_t>(bny) *
                                        static_cast<std::size_t>(bnz),
                                    2);
    detail::parallel_for(
        static_cast<std::size_t>(bnz), 1,
        [&](std::size_t z_begin, std::size_t z_end) {
            for (auto bz = static_cast<int>(z_begin);
                 bz < static_cast<int>(z_end); ++bz)
                for (int by = 0; by < bny; ++by)
                    for (int bx = 0; bx < bnx; ++bx) {
                        const VoxelCoord c0{(blo.x + bx) * 8, (blo.y + by) * 8,
                                            (blo.z + bz) * 8};
                        // A brick the box only partly covers stays mixed.
                        if (c0.x < lo.x || c0.y < lo.y || c0.z < lo.z ||
                            c0.x + 7 > hi.x || c0.y + 7 > hi.y ||
                            c0.z + 7 > hi.z)
                            continue;
                        const float first = before[index(c0.x, c0.y, c0.z)];
                        if (first != 0.F && first != 1.F)
                            continue;
                        bool same = true;
                        for (int z = 0; z < 8 && same; ++z)
                            for (int y = 0; y < 8 && same; ++y) {
                                const std::size_t row =
                                    index(c0.x, c0.y + y, c0.z + z);
                                for (int x = 0; x < 8; ++x)
                                    same =
                                        same &&
                                        before[row + static_cast<std::size_t>(
                                                         x)] == first;
                            }
                        if (same)
                            kinds[static_cast<std::size_t>(bx) +
                                  static_cast<std::size_t>(bnx) *
                                      (static_cast<std::size_t>(by) +
                                       static_cast<std::size_t>(bny) *
                                           static_cast<std::size_t>(bz))] =
                                first == 1.F ? 1 : 0;
                    }
        });
    // -1: read per cell; 0 or 1: the whole lattice cell takes that value.
    std::vector<std::int8_t> uniform(lattice.size(), -1);
    if (kStride > 1)
        detail::parallel_for(
            static_cast<std::size_t>(lz - 1), 1,
            [&](std::size_t k_begin, std::size_t k_end) {
                for (auto k = static_cast<int>(k_begin);
                     k < static_cast<int>(k_end); ++k)
                    for (int j = 0; j + 1 < ly; ++j)
                        for (int i = 0; i + 1 < lx; ++i) {
                            const float half = 0.5F * stride;
                            const Vec3 p{
                                (static_cast<float>(base.x + i * kStride) +
                                 0.5F + half) *
                                    voxel,
                                (static_cast<float>(base.y + j * kStride) +
                                 0.5F + half) *
                                    voxel,
                                (static_cast<float>(base.z + k * kStride) +
                                 0.5F + half) *
                                    voxel};
                            if (!reached(p, lattice_margin))
                                continue;
                            Vec3 mean{};
                            for (int c = 0; c < 8; ++c) {
                                const Vec3 &b =
                                    lattice_at(i + (c & 1), j + ((c >> 1) & 1),
                                               k + ((c >> 2) & 1));
                                mean = {mean.x + b.x * 0.125F,
                                        mean.y + b.y * 0.125F,
                                        mean.z + b.z * 0.125F};
                            }
                            const Vec3 exact = source(p);
                            const std::size_t cell =
                                static_cast<std::size_t>(i) +
                                static_cast<std::size_t>(lx) *
                                    (static_cast<std::size_t>(j) +
                                     static_cast<std::size_t>(ly) *
                                         static_cast<std::size_t>(k));
                            const float err =
                                std::max({std::abs(exact.x - p.x - mean.x),
                                          std::abs(exact.y - p.y - mean.y),
                                          std::abs(exact.z - p.z - mean.z)});
                            bend[cell] = err;
                            // Where this lattice cell's clay comes from:
                            // its corners' sources, padded by the lattice's
                            // error and the trilinear reach of a cell.
                            Vec3 a{std::numeric_limits<float>::max(),
                                   std::numeric_limits<float>::max(),
                                   std::numeric_limits<float>::max()};
                            Vec3 b{-a.x, -a.y, -a.z};
                            for (int c = 0; c < 8; ++c) {
                                const int ci = i + (c & 1),
                                          cj = j + ((c >> 1) & 1),
                                          ck = k + ((c >> 2) & 1);
                                const Vec3 &back = lattice_at(ci, cj, ck);
                                const Vec3 q{(static_cast<float>(
                                                  base.x + ci * kStride) +
                                              0.5F) * voxel +
                                                 back.x,
                                             (static_cast<float>(
                                                  base.y + cj * kStride) +
                                              0.5F) * voxel +
                                                 back.y,
                                             (static_cast<float>(
                                                  base.z + ck * kStride) +
                                              0.5F) * voxel +
                                                 back.z};
                                a = {std::min(a.x, q.x), std::min(a.y, q.y),
                                     std::min(a.z, q.z)};
                                b = {std::max(b.x, q.x), std::max(b.y, q.y),
                                     std::max(b.z, q.z)};
                            }
                            const float pad = 2.F * err + 2.F * voxel;
                            const auto cell_of = [voxel](float v) {
                                return static_cast<std::int32_t>(
                                    std::floor(v / voxel));
                            };
                            const VoxelCoord c0{cell_of(a.x - pad),
                                                cell_of(a.y - pad),
                                                cell_of(a.z - pad)};
                            const VoxelCoord c1{cell_of(b.x + pad),
                                                cell_of(b.y + pad),
                                                cell_of(b.z + pad)};
                            if (c0.x < lo.x || c0.y < lo.y || c0.z < lo.z ||
                                c1.x > hi.x || c1.y > hi.y || c1.z > hi.z)
                                continue;
                            int kind = -1;
                            for (auto bz = brick_of(c0.z);
                                 bz <= brick_of(c1.z) && kind != 2; ++bz)
                                for (auto by = brick_of(c0.y);
                                     by <= brick_of(c1.y) && kind != 2; ++by)
                                    for (auto bx = brick_of(c0.x);
                                         bx <= brick_of(c1.x) && kind != 2;
                                         ++bx) {
                                        const int here = kinds
                                            [static_cast<std::size_t>(bx -
                                                                      blo.x) +
                                             static_cast<std::size_t>(bnx) *
                                                 (static_cast<std::size_t>(
                                                      by - blo.y) +
                                                  static_cast<std::size_t>(
                                                      bny) *
                                                      static_cast<std::size_t>(
                                                          bz - blo.z))];
                                        kind = kind == -1 || kind == here
                                                   ? here
                                                   : 2;
                                    }
                            if (kind == 0 || kind == 1)
                                uniform[cell] = static_cast<std::int8_t>(kind);
                        }
            });
    std::vector<std::vector<VoxelChange>> slab_changes(
        static_cast<std::size_t>(nz));
    std::vector<std::vector<VoxelPbrChange>> slab_paint(
        static_cast<std::size_t>(nz));
    detail::parallel_for(
        static_cast<std::size_t>(nz), 1,
        [&](std::size_t z_begin, std::size_t z_end) {
            for (auto zi = z_begin; zi < z_end; ++zi) {
                const auto z = lo.z + static_cast<std::int32_t>(zi);
                const int k = (z - base.z) / kStride;
                const float tz =
                    static_cast<float>((z - base.z) % kStride) / stride;
                for (auto y = lo.y; y <= hi.y; ++y) {
                    const int j = (y - base.y) / kStride;
                    const float ty =
                        static_cast<float>((y - base.y) % kStride) / stride;
                    for (auto x = lo.x; x <= hi.x; ++x) {
                        const Vec3 p{(static_cast<float>(x) + 0.5F) * voxel,
                                     (static_cast<float>(y) + 0.5F) * voxel,
                                     (static_cast<float>(z) + 0.5F) * voxel};
                        const auto at_cell = index(x, y, z);
                        Vec3 from = p;
                        // A whole lattice cell of clay or air: its value,
                        // with nothing read per cell.
                        float whole = -1.F;
                        if (reached(p, 0.F)) {
                            const int i = (x - base.x) / kStride;
                            const std::size_t node =
                                static_cast<std::size_t>(i) +
                                static_cast<std::size_t>(lx) *
                                    (static_cast<std::size_t>(j) +
                                     static_cast<std::size_t>(ly) *
                                         static_cast<std::size_t>(k));
                            if (uniform[node] >= 0 && !painted) {
                                whole = static_cast<float>(uniform[node]);
                            } else {
                                const float tx = static_cast<float>(
                                                     (x - base.x) % kStride) /
                                                 stride;
                                Vec3 back{};
                                for (int c = 0; c < 8; ++c) {
                                    const int di = c & 1, dj = (c >> 1) & 1,
                                              dk = (c >> 2) & 1;
                                    const Vec3 &b =
                                        lattice_at(i + di, j + dj, k + dk);
                                    const float w = (di ? tx : 1.F - tx) *
                                                    (dj ? ty : 1.F - ty) *
                                                    (dk ? tz : 1.F - tz);
                                    back = {back.x + b.x * w, back.y + b.y * w,
                                            back.z + b.z * w};
                                }
                                // The lattice is exact at its nodes and off
                                // by up to its measured bend between them.
                                // Clay deep inside or air far out reads
                                // exactly 1 or 0 for kSculptBand voxels round
                                // it, so a read there within two voxels of
                                // the truth is the truth; the surface's
                                // shell, and wherever the pull bends the
                                // lattice, are solved exactly, or the
                                // stretched surface facets.
                                const float error = bend[node];
                                bool settled = kStride == 1 ||
                                               error < 0.1F * voxel ||
                                               uniform[node] >= 0;
                                if (!settled && error < 2.F * voxel) {
                                    const float v =
                                        trilinear({p.x + back.x, p.y + back.y,
                                                   p.z + back.z});
                                    settled = v == 0.F || v == 1.F;
                                }
                                if (!settled) {
                                    const Vec3 exact = source(p);
                                    back = {exact.x - p.x, exact.y - p.y,
                                            exact.z - p.z};
                                }
                                from = {p.x + back.x, p.y + back.y,
                                        p.z + back.z};
                            }
                        }
                        // Clay nothing pulled keeps its own value exactly.
                        const bool moved =
                            from.x != p.x || from.y != p.y || from.z != p.z;
                        const float value = whole >= 0.F ? whole
                                            : moved      ? trilinear(from)
                                                         : before[at_cell];
                        if (value != now[at_cell])
                            slab_changes[zi].push_back(
                                {{x, y, z}, now[at_cell], value});
                        if (!painted || (value == 0.F && now[at_cell] == 0.F))
                            continue;
                        // Paint goes with the clay: the cell takes what was
                        // painted where its clay came from.
                        const VoxelCoord cell{x, y, z};
                        const VoxelCoord src{static_cast<std::int32_t>(
                                                 std::floor(from.x / voxel)),
                                             static_cast<std::int32_t>(
                                                 std::floor(from.y / voxel)),
                                             static_cast<std::int32_t>(
                                                 std::floor(from.z / voxel))};
                        const VoxelPbr *was = nullptr;
                        if (const auto it = stroke_material_index_.find(src);
                            it != stroke_material_index_.end()) {
                            const auto &first = stroke_material_[it->second];
                            was = first.had_before ? &first.before : nullptr;
                        } else {
                            was = material_.sample(src);
                        }
                        const VoxelPbr *current = material_.sample(cell);
                        if (was == nullptr && current == nullptr)
                            continue;
                        const VoxelPbr after = was ? *was : base_material_;
                        if (current != nullptr && *current == after)
                            continue;
                        slab_paint[zi].push_back(
                            {cell, current ? *current : base_material_, after,
                             current != nullptr});
                    }
                }
            }
        });
    SculptTransaction tx;
    std::vector<SparseVoxelVolume::CellWrite> writes;
    for (const auto &slab : slab_changes)
        for (const auto &change : slab) {
            tx.changes.push_back(change);
            writes.push_back({change.cell, change.after});
        }
    volume_.set_densities(writes);
    std::vector<VoxelPbrChange> paint;
    for (auto &slab : slab_paint)
        paint.insert(paint.end(), slab.begin(), slab.end());
    for (const auto &change : paint)
        material_.put(change.cell, change.after);
    merge_material(paint);
    grab.lo = lo;
    grab.hi = hi;
    grab.written = true;
    apply_mask(tx);
    merge_into_stroke(tx);
    shed_relief(tx, stroke_relief_);
    note_effect(tx);
    if (!tx.changes.empty())
        ++revision_;
    return !tx.changes.empty() || !paint.empty();
}
void SculptSession::finish() {
    if (!open_)
        return;
    open_ = false;
    grab_.reset();
    tube_blend_.shape.clear();
    SculptTransaction tx;
    for (const auto &change : stroke_)
        if (change.before != change.after)
            tx.changes.push_back(change);
    stroke_.clear();
    stroke_index_.clear();
    std::vector<VoxelPbrChange> material;
    for (const auto &change : stroke_material_)
        if (change.had_before ? !(change.before == change.after) : true)
            material.push_back(change);
    stroke_material_.clear();
    stroke_material_index_.clear();
    // Each patch the stroke touched, as it was before and as it is now.
    auto relief = stroke_relief_.changes(relief_);
    stroke_relief_.before.clear();
    if (tx.changes.empty() && material.empty() && relief.empty())
        return;
    push_record(std::move(tx), std::move(material), std::move(relief));
}
SculptSession::PieceRemoval
SculptSession::remove_pieces(const std::vector<std::vector<VoxelCoord>> &all,
                             const std::vector<std::size_t> &doomed) {
    PieceRemoval result;
    result.pieces = all.size();
    if (doomed.empty())
        return result;
    constexpr float kIso = 0.5F;
    SculptTransaction tx;
    std::set<VoxelCoord> touched;
    const auto clear = [&](VoxelCoord cell) {
        const float before = volume_.density(cell);
        if (before != 0.F && touched.insert(cell).second)
            tx.changes.push_back({cell, before, 0.F});
    };
    std::vector<VoxelCoord> rim;
    constexpr std::array<VoxelCoord, 6> kFaces{
        VoxelCoord{1, 0, 0},  VoxelCoord{-1, 0, 0}, VoxelCoord{0, 1, 0},
        VoxelCoord{0, -1, 0}, VoxelCoord{0, 0, 1},  VoxelCoord{0, 0, -1}};
    const auto inside = [&](VoxelCoord c) {
        return volume_.density(c) >= kIso;
    };
    for (const auto d : doomed) {
        result.cells += all[d].size();
        // The cells round the piece's surface, three deep: its falloff.
        for (const auto &cell : all[d]) {
            bool surface = false;
            for (const auto &s : kFaces)
                surface = surface ||
                          !inside({cell.x + s.x, cell.y + s.y, cell.z + s.z});
            if (!surface)
                continue;
            for (int z = -3; z <= 3; ++z)
                for (int y = -3; y <= 3; ++y)
                    for (int x = -3; x <= 3; ++x)
                        if (x != 0 || y != 0 || z != 0)
                            rim.push_back(
                                {cell.x + x, cell.y + y, cell.z + z});
        }
    }
    for (const auto d : doomed)
        for (const auto &cell : all[d])
            clear(cell);
    for (const auto &c : tx.changes)
        volume_.set_density(c.cell, 0.F);
    std::sort(rim.begin(), rim.end());
    rim.erase(std::unique(rim.begin(), rim.end()), rim.end());
    for (const auto &cell : rim) {
        const float value = volume_.density(cell);
        if (value == 0.F || value >= kIso)
            continue;
        // A sample next to kept material shapes its surface: it stays.
        bool shapes = false;
        for (const auto &step : kFaces)
            shapes = shapes || inside({cell.x + step.x, cell.y + step.y,
                                       cell.z + step.z});
        if (!shapes) {
            clear(cell);
            volume_.set_density(cell, 0.F);
        }
    }
    for (std::size_t i = 0; i < all.size(); ++i)
        result.kept += all[i].size();
    result.kept -= result.cells;
    result.removed = doomed.size();
    if (tx.changes.empty())
        return result;
    ++revision_;
    push_record(std::move(tx), {});
    return result;
}

SculptSession::PieceRemoval
SculptSession::remove_small_pieces(float fraction) {
    if (open_ || stamp_)
        return {};
    const auto all = volume_.pieces();
    std::vector<std::size_t> doomed;
    if (all.size() > 1) {
        const auto limit = static_cast<double>(all.front().size()) *
                           std::clamp(static_cast<double>(fraction), 0.0, 1.0);
        for (std::size_t i = 1; i < all.size(); ++i)
            if (static_cast<double>(all[i].size()) < limit)
                doomed.push_back(i);
    }
    return remove_pieces(all, doomed);
}

SculptSession::PieceRemoval SculptSession::remove_piece_near(Vec3 point,
                                                             float reach) {
    if (open_ || stamp_)
        return {};
    point = frame_.local_point(point);
    const auto all = volume_.pieces();
    const float voxel = volume_.voxel_size();
    std::size_t best = all.size();
    float nearest = reach * reach;
    for (std::size_t i = 0; i < all.size(); ++i)
        for (const auto &c : all[i]) {
            const float dx =
                            (static_cast<float>(c.x) + 0.5F) * voxel - point.x,
                        dy =
                            (static_cast<float>(c.y) + 0.5F) * voxel - point.y,
                        dz =
                            (static_cast<float>(c.z) + 0.5F) * voxel - point.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= nearest) {
                nearest = d2;
                best = i;
            }
        }
    // Never the largest: pointing at the sculpt itself must not delete it.
    if (best == all.size() || best == 0)
        return {all.size(), 0, 0, 0};
    return remove_pieces(all, {best});
}

void SculptSession::apply(const SculptTransaction &tx, bool forward) {
    for (const auto &c : tx.changes)
        volume_.set_density(c.cell, forward ? c.after : c.before);
    ++revision_;
}
void SculptSession::apply_record(Record &record, bool forward) {
    if (!record.grid) {
        if (!record.shape.changes.empty())
            apply(record.shape, forward);
        apply_material(record.material, forward);
        if (!record.relief.empty()) {
            if (forward)
                relief_.redo(record.relief);
            else
                relief_.undo(record.relief);
            ++relief_revision_;
        }
        return;
    }
    std::swap(volume_, record.grid->volume);
    std::swap(material_, record.grid->material);
    grid_changed_ = true;
    material_chunks_.clear();
    ++revision_;
    ++material_revision_;
}

bool SculptSession::replace_volume(SparseVoxelVolume volume,
                                   SparseVoxelMaterial material) {
    if (open_ || stamp_)
        return false;
    // Allocate the history entry before moving any live data. The snapshot
    // swaps between undo and redo; it never duplicates both large grids.
    Record record;
    record.grid = std::make_unique<GridState>();
    undo_.reserve(undo_.size() + 1);
    record.grid->volume = std::move(volume_);
    record.grid->material = std::move(material_);
    volume_ = std::move(volume);
    material_ = std::move(material);
    redo_.clear();
    undo_.push_back(std::move(record));
    if (undo_.size() > kSculptUndoDepth)
        undo_.erase(undo_.begin());
    grid_changed_ = true;
    material_chunks_.clear();
    ++revision_;
    ++material_revision_;
    return true;
}

bool SculptSession::undo() {
    // Not under a live stamp: it would rewind history beneath the preview.
    if (open_ || stamp_ || undo_.empty())
        return false;
    apply_record(undo_.back(), false);
    redo_.push_back(std::move(undo_.back()));
    undo_.pop_back();
    return true;
}
bool SculptSession::redo() {
    // Not under a live stamp: it would rewind history beneath the preview.
    if (open_ || stamp_ || redo_.empty())
        return false;
    apply_record(redo_.back(), true);
    undo_.push_back(std::move(redo_.back()));
    redo_.pop_back();
    return true;
}
void SculptSession::push_record(SculptTransaction tx,
                                std::vector<VoxelPbrChange> material,
                                std::vector<ReliefChange> relief) {
    redo_.clear();
    undo_.push_back(
        {std::move(tx), std::move(material), {}, std::move(relief)});
    if (undo_.size() > kSculptUndoDepth) {
        undo_.erase(undo_.begin());
    }
}
namespace {
// A material change shades the vertices of every chunk whose dual cells
// read the cell: its own brick, and the neighbours it borders.
void note_material_chunks(std::set<VoxelCoord> &chunks,
                          std::span<const VoxelPbrChange> changes) {
    const auto axis = [](std::int32_t v) {
        return v / 8 - (v % 8 < 0 ? 1 : 0);
    };
    // One mask per source brick: a set bit names an affected neighbouring
    // chunk. Interior cells affect only their own chunk; lower-face samples
    // also shade the previous chunk through trilinear interpolation.
    std::map<VoxelCoord, std::uint8_t> masks;
    VoxelCoord previous{};
    std::uint8_t *mask = nullptr;
    for (const auto &change : changes) {
        const auto cell = change.cell;
        const VoxelCoord key{axis(cell.x), axis(cell.y), axis(cell.z)};
        if (!mask || key != previous) {
            mask = &masks[key];
            previous = key;
        }
        for (int dz = 0; dz <= (cell.z % 8 == 0 ? 1 : 0); ++dz)
            for (int dy = 0; dy <= (cell.y % 8 == 0 ? 1 : 0); ++dy)
                for (int dx = 0; dx <= (cell.x % 8 == 0 ? 1 : 0); ++dx)
                    *mask |= static_cast<std::uint8_t>(
                        1U << (dx + 2 * dy + 4 * dz));
    }
    for (const auto &[key, mask_bits] : masks)
        for (int i = 0; i < 8; ++i)
            if ((mask_bits & (1U << i)) != 0)
                chunks.insert({key.x - (i & 1), key.y - ((i >> 1) & 1),
                               key.z - ((i >> 2) & 1)});
}
} // namespace
void SculptSession::merge_material(
    const std::vector<VoxelPbrChange> &changes) {
    note_material_chunks(material_chunks_, changes);
    for (const auto &change : changes) {
        const auto [it, fresh] = stroke_material_index_.try_emplace(
            change.cell, stroke_material_.size());
        if (fresh)
            stroke_material_.push_back(change);
        else
            stroke_material_[it->second].after = change.after;
    }
    if (!changes.empty())
        ++material_revision_;
}
bool SculptSession::write_material(
    std::span<const std::pair<VoxelCoord, VoxelPbr>> cells,
    const SurfaceReliefLay *relief) {
    if (open_ || stamp_)
        return false;
    std::vector<ReliefChange> relief_changes;
    if (relief != nullptr && relief->target && relief->depth > 0.F)
        relief_changes = lay_surface_relief(*relief);
    std::vector<VoxelPbrChange> changes;
    changes.reserve(cells.size());
    for (const auto &[cell, value] : cells) {
        const auto *had = material_.sample(cell);
        if (had != nullptr && *had == value)
            continue;
        VoxelPbrChange change;
        change.cell = cell;
        change.had_before = had != nullptr;
        change.before = had != nullptr ? *had : base_material_;
        change.after = value;
        changes.push_back(change);
    }
    if (changes.empty() && relief_changes.empty())
        return false;
    std::sort(changes.begin(), changes.end(),
              [](const auto &a, const auto &b) { return a.cell < b.cell; });
    apply_material(changes, true);
    push_record({}, std::move(changes), std::move(relief_changes));
    return true;
}

std::vector<ReliefChange>
SculptSession::lay_surface_relief(const SurfaceReliefLay &lay) {
    const float voxel = volume_.voxel_size();
    const float scale = relief_frame_.scale();
    if (relief_.empty() && relief_.cell() != voxel * scale) {
        // A fresh relief takes the sculpt's current voxel size, in the
        // object's own units, as a stroke's does.
        relief_ = SurfaceRelief(voxel * scale);
        ++relief_generation_;
    }
    const auto bounds = volume_.cell_bounds();
    if (!bounds)
        return {};
    // Every cell the surface passes through, as relief cells.
    const auto samples =
        volume_.surface_samples(bounds->first, bounds->second);
    VoxelCoord shift{};
    const bool aligned = relief_aligned(shift);
    const float cell = relief_.cell();
    std::vector<VoxelCoord> cells;
    cells.reserve(samples.size() * (aligned ? 1 : 8));
    for (const auto c : samples) {
        const Vec3 centre{(static_cast<float>(c.x) + 0.5F) * voxel,
                          (static_cast<float>(c.y) + 0.5F) * voxel,
                          (static_cast<float>(c.z) + 0.5F) * voxel};
        const Vec3 local = relief_frame_.point(centre);
        if (aligned) {
            cells.push_back(relief_.cell_of(local));
            continue;
        }
        const auto low =
            relief_.cell_of({local.x - 0.5F * cell, local.y - 0.5F * cell,
                             local.z - 0.5F * cell});
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx)
                    cells.push_back({low.x + dx, low.y + dy, low.z + dz});
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    // Laid as a pattern's relief is: toward the target, by the cover.
    ReliefStamp stamp;
    stamp.mode = ReliefStamp::Mode::lay;
    stamp.opacity = 1.F;
    stamp.depth = lay.depth * scale;
    const auto unframe = relief_unframe_;
    const auto target = lay.target;
    stamp.profile = [unframe, target](Vec3 q) -> std::optional<float> {
        const auto v = target(unframe.point(q));
        if (!v || !(v->second > 0.F))
            return std::nullopt;
        return v->first;
    };
    stamp.weight = [unframe, target](Vec3 q) {
        const auto v = target(unframe.point(q));
        return v ? std::clamp(v->second, 0.F, 1.F) : 0.F;
    };
    ReliefRecord record;
    if (!relief_.stamp(
            cells,
            [&](VoxelCoord c) {
                return relief_plane(c, aligned, shift, nullptr);
            },
            stamp, record))
        return {};
    ++relief_revision_;
    return record.changes(relief_);
}

void SculptSession::apply_material(const std::vector<VoxelPbrChange> &changes,
                                   bool forward) {
    if (changes.empty())
        return;
    if (forward)
        material_.redo(changes);
    else
        material_.undo(changes);
    note_material_chunks(material_chunks_, changes);
    ++material_revision_;
}
void SculptSession::carry_clay(const SculptTransaction &tx) {
    if (!clay_material_)
        return;
    std::vector<VoxelCoord> grown;
    for (const auto &change : tx.changes)
        if (change.after > change.before)
            grown.push_back(change.cell);
    merge_material(
        material_.fill(grown, *clay_material_, clay_mask_, base_material_));
}
std::vector<VoxelCoord> SculptSession::take_material_chunks() {
    std::vector<VoxelCoord> out(material_chunks_.begin(),
                                material_chunks_.end());
    material_chunks_.clear();
    return out;
}
bool SculptSession::paint_to(Vec3 point, float radius, float depth,
                             VoxelPbr material, float opacity,
                             const SculptBrush *mirrored,
                             std::optional<Vec3> toward, VoxelPbrMask mask,
                             bool surface_only, bool image_alpha,
                             bool image_stencil) {
    if (!open_ || !std::isfinite(point.x) || !std::isfinite(point.y) ||
        !std::isfinite(point.z))
        return false;
    point = frame_.local_point(point);
    if (toward)
        toward = frame_.local_vector(*toward);
    std::optional<SculptBrush> local;
    if (mirrored != nullptr)
        local = local_brush(*mirrored);
    const SculptBrush *symmetry = local ? &*local : nullptr;
    refresh_screen();
    radius = std::clamp(radius, brush_min(), brush_max());
    // Three radii deep at most: the dab visits the column's bounding box.
    depth = std::clamp(std::isfinite(depth) ? depth : 0.F, 0.F, 3.F * radius);
    // Dabs every quarter radius from the last point, so a fast stroke is a
    // line, not a row of spots.
    std::vector<Vec3> dabs;
    if (!paint_last_) {
        dabs.push_back(point);
    } else {
        const Vec3 from = *paint_last_;
        const float dx = point.x - from.x, dy = point.y - from.y,
                    dz = point.z - from.z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float step = radius * 0.25F;
        if (distance < step)
            return false;
        const int n = static_cast<int>(std::min(distance / step, 512.F));
        for (int i = 1; i <= n; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(n);
            dabs.push_back(
                {from.x + dx * u, from.y + dy * u, from.z + dz * u});
        }
    }
    const std::optional<Vec3> previous = paint_last_;
    paint_last_ = point;
    const SculptAlpha *alpha =
        image_alpha && symmetry && !symmetry->alpha.empty() ? &symmetry->alpha
                                                            : nullptr;
    const SculptStencil *stencil = image_stencil && stencil_ && screen_ &&
                                           stencil_->visible &&
                                           !stencil_->empty()
                                       ? stencil_
                                       : nullptr;
    std::size_t changed = 0;
    for (std::size_t d = 0; d < dabs.size(); ++d) {
        const Vec3 dab = dabs[d];
        // The pointer's step into this dab, for an alpha that follows it;
        // the first dab of a stroke has none.
        const std::optional<Vec3> from =
            d > 0 ? std::optional<Vec3>{dabs[d - 1]} : previous;
        const Vec3 step =
            from ? Vec3{dab.x - from->x, dab.y - from->y, dab.z - from->z}
                 : Vec3{};
        for (const unsigned bits : mirror_copies(symmetry)) {
            const auto *frame =
                bits != 0U ? &symmetry->symmetry_frame : nullptr;
            const Vec3 at = frame ? frame->mirror_point(dab, bits) : dab;
            const Vec3 axis =
                toward
                    ? (frame ? frame->mirror_vector(*toward, bits) : *toward)
                    : grid_normal(at);
            VoxelPaintCoverage coverage;
            Vec3 along{}, across{};
            if (alpha)
                sculpt_alpha_axes(
                    axis, frame ? frame->mirror_vector(step, bits) : step,
                    alpha->follow_stroke, alpha->rotation, along, across);
            {
                const auto before = relief_.revision();
                stamp_relief(at, axis, radius, opacity, alpha, along, across,
                             stencil, &material, mask);
                if (relief_.revision() != before)
                    ++changed;
            }
            if ((alpha || stencil) &&
                (!relief_brush_ || relief_brush_->mask_material)) {
                coverage = [alpha, stencil, screen = screen_, at, along,
                            across, radius](Vec3 cell) {
                    float w = 1.F;
                    if (alpha)
                        w *= sculpt_alpha_weight(
                            *alpha,
                            {cell.x - at.x, cell.y - at.y, cell.z - at.z},
                            along, across, radius);
                    if (stencil && w > 0.F)
                        w *= sculpt_stencil_weight(*stencil, cell, *screen);
                    return w;
                };
            }
            // A pattern paints each cell its own material, read where the
            // cell is in the object's own space.
            VoxelPaintSource source;
            if (pattern_) {
                const Vec3 n_local = local_normal(axis);
                source = [this, n_local, material](Vec3 cell) {
                    return pattern_->material(relief_frame_.point(cell),
                                              n_local, pattern_tile_,
                                              material);
                };
            }
            const auto changes =
                surface_only
                    ? material_.paint_surface(
                          volume_, at, radius, axis, material, opacity,
                          base_material_, mask, coverage, source)
                    : material_.paint(volume_, at, radius, axis, depth,
                                      material, opacity, base_material_, mask,
                                      coverage, source);
            changed += changes.size();
            merge_material(changes);
        }
    }
    return changed > 0;
}
Vec3 SculptSession::local_normal(Vec3 v) const noexcept {
    // Normals cross by the inverse transpose: the unframe's columns.
    const auto &i = relief_unframe_.m;
    Vec3 out{i[0] * v.x + i[4] * v.y + i[8] * v.z,
             i[1] * v.x + i[5] * v.y + i[9] * v.z,
             i[2] * v.x + i[6] * v.y + i[10] * v.z};
    const float len = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return len > 0.F ? Vec3{out.x / len, out.y / len, out.z / len}
                     : Vec3{0.F, 0.F, 1.F};
}
bool SculptSession::set_relief(SurfaceRelief relief,
                               const ReliefFrame &frame) {
    if (open_ || stamp_)
        return false;
    // Changes recorded against the old relief cannot apply to another.
    for (auto &record : undo_)
        record.relief.clear();
    for (auto &record : redo_)
        record.relief.clear();
    relief_ = std::move(relief);
    ++relief_generation_;
    relief_world_ = frame;
    compose_rows(relief_world_.m.data(), relief_frame_.m.data(), 3, frame_);
    relief_unframe_ = relief_frame_.inverse();
    ++relief_revision_;
    return true;
}
bool SculptSession::relief_aligned(VoxelCoord &shift) const {
    const float voxel = volume_.voxel_size();
    const float scale = relief_frame_.scale();
    const float cell = relief_.cell();
    const auto &f = relief_frame_.m;
    const auto whole = [&](float v) {
        return std::abs(v - std::round(v)) < 1e-3F;
    };
    const float tolerance = 1e-5F * scale;
    const bool aligned =
        std::abs(cell - voxel * scale) <= 1e-5F * cell &&
        std::abs(f[0] - scale) < tolerance &&
        std::abs(f[5] - scale) < tolerance &&
        std::abs(f[10] - scale) < tolerance && std::abs(f[1]) < tolerance &&
        std::abs(f[2]) < tolerance && std::abs(f[4]) < tolerance &&
        std::abs(f[6]) < tolerance && std::abs(f[8]) < tolerance &&
        std::abs(f[9]) < tolerance && whole(f[3] / cell) &&
        whole(f[7] / cell) && whole(f[11] / cell);
    shift =
        aligned
            ? VoxelCoord{static_cast<std::int32_t>(std::lround(f[3] / cell)),
                         static_cast<std::int32_t>(std::lround(f[7] / cell)),
                         static_cast<std::int32_t>(std::lround(f[11] / cell))}
            : VoxelCoord{};
    return aligned;
}

std::optional<ReliefPlane>
SculptSession::relief_plane(VoxelCoord c, bool aligned, VoxelCoord shift,
                            const Vec3 *facing) const {
    const float voxel = volume_.voxel_size();
    const float cell = relief_.cell();
    const Vec3 local{(static_cast<float>(c.x) + 0.5F) * cell,
                     (static_cast<float>(c.y) + 0.5F) * cell,
                     (static_cast<float>(c.z) + 0.5F) * cell};
    const Vec3 centre = relief_unframe_.point(local);
    float density = 0.F;
    Vec3 out{};
    if (aligned) {
        const VoxelCoord v{c.x - shift.x, c.y - shift.y, c.z - shift.z};
        // The cell's brick, looked up once; a neighbour across its face
        // is looked up on its own.
        const VoxelCoord key{v.x >> 3, v.y >> 3, v.z >> 3};
        const auto brick = volume_.density_brick(key);
        const auto at_cell = [&](int dx, int dy, int dz) {
            const VoxelCoord w{v.x + dx, v.y + dy, v.z + dz};
            if ((w.x >> 3) != key.x || (w.y >> 3) != key.y ||
                (w.z >> 3) != key.z)
                return volume_.density(w);
            if (brick.empty())
                return 0.F;
            return brick[static_cast<std::size_t>((w.x & 7) + 8 * (w.y & 7) +
                                                  64 * (w.z & 7))];
        };
        density = at_cell(0, 0, 0);
        if (!(density > 0.02F && density < 0.98F))
            return std::nullopt;
        // Density rises inward.
        const Vec3 g{at_cell(-1, 0, 0) - at_cell(1, 0, 0),
                     at_cell(0, -1, 0) - at_cell(0, 1, 0),
                     at_cell(0, 0, -1) - at_cell(0, 0, 1)};
        const float len = std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z);
        if (!(len > 0.F))
            return std::nullopt;
        out = {g.x / len, g.y / len, g.z / len};
    } else {
        density = sample(centre, false);
        if (!(density > 0.02F && density < 0.98F))
            return std::nullopt;
        out = grid_normal(centre);
    }
    if (facing != nullptr &&
        out.x * facing->x + out.y * facing->y + out.z * facing->z <= 0.F)
        return std::nullopt;
    const float inside = sculpt_distance_of(density) * voxel;
    const Vec3 on{centre.x + out.x * inside, centre.y + out.y * inside,
                  centre.z + out.z * inside};
    const Vec3 at_local = relief_frame_.point(on);
    const float dx = at_local.x - local.x, dy = at_local.y - local.y,
                dz = at_local.z - local.z;
    if (dx * dx + dy * dy + dz * dz > cell * cell)
        return std::nullopt;
    // Normals cross by the inverse transpose: the unframe's columns.
    const auto &i = relief_unframe_.m;
    return ReliefPlane{at_local,
                       {i[0] * out.x + i[4] * out.y + i[8] * out.z,
                        i[1] * out.x + i[5] * out.y + i[9] * out.z,
                        i[2] * out.x + i[6] * out.y + i[10] * out.z}};
}

void SculptSession::stamp_relief(Vec3 at, Vec3 axis, float radius,
                                 float opacity, const SculptAlpha *alpha,
                                 Vec3 along, Vec3 across,
                                 const SculptStencil *stencil,
                                 const VoxelPbr *paint, VoxelPbrMask mask) {
    const bool has_brush = relief_brush_.has_value();
    const ReliefBrush brush = has_brush ? *relief_brush_ : ReliefBrush{};
    const bool erase = has_brush && brush.mode == ReliefStamp::Mode::erase;
    const bool from_pattern = has_brush && !erase && brush.pattern &&
                              pattern_ && pattern_->has_height();
    if (from_pattern || (pattern_ && !has_brush)) {
        // The pattern, under the round brush: not the image.
        alpha = nullptr;
        stencil = nullptr;
    }
    const bool height =
        has_brush && (erase || alpha || stencil || from_pattern);
    // Relief paint: a pattern's colours, an image's or stencil's shape, or a
    // flat coat over paint the layer already holds (else it would stay on
    // top). An image the relief brush keeps to itself shapes no paint.
    const bool image_paints = !has_brush || brush.mask_material;
    const SculptAlpha *paint_alpha = image_paints ? alpha : nullptr;
    const SculptStencil *paint_stencil = image_paints ? stencil : nullptr;
    const bool colour_armed = (mask & 0x3FU) != 0;
    const bool paint_layer =
        paint != nullptr && !erase && colour_armed &&
        (pattern_ || paint_alpha || paint_stencil || relief_.maybe_painted());
    if (!height && !paint_layer)
        return;
    const float voxel = volume_.voxel_size();
    const float scale = relief_frame_.scale();
    if (relief_.empty() && relief_.cell() != voxel * scale) {
        // A fresh relief takes the sculpt's current voxel size, in the
        // object's own units. Nothing recorded refers to an empty one.
        relief_ = SurfaceRelief(voxel * scale);
        ++relief_generation_;
    }
    const float len = std::hypot(axis.x, axis.y, axis.z);
    const Vec3 n = len > 0.F ? Vec3{axis.x / len, axis.y / len, axis.z / len}
                             : Vec3{0, 1, 0};
    // Where the stamp can write: the image's square (alpha) or the round
    // brush (stencil, erase) across the dab, as deep along the normal as the
    // square's half-diagonal -- the box around that region, axis by axis.
    const bool square = alpha && !erase;
    const float half =
        square
            ? radius * std::max(1.F, std::isfinite(alpha->scale) ? alpha->scale
                                                                 : 1.F)
            : radius;
    const float depth_reach = half * 1.4143F + voxel;
    Vec3 u_axis = along, v_axis = across;
    if (!square) {
        // Any two directions across the normal bound a round region.
        sculpt_alpha_axes(n, {}, false, 0.F, u_axis, v_axis);
    }
    const auto extent = [&](float a, float b, float c) {
        return half * (std::abs(a) + std::abs(b)) + depth_reach * std::abs(c) +
               voxel;
    };
    const Vec3 reach{extent(u_axis.x, v_axis.x, n.x),
                     extent(u_axis.y, v_axis.y, n.y),
                     extent(u_axis.z, v_axis.z, n.z)};
    const auto cell_at = [&](float v) {
        return static_cast<std::int32_t>(std::floor(v / voxel));
    };
    // A sample whose centre is beyond the region by more than a cell and a
    // half cannot hold a texel the stamp writes.
    const float slack = 1.5F * std::max(voxel, relief_.cell() / scale) + voxel;
    const auto inside = [&](Vec3 centre) {
        const Vec3 d{centre.x - at.x, centre.y - at.y, centre.z - at.z};
        if (square) {
            const float x = d.x * along.x + d.y * along.y + d.z * along.z;
            const float y = d.x * across.x + d.y * across.y + d.z * across.z;
            return std::abs(x) <= half + slack && std::abs(y) <= half + slack;
        }
        const float a = d.x * n.x + d.y * n.y + d.z * n.z;
        const float r = half + slack;
        return d.x * d.x + d.y * d.y + d.z * d.z - a * a <= r * r;
    };
    const auto samples = volume_.surface_samples(
        {cell_at(at.x - reach.x), cell_at(at.y - reach.y),
         cell_at(at.z - reach.z)},
        {cell_at(at.x + reach.x), cell_at(at.y + reach.y),
         cell_at(at.z + reach.z)},
        n);
    if (samples.empty())
        return;
    // Relief cells around each surface sample. When the relief's grid is the
    // voxels' own (the usual case: an untransformed object, painted at the
    // voxel size it has now), the sample's own cell; otherwise every cell
    // within half a cell of its centre, so a grid turned against the voxels
    // is still covered.
    const float cell = relief_.cell();
    VoxelCoord shift{};
    const bool aligned = relief_aligned(shift);
    std::vector<VoxelCoord> cells;
    cells.reserve(samples.size() * (aligned ? 1 : 8));
    for (const auto c : samples) {
        const Vec3 centre{(static_cast<float>(c.x) + 0.5F) * voxel,
                          (static_cast<float>(c.y) + 0.5F) * voxel,
                          (static_cast<float>(c.z) + 0.5F) * voxel};
        if (!inside(centre))
            continue;
        const Vec3 local = relief_frame_.point(centre);
        if (aligned) {
            cells.push_back(relief_.cell_of(local));
            continue;
        }
        const auto low =
            relief_.cell_of({local.x - 0.5F * cell, local.y - 0.5F * cell,
                             local.z - 0.5F * cell});
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx)
                    cells.push_back({low.x + dx, low.y + dy, low.z + dz});
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    // A cell's surface: from its centre, along the field's normal, to where
    // the distance band says the surface is. Cells the band does not reach
    // and surfaces facing away from the stroke are skipped.
    // On an aligned grid a relief cell is a voxel, whose centre value and
    // its six neighbours give the same estimate as the trilinear samples
    // below, for 7 lookups rather than 56.
    const auto plane = [&](VoxelCoord c) {
        return relief_plane(c, aligned, shift, &n);
    };
    ReliefStamp stamp;
    stamp.mode = brush.mode;
    stamp.opacity = opacity;
    stamp.depth = brush.depth * scale;
    const auto unframe = relief_unframe_;
    const auto *screen = screen_;
    if (from_pattern) {
        const Vec3 n_local = local_normal(n);
        // Laid around the surface, not raised onto it: the pattern's
        // heights less their mean, so a patterned stretch averages to the
        // surface it is painted on and meets unpainted surface -- plain
        // voxel paint -- without a step. Raised, it stood half its depth
        // proud as a plateau, and the faded rim drew a bevel round every
        // stroke.
        const float mean = pattern_->height_mean();
        stamp.mode = ReliefStamp::Mode::lay;
        stamp.profile = [pattern = pattern_, n_local, mean,
                         tile =
                             pattern_tile_](Vec3 q) -> std::optional<float> {
            return pattern->height(q, n_local, tile) - mean;
        };
        // Faded at the rim as the paint is, so the relief ends where the
        // colour does -- now into the surface, the fade a blend, not a ramp.
        stamp.weight = [unframe, at, n, radius](Vec3 q) {
            const Vec3 p = unframe.point(q);
            const Vec3 d{p.x - at.x, p.y - at.y, p.z - at.z};
            const float along_n = d.x * n.x + d.y * n.y + d.z * n.z;
            const float across2 =
                d.x * d.x + d.y * d.y + d.z * d.z - along_n * along_n;
            if (across2 >= radius * radius)
                return 0.F;
            const float t = std::sqrt(std::max(across2, 0.F)) / radius;
            return std::clamp((1.F - t * t * (3.F - 2.F * t)) * 1.5F, 0.F,
                              1.F);
        };
        // At full weight straight to the pattern's own height: overlapping
        // dabs then agree instead of stacking partial steps.
        stamp.opacity = 1.F;
    } else if (erase) {
        stamp.profile = [unframe, at, n,
                         radius](Vec3 q) -> std::optional<float> {
            const Vec3 p = unframe.point(q);
            const Vec3 d{p.x - at.x, p.y - at.y, p.z - at.z};
            const float along_n = d.x * n.x + d.y * n.y + d.z * n.z;
            const float across2 = std::max(
                0.F, d.x * d.x + d.y * d.y + d.z * d.z - along_n * along_n);
            if (across2 >= radius * radius)
                return std::nullopt;
            const float t = std::sqrt(across2) / radius;
            return std::clamp((1.F - t * t * (3.F - 2.F * t)) * 1.5F, 0.F,
                              1.F);
        };
    } else {
        if (alpha && !stencil) {
            // The footprint alone, per texel: the image's (u, v) as two
            // affine rows of the relief-space point, then
            // sculpt_alpha_weight's bilinear read, inline.
            const float span =
                radius * (std::isfinite(alpha->scale) && alpha->scale > 1e-6F
                              ? alpha->scale
                              : 1.F);
            const auto &m = unframe.m;
            const auto row = [&](Vec3 dir) {
                const float k = 0.5F / span;
                return std::array<float, 4>{
                    k * (dir.x * m[0] + dir.y * m[4] + dir.z * m[8]),
                    k * (dir.x * m[1] + dir.y * m[5] + dir.z * m[9]),
                    k * (dir.x * m[2] + dir.y * m[6] + dir.z * m[10]),
                    0.5F + k * (dir.x * (m[3] - at.x) + dir.y * (m[7] - at.y) +
                                dir.z * (m[11] - at.z))};
            };
            const auto ru = row(along), rv = row(across);
            stamp.profile = [ru, rv, alpha](Vec3 q) -> std::optional<float> {
                const float u =
                    ru[0] * q.x + ru[1] * q.y + ru[2] * q.z + ru[3];
                const float v =
                    rv[0] * q.x + rv[1] * q.y + rv[2] * q.z + rv[3];
                if (!(u >= 0.F && u <= 1.F && v >= 0.F && v <= 1.F))
                    return std::nullopt;
                const float fx = u * static_cast<float>(alpha->width - 1);
                const float fy = v * static_cast<float>(alpha->height - 1);
                const auto x0 = static_cast<std::uint32_t>(fx);
                const auto y0 = static_cast<std::uint32_t>(fy);
                const auto x1 = std::min(x0 + 1, alpha->width - 1);
                const auto y1 = std::min(y0 + 1, alpha->height - 1);
                const float tx = fx - static_cast<float>(x0);
                const float ty = fy - static_cast<float>(y0);
                const auto *luma = alpha->luma.data();
                const auto at_texel = [&](std::uint32_t c, std::uint32_t r) {
                    return static_cast<float>(
                        luma[static_cast<std::size_t>(r) * alpha->width + c]);
                };
                const float s0 =
                    std::lerp(at_texel(x0, y0), at_texel(x1, y0), tx);
                const float s1 =
                    std::lerp(at_texel(x0, y1), at_texel(x1, y1), tx);
                const float w = std::lerp(s0, s1, ty) * (1.F / 255.F);
                if (!(w > 0.F))
                    return std::nullopt;
                return w;
            };
        } else {
            stamp.profile = [unframe, at, n, alpha, along, across, radius,
                             stencil, screen](Vec3 q) -> std::optional<float> {
                const Vec3 p = unframe.point(q);
                float value = 1.F;
                if (!alpha) {
                    // A stencil shows through the round brush only.
                    const Vec3 d{p.x - at.x, p.y - at.y, p.z - at.z};
                    const float along_n = d.x * n.x + d.y * n.y + d.z * n.z;
                    if (d.x * d.x + d.y * d.y + d.z * d.z -
                            along_n * along_n >=
                        radius * radius)
                        return std::nullopt;
                }
                if (alpha) {
                    const float w = sculpt_alpha_weight(
                        *alpha, {p.x - at.x, p.y - at.y, p.z - at.z}, along,
                        across, radius);
                    if (!(w > 0.F))
                        return std::nullopt;
                    value *= w;
                }
                if (stencil && screen) {
                    const auto s = sculpt_stencil_sample(*stencil, p, *screen);
                    if (!s)
                        return std::nullopt;
                    value *= *s;
                }
                return value;
            };
        }
    }
    if (height && relief_.stamp(cells, plane, stamp, stroke_relief_))
        ++relief_revision_;
    if (!paint_layer)
        return;
    // The paint: the round brush, faded at its rim as the voxel paint is,
    // shaped by the image or stencil when they shape the paint; its material
    // the pattern's at each texel, or the dab's own.
    ReliefPaintStamp coat;
    coat.opacity = opacity;
    coat.color = (mask & 0x0FU) != 0;
    coat.metallic = (mask & 0x10U) != 0;
    coat.roughness = (mask & 0x20U) != 0;
    // A flat coat -- no pattern, nothing shaping it -- tints the paint the
    // layer holds by what it does to the voxels beneath, so the detail
    // there survives it. Patterns and images lay new paint.
    const bool flat = !pattern_ && !paint_alpha && !paint_stencil;
    if (flat)
        coat.mode = ReliefPaintStamp::Mode::tint;
    const Vec3 n_local = local_normal(n);
    coat.sample =
        [unframe, at, n, radius, n_local, pattern = pattern_,
         tile = pattern_tile_, material = *paint, alpha = paint_alpha,
         stencil = paint_stencil, screen, along, across, flat,
         beneath = &material_, voxel,
         base = base_material_](Vec3 q) -> std::optional<ReliefPaintSample> {
        const Vec3 p = unframe.point(q);
        const Vec3 d{p.x - at.x, p.y - at.y, p.z - at.z};
        const float along_n = d.x * n.x + d.y * n.y + d.z * n.z;
        const float across2 = std::max(0.F, d.x * d.x + d.y * d.y + d.z * d.z -
                                                along_n * along_n);
        float weight = 1.F;
        if (alpha) {
            weight = sculpt_alpha_weight(*alpha, d, along, across, radius);
        } else {
            if (across2 >= radius * radius)
                return std::nullopt;
            const float t = std::sqrt(across2) / radius;
            weight =
                std::clamp((1.F - t * t * (3.F - 2.F * t)) * 1.5F, 0.F, 1.F);
        }
        if (stencil && screen) {
            const auto s = sculpt_stencil_sample(*stencil, p, *screen);
            if (!s)
                return std::nullopt;
            weight *= *s;
        }
        if (!(weight > 0.F))
            return std::nullopt;
        const VoxelPbr m =
            pattern ? pattern->material(q, n_local, tile, material) : material;
        ReliefPaintSample out{{m.color[0], m.color[1], m.color[2]},
                              m.roughness,
                              m.metallic,
                              weight};
        if (flat) {
            // The voxels' paint here before this dab lays its own.
            const VoxelPbr under = beneath->at(p, voxel, base);
            out.base_color = {under.color[0], under.color[1], under.color[2]};
            out.base_roughness = under.roughness;
            out.base_metallic = under.metallic;
        }
        return out;
    };
    if (relief_.paint(cells, plane, coat, stroke_relief_))
        ++relief_revision_;
}
Mesh SculptSession::local_mesh() const {
    return volume_.remesh(MeshId{1}, "Sculpt sphere");
}
Mesh SculptSession::mesh() const {
    auto out = local_mesh();
    if (!is_world(frame_))
        for (auto &vertex : out.vertices) {
            vertex.position = frame_.world_point(vertex.position);
            vertex.normal = frame_.world_vector(vertex.normal);
        }
    return out;
}
Mesh SculptSession::mesh_full() const {
    auto out = volume_.extract_surface(MeshId{1}, "Sculpt sphere");
    if (!is_world(frame_))
        for (auto &vertex : out.vertices) {
            vertex.position = frame_.world_point(vertex.position);
            vertex.normal = frame_.world_vector(vertex.normal);
        }
    return out;
}
float SculptSession::sample(Vec3 p, bool original) const {
    // Trilinear between cell centres, which is the field the extractor meshes.
    // A nearest-cell probe reports the isosurface a whole cell at a time, and
    // the brush centre it hands back is quantized to that same grid.
    const float voxel = volume_.voxel_size();
    const float ux = p.x / voxel - 0.5F, uy = p.y / voxel - 0.5F,
                uz = p.z / voxel - 0.5F;
    const float fx = std::floor(ux), fy = std::floor(uy), fz = std::floor(uz);
    const auto ix = static_cast<std::int32_t>(fx),
               iy = static_cast<std::int32_t>(fy),
               iz = static_cast<std::int32_t>(fz);
    const float tx = ux - fx, ty = uy - fy, tz = uz - fz;
    float out = 0.F;
    const auto density = [&](VoxelCoord cell) {
        if (original)
            if (const auto *change = stroke_change(cell))
                return change->before;
        return volume_.density(cell);
    };
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx)
                out += density({ix + dx, iy + dy, iz + dz}) *
                       (dx ? tx : 1.F - tx) * (dy ? ty : 1.F - ty) *
                       (dz ? tz : 1.F - tz);
    return out;
}
std::optional<Vec3> SculptSession::hit(Vec3 origin, Vec3 direction) const {
    const auto found = hit_surface(frame_.local_point(origin),
                                   frame_.local_vector(direction), false);
    if (!found)
        return std::nullopt;
    return frame_.world_point(*found);
}
std::optional<Vec3> SculptSession::hit_surface(Vec3 origin, Vec3 direction,
                                               bool original) const {
    const float length =
        std::sqrt(direction.x * direction.x + direction.y * direction.y +
                  direction.z * direction.z);
    if (!(length > 0.F))
        return std::nullopt;
    direction = {direction.x / length, direction.y / length,
                 direction.z / length};
    // Slab test against the content's own bounds, padded a voxel: the surface
    // can only be in there, so the march never crosses the empty space around
    // it, and a sculpt of any size or position is reachable.
    const auto bounds = volume_.cell_bounds();
    if (!bounds)
        return std::nullopt;
    const float voxel = volume_.voxel_size();
    const float box_lo[3]{static_cast<float>(bounds->first.x - 1) * voxel,
                          static_cast<float>(bounds->first.y - 1) * voxel,
                          static_cast<float>(bounds->first.z - 1) * voxel};
    const float box_hi[3]{static_cast<float>(bounds->second.x + 2) * voxel,
                          static_cast<float>(bounds->second.y + 2) * voxel,
                          static_cast<float>(bounds->second.z + 2) * voxel};
    float near = 0.F, far = std::numeric_limits<float>::max();
    const float o[3]{origin.x, origin.y, origin.z},
        d[3]{direction.x, direction.y, direction.z};
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(d[axis]) < 1e-9F) {
            if (o[axis] < box_lo[axis] || o[axis] > box_hi[axis])
                return std::nullopt;
            continue;
        }
        float lo = (box_lo[axis] - o[axis]) / d[axis],
              hi = (box_hi[axis] - o[axis]) / d[axis];
        if (lo > hi)
            std::swap(lo, hi);
        near = std::max(near, lo);
        far = std::min(far, hi);
    }
    if (near > far)
        return std::nullopt;
    // Half-voxel steps cannot step over a cell, and the crossing is then
    // interpolated rather than snapped: a brush that tracks the surface it is
    // building needs the hit to move as smoothly as the surface does.
    const float step = volume_.voxel_size() * 0.5F;
    const auto point_at = [&](float t) {
        return Vec3{origin.x + t * direction.x, origin.y + t * direction.y,
                    origin.z + t * direction.z};
    };
    float previous_t = near, previous = sample(point_at(near), original);
    if (previous >= 0.5F)
        return point_at(near);
    for (float t = near + step; t <= far + step; t += step) {
        const float clamped = std::min(t, far);
        const float value = sample(point_at(clamped), original);
        if (value >= 0.5F) {
            const float span = value - previous;
            const float crossing =
                span > 0.F ? previous_t + (clamped - previous_t) *
                                              (0.5F - previous) / span
                           : clamped;
            return point_at(crossing);
        }
        previous_t = clamped;
        previous = value;
        if (clamped >= far)
            break;
    }
    return std::nullopt;
}
} // namespace dcc
