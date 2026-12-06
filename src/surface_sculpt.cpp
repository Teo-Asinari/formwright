#include "dcc/surface_sculpt.hpp"

#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace dcc {
namespace {
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
float length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 unit(Vec3 a) {
    const float l = length(a);
    return l > 0.0F ? mul(a, 1.0F / l) : Vec3{};
}
Vec3 mirrored(Vec3 p, std::uint8_t axes) {
    if ((axes & 1U) != 0U)
        p.x = -p.x;
    if ((axes & 2U) != 0U)
        p.y = -p.y;
    if ((axes & 4U) != 0U)
        p.z = -p.z;
    return p;
}
// One copy of a symmetric stroke: a turn about the radial axis, then the
// mirror axes. The first copy is the stroke itself.
struct SymmetryCopy {
    std::uint8_t mirror{};
    std::uint8_t axis{2};
    float cos{1.0F};
    float sin{0.0F};
    // The object's frame: the turn and the mirrors act in its coordinates.
    SymmetryFrame frame{};
};
// The turn, then the mirrors, in the frame's local coordinates.
Vec3 local_copy(Vec3 p, const SymmetryCopy &copy) {
    const float c = copy.cos, s = copy.sin;
    if (copy.axis == 0)
        p = {p.x, p.y * c - p.z * s, p.y * s + p.z * c};
    else if (copy.axis == 1)
        p = {p.z * s + p.x * c, p.y, p.z * c - p.x * s};
    else
        p = {p.x * c - p.y * s, p.x * s + p.y * c, p.z};
    return mirrored(p, copy.mirror);
}
// A point of the stroke as this copy places it.
Vec3 transformed(Vec3 p, const SymmetryCopy &copy) {
    if (copy.mirror == 0U && copy.sin == 0.0F && copy.cos == 1.0F)
        return p;
    return copy.frame.world_point(local_copy(copy.frame.local_point(p), copy));
}
// A direction or offset of the stroke as this copy turns it.
Vec3 transformed_vector(Vec3 v, const SymmetryCopy &copy) {
    if (copy.mirror == 0U && copy.sin == 0.0F && copy.cos == 1.0F)
        return v;
    return copy.frame.world_vector(
        local_copy(copy.frame.local_vector(v), copy));
}
std::vector<SymmetryCopy> symmetry_copies(const SurfaceBrush &brush) {
    std::vector<std::uint8_t> mirrors{0U};
    const auto append_axis = [&](std::uint8_t axis) {
        const std::size_t existing = mirrors.size();
        for (std::size_t i = 0; i < existing; ++i)
            mirrors.push_back(static_cast<std::uint8_t>(mirrors[i] | axis));
    };
    if (brush.symmetry_x)
        append_axis(1U);
    if (brush.symmetry_y)
        append_axis(2U);
    if (brush.symmetry_z)
        append_axis(4U);
    const int turns =
        std::clamp<int>(brush.radial_count, 1, kSurfaceRadialMax);
    const auto axis = std::min<std::uint8_t>(brush.radial_axis, 2U);
    std::vector<SymmetryCopy> copies;
    copies.reserve(mirrors.size() * static_cast<std::size_t>(turns));
    for (const auto mirror : mirrors)
        for (int turn = 0; turn < turns; ++turn) {
            const double angle = 2.0 * 3.14159265358979323846 * turn / turns;
            copies.push_back(
                {mirror, axis,
                 turn == 0 ? 1.0F : static_cast<float>(std::cos(angle)),
                 turn == 0 ? 0.0F : static_cast<float>(std::sin(angle)),
                 brush.symmetry_frame});
        }
    return copies;
}
// The largest cosine among a triangle's angles; its smallest angle is acos of
// it.
float max_cos(Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = sub(b, a), ac = sub(c, a), bc = sub(c, b);
    const float lab = length(ab), lac = length(ac), lbc = length(bc);
    if (!(lab > 0.0F) || !(lac > 0.0F) || !(lbc > 0.0F))
        return 1.0F;
    return std::max({dot(ab, ac) / (lab * lac), -dot(ab, bc) / (lab * lbc),
                     dot(ac, bc) / (lac * lbc)});
}
// A brush may not thin a triangle past a tenth of a degree over the sliver
// floor, so rounding never lands one under it.
const float kCosGuard =
    std::cos((kSurfaceMinAngleDeg + 0.1F) * 3.14159265F / 180.0F);
} // namespace
namespace {
bool finite(Vec3 p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
// The voxel brushes' falloff, point for point.
float falloff(float u, SculptFalloff f) {
    if (f == SculptFalloff::constant)
        return u <= 1.0F ? 1.0F : 0.0F;
    const float x = std::clamp(1.0F - u, 0.0F, 1.0F);
    return f == SculptFalloff::linear ? x : x * x * (3.0F - 2.0F * x);
}
// Smooth and flatten relax toward a target; this is the fraction of the way a
// dab goes per unit of per-stroke share, as for the voxel brushes.
constexpr float kRelaxGain = 3.0F;
// Smooth's pull toward the ring centroid, per unit of that rate.
constexpr float kSmoothGain = 4.0F;
// Clay fills toward a plane above the brush's weighted mean, and that mean
// rises under its own clay as the stroke overlaps, so its plane sits higher
// than draw's step to build as much per stroke. Measured on the sheet
// (dcc_surface_tuning): with these, one stroke of each matches the reticle.
constexpr float kClayLift = 1.33F;
constexpr float kClayStripsLift = 1.16F;
// Clay Thumb's plane starts this tilted toward the stroke and leans further
// with every radius the stroke travels, up to the limit.
constexpr float kClayThumbFirstTilt = 0.17F; // ~10 degrees
constexpr float kClayThumbTiltPerRadius = 0.2F;
constexpr float kClayThumbMaxTilt = 0.79F; // ~45 degrees
// How hard Clay Thumb presses down behind its centre, against flatten.
constexpr float kClayThumbPress = 0.3F;
// A fixed value in [-1, 1] for dab `n` of a stroke and stream `k`, for
// jitter and random rotation.
float dab_noise(std::size_t n, std::uint64_t k) {
    std::uint64_t z = n * 3U + k + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    z ^= z >> 31U;
    return static_cast<float>(z >> 40U) / static_cast<float>(1U << 23U) - 1.0F;
}
// Multiplane Scrape's planes each lean 30 degrees from the surface, meeting
// at 120 degrees, as Blender's default.
constexpr float kMultiplaneCos = 0.8660254F;
constexpr float kMultiplaneSin = 0.5F;
// Reductions are summed in fixed blocks, then in block order, so the brush's
// plane is the same at any thread count.
constexpr std::size_t kBlock = 1024;

bool changes_topology(const SurfaceEdit &edit) {
    // Plain sculpt moves and masks touch only vertices. Every split, collapse,
    // flip or repair records at least one triangle, so this is both exact and
    // constant time for very large edits.
    return !edit.tri_before.empty() || !edit.tri_after.empty();
}

// --- journal encoding
// ----------------------------------------------------------
constexpr char kJournalMagic[8] = {'G', 'S', 'U', 'R', 'F', 'J', '1', '\n'};
constexpr std::uint32_t kRecordMagic = 0x52535347U;
constexpr std::uint32_t kApply = 1, kUndo = 2, kRedo = 3;

std::uint64_t checksum(const std::string &bytes) {
    std::uint64_t h = 1469598103934665603ULL;
    for (const char c : bytes) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}
template <class T> void put(std::string &out, T value) {
    char raw[sizeof(T)];
    std::memcpy(raw, &value, sizeof(T));
    out.append(raw, sizeof(T));
}
template <class T>
bool take(const std::string &in, std::size_t &at, T &value) {
    if (at + sizeof(T) > in.size())
        return false;
    std::memcpy(&value, in.data() + at, sizeof(T));
    at += sizeof(T);
    return true;
}
void put_tri(std::string &out, const SurfaceTriangleState &s) {
    put(out, s.id);
    for (const auto v : s.v)
        put(out, v);
    for (const auto o : s.o)
        put(out, o);
    put(out, s.leaf);
    // Bit 0 alive, bit 1 hidden, bit 31 the hand's, the rest the face set:
    // a journal written before any of them existed held only 0 or 1 here,
    // and reads the same.
    put(out, (s.hand ? 0x80000000U : 0U) |
                 (std::min(s.face_set, kSurfaceFaceSetMax) << 2U) |
                 (s.hidden ? 2U : 0U) | (s.alive ? 1U : 0U));
}
bool take_tri(const std::string &in, std::size_t &at,
              SurfaceTriangleState &s) {
    std::uint32_t alive{};
    bool ok = take(in, at, s.id);
    for (auto &v : s.v)
        ok = ok && take(in, at, v);
    for (auto &o : s.o)
        ok = ok && take(in, at, o);
    ok = ok && take(in, at, s.leaf) && take(in, at, alive);
    s.alive = (alive & 1U) != 0U;
    s.hidden = (alive & 2U) != 0U;
    s.face_set = (alive >> 2U) & kSurfaceFaceSetMax;
    s.hand = (alive & 0x80000000U) != 0U;
    return ok;
}
void put_vert(std::string &out, const SurfaceVertexState &s) {
    put(out, s.id);
    put(out, s.position.x);
    put(out, s.position.y);
    put(out, s.position.z);
    put(out, s.mask);
    put(out, s.corner);
    put(out, static_cast<std::uint32_t>(s.alive ? 1 : 0));
}
bool take_vert(const std::string &in, std::size_t &at, SurfaceVertexState &s) {
    std::uint32_t alive{};
    const bool ok = take(in, at, s.id) && take(in, at, s.position.x) &&
                    take(in, at, s.position.y) && take(in, at, s.position.z) &&
                    take(in, at, s.mask) && take(in, at, s.corner) &&
                    take(in, at, alive);
    s.alive = alive != 0;
    return ok;
}
std::string encode(const SurfaceEdit &e) {
    std::string out;
    out.reserve(32 + e.bytes());
    put(out, static_cast<std::uint64_t>(e.tri_before.size()));
    put(out, static_cast<std::uint64_t>(e.vert_before.size()));
    for (const auto &s : e.tri_before)
        put_tri(out, s);
    for (const auto &s : e.tri_after)
        put_tri(out, s);
    for (const auto &s : e.vert_before)
        put_vert(out, s);
    for (const auto &s : e.vert_after)
        put_vert(out, s);
    return out;
}
bool decode(const std::string &in, SurfaceEdit &e) {
    std::size_t at = 0;
    std::uint64_t tris{}, verts{};
    if (!take(in, at, tris) || !take(in, at, verts))
        return false;
    // Each state is at least 28 bytes; refuse counts the payload cannot hold.
    if (tris > in.size() / 28 || verts > in.size() / 28)
        return false;
    e.tri_before.resize(tris);
    e.tri_after.resize(tris);
    e.vert_before.resize(verts);
    e.vert_after.resize(verts);
    for (auto &s : e.tri_before)
        if (!take_tri(in, at, s))
            return false;
    for (auto &s : e.tri_after)
        if (!take_tri(in, at, s))
            return false;
    for (auto &s : e.vert_before)
        if (!take_vert(in, at, s))
            return false;
    for (auto &s : e.vert_after)
        if (!take_vert(in, at, s))
            return false;
    return at == in.size();
}
} // namespace

float DetailSettings::edge_length(float radius) const {
    float edge = 0.0F;
    switch (mode) {
    case DetailMode::relative:
        edge = std::clamp(relative, 0.01F, 1.0F) * radius;
        break;
    case DetailMode::constant:
        edge = constant;
        break;
    case DetailMode::screen:
        edge = pixels * world_per_pixel;
        break;
    case DetailMode::off:
        return 0.0F;
    }
    if (!(edge > 0.0F) || !std::isfinite(edge))
        return 0.0F;
    return std::max(edge, radius * 0.01F);
}

// --- session
// ---------------------------------------------------------------------

SurfaceSculptSession::SurfaceSculptSession(SurfaceMesh mesh,
                                           std::filesystem::path journal)
    : mesh_(std::move(mesh)), journal_(std::move(journal)) {
    if (journal_.empty())
        return;
    std::ofstream out(journal_, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("cannot create surface sculpt journal");
    out.write(kJournalMagic, sizeof kJournalMagic);
    const std::uint64_t base = mesh_.state_hash();
    out.write(reinterpret_cast<const char *>(&base), sizeof base);
    out.flush();
    if (!out)
        throw std::runtime_error("cannot write surface sculpt journal");
}

SurfaceSculptSession
SurfaceSculptSession::from_mesh(const Mesh &mesh,
                                std::filesystem::path journal,
                                const SurfaceRegions *regions) {
    return SurfaceSculptSession(
        SurfaceMesh::from_mesh(mesh, journal.empty() ? regions : nullptr),
        std::move(journal));
}

SurfaceSculptSession
SurfaceSculptSession::recover(const Mesh &base,
                              const std::filesystem::path &journal) {
    SurfaceSculptSession session(SurfaceMesh::from_mesh(base));
    std::ifstream in(journal, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open surface sculpt journal");
    char magic[sizeof kJournalMagic]{};
    std::uint64_t hash{};
    in.read(magic, sizeof magic);
    in.read(reinterpret_cast<char *>(&hash), sizeof hash);
    if (!in || std::memcmp(magic, kJournalMagic, sizeof magic) != 0)
        throw std::runtime_error("not a surface sculpt journal");
    if (hash != session.mesh_.state_hash())
        throw std::invalid_argument(
            "surface sculpt journal belongs to another mesh");
    const auto size =
        static_cast<std::uint64_t>(std::filesystem::file_size(journal));
    std::uint64_t valid = sizeof kJournalMagic + sizeof hash;
    for (;;) {
        std::uint32_t record{}, kind{};
        std::uint64_t length{}, sum{};
        in.read(reinterpret_cast<char *>(&record), sizeof record);
        in.read(reinterpret_cast<char *>(&kind), sizeof kind);
        in.read(reinterpret_cast<char *>(&length), sizeof length);
        if (!in || record != kRecordMagic ||
            length > size - std::min(size, valid + 16))
            break;
        std::string payload(static_cast<std::size_t>(length), '\0');
        in.read(payload.data(), static_cast<std::streamsize>(length));
        in.read(reinterpret_cast<char *>(&sum), sizeof sum);
        if (!in || sum != checksum(payload))
            break;
        if (kind == kApply) {
            SurfaceEdit edit;
            if (!decode(payload, edit))
                break;
            session.mesh_.apply_edit(edit, true);
            session.undo_.push_back(SurfaceRecord::from_edit(std::move(edit)));
            session.redo_.clear();
            if (session.undo_.size() > kSurfaceUndoDepth)
                session.undo_.erase(session.undo_.begin());
        } else if (kind == kUndo) {
            if (session.undo_.empty() ||
                session.undo_.back().kind != SurfaceRecord::Kind::edit)
                break;
            session.mesh_.apply_edit(session.undo_.back().edit, false);
            session.redo_.push_back(std::move(session.undo_.back()));
            session.undo_.pop_back();
        } else if (kind == kRedo) {
            if (session.redo_.empty() ||
                session.redo_.back().kind != SurfaceRecord::Kind::edit)
                break;
            session.mesh_.apply_edit(session.redo_.back().edit, true);
            session.undo_.push_back(std::move(session.redo_.back()));
            session.redo_.pop_back();
        } else {
            break;
        }
        valid = static_cast<std::uint64_t>(in.tellg());
        ++session.revision_;
    }
    in.close();
    // A torn tail would hide every record appended after it; cut it off.
    if (valid < size)
        std::filesystem::resize_file(journal, valid);
    session.journal_ = journal;
    return session;
}

void SurfaceSculptSession::journal_append(std::uint32_t kind,
                                          const SurfaceEdit *edit) const {
    if (journal_.empty())
        return;
    const std::string payload =
        edit != nullptr ? encode(*edit) : std::string{};
    std::ofstream out(journal_, std::ios::binary | std::ios::app);
    if (!out)
        throw std::runtime_error("cannot open surface sculpt journal");
    const std::uint64_t length = payload.size(), sum = checksum(payload);
    out.write(reinterpret_cast<const char *>(&kRecordMagic),
              sizeof kRecordMagic);
    out.write(reinterpret_cast<const char *>(&kind), sizeof kind);
    out.write(reinterpret_cast<const char *>(&length), sizeof length);
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.write(reinterpret_cast<const char *>(&sum), sizeof sum);
    out.flush();
    if (!out)
        throw std::runtime_error("cannot write surface sculpt journal");
}

void SurfaceSculptSession::push_record(SurfaceEdit edit) {
    if (edit.empty())
        return;
    last_record_bytes_ = edit.bytes();
    undo_.push_back(SurfaceRecord::from_edit(std::move(edit)));
    redo_.clear();
    try {
        journal_append(kApply, &undo_.back().edit);
    } catch (...) {
        mesh_.apply_edit(undo_.back().edit, false);
        undo_.pop_back();
        ++revision_;
        throw;
    }
    if (undo_.size() > kSurfaceUndoDepth)
        undo_.erase(undo_.begin());
}

std::size_t SurfaceSculptSession::history_bytes() const noexcept {
    std::size_t bytes = 0;
    for (const auto &e : undo_)
        bytes += e.bytes();
    for (const auto &e : redo_)
        bytes += e.bytes();
    return bytes;
}

void SurfaceSculptSession::begin() {
    if (open_ || pose_transform_open_ || filter_open_)
        return;
    open_ = true;
    mesh_.begin_edit();
    dabs_ = 0;
    previous_.reset();
    travelled_ = 0.0F;
    anchor_.reset();
    last_dab_.reset();
    grips_.clear();
    face_sets_chosen_ = false;
    rotate_reference_.reset();
    tips_.clear();
    layer_planes_.clear();
    layer_normals_.clear();
    layer_plane_valid_.clear();
    layer_origins_.clear();
    topology_components_.clear();
}

void SurfaceSculptSession::begin_topology_component(Vec3 center, float radius,
                                                    unsigned copy) {
    if (topology_components_.size() <= copy)
        topology_components_.resize(copy + 1);
    auto &component = topology_components_[copy];
    if (!component.empty())
        return;
    component.resize(mesh_.vertex_capacity(), 0U);
    const auto seed = mesh_.nearest_vertex(center, radius);
    if (seed == SurfaceMesh::npos)
        return;
    std::vector<std::uint32_t> queue{seed};
    component[seed] = 1U;
    std::vector<std::uint32_t> neighbours;
    for (std::size_t head = 0; head < queue.size(); ++head) {
        mesh_.ring(queue[head], neighbours);
        for (const auto vertex : neighbours) {
            if (component[vertex] != 0U)
                continue;
            component[vertex] = 1U;
            queue.push_back(vertex);
        }
    }
}

bool SurfaceSculptSession::in_topology_component(std::uint32_t vertex,
                                                 unsigned copy) const {
    if (copy >= topology_components_.size())
        return false;
    const auto &component = topology_components_[copy];
    return vertex < component.size() && component[vertex] != 0U;
}

void SurfaceSculptSession::finish() {
    if (!open_)
        return;
    open_ = false;
    anchor_.reset();
    grips_.clear();
    if (mark_hand_)
        (void)mesh_.mark_edit_as_hand();
    mark_hand_ = false;
    mesh_.set_guard_hand(false);
    push_record(mesh_.end_edit());
}

void SurfaceSculptSession::apply_record(SurfaceRecord &record, bool forward) {
    if (record.kind == SurfaceRecord::Kind::replace) {
        if (record.snapshot == nullptr)
            throw std::logic_error("surface replacement has no snapshot");
        (void)mesh_.clear_pose_weights();
        SurfaceMesh restored = std::move(*record.snapshot);
        *record.snapshot = std::move(mesh_);
        mesh_ = std::move(restored);
        pose_grip_ = {};
        return;
    }
    if (changes_topology(record.edit))
        (void)mesh_.clear_pose_weights();
    mesh_.apply_edit(record.edit, forward);
}

bool SurfaceSculptSession::undo() {
    if (open_ || pose_transform_open_ || filter_open_ || undo_.empty())
        return false;
    apply_record(undo_.back(), false);
    redo_.push_back(std::move(undo_.back()));
    undo_.pop_back();
    ++revision_;
    if (redo_.back().kind == SurfaceRecord::Kind::edit)
        journal_append(kUndo, nullptr);
    return true;
}
bool SurfaceSculptSession::redo() {
    if (open_ || pose_transform_open_ || filter_open_ || redo_.empty())
        return false;
    apply_record(redo_.back(), true);
    undo_.push_back(std::move(redo_.back()));
    redo_.pop_back();
    ++revision_;
    if (undo_.back().kind == SurfaceRecord::Kind::edit)
        journal_append(kRedo, nullptr);
    return true;
}

namespace {

void reproject_selection(SurfaceMesh &target, const SurfaceMesh &source,
                         float radius, bool include_pose) {
    if (!std::isfinite(radius) || radius <= 0.F)
        throw std::invalid_argument("invalid mask reprojection radius");
    std::vector<std::uint32_t> ids;
    std::vector<float> masks;
    std::vector<float> poses;
    for (std::uint32_t v = 0; v < target.vertex_capacity(); ++v) {
        if (!target.vertex_alive(v))
            continue;
        const auto nearest = source.nearest_vertex(target.position(v), radius);
        if (nearest == SurfaceMesh::npos)
            continue;
        ids.push_back(v);
        masks.push_back(source.mask(nearest));
        poses.push_back(source.pose_weight(nearest));
    }
    // The hand's triangles: a triangle is the hand's when the source vertex
    // nearest its centre was beside one.
    std::vector<std::uint32_t> hand;
    if (source.hand_count() != 0)
        for (std::uint32_t t = 0; t < target.triangle_capacity(); ++t) {
            if (!target.triangle_alive(t))
                continue;
            const auto c = target.triangle(t);
            const Vec3 a = target.position(c[0]), b = target.position(c[1]),
                       d = target.position(c[2]);
            const Vec3 centre{(a.x + b.x + d.x) / 3.F, (a.y + b.y + d.y) / 3.F,
                              (a.z + b.z + d.z) / 3.F};
            const auto nearest = source.nearest_vertex(centre, radius);
            if (nearest != SurfaceMesh::npos && source.touches_hand(nearest))
                hand.push_back(t);
        }
    if (ids.empty() && hand.empty())
        return;
    target.begin_edit();
    target.set_masks(ids, masks);
    target.set_hand(hand, true);
    (void)target.end_edit();
    if (include_pose)
        target.set_pose_weights(ids, poses);
}

} // namespace

void SurfaceSculptSession::reproject_mask_from(const SurfaceMesh &source,
                                               float radius) {
    if (open_)
        throw std::invalid_argument("invalid mask reprojection radius");
    reproject_selection(mesh_, source, radius, false);
    ++revision_;
}

void SurfaceSculptSession::reproject_selection_from(const SurfaceMesh &source,
                                                    float radius) {
    if (open_ || pose_transform_open_)
        throw std::invalid_argument("invalid selection reprojection state");
    reproject_selection(mesh_, source, radius, true);
    ++revision_;
}

bool SurfaceSculptSession::replace_mesh(SurfaceMesh next,
                                        const SurfaceMesh *mask_source,
                                        float mask_radius) {
    if (open_ || pose_transform_open_ || filter_open_ || !journal_.empty())
        return false;
    if (next.vertex_count() == 0 || next.triangle_count() == 0)
        return false;
    if (mask_source != nullptr && mask_radius > 0.F)
        reproject_selection(next, *mask_source, mask_radius, false);
    auto snapshot = std::make_unique<SurfaceMesh>(std::move(mesh_));
    mesh_ = std::move(next);
    (void)mesh_.clear_pose_weights();
    pose_grip_ = {};
    SurfaceRecord record;
    record.kind = SurfaceRecord::Kind::replace;
    record.snapshot = std::move(snapshot);
    last_record_bytes_ = record.bytes();
    undo_.push_back(std::move(record));
    redo_.clear();
    if (undo_.size() > kSurfaceUndoDepth)
        undo_.erase(undo_.begin());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::mask_all(bool invert) {
    if (open_)
        return false;
    std::vector<std::uint32_t> ids;
    std::vector<float> values;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v))
            continue;
        const float m = mesh_.mask(v);
        const float next = invert ? 1.0F - m : 0.0F;
        if (next == m)
            continue;
        ids.push_back(v);
        values.push_back(next);
    }
    if (ids.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_masks(ids, values);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}
bool SurfaceSculptSession::invert_mask() { return mask_all(true); }
bool SurfaceSculptSession::clear_mask() { return mask_all(false); }

bool SurfaceSculptSession::smooth_mask() {
    if (open_)
        return false;
    std::vector<std::uint32_t> ids;
    std::vector<float> values;
    std::vector<std::uint32_t> neighbours;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v))
            continue;
        mesh_.ring(v, neighbours);
        if (neighbours.empty())
            continue;
        double sum = static_cast<double>(mesh_.mask(v)) * 2.0;
        double count = 2.0;
        for (const auto n : neighbours) {
            sum += mesh_.mask(n);
            count += 1.0;
        }
        const float next = static_cast<float>(sum / count);
        if (next == mesh_.mask(v))
            continue;
        ids.push_back(v);
        values.push_back(next);
    }
    if (ids.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_masks(ids, values);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

namespace {

bool on_gesture_edge(SurfaceSculptSession::MaskGesturePoint p,
                     SurfaceSculptSession::MaskGesturePoint a,
                     SurfaceSculptSession::MaskGesturePoint b) {
    const float cross = (p.u - a.u) * (b.v - a.v) - (p.v - a.v) * (b.u - a.u);
    if (std::abs(cross) > 1e-6F)
        return false;
    return p.u >= std::min(a.u, b.u) - 1e-6F &&
           p.u <= std::max(a.u, b.u) + 1e-6F &&
           p.v >= std::min(a.v, b.v) - 1e-6F &&
           p.v <= std::max(a.v, b.v) + 1e-6F;
}

bool inside_gesture(
    SurfaceSculptSession::MaskGesturePoint p,
    std::span<const SurfaceSculptSession::MaskGesturePoint> polygon) {
    bool inside = false;
    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size();
         j = i++) {
        const auto a = polygon[j];
        const auto b = polygon[i];
        if (on_gesture_edge(p, a, b))
            return true;
        const bool crosses = (a.v > p.v) != (b.v > p.v);
        if (crosses && p.u < (b.u - a.u) * (p.v - a.v) / (b.v - a.v) + a.u)
            inside = !inside;
    }
    return inside;
}

} // namespace

bool SurfaceSculptSession::apply_mask_gesture(
    const SculptScreenProjection &screen,
    std::span<const MaskGesturePoint> polygon, bool erase) {
    if (open_ || polygon.size() < 3)
        return false;
    for (const auto point : polygon)
        if (!std::isfinite(point.u) || !std::isfinite(point.v))
            throw std::invalid_argument("invalid mask gesture point");
    std::vector<std::uint32_t> ids;
    std::vector<float> values;
    const float next = erase ? 0.0F : 1.0F;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v) || mesh_.mask(v) == next ||
            mesh_.vertex_hidden(v))
            continue;
        float u{}, projected_v{};
        if (!screen.project(mesh_.position(v), u, projected_v) ||
            !inside_gesture({u, projected_v}, polygon))
            continue;
        ids.push_back(v);
        values.push_back(next);
    }
    if (ids.empty())
        return false;
    mesh_.begin_edit();
    mesh_.set_masks(ids, values);
    push_record(mesh_.end_edit());
    ++revision_;
    return true;
}

bool SurfaceSculptSession::pose_all(bool invert) {
    if (open_ || pose_transform_open_)
        return false;
    std::vector<std::uint32_t> ids;
    std::vector<float> values;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v))
            continue;
        const float old = mesh_.pose_weight(v);
        const float next = invert ? 1.0F - old : 0.0F;
        if (next == old)
            continue;
        ids.push_back(v);
        values.push_back(next);
    }
    if (ids.empty())
        return false;
    mesh_.set_pose_weights(ids, values);
    ++revision_;
    return true;
}

bool SurfaceSculptSession::invert_pose() { return pose_all(true); }
bool SurfaceSculptSession::clear_pose() { return pose_all(false); }

bool SurfaceSculptSession::smooth_pose() {
    if (open_ || pose_transform_open_)
        return false;
    std::vector<std::uint32_t> ids;
    std::vector<float> values;
    std::vector<std::uint32_t> neighbours;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v))
            continue;
        mesh_.ring(v, neighbours);
        if (neighbours.empty())
            continue;
        double sum = static_cast<double>(mesh_.pose_weight(v)) * 2.0;
        double count = 2.0;
        for (const auto n : neighbours) {
            sum += mesh_.pose_weight(n);
            count += 1.0;
        }
        ids.push_back(v);
        values.push_back(static_cast<float>(sum / count));
    }
    if (ids.empty())
        return false;
    bool changed = false;
    for (std::size_t i = 0; i < ids.size(); ++i)
        changed = changed || values[i] != mesh_.pose_weight(ids[i]);
    if (!changed)
        return false;
    mesh_.set_pose_weights(ids, values);
    ++revision_;
    return true;
}

std::size_t SurfaceSculptSession::pose_vertex_count() const noexcept {
    std::size_t count = 0;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v)
        if (mesh_.vertex_alive(v) && mesh_.pose_weight(v) > 0.0F)
            ++count;
    return count;
}

std::optional<Vec3> SurfaceSculptSession::pose_centroid() const noexcept {
    Vec3 sum{};
    double total = 0.0;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v))
            continue;
        const double w = mesh_.pose_weight(v);
        if (!(w > 0.0))
            continue;
        const auto p = mesh_.position(v);
        sum.x += static_cast<float>(w * p.x);
        sum.y += static_cast<float>(w * p.y);
        sum.z += static_cast<float>(w * p.z);
        total += w;
    }
    return total > 0.0
               ? std::optional<Vec3>{mul(sum, static_cast<float>(1.0 / total))}
               : std::nullopt;
}

bool SurfaceSculptSession::begin_pose_transform() {
    if (open_ || pose_transform_open_ || filter_open_)
        return false;
    const auto pivot = pose_centroid();
    if (!pivot)
        return false;
    pose_grip_ = {};
    pose_pivot_ = *pivot;
    for (std::uint32_t v = 0;
         v < static_cast<std::uint32_t>(mesh_.vertex_capacity()); ++v) {
        if (!mesh_.vertex_alive(v) || !(mesh_.pose_weight(v) > 0.0F))
            continue;
        pose_grip_.ids.push_back(v);
        pose_grip_.start.push_back(mesh_.position(v));
        pose_grip_.weight.push_back(mesh_.pose_weight(v));
    }
    if (pose_grip_.ids.empty())
        return false;
    find_pose_frame();
    mesh_.begin_edit();
    pose_transform_open_ = true;
    return true;
}

// The base is the mean of the marked vertices that touch unmarked ones --
// under 1%, since erasing a marking leaves a trace rather than zero -- and
// the length runs from it through the weighted centroid. A marking with no
// such edge -- the whole mesh, or a closed part of it -- or whose centroid
// sits on its base, like a band, runs along its longest extent instead, from
// the end the axis starts at.
void SurfaceSculptSession::find_pose_frame() {
    const auto &ids = pose_grip_.ids;
    Vec3 base{};
    std::size_t edge = 0;
    std::vector<std::uint32_t> ring;
    constexpr float kMarked = 0.01F;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (pose_grip_.weight[i] < kMarked)
            continue;
        mesh_.ring(ids[i], ring);
        for (const auto r : ring)
            if (!(mesh_.pose_weight(r) >= kMarked)) {
                base = add(base, pose_grip_.start[i]);
                ++edge;
                break;
            }
    }
    Vec3 axis{};
    if (edge > 0) {
        base = mul(base, 1.0F / static_cast<float>(edge));
        axis = sub(pose_pivot_, base);
    }
    float extent = 0.0F;
    for (const auto &p : pose_grip_.start)
        extent = std::max(extent, length(sub(p, pose_pivot_)));
    if (edge == 0 || length(axis) < extent * 0.05F) {
        // The covariance's leading eigenvector, by power iteration.
        double c[3][3]{};
        for (const auto &p : pose_grip_.start) {
            const Vec3 d = sub(p, pose_pivot_);
            const double v[3]{d.x, d.y, d.z};
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    c[a][b] += v[a] * v[b];
        }
        double e[3]{1.0, 0.7, 0.3};
        for (int step = 0; step < 48; ++step) {
            double n[3]{};
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    n[a] += c[a][b] * e[b];
            const double size =
                std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (!(size > 0.0))
                break;
            for (int a = 0; a < 3; ++a)
                e[a] = n[a] / size;
        }
        axis = {static_cast<float>(e[0]), static_cast<float>(e[1]),
                static_cast<float>(e[2])};
        float low = 0.0F;
        for (const auto &p : pose_grip_.start)
            low = std::min(low, dot(sub(p, pose_pivot_), unit(axis)));
        base = add(pose_pivot_, mul(unit(axis), low));
    }
    axis = unit(axis);
    if (length(axis) == 0.0F)
        axis = {0.0F, 1.0F, 0.0F};
    float reach = 0.0F;
    for (const auto &p : pose_grip_.start)
        reach = std::max(reach, dot(sub(p, base), axis));
    pose_frame_ = {base, axis, std::max(reach, 1e-6F)};
}

// Moves each gripped vertex toward its target by its weight, as the rigid
// transforms do.
bool SurfaceSculptSession::apply_pose_targets(std::vector<Vec3> &next) {
    for (std::size_t i = 0; i < next.size(); ++i)
        next[i] =
            add(pose_grip_.start[i],
                mul(sub(next[i], pose_grip_.start[i]), pose_grip_.weight[i]));
    guard_moves(pose_grip_.ids, next);
    mesh_.move_vertices(pose_grip_.ids, next);
    last_effect_ = {pose_grip_.ids.size(), 0.0F, {}};
    ++revision_;
    return true;
}

bool SurfaceSculptSession::update_pose_bend(Vec3 toward, float radians) {
    if (!pose_transform_open_ || !finite(toward) || !std::isfinite(radians))
        return false;
    const auto [base, u, span] = pose_frame_;
    // Bending by a negative angle is bending the other way.
    Vec3 v = sub(toward, mul(u, dot(toward, u)));
    if (radians < 0.0F) {
        radians = -radians;
        v = mul(v, -1.0F);
    }
    v = unit(v);
    std::vector<Vec3> next(pose_grip_.start);
    if (length(v) == 0.0F || radians < 1e-6F)
        return apply_pose_targets(next);
    // The base's cross-section stays; the axis becomes an arc of radius
    // span / radians whose centre lies along v, and every point keeps its
    // offset from the axis in the arc's turning frame. Past the tip the arc
    // carries on straight, along its last tangent.
    const float radius = span / radians;
    for (auto &p : next) {
        const Vec3 d = sub(p, base);
        const float s = dot(d, u);
        if (s <= 0.0F)
            continue;
        const float t = dot(d, v);
        const Vec3 rest = sub(d, add(mul(u, s), mul(v, t)));
        const float phi = std::min(s, span) / radius;
        const float c = std::cos(phi), n = std::sin(phi);
        Vec3 moved =
            add(mul(u, (radius - t) * n), mul(v, radius - (radius - t) * c));
        if (s > span)
            moved = add(moved, mul(add(mul(u, c), mul(v, n)), s - span));
        p = add(add(base, moved), rest);
    }
    return apply_pose_targets(next);
}

bool SurfaceSculptSession::update_pose_twist(float radians) {
    if (!pose_transform_open_ || !std::isfinite(radians))
        return false;
    const auto [base, u, span] = pose_frame_;
    std::vector<Vec3> next(pose_grip_.start);
    for (auto &p : next) {
        const Vec3 d = sub(p, base);
        const float s = dot(d, u);
        if (s <= 0.0F)
            continue;
        const float angle = radians * std::min(s / span, 1.0F);
        const float c = std::cos(angle), n = std::sin(angle);
        const Vec3 turned = add(add(mul(d, c), mul(cross(u, d), n)),
                                mul(u, dot(u, d) * (1.0F - c)));
        p = add(base, turned);
    }
    return apply_pose_targets(next);
}

bool SurfaceSculptSession::update_pose_warp(float tip_scale) {
    if (!pose_transform_open_ || !std::isfinite(tip_scale) ||
        !(tip_scale >= 0.0F))
        return false;
    const auto [base, u, span] = pose_frame_;
    std::vector<Vec3> next(pose_grip_.start);
    for (auto &p : next) {
        const Vec3 d = sub(p, base);
        const float s = dot(d, u);
        if (s <= 0.0F)
            continue;
        const float scale =
            1.0F + (tip_scale - 1.0F) * std::min(s / span, 1.0F);
        const Vec3 along = mul(u, s);
        p = add(base, add(along, mul(sub(d, along), scale)));
    }
    return apply_pose_targets(next);
}

bool SurfaceSculptSession::apply_pose_transform(Vec3 translation, Vec3 axis,
                                                float radians, float scale) {
    if (!pose_transform_open_ || !finite(translation) || !finite(axis) ||
        !std::isfinite(radians) || !std::isfinite(scale) || !(scale > 0.0F))
        return false;
    axis = unit(axis);
    if (length(axis) == 0.0F)
        axis = {0.0F, 0.0F, 1.0F};
    const float c = std::cos(radians), s = std::sin(radians);
    std::vector<Vec3> next(pose_grip_.ids.size());
    for (std::size_t i = 0; i < next.size(); ++i) {
        const Vec3 relative =
            mul(sub(pose_grip_.start[i], pose_pivot_), scale);
        const Vec3 rotated =
            add(add(mul(relative, c), mul(cross(axis, relative), s)),
                mul(axis, dot(axis, relative) * (1.0F - c)));
        const Vec3 transformed = add(add(pose_pivot_, rotated), translation);
        next[i] =
            add(pose_grip_.start[i], mul(sub(transformed, pose_grip_.start[i]),
                                         pose_grip_.weight[i]));
    }
    guard_moves(pose_grip_.ids, next);
    mesh_.move_vertices(pose_grip_.ids, next);
    last_effect_ = {pose_grip_.ids.size(), 0.0F, {}};
    ++revision_;
    return true;
}

bool SurfaceSculptSession::update_pose_translation(Vec3 offset) {
    return apply_pose_transform(offset, {0.0F, 0.0F, 1.0F}, 0.0F, 1.0F);
}
bool SurfaceSculptSession::update_pose_rotation(Vec3 axis, float radians) {
    return apply_pose_transform({}, axis, radians, 1.0F);
}
bool SurfaceSculptSession::update_pose_scale(float scale) {
    return apply_pose_transform({}, {0.0F, 0.0F, 1.0F}, 0.0F, scale);
}

bool SurfaceSculptSession::finish_pose_transform(bool keep) {
    if (!pose_transform_open_)
        return false;
    pose_transform_open_ = false;
    auto edit = mesh_.end_edit();
    pose_grip_ = {};
    if (edit.empty())
        return false;
    if (keep)
        push_record(std::move(edit));
    else {
        mesh_.apply_edit(edit, false);
        ++revision_;
    }
    return true;
}

std::optional<SurfaceHit> SurfaceSculptSession::hit(Vec3 origin,
                                                    Vec3 direction) const {
    return mesh_.raycast(origin, direction, false);
}
std::optional<SurfaceHit>
SurfaceSculptSession::stroke_point(Vec3 origin, Vec3 direction) const {
    return mesh_.raycast(origin, direction, open_);
}
Mesh SurfaceSculptSession::mesh(MeshId id, std::string name) const {
    return mesh_.to_mesh(id, std::move(name));
}

void SurfaceSculptSession::set_view_direction(std::optional<Vec3> direction) {
    if (direction && finite(*direction) && length(*direction) > 0.0F)
        view_ = unit(*direction);
    else
        view_.reset();
}

float SurfaceSculptSession::auto_mask_factor(std::uint32_t v,
                                             const SurfaceBrush &b) const {
    if (mesh_.vertex_hidden(v))
        return 0.0F;
    if (!b.auto_mask_cavity && !b.auto_mask_boundary &&
        !b.auto_mask_front_faces && !b.auto_mask_occlusion &&
        !b.auto_mask_face_set)
        return 1.0F;
    float factor = 1.0F;
    if (b.auto_mask_face_set) {
        std::vector<std::uint32_t> around;
        mesh_.triangles_around(v, around);
        std::size_t in = 0;
        for (const auto t : around)
            in += mesh_.face_set(t) == mask_face_set_ ? 1U : 0U;
        if (in == 0)
            return 0.0F;
        if (in < around.size())
            factor *= 0.5F;
    }
    const Vec3 p = mesh_.position(v);
    const Vec3 n = mesh_.normal(v);
    std::vector<std::uint32_t> ring;
    if (b.auto_mask_boundary || b.auto_mask_cavity)
        mesh_.ring(v, ring);
    if (b.auto_mask_boundary) {
        if (mesh_.on_boundary(v))
            return 0.0F;
        for (const auto r : ring)
            if (mesh_.on_boundary(r)) {
                factor *= 0.5F;
                break;
            }
    }
    if (b.auto_mask_cavity && !ring.empty()) {
        // Curvature across the ring -- twice the ring's height above the
        // vertex along its normal over the squared edge -- in units of the
        // brush radius, so the same hollow reads the same at any mesh density:
        // positive in a hollow, negative on a peak, zero on a plane, which
        // gets half.
        Vec3 sum{};
        float squares = 0.0F;
        for (const auto r : ring) {
            const Vec3 e = sub(mesh_.position(r), p);
            sum = add(sum, mesh_.position(r));
            squares += dot(e, e);
        }
        const float count = static_cast<float>(ring.size());
        const float height = dot(n, sub(mul(sum, 1.0F / count), p));
        const float mean_square = squares / count;
        float w = 0.5F;
        if (mean_square > 0.0F) {
            const float curvature = 2.0F * height / mean_square * b.radius;
            w = std::clamp(0.5F + 0.5F * curvature, 0.0F, 1.0F);
        }
        if (b.auto_mask_cavity_invert)
            w = 1.0F - w;
        factor *= w;
    }
    if (view_ && (b.auto_mask_front_faces || b.auto_mask_occlusion)) {
        const Vec3 toward_eye = mul(*view_, -1.0F);
        if (b.auto_mask_front_faces) {
            // Full facing the view, fading out as the surface turns edge on.
            const float t = std::clamp(dot(n, toward_eye) / 0.35F, 0.0F, 1.0F);
            factor *= t * t * (3.0F - 2.0F * t);
        }
        if (b.auto_mask_occlusion && factor > 0.0F) {
            const auto box = mesh_.bounds();
            const float lift =
                box ? 1e-4F * length(sub(box->second, box->first)) : 1e-4F;
            const Vec3 origin =
                add(p, add(mul(n, lift), mul(toward_eye, lift)));
            if (mesh_.raycast(origin, toward_eye, false))
                return 0.0F;
        }
    }
    return factor;
}

void SurfaceSculptSession::set_stencil(const SculptStencil *stencil,
                                       const SculptScreenProjection *screen) {
    stencil_ = stencil;
    screen_ = screen;
}

bool SurfaceSculptSession::dab(Vec3 point, const SurfaceBrush &brush,
                               float pressure) {
    if (!open_ || dabs_ >= kSurfaceStrokeDabs || !finite(point))
        return false;
    SurfaceBrush b = brush;
    if (!(b.radius > 0.0F) || !std::isfinite(b.radius))
        return false;
    b.strength = std::clamp(std::isfinite(b.strength) ? b.strength
                                                      : kSculptDefaultStrength,
                            0.01F, 1.0F);
    b.spacing = std::clamp(std::isfinite(b.spacing) ? b.spacing : 0.2F, 0.01F,
                           kSculptMaxSpacing);
    const float press =
        std::clamp(std::isfinite(pressure) ? pressure : 1.0F, 0.0F, 1.0F);
    const float curve = std::pow(press, std::max(b.pressure_gamma, 0.05F));
    if (!face_sets_chosen_) {
        face_sets_chosen_ = true;
        const std::uint32_t under = face_set_near(point, b.radius);
        mask_face_set_ = under;
        paint_face_set_ = b.invert && under != 0U ? under : next_face_set();
    }
    if (b.mode == SurfaceBrushMode::grab ||
        b.mode == SurfaceBrushMode::rotate ||
        b.mode == SurfaceBrushMode::elastic)
        return grab_dab(point, b, curve);
    if (b.mode == SurfaceBrushMode::snake_hook)
        return snake_hook_dab(point, b, curve);
    return placed_dab(point, b, press);
}

namespace {

// Elastic Deform reaches this many radii and fades out over the outer half,
// where the Kelvinlet has fallen to a fraction of its pull.
constexpr float kElasticReach = 4.0F;

// A regularised Kelvinlet (de Goes and James 2017): how far a point `r`
// from where an elastic solid is pulled by `force` moves, scaled so the
// point pulled moves exactly `force`. Poisson's ratio 0.4, as Blender uses.
Vec3 kelvinlet(Vec3 r, Vec3 force, float radius) {
    constexpr float kA = 1.0F;
    constexpr float kB = kA / (4.0F * (1.0F - 0.4F));
    const float eps2 = radius * radius;
    const float re = std::sqrt(dot(r, r) + eps2);
    const float re3 = re * re * re;
    const float at_centre = (kA - kB) / radius + kA / (2.0F * radius);
    const Vec3 u = add(mul(force, (kA - kB) / re + kA * eps2 / (2.0F * re3)),
                       mul(r, kB / re3 * dot(r, force)));
    return mul(u, 1.0F / at_centre);
}

// Turns p about the axis through `centre` by `angle`, Rodrigues' formula.
Vec3 turned(Vec3 p, Vec3 centre, Vec3 axis, float angle) {
    const Vec3 r = sub(p, centre);
    const float c = std::cos(angle), s = std::sin(angle);
    return add(centre, add(add(mul(r, c), mul(cross(axis, r), s)),
                           mul(axis, dot(axis, r) * (1.0F - c))));
}

} // namespace

// Grab, Rotate and Elastic Deform hold what was under the first dab and
// move it from where it started, so each event places the grip afresh
// rather than adding to the last.
void SurfaceSculptSession::capture_grip(Vec3 point, const SurfaceBrush &b) {
    const auto copies = symmetry_copies(b);
    const auto copy_count = static_cast<unsigned>(copies.size());
    const bool elastic = b.mode == SurfaceBrushMode::elastic;
    const float reach = elastic ? kElasticReach * b.radius : b.radius;
    // Refine before capturing IDs. A tiny brush inside a coarse triangle
    // otherwise grabs nothing, or pulls just one vertex into a spike. Never
    // change topology once the grip is held. Respect the same restrictions
    // as placed brushes, including hidden geometry and topology auto-mask.
    RefineStats topology;
    if (!b.auto_mask_topology)
        if (const float edge = detail_.edge_length(b.radius); edge > 0.F)
            for (const auto &copy : copies) {
                const Vec3 centre = transformed(point, copy);
                if (hidden_near(centre, reach))
                    continue;
                const auto refined = mesh_.refine(
                    centre, reach, edge, detail_.refine, detail_.budget);
                topology.splits += refined.splits;
                topology.collapses += refined.collapses;
                topology.flips += refined.flips;
                topology.repaired += refined.repaired;
            }
    clear_pose_after_topology(topology);
    last_effect_ = {0, 0.F, topology};
    if (topology.total() > 0)
        ++revision_;
    anchor_ = point;
    grips_.clear();
    // The axis Rotate turns about: the surface normal where it began.
    grab_axis_ = {0.0F, 0.0F, 1.0F};
    if (const auto v = mesh_.nearest_vertex(point, b.radius);
        v != SurfaceMesh::npos)
        grab_axis_ = mesh_.normal(v);
    // Every copy holds every vertex in its reach, even one another copy
    // holds too: near the mirror plane the copies overlap, and handing a
    // vertex to whichever copy came first moved the mirror side with the
    // unmirrored pull. grab_dab combines the copies per vertex.
    for (unsigned copy = 0; copy < copy_count; ++copy) {
        const Vec3 centre = transformed(point, copies[copy]);
        if (b.auto_mask_topology)
            begin_topology_component(centre, b.radius, copy);
        std::vector<std::uint32_t> ids;
        mesh_.vertices_in_sphere(centre, reach, ids);
        Grip grip;
        grip.copy = copy;
        for (const auto v : ids) {
            if (b.auto_mask_topology && !in_topology_component(v, copy))
                continue;
            const float d = length(sub(mesh_.position(v), centre));
            float shape = 1.0F;
            if (elastic) {
                // The Kelvinlet shapes the move; this only lets it end.
                const float t = std::clamp((d - 0.5F * reach) / (0.5F * reach),
                                           0.0F, 1.0F);
                shape = 1.0F - t * t * (3.0F - 2.0F * t);
            } else {
                shape = falloff(d / b.radius, b.falloff);
            }
            const float w =
                shape * (1.0F - mesh_.mask(v)) * auto_mask_factor(v, b);
            if (!(w > 0.0F))
                continue;
            grip.ids.push_back(v);
            grip.start.push_back(mesh_.position(v));
            grip.weight.push_back(w);
        }
        grips_.push_back(std::move(grip));
    }
}

bool SurfaceSculptSession::grab_dab(Vec3 point, const SurfaceBrush &b,
                                    float curve) {
    if (!anchor_) {
        capture_grip(point, b);
        return last_effect_.topology.total() > 0;
    }
    const auto copies = symmetry_copies(b);
    const Vec3 offset = sub(point, *anchor_);
    // Rotate: the pointer's turn about the anchor, in the plane across the
    // axis, from the direction it first left the anchor in.
    float angle = 0.0F;
    if (b.mode == SurfaceBrushMode::rotate) {
        const Vec3 flat =
            sub(offset, mul(grab_axis_, dot(offset, grab_axis_)));
        if (!rotate_reference_ && length(flat) > 0.1F * b.radius)
            rotate_reference_ = unit(flat);
        if (!rotate_reference_)
            return false;
        const Vec3 now = unit(flat);
        angle = std::atan2(dot(cross(*rotate_reference_, now), grab_axis_),
                           dot(*rotate_reference_, now));
        if (b.invert)
            angle = -angle;
    }
    // Each copy's move, summed per vertex. Elastic Deform is a sum of
    // Kelvinlets, so overlapping copies superpose as forces do. Grab and
    // Rotate divide by the copies' summed weight once it passes one, so a
    // vertex both copies hold fully (one on the mirror plane) takes their
    // mean -- it follows the pointer and stays on the plane -- and the
    // result is a mirror image either way.
    std::vector<std::uint32_t> ids;
    std::vector<Vec3> starts, steps;
    std::vector<float> weights;
    std::unordered_map<std::uint32_t, std::size_t> slot;
    for (const auto &grip : grips_) {
        const auto &copy = copies[grip.copy];
        const Vec3 d = transformed_vector(offset, copy);
        const Vec3 centre = transformed(*anchor_, copy);
        // A mirrored copy turns the other way.
        const bool mirrored_copy = (std::popcount(copy.mirror) & 1) != 0;
        const Vec3 axis = transformed_vector(grab_axis_, copy);
        for (std::size_t i = 0; i < grip.ids.size(); ++i) {
            const Vec3 start = grip.start[i];
            Vec3 step{};
            switch (b.mode) {
            case SurfaceBrushMode::rotate:
                step = sub(turned(start, centre, axis,
                                  (mirrored_copy ? -angle : angle) *
                                      grip.weight[i] * curve),
                           start);
                break;
            case SurfaceBrushMode::elastic:
                step = mul(kelvinlet(sub(start, centre), d, b.radius),
                           grip.weight[i] * curve);
                break;
            default:
                step = mul(d, grip.weight[i] * curve);
                break;
            }
            const auto [it, fresh] = slot.try_emplace(grip.ids[i], ids.size());
            if (fresh) {
                ids.push_back(grip.ids[i]);
                starts.push_back(start);
                steps.push_back(step);
                weights.push_back(grip.weight[i]);
            } else {
                steps[it->second] = add(steps[it->second], step);
                weights[it->second] += grip.weight[i];
            }
        }
    }
    if (ids.empty())
        return false;
    const bool superpose = b.mode == SurfaceBrushMode::elastic;
    std::vector<Vec3> positions(ids.size());
    float peak = 0.0F;
    for (std::size_t k = 0; k < ids.size(); ++k) {
        const float share =
            superpose ? 1.0F : 1.0F / std::max(weights[k], 1.0F);
        const Vec3 step = mul(steps[k], share);
        positions[k] = add(starts[k], step);
        peak = std::max(peak, length(step));
    }
    // Guarded like any brush. No topology while the grip is held: a
    // collapse would retire vertices the grip still carries.
    guard_moves(ids, positions);
    mesh_.move_vertices(ids, positions);
    last_effect_ = {ids.size(), peak, {}};
    ++dabs_;
    ++revision_;
    return true;
}

bool SurfaceSculptSession::snake_hook_dab(Vec3 point, const SurfaceBrush &b,
                                          float curve) {
    const auto copies = symmetry_copies(b);
    const auto copy_count = static_cast<unsigned>(copies.size());
    // Snake hook drags the surface at its tip along with the pointer,
    // refining as it goes, so a pull draws out a limb with triangles along
    // its length.
    if (!anchor_) {
        anchor_ = point;
        previous_ = point;
        tips_.resize(copy_count);
        for (unsigned copy = 0; copy < copy_count; ++copy) {
            tips_[copy] = transformed(point, copies[copy]);
            if (b.auto_mask_topology)
                begin_topology_component(tips_[copy], b.radius, copy);
        }
        return false;
    }
    const Vec3 delta = sub(point, *previous_);
    previous_ = point;
    const float travel = length(delta);
    if (!(travel > 1e-4F * b.radius))
        return false;
    // Long moves go in steps of at most a fifth of the radius, each
    // refined before it moves, so no step stretches a triangle past what
    // the next refinement repairs.
    const int steps =
        std::max(1, static_cast<int>(std::ceil(travel / (0.2F * b.radius))));
    const Vec3 step = mul(delta, 1.0F / static_cast<float>(steps));
    SnakeStep move{b, step, curve, {}};
    for (int s = 0; s < steps && dabs_ < kSurfaceStrokeDabs; ++s, ++dabs_)
        for (unsigned copy = 0; copy < copy_count; ++copy)
            move_snake_tip(move, copy);
    last_effect_ = move.effect;
    ++revision_;
    return true;
}

void SurfaceSculptSession::move_snake_tip(SnakeStep &move, unsigned copy) {
    const auto &b = move.brush;
    const Vec3 step = move.offset;
    const float curve = move.curve;
    auto &effect = move.effect;
    const auto copies = symmetry_copies(b);
    const Vec3 d = transformed_vector(step, copies[copy]);
    const Vec3 tip = tips_[copy];
    if (!b.auto_mask_topology && !hidden_near(tip, b.radius)) {
        if (const float edge = detail_.edge_length(b.radius); edge > 0.0F) {
            const auto stats = mesh_.refine(tip, b.radius, edge,
                                            detail_.refine, detail_.budget);
            effect.topology.splits += stats.splits;
            effect.topology.collapses += stats.collapses;
            effect.topology.flips += stats.flips;
            effect.topology.repaired += stats.repaired;
        }
    }
    std::vector<std::uint32_t> ids;
    mesh_.vertices_in_sphere(tip, b.radius, ids);
    std::vector<std::uint32_t> moving;
    std::vector<Vec3> positions;
    for (const auto v : ids) {
        if (b.auto_mask_topology && !in_topology_component(v, copy))
            continue;
        const float w = falloff(length(sub(mesh_.position(v), tip)) / b.radius,
                                b.falloff) *
                        (1.0F - mesh_.mask(v)) * auto_mask_factor(v, b);
        if (!(w > 0.0F))
            continue;
        moving.push_back(v);
        positions.push_back(add(mesh_.position(v), mul(d, w * curve)));
    }
    guard_moves(moving, positions);
    if (!moving.empty())
        mesh_.move_vertices(moving, positions);
    if (!b.auto_mask_topology && !hidden_near(tip, b.radius)) {
        if (const float edge = detail_.edge_length(b.radius);
            edge > 0.0F && !moving.empty()) {
            const auto tidied = mesh_.tidy(tip, 1.25F * b.radius, edge,
                                           detail_.budget / 4 + 1);
            effect.topology.splits += tidied.splits;
            effect.topology.collapses += tidied.collapses;
            effect.topology.flips += tidied.flips;
            effect.topology.repaired += tidied.repaired;
        }
    }
    effect.vertices += moving.size();
    effect.peak = std::max(effect.peak, length(d) * curve);
    tips_[copy] = add(tip, mul(d, curve));
}

bool SurfaceSculptSession::placed_dab(Vec3 point, const SurfaceBrush &b,
                                      float press) {
    const std::uint64_t before = revision_;
    const auto copies = symmetry_copies(b);
    const auto copy_count = static_cast<unsigned>(copies.size());
    // Placed brushes: dabs every `spacing` along the pointer's path, carrying
    // the distance travelled since the last one, pressure interpolated between
    // events.
    const float spacing = b.radius * b.spacing;
    struct Sample {
        Vec3 position;
        float pressure;
    };
    std::vector<Sample> samples;
    if (!previous_) {
        anchor_ = point;
        samples.push_back({point, press});
        travelled_ = 0.0F;
    } else {
        const Vec3 from = *previous_;
        const Vec3 d = sub(point, from);
        const float distance = length(d);
        float t = spacing - travelled_;
        while (t <= distance && dabs_ + samples.size() < kSurfaceStrokeDabs) {
            const float u = t / distance;
            samples.push_back({add(from, mul(d, u)),
                               std::lerp(previous_pressure_, press, u)});
            t += spacing;
        }
        travelled_ = distance - (t - spacing);
    }
    previous_ = point;
    previous_pressure_ = press;
    const float jitter =
        std::clamp(std::isfinite(b.jitter) ? b.jitter : 0.0F, 0.0F, 1.0F);
    for (const auto &s : samples) {
        const Vec3 direction =
            last_dab_ ? sub(s.position, *last_dab_) : Vec3{};
        last_dab_ = s.position;
        Vec3 at = s.position;
        if (jitter > 0.0F) {
            // Across the surface where the dab lands, by an amount fixed by
            // the dab's number.
            Vec3 normal{0.0F, 0.0F, 1.0F};
            if (const auto v = mesh_.nearest_vertex(at, b.radius);
                v != SurfaceMesh::npos)
                normal = mesh_.normal(v);
            const Vec3 axis = std::abs(normal.x) < 0.9F
                                  ? Vec3{1.0F, 0.0F, 0.0F}
                                  : Vec3{0.0F, 1.0F, 0.0F};
            const Vec3 u = unit(cross(axis, normal));
            const Vec3 w = cross(normal, u);
            at = add(at, mul(add(mul(u, dab_noise(dabs_, 0)),
                                 mul(w, dab_noise(dabs_, 1))),
                             jitter * b.radius));
        }
        for (unsigned copy = 0; copy < copy_count; ++copy)
            apply_dab(transformed(at, copies[copy]), s.pressure, b,
                      transformed_vector(direction, copies[copy]), copy);
        ++dabs_;
    }
    return revision_ != before;
}

void SurfaceSculptSession::guard_moves(std::span<const std::uint32_t> ids,
                                       std::vector<Vec3> &next) {
    // No move turns a triangle over, thins one into a sliver (or a sliver
    // further), or folds one against its neighbours. A vertex whose move would
    // has it halved, four times, then dropped, until a round flags nothing --
    // dropping a move is itself a change the moves beside it are checked
    // against. Each round reads the previous round's scales, so the result
    // does not depend on the order anything is visited in. Every triangle's
    // normal is computed once a round, as it stands and as proposed, and the
    // verdicts read those: a fold test looks at four triangles, and
    // recomputing a neighbour's normal for every triangle that looks at it was
    // most of this function's time.
    const std::size_t n = ids.size();
    if (n == 0)
        return;
    auto &slot = region_slot_;
    if (slot.size() < mesh_.vertex_capacity())
        slot.resize(mesh_.vertex_capacity(), -1);
    for (std::size_t i = 0; i < n; ++i)
        slot[ids[i]] = static_cast<std::int32_t>(i);
    const auto moves = [&](std::uint32_t v) {
        const auto s = slot[v];
        return s >= 0 &&
               !(next[static_cast<std::size_t>(s)] == mesh_.position(v));
    };
    // Every triangle with a moving corner, once: listed by whichever of its
    // moving corners comes first in the region, so no list needs merging.
    constexpr std::size_t kGrain = 512;
    std::vector<std::vector<std::uint32_t>> parts((n + kGrain - 1) / kGrain);
    detail::parallel_for(
        parts.size(), 1, [&](std::size_t begin, std::size_t end) {
            std::vector<std::uint32_t> around;
            for (std::size_t blk = begin; blk < end; ++blk)
                for (std::size_t i = blk * kGrain;
                     i < std::min(n, (blk + 1) * kGrain); ++i) {
                    if (!moves(ids[i]))
                        continue;
                    mesh_.triangles_around(ids[i], around);
                    for (const auto t : around) {
                        bool first = true;
                        for (const auto w : mesh_.triangle(t))
                            if (const auto s = slot[w];
                                s >= 0 && static_cast<std::size_t>(s) < i &&
                                moves(w))
                                first = false;
                        if (first)
                            parts[blk].push_back(t);
                    }
                }
        });
    std::vector<std::uint32_t> inner;
    for (const auto &p : parts)
        inner.insert(inner.end(), p.begin(), p.end());
    const std::size_t listed = inner.size();
    auto &triangle_slot = region_triangle_slot_;
    if (triangle_slot.size() < mesh_.triangle_capacity())
        triangle_slot.resize(mesh_.triangle_capacity(), -1);
    for (std::size_t j = 0; j < listed; ++j)
        triangle_slot[inner[j]] = static_cast<std::int32_t>(j);
    // The triangles across the listed ones' edges, which the fold test also
    // reads: after the listed ones, each once, in listing order.
    std::vector<std::uint32_t> tris = inner;
    for (std::size_t j = 0; j < listed; ++j)
        for (std::uint32_t k = 3 * inner[j]; k < 3 * inner[j] + 3; ++k)
            if (const std::uint32_t o = mesh_.opposite(k);
                o != dcc::SurfaceMesh::npos && triangle_slot[o / 3] < 0) {
                triangle_slot[o / 3] = static_cast<std::int32_t>(tris.size());
                tris.push_back(o / 3);
            }
    std::vector<float> scale(n, 1.0F);
    const auto proposed = [&](std::uint32_t v) {
        const Vec3 p = mesh_.position(v);
        const auto s = slot[v];
        if (s < 0)
            return p;
        const auto i = static_cast<std::size_t>(s);
        return add(p, mul(sub(next[i], p), scale[i]));
    };
    const auto face = [&](std::uint32_t t, bool now) {
        const auto tri = mesh_.triangle(t);
        const Vec3 a = now ? proposed(tri[0]) : mesh_.position(tri[0]);
        const Vec3 bb = now ? proposed(tri[1]) : mesh_.position(tri[1]);
        const Vec3 c = now ? proposed(tri[2]) : mesh_.position(tri[2]);
        return unit(cross(sub(bb, a), sub(c, a)));
    };
    std::vector<Vec3> was_normal(tris.size()), now_normal(tris.size());
    detail::parallel_for(
        tris.size(), 1024, [&](std::size_t begin, std::size_t end) {
            for (std::size_t j = begin; j < end; ++j) {
                was_normal[j] = face(tris[j], false);
                now_normal[j] =
                    j < listed ? face(tris[j], true) : was_normal[j];
            }
        });
    // A triangle's unit normal, from the cache; one further out than the
    // cache reaches cannot be moved by this dab and is read as it stands.
    const auto normal_of = [&](std::uint32_t t, bool now) {
        const auto s = triangle_slot[t];
        if (s < 0)
            return mesh_.face_normal(t);
        const auto j = static_cast<std::size_t>(s);
        return now ? now_normal[j] : was_normal[j];
    };
    // What quality() calls folded: facing against the sum of the unit normals
    // across its edges -- with every vertex as it stands, or as proposed.
    const auto folded = [&](std::uint32_t t, bool now) {
        Vec3 sum{};
        for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k)
            if (const std::uint32_t o = mesh_.opposite(k);
                o != dcc::SurfaceMesh::npos)
                sum = add(sum, normal_of(o / 3, now));
        return dot(sum, sum) > 0.0F && dot(normal_of(t, now), sum) < 0.0F;
    };
    const auto has_moving_corner = [&](std::uint32_t t) {
        const auto s = triangle_slot[t];
        return s >= 0 && static_cast<std::size_t>(s) < listed;
    };
    std::vector<std::uint32_t> active(listed);
    std::iota(active.begin(), active.end(), 0U);
    // Per listed triangle, per round: 1 -- it turned over or thinned, its own
    // corners are at fault; 2 -- `blame` folded, and anything that can turn it
    // or the triangles beside it may be.
    std::vector<std::uint8_t> verdict(listed);
    std::vector<std::uint32_t> blame(listed);
    std::vector<std::uint8_t> flag(n);
    for (std::size_t round = 0; round < n + 5; ++round) {
        // The proposed normals of what this round re-judges, before any
        // verdict reads them -- a verdict reads its neighbours' too.
        if (round > 0)
            detail::parallel_for(
                active.size(), 512, [&](std::size_t begin, std::size_t end) {
                    for (std::size_t at = begin; at < end; ++at)
                        now_normal[active[at]] = face(inner[active[at]], true);
                });
        detail::parallel_for(
            active.size(), 256, [&](std::size_t begin, std::size_t end) {
                for (std::size_t at = begin; at < end; ++at) {
                    const std::size_t j = active[at];
                    verdict[j] = 0;
                    const std::uint32_t t = inner[j];
                    const auto tri = mesh_.triangle(t);
                    const Vec3 a = mesh_.position(tri[0]),
                               bb = mesh_.position(tri[1]),
                               c = mesh_.position(tri[2]);
                    const Vec3 pa = proposed(tri[0]), pb = proposed(tri[1]),
                               pc = proposed(tri[2]);
                    const Vec3 was = was_normal[j], now = now_normal[j];
                    if ((dot(was, was) > 0.0F && dot(was, now) <= 0.0F) ||
                        max_cos(pa, pb, pc) >
                            std::max(kCosGuard, max_cos(a, bb, c))) {
                        verdict[j] = 1;
                        continue;
                    }
                    if (folded(t, true) && !folded(t, false)) {
                        verdict[j] = 2;
                        blame[j] = t;
                        continue;
                    }
                    // Beside it, a triangle with no moving corner of its own
                    // can still fold as this one turns; ones with moving
                    // corners are listed.
                    for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k) {
                        const std::uint32_t o = mesh_.opposite(k);
                        if (o == dcc::SurfaceMesh::npos ||
                            has_moving_corner(o / 3))
                            continue;
                        if (folded(o / 3, true) && !folded(o / 3, false)) {
                            verdict[j] = 2;
                            blame[j] = o / 3;
                            break;
                        }
                    }
                }
            });
        std::fill(flag.begin(), flag.end(), std::uint8_t{0});
        bool any = false;
        const auto mark = [&](std::uint32_t t) {
            for (const auto w : mesh_.triangle(t))
                if (const auto s = slot[w];
                    s >= 0 && scale[static_cast<std::size_t>(s)] != 0.0F &&
                    moves(w)) {
                    flag[static_cast<std::size_t>(s)] = 1;
                    any = true;
                }
        };
        for (const auto j : active) {
            if (verdict[j] == 1) {
                mark(inner[j]);
            } else if (verdict[j] == 2) {
                mark(blame[j]);
                for (std::uint32_t k = 3 * blame[j]; k < 3 * blame[j] + 3; ++k)
                    if (const std::uint32_t o = mesh_.opposite(k);
                        o != dcc::SurfaceMesh::npos)
                        mark(o / 3);
            }
        }
        if (!any)
            break;
        std::size_t changed = 0;
        for (std::size_t i = 0; i < n; ++i)
            if (flag[i] != 0U) {
                scale[i] = round < 4 ? 0.5F * scale[i] : 0.0F;
                ++changed;
            }
        if (changed < n / 8) {
            // Only what a changed move can reach is judged again: the
            // triangles round it and those across their edges.
            std::vector<std::uint8_t> seen(listed);
            std::vector<std::uint32_t> next_active;
            const auto include = [&](std::uint32_t t) {
                const auto j = triangle_slot[t];
                if (j >= 0 && static_cast<std::size_t>(j) < listed &&
                    seen[static_cast<std::size_t>(j)] == 0U) {
                    seen[static_cast<std::size_t>(j)] = 1;
                    next_active.push_back(static_cast<std::uint32_t>(j));
                }
            };
            std::vector<std::uint32_t> around;
            for (std::size_t i = 0; i < n; ++i) {
                if (flag[i] == 0U)
                    continue;
                mesh_.triangles_around(ids[i], around);
                for (const auto t : around) {
                    include(t);
                    for (std::uint32_t k = 3 * t; k < 3 * t + 3; ++k)
                        if (const auto o = mesh_.opposite(k);
                            o != SurfaceMesh::npos)
                            include(o / 3);
                }
            }
            active = std::move(next_active);
        } else {
            active.resize(listed);
            std::iota(active.begin(), active.end(), 0U);
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3 p = mesh_.position(ids[i]);
        next[i] = add(p, mul(sub(next[i], p), scale[i]));
    }
    for (std::size_t i = 0; i < n; ++i)
        slot[ids[i]] = -1;
    for (const auto t : tris)
        triangle_slot[t] = -1;
}

void SurfaceSculptSession::apply_dab(Vec3 center, float pressure,
                                     const SurfaceBrush &brush, Vec3 direction,
                                     unsigned symmetry_copy) {
    DabFrame dab;
    dab.brush = brush;
    dab.center = center;
    dab.direction = direction;
    dab.press = std::pow(std::clamp(pressure, 0.0F, 1.0F),
                         std::max(brush.pressure_gamma, 0.05F));
    if (!(dab.press > 0.0F))
        return;
    dab.radius = brush.pressure_size ? brush.radius * (0.2F + 0.8F * dab.press)
                                     : brush.radius;
    if (brush.auto_mask_topology)
        begin_topology_component(center, dab.radius, symmetry_copy);
    const float mean = brush.falloff == SculptFalloff::constant ? 1.0F : 0.5F;
    // Wide-spaced dabs barely overlap: each is the whole pass at its centre.
    const float share = std::min(brush.spacing / (2.0F * mean), 1.0F);
    dab.advance =
        kSculptStrokeGain * brush.strength * dab.press * dab.radius * share;
    dab.rate = std::clamp(kRelaxGain * brush.strength * dab.press * share,
                          0.0F, 1.0F);
    dab.sign = brush.invert ? -1.0F : 1.0F;
    const bool topology_only = brush.mode == SurfaceBrushMode::subdivide ||
                               brush.mode == SurfaceBrushMode::collapse;
    const bool strips = brush.mode == SurfaceBrushMode::clay_strips;
    const float footprint = strips ? dab.radius * 1.4142136F : dab.radius;
    const bool beside_hidden = hidden_near(center, footprint);
    if (topology_only) {
        if (brush.auto_mask_topology || beside_hidden)
            return;
        float edge = detail_.edge_length(dab.radius);
        if (!(edge > 0.0F))
            edge = std::max(detail_.relative, 0.01F) * dab.radius;
        const auto mode = brush.mode == SurfaceBrushMode::subdivide
                              ? RefineMode::split_only
                              : RefineMode::collapse_only;
        dab.effect.topology =
            mesh_.refine(center, dab.radius, edge, mode, detail_.budget);
        clear_pose_after_topology(dab.effect.topology);
        last_effect_ = dab.effect;
        if (dab.effect.topology.total() > 0)
            ++revision_;
        return;
    }
    if (!brush.auto_mask_topology && !beside_hidden &&
        brush.mode != SurfaceBrushMode::mask &&
        brush.mode != SurfaceBrushMode::pose &&
        brush.mode != SurfaceBrushMode::face_set)
        if (const float edge = detail_.edge_length(dab.radius); edge > 0.0F)
            dab.effect.topology = mesh_.refine(center, footprint, edge,
                                               detail_.refine, detail_.budget);
    clear_pose_after_topology(dab.effect.topology);
    mesh_.vertices_in_sphere(center, footprint, dab.ids);
    if (brush.auto_mask_topology)
        std::erase_if(dab.ids, [&](std::uint32_t vertex) {
            return !in_topology_component(vertex, symmetry_copy);
        });
    if (dab.ids.empty()) {
        last_effect_ = dab.effect;
        if (dab.effect.topology.total() > 0)
            ++revision_;
        return;
    }
    if (brush.mode == SurfaceBrushMode::mask) {
        paint_mask(dab);
        return;
    }
    if (brush.mode == SurfaceBrushMode::face_set) {
        paint_face_set(dab);
        return;
    }
    if (brush.mode == SurfaceBrushMode::pose) {
        paint_pose(dab);
        return;
    }
    sample_brush_plane(dab);
    const float spin =
        std::clamp(std::isfinite(brush.random_rotation) ? brush.random_rotation
                                                        : 0.0F,
                   0.0F, 1.0F) *
        3.14159265F * dab_noise(dabs_, 2);
    sculpt_alpha_axes(dab.normal, dab.direction, brush.alpha.follow_stroke,
                      brush.alpha.rotation + spin, dab.alpha_along,
                      dab.alpha_across);
    if (brush.mode == SurfaceBrushMode::layer) {
        const std::size_t slot = symmetry_copy;
        if (layer_plane_valid_.size() <= slot) {
            layer_planes_.resize(slot + 1);
            layer_normals_.resize(slot + 1);
            layer_plane_valid_.resize(slot + 1, 0U);
        }
        if (!layer_plane_valid_[slot]) {
            layer_planes_[slot] = dab.plane;
            layer_normals_[slot] = dab.normal;
            layer_plane_valid_[slot] = 1U;
        } else {
            dab.plane = layer_planes_[slot];
            dab.normal = layer_normals_[slot];
        }
    }
    if (strips) {
        // The sphere round clay strips' square is half as big again as the
        // square; what lies outside the square weighs nothing and would stay
        // where it is, so it leaves the dab here rather than being carried
        // through the move, the guard and the commit. Kept in order.
        const float r = dab.radius;
        std::erase_if(dab.ids, [&](std::uint32_t v) {
            const Vec3 d = sub(mesh_.position(v), center);
            return std::abs(dot(d, dab.along)) > r ||
                   std::abs(dot(d, dab.across)) > r;
        });
    }
    dab.next.resize(dab.ids.size());
    if (brush.mode == SurfaceBrushMode::smooth ||
        brush.mode == SurfaceBrushMode::relax)
        move_smooth(dab);
    else
        move_regular(dab);
    commit_dab(dab);
}

void SurfaceSculptSession::paint_mask(DabFrame &dab) {
    const auto &b = dab.brush;
    const auto &ids = dab.ids;
    const std::size_t n = ids.size();
    const Vec3 center = dab.center;
    const float radius = dab.radius;
    const float rate = dab.rate;
    std::vector<float> masks(n);
    const float target = b.invert ? 0.0F : 1.0F;
    for (std::size_t i = 0; i < n; ++i) {
        const float m = mesh_.mask(ids[i]);
        const float w =
            falloff(length(sub(mesh_.position(ids[i]), center)) / radius,
                    b.falloff) *
            auto_mask_factor(ids[i], b);
        masks[i] = m + (target - m) * std::min(1.0F, rate * w);
    }
    mesh_.set_masks(ids, masks);
    last_effect_ = {n, 0.0F, {}};
    ++revision_;
}

void SurfaceSculptSession::paint_pose(DabFrame &dab) {
    const auto &b = dab.brush;
    const auto &ids = dab.ids;
    std::vector<float> weights(ids.size());
    const float target = b.invert ? 0.0F : 1.0F;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const float old = mesh_.pose_weight(ids[i]);
        const float brush_weight = falloff(
            length(sub(mesh_.position(ids[i]), dab.center)) / dab.radius,
            b.falloff);
        weights[i] =
            old + (target - old) * std::min(1.0F, dab.rate * brush_weight);
    }
    mesh_.set_pose_weights(ids, weights);
    last_effect_ = {ids.size(), 0.0F, {}};
    ++revision_;
}

void SurfaceSculptSession::clear_pose_after_topology(
    const RefineStats &topology) {
    if (topology.total() > 0 && mesh_.clear_pose_weights())
        ++revision_;
}

void SurfaceSculptSession::sample_brush_plane(DabFrame &dab) {
    const auto &b = dab.brush;
    const auto &ids = dab.ids;
    const std::size_t n = ids.size();
    const Vec3 center = dab.center;
    const float radius = dab.radius;
    const Vec3 direction = dab.direction;
    // The brush's plane: falloff-weighted mean position and normal of the
    // surface under it.
    const std::size_t blocks = (n + kBlock - 1) / kBlock;
    std::vector<std::array<double, 7>> partial(blocks);
    detail::parallel_for(blocks, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t blk = begin; blk < end; ++blk) {
            std::array<double, 7> s{};
            for (std::size_t i = blk * kBlock;
                 i < std::min(n, (blk + 1) * kBlock); ++i) {
                const Vec3 p = mesh_.position(ids[i]),
                           nv = mesh_.normal(ids[i]);
                const double w =
                    falloff(length(sub(p, center)) / radius, b.falloff);
                s[0] += w;
                s[1] += w * p.x;
                s[2] += w * p.y;
                s[3] += w * p.z;
                s[4] += w * nv.x;
                s[5] += w * nv.y;
                s[6] += w * nv.z;
            }
            partial[blk] = s;
        }
    });
    std::array<double, 7> total{};
    for (const auto &s : partial)
        for (std::size_t k = 0; k < 7; ++k)
            total[k] += s[k];
    Vec3 normal =
        unit(Vec3{static_cast<float>(total[4]), static_cast<float>(total[5]),
                  static_cast<float>(total[6])});
    if (length(normal) == 0.0F)
        normal = {0.0F, 0.0F, 1.0F};
    const Vec3 plane = total[0] > 0.0
                           ? Vec3{static_cast<float>(total[1] / total[0]),
                                  static_cast<float>(total[2] / total[0]),
                                  static_cast<float>(total[3] / total[0])}
                           : center;
    // Clay strips' frame: along the stroke, and across it in the brush's
    // plane.
    Vec3 along = sub(direction, mul(normal, dot(direction, normal)));
    if (length(along) < 1e-12F) {
        const Vec3 axis = std::abs(normal.x) < 0.9F ? Vec3{1.0F, 0.0F, 0.0F}
                                                    : Vec3{0.0F, 1.0F, 0.0F};
        along = cross(axis, normal);
    }
    along = unit(along);
    const Vec3 across = cross(normal, along);
    dab.normal = normal;
    dab.plane = plane;
    dab.along = along;
    dab.across = across;
}

void SurfaceSculptSession::move_regular(DabFrame &dab) {
    const auto &b = dab.brush;
    const auto &ids = dab.ids;
    auto &next = dab.next;
    const std::size_t n = ids.size();
    const Vec3 center = dab.center;
    const Vec3 normal = dab.normal;
    const Vec3 plane = dab.plane;
    const Vec3 along = dab.along;
    const Vec3 across = dab.across;
    const float radius = dab.radius;
    const float advance = dab.advance;
    const float rate = dab.rate;
    const float sign = dab.sign;
    const bool strips = b.mode == SurfaceBrushMode::clay_strips;
    // How far the stroke moved since the last dab, for Nudge and Thumb;
    // nothing on a stroke's first dab. Strength scales it, full at 0.5.
    const float stroke_step =
        length(dab.direction) * std::min(1.0F, 2.0F * b.strength) * dab.press;
    // Layer remembers each vertex as it first found it; added here, before
    // the parallel pass only reads them.
    if (b.mode == SurfaceBrushMode::layer_height)
        for (const auto v : ids)
            layer_origins_.try_emplace(
                v, LayerOrigin{mesh_.position(v), mesh_.normal(v)});
    // Clay Thumb's plane, tilted up ahead of the stroke (spacing is in
    // radii, so dabs times spacing is how many radii it has come).
    Vec3 thumb_normal = normal;
    if (b.mode == SurfaceBrushMode::clay_thumb) {
        const float tilt = std::min(
            kClayThumbMaxTilt,
            kClayThumbFirstTilt + kClayThumbTiltPerRadius *
                                      static_cast<float>(dabs_) * b.spacing);
        thumb_normal =
            unit(sub(mul(normal, std::cos(tilt)), mul(along, std::sin(tilt))));
    }
    detail::parallel_for(n, 512, [&](std::size_t begin, std::size_t end) {
        std::vector<std::uint32_t> ring;
        for (std::size_t i = begin; i < end; ++i) {
            const std::uint32_t v = ids[i];
            const Vec3 p = mesh_.position(v);
            const Vec3 d = sub(p, center);
            float w = strips ? falloff(std::max(std::abs(dot(d, along)),
                                                std::abs(dot(d, across))) /
                                           radius,
                                       b.falloff)
                             : falloff(length(d) / radius, b.falloff);
            w *= sculpt_alpha_weight(b.alpha, d, dab.alpha_along,
                                     dab.alpha_across, radius);
            if (stencil_ && screen_)
                w *= sculpt_stencil_weight(*stencil_, p, *screen_);
            w *= (1.0F - mesh_.mask(v)) * auto_mask_factor(v, b);
            // Mud scales the step, and the height a brush builds toward:
            // otherwise a clay-like brush would only reach its target more
            // slowly, and repeated passes would even the lumps back out.
            const float lump =
                b.noise > 0.0F
                    ? sculpt_noise_weight(mesh_.original_position(v), b.noise,
                                          b.noise_scale * radius)
                    : 1.0F;
            w *= lump;
            Vec3 q = p;
            if (w > 0.0F) {
                switch (b.mode) {
                case SurfaceBrushMode::draw:
                    q = add(p, mul(normal, advance * w * sign));
                    break;
                case SurfaceBrushMode::draw_sharp: {
                    const float sharp = w * w * w;
                    q = add(p, mul(normal, advance * sharp * sign));
                    Vec3 inward = sub(center, p);
                    inward = sub(inward, mul(normal, dot(inward, normal)));
                    q = add(q, mul(inward, 0.25F * rate * w));
                    break;
                }
                case SurfaceBrushMode::pinch: {
                    Vec3 inward = sub(center, p);
                    inward = sub(inward, mul(normal, dot(inward, normal)));
                    q = add(p, mul(inward, rate * w * sign));
                    break;
                }
                case SurfaceBrushMode::inflate:
                    q = add(p, mul(mesh_.normal(v), advance * w * sign));
                    break;
                case SurfaceBrushMode::clay:
                case SurfaceBrushMode::clay_strips: {
                    // Fill toward a plane one dab's advance off the surface:
                    // hollows rise, what already stands above the plane is
                    // left, so clay builds flat-topped rather than piling up
                    // at the centre.
                    const Vec3 target = add(
                        plane,
                        mul(normal,
                            advance * (strips ? kClayStripsLift : kClayLift) *
                                sign * lump));
                    const float h = dot(sub(p, target), normal);
                    if (sign * h < 0.0F) {
                        // On a curved form the fitted plane can be far below
                        // a peak. Bound strips' cut per dab instead of
                        // snapping the peak to that plane in one event.
                        const float limit = advance * kClayStripsLift * lump;
                        const float step =
                            strips ? std::clamp(h, -limit, limit) : h;
                        q = sub(p, mul(normal, step * w));
                    }
                    break;
                }
                case SurfaceBrushMode::flatten: {
                    const float h = dot(sub(p, plane), normal);
                    q = sub(p, mul(normal, h * rate * w * sign));
                    break;
                }
                case SurfaceBrushMode::scrape:
                case SurfaceBrushMode::fill: {
                    const float h = dot(sub(p, plane), normal);
                    const bool affected = b.mode == SurfaceBrushMode::scrape
                                              ? sign * h > 0.0F
                                              : sign * h < 0.0F;
                    if (affected)
                        q = sub(p, mul(normal, h * rate * w));
                    break;
                }
                case SurfaceBrushMode::layer: {
                    const Vec3 target =
                        add(plane,
                            mul(normal, sign * b.radius * b.strength * lump));
                    const float h = dot(sub(p, target), normal);
                    if (sign * h < 0.0F)
                        q = sub(p, mul(normal, h * rate * w));
                    break;
                }
                case SurfaceBrushMode::layer_height: {
                    // Up to the falloff's share of the height, measured
                    // from where the stroke found the vertex.
                    const auto &origin = layer_origins_.at(v);
                    const float height = b.radius * b.strength * w;
                    const float h =
                        dot(sub(p, origin.position), origin.normal);
                    const float remaining = sign * height - h;
                    // Strength already sets the height, so it does not slow
                    // the approach too: a pass at any strength gets there.
                    const float approach =
                        std::min(1.0F, rate / std::max(b.strength, 1e-3F));
                    if (sign * remaining > 0.0F)
                        q = add(p, mul(origin.normal, remaining * approach));
                    break;
                }
                case SurfaceBrushMode::clay_thumb: {
                    // Clay toward a plane tilted up ahead: hollows below it
                    // fill, so the build banks up in front; behind the
                    // centre, what stands above it is pressed down gently,
                    // the thumb's trough. Carried a little along.
                    const Vec3 target = add(
                        plane, mul(normal, advance * kClayLift * sign * lump));
                    const float h = dot(sub(p, target), thumb_normal);
                    if (sign * h < 0.0F)
                        q = sub(p, mul(thumb_normal, h * w));
                    else if (dot(d, along) < 0.0F)
                        q = sub(p, mul(thumb_normal,
                                       h * kClayThumbPress * rate * w));
                    q = add(q, mul(along, 0.5F * stroke_step * w));
                    break;
                }
                case SurfaceBrushMode::smooth:
                    break; // below: it reads its neighbours, so it runs as its
                           // own passes
                case SurfaceBrushMode::crease: {
                    // A narrow groove (the voxel crease's cubed falloff)
                    // pinched in toward the stroke's centre line.
                    q = sub(p, mul(normal, advance * w * w * w * sign));
                    Vec3 in = sub(center, p);
                    in = sub(in, mul(normal, dot(in, normal)));
                    in = sub(in, mul(along, dot(in, along)));
                    q = add(q, mul(in, 0.5F * rate * w));
                    break;
                }
                case SurfaceBrushMode::nudge:
                case SurfaceBrushMode::thumb: {
                    // Along the stroke, as far as the pointer went since
                    // the last dab, across the surface; Thumb also presses
                    // what it pushes flat.
                    q = add(p, mul(along, stroke_step * w * sign));
                    if (b.mode == SurfaceBrushMode::thumb) {
                        const float h = dot(sub(q, plane), normal);
                        q = sub(q, mul(normal, h * rate * w));
                    }
                    break;
                }
                case SurfaceBrushMode::multiplane_scrape: {
                    // Two planes through the brush's plane point, tilted
                    // each way across the stroke, meeting in a ridge (a
                    // valley, inverted); what stands above its side's plane
                    // is cut down to it.
                    // Inverted, the planes meet a quarter radius below the
                    // surface, so a valley has somewhere to cut.
                    const Vec3 apex =
                        sign > 0.0F ? plane
                                    : sub(plane, mul(normal, 0.25F * radius));
                    const float side =
                        dot(sub(p, apex), across) >= 0.0F ? 1.0F : -1.0F;
                    const Vec3 tilt =
                        unit(add(mul(normal, kMultiplaneCos),
                                 mul(across, side * sign * kMultiplaneSin)));
                    const float h = dot(sub(p, apex), tilt);
                    if (h > 0.0F)
                        q = sub(p, mul(tilt, h * rate * w));
                    break;
                }
                case SurfaceBrushMode::grab:
                case SurfaceBrushMode::snake_hook:
                case SurfaceBrushMode::mask:
                case SurfaceBrushMode::pose:
                case SurfaceBrushMode::subdivide:
                case SurfaceBrushMode::collapse:
                case SurfaceBrushMode::face_set:
                case SurfaceBrushMode::rotate:
                case SurfaceBrushMode::elastic:
                case SurfaceBrushMode::relax:
                    break;
                }
            }
            next[i] = q;
        }
    });
}

void SurfaceSculptSession::move_smooth(DabFrame &dab) {
    const auto &b = dab.brush;
    const auto &ids = dab.ids;
    auto &next = dab.next;
    const std::size_t n = ids.size();
    const Vec3 center = dab.center;
    const float radius = dab.radius;
    const float advance = dab.advance;
    const float rate = dab.rate;
    const float sign = dab.sign;
    const float press = dab.press;
    // Laplacian relaxation toward each vertex's ring centroid, in Jacobi
    // passes so the result does not depend on visiting order. One ring is
    // a small neighbourhood next to a brush many edges across, so a dab
    // takes several strong passes; measured on the sheet's ridge
    // (dcc_surface_tuning) one default stroke then takes a bite comparable
    // to the voxel smooth's. Inverted, it sharpens: one pass pushing each
    // vertex along its normal away from its ring, clamped to draw's step.
    // Unclamped, the opposite of smoothing amplifies every bump it passes
    // over by a fixed factor per dab, and a few strokes turn the surface
    // into noise.
    // Relax is smooth with the normal part of each step taken out: it moves
    // vertices across the surface, evening the mesh, never off it.
    const bool relax = b.mode == SurfaceBrushMode::relax;
    const bool smoothing = sign > 0.0F || relax;
    const int passes = smoothing ? 3 : 1;
    const float amount = std::min(1.0F, kSmoothGain * rate);
    std::vector<float> weight(n);
    std::vector<float> push(n, 0.0F);
    std::vector<Vec3> current(n);
    std::vector<std::int32_t> index_of; // mesh vertex -> region slot, for
                                        // reading moved neighbours
    index_of.assign(mesh_.vertex_capacity(), -1);
    for (std::size_t i = 0; i < n; ++i) {
        index_of[ids[i]] = static_cast<std::int32_t>(i);
        current[i] = mesh_.position(ids[i]);
        weight[i] =
            falloff(length(sub(current[i], center)) / radius, b.falloff) *
            sculpt_alpha_weight(b.alpha, sub(current[i], center),
                                dab.alpha_along, dab.alpha_across, radius) *
            (stencil_ && screen_
                 ? sculpt_stencil_weight(*stencil_, current[i], *screen_)
                 : 1.0F) *
            (1.0F - mesh_.mask(ids[i])) * auto_mask_factor(ids[i], b);
    }
    for (int pass = 0; pass < passes; ++pass) {
        detail::parallel_for(n, 512, [&](std::size_t begin, std::size_t end) {
            std::vector<std::uint32_t> ring;
            for (std::size_t i = begin; i < end; ++i) {
                next[i] = current[i];
                if (!(weight[i] > 0.0F))
                    continue;
                mesh_.ring(ids[i], ring);
                if (ring.empty())
                    continue;
                Vec3 centroid{};
                for (const auto r : ring) {
                    const auto slot = index_of[r];
                    centroid =
                        add(centroid,
                            slot >= 0 ? current[static_cast<std::size_t>(slot)]
                                      : mesh_.position(r));
                }
                centroid =
                    mul(centroid, 1.0F / static_cast<float>(ring.size()));
                if (smoothing) {
                    Vec3 step = sub(centroid, current[i]);
                    if (relax) {
                        const Vec3 nv = mesh_.normal(ids[i]);
                        step = sub(step, mul(nv, dot(step, nv)));
                    }
                    next[i] = add(current[i], mul(step, amount * weight[i]));
                } else {
                    const float bulge =
                        dot(sub(centroid, current[i]), mesh_.normal(ids[i]));
                    push[i] = std::clamp(-bulge * amount, -advance, advance) *
                              weight[i];
                }
            }
        });
        std::swap(current, next);
    }
    next = std::move(current);
    if (!smoothing) {
        // The push is averaged over each vertex and its ring before it is
        // applied, so noise one edge across -- neighbours pushed opposite
        // ways -- cancels instead of being amplified, while bumps the
        // brush's size keep theirs; and no vertex strays further than half
        // a draw stroke from where the stroke found it. Both limits are
        // what keep sharpening from turning a surface into spikes over
        // repeated passes.
        const float limit =
            0.5F * kSculptStrokeGain * b.strength * press * radius;
        detail::parallel_for(n, 512, [&](std::size_t begin, std::size_t end) {
            std::vector<std::uint32_t> ring;
            for (std::size_t i = begin; i < end; ++i) {
                const Vec3 p = mesh_.position(ids[i]);
                next[i] = p;
                if (!(weight[i] > 0.0F))
                    continue;
                mesh_.ring(ids[i], ring);
                float sum = push[i];
                for (const auto r : ring)
                    if (const auto slot = index_of[r]; slot >= 0)
                        sum += push[static_cast<std::size_t>(slot)];
                const float step = sum / static_cast<float>(1 + ring.size());
                const Vec3 nv = mesh_.normal(ids[i]);
                const float offset =
                    dot(sub(p, mesh_.original_position(ids[i])), nv);
                const float target = std::clamp(offset + step, -limit, limit);
                next[i] = add(p, mul(nv, target - offset));
            }
        });
    }
}

void SurfaceSculptSession::commit_dab(DabFrame &dab) {
    const auto &ids = dab.ids;
    auto &next = dab.next;
    auto &effect = dab.effect;
    const Vec3 center = dab.center;
    const float radius = dab.radius;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < dab.ids.size(); ++i) {
        if (next[i] == mesh_.position(dab.ids[i]))
            continue;
        dab.ids[kept] = dab.ids[i];
        next[kept++] = next[i];
    }
    dab.ids.resize(kept);
    next.resize(kept);
    const std::size_t n = kept;
    guard_moves(ids, next);
    std::vector<std::uint32_t> moving;
    std::vector<Vec3> positions;
    moving.reserve(n);
    positions.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3 p = mesh_.position(ids[i]);
        if (next[i] == p)
            continue;
        moving.push_back(ids[i]);
        positions.push_back(next[i]);
        effect.peak = std::max(effect.peak, length(sub(next[i], p)));
    }
    if (!moving.empty())
        mesh_.move_vertices(moving, positions);
    // The move can squash triangles the refinement above left sound -- flatten
    // presses a flank's triangles thin -- so the dab ends with a sliver
    // repair.
    if (!moving.empty())
        if (const float edge = detail_.edge_length(radius); edge > 0.0F) {
            // A quarter radius past the brush: the border where its fine
            // triangles meet the coarse ones outside is where a squashed one
            // ends up.
            const float footprint =
                dab.brush.mode == SurfaceBrushMode::clay_strips
                    ? radius * 1.4142136F
                    : radius;
            const auto tidied = mesh_.tidy(center, footprint + 0.25F * radius,
                                           edge, detail_.budget / 4 + 1);
            effect.topology.splits += tidied.splits;
            effect.topology.collapses += tidied.collapses;
            effect.topology.flips += tidied.flips;
            effect.topology.repaired += tidied.repaired;
        }
    effect.vertices = moving.size();
    last_effect_ = effect;
    if (!moving.empty() || effect.topology.total() > 0)
        ++revision_;
}

// --- readout and tuning
// --------------------------------------------------------------

BrushReticle surface_brush_reticle(const SurfaceBrush &b, float pressure) {
    SculptBrush s;
    s.radius = b.radius;
    s.strength = b.strength;
    s.spacing = b.spacing;
    s.falloff = b.falloff;
    s.pressure_gamma = b.pressure_gamma;
    s.pressure_size = b.pressure_size;
    bool moves = true;
    switch (b.mode) {
    case SurfaceBrushMode::draw:
        s.mode = SculptBrushMode::add;
        break;
    case SurfaceBrushMode::draw_sharp:
        s.mode = SculptBrushMode::crease;
        break;
    case SurfaceBrushMode::pinch:
        s.mode = SculptBrushMode::pinch;
        break;
    case SurfaceBrushMode::scrape:
        s.mode = SculptBrushMode::scrape;
        break;
    case SurfaceBrushMode::fill:
        s.mode = SculptBrushMode::fill;
        break;
    case SurfaceBrushMode::layer:
        s.mode = SculptBrushMode::clay_add;
        break;
    case SurfaceBrushMode::clay:
        s.mode = SculptBrushMode::clay_add;
        break;
    case SurfaceBrushMode::clay_strips:
        s.mode = SculptBrushMode::clay_strips;
        break;
    case SurfaceBrushMode::smooth:
        s.mode = SculptBrushMode::smooth;
        break;
    case SurfaceBrushMode::flatten:
        s.mode = SculptBrushMode::flatten;
        break;
    case SurfaceBrushMode::inflate:
        s.mode = SculptBrushMode::inflate;
        break;
    case SurfaceBrushMode::crease:
        s.mode = SculptBrushMode::crease;
        break;
    case SurfaceBrushMode::multiplane_scrape:
        s.mode = SculptBrushMode::scrape;
        break;
    case SurfaceBrushMode::clay_thumb:
    case SurfaceBrushMode::layer_height:
        s.mode = SculptBrushMode::clay_add;
        break;
    case SurfaceBrushMode::grab:
    case SurfaceBrushMode::snake_hook:
    case SurfaceBrushMode::mask:
    case SurfaceBrushMode::pose:
    case SurfaceBrushMode::subdivide:
    case SurfaceBrushMode::collapse:
    case SurfaceBrushMode::face_set:
    case SurfaceBrushMode::nudge:
    case SurfaceBrushMode::thumb:
    case SurfaceBrushMode::rotate:
    case SurfaceBrushMode::elastic:
    case SurfaceBrushMode::relax:
        s.mode = SculptBrushMode::add;
        moves = false;
        break;
    }
    auto r = brush_reticle(s, pressure);
    if (!moves)
        r.stroke_displacement = 0.0F;
    if (b.invert)
        r.stroke_displacement = -r.stroke_displacement;
    return r;
}

StrokeResponse measure_surface_stroke(SurfaceBrush brush, int edges_per_radius,
                                      float pressure, int passes,
                                      DetailSettings detail) {
    brush.radius = 1.0F; // everything below is in radii
    const float spacing =
        1.0F / static_cast<float>(std::max(edges_per_radius, 1));
    auto session = SurfaceSculptSession::from_mesh(
        make_surface_sheet(4.5F, 3.5F, spacing));
    session.detail() = detail;
    constexpr float kStep = 1.0F / 32.0F;
    const auto profile = [&] {
        std::vector<float> h;
        for (float y = -2.0F; y <= 2.0F + 1e-4F; y += kStep) {
            const auto hit =
                session.hit({0.0F, y, 10.0F}, {0.0F, 0.0F, -1.0F});
            h.push_back(hit ? hit->point.z : 0.0F);
        }
        return h;
    };
    // Each pass follows the surface as it stood when the pass began, with
    // control points as dense as a slow stroke's pointer events.
    const auto stroke = [&](const SurfaceBrush &b, float press, int count) {
        for (int pass = 0; pass < count; ++pass) {
            session.begin();
            for (float x = -2.0F; x <= 2.0F + 1e-4F; x += 0.05F)
                if (const auto hit = session.stroke_point({x, 0.0F, 10.0F},
                                                          {0.0F, 0.0F, -1.0F}))
                    (void)session.dab(hit->point, b, press);
            session.finish();
        }
    };
    const auto before = profile();
    const bool relative = brush.mode == SurfaceBrushMode::smooth ||
                          brush.mode == SurfaceBrushMode::flatten;
    if (relative) {
        SurfaceBrush ridge = brush;
        ridge.mode = SurfaceBrushMode::draw;
        ridge.invert = false;
        stroke(ridge, 1.0F, 3);
    }
    const auto base = profile();
    stroke(brush, pressure, passes);
    const auto after = profile();
    std::vector<float> delta(after.size());
    for (std::size_t i = 0; i < after.size(); ++i)
        delta[i] = after[i] - (relative ? base[i] : before[i]);
    float peak = 0.0F;
    for (const float d : delta)
        if (std::abs(d) > std::abs(peak))
            peak = d;
    std::size_t wide = 0;
    for (const float d : delta)
        if (peak != 0.0F && d / peak >= 0.5F)
            ++wide;
    return {peak, static_cast<float>(wide) * kStep};
}

// --- test meshes
// --------------------------------------------------------------------------

Mesh make_surface_icosphere(float radius, int subdivisions) {
    const float t = (1.0F + std::sqrt(5.0F)) / 2.0F;
    std::vector<Vec3> p{{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0},
                        {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t},
                        {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto &v : p)
        v = unit(v);
    std::vector<std::uint32_t> f{
        0, 11, 5,  0, 5,  1, 0, 1, 7, 0, 7,  10, 0, 10, 11, 1, 5, 9, 5, 11,
        4, 11, 10, 2, 10, 7, 6, 7, 1, 8, 3,  9,  4, 3,  4,  2, 3, 2, 6, 3,
        6, 8,  3,  8, 9,  4, 9, 5, 2, 4, 11, 6,  2, 10, 8,  6, 7, 9, 8, 1};
    for (int level = 0; level < subdivisions; ++level) {
        std::unordered_map<std::uint64_t, std::uint32_t> mid;
        mid.reserve(f.size());
        const auto midpoint_of = [&](std::uint32_t a, std::uint32_t b) {
            const std::uint64_t key =
                (static_cast<std::uint64_t>(std::min(a, b)) << 32U) |
                std::max(a, b);
            const auto [it, inserted] =
                mid.emplace(key, static_cast<std::uint32_t>(p.size()));
            if (inserted)
                p.push_back(unit(mul(add(p[a], p[b]), 0.5F)));
            return it->second;
        };
        std::vector<std::uint32_t> g;
        g.reserve(f.size() * 4);
        for (std::size_t i = 0; i < f.size(); i += 3) {
            const std::uint32_t a = f[i], b = f[i + 1], c = f[i + 2];
            const std::uint32_t ab = midpoint_of(a, b), bc = midpoint_of(b, c),
                                ca = midpoint_of(c, a);
            g.insert(g.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
        }
        f = std::move(g);
    }
    Mesh mesh{MeshId{1}, "Icosphere"};
    mesh.vertices.reserve(p.size());
    for (const auto &v : p)
        mesh.vertices.push_back({mul(v, radius), v});
    mesh.indices = std::move(f);
    return mesh;
}

Mesh make_surface_sheet(float half_x, float half_y, float spacing) {
    Mesh mesh{MeshId{1}, "Sheet"};
    const float row = spacing * std::sqrt(3.0F) / 2.0F;
    const auto cols =
        static_cast<std::uint32_t>(std::floor(2.0F * half_x / spacing)) + 1U;
    const auto rows =
        static_cast<std::uint32_t>(std::floor(2.0F * half_y / row)) + 1U;
    for (std::uint32_t j = 0; j < rows; ++j)
        for (std::uint32_t i = 0; i < cols; ++i) {
            const float offset = (j % 2U == 1U) ? 0.5F * spacing : 0.0F;
            mesh.vertices.push_back(
                {{-half_x + static_cast<float>(i) * spacing + offset,
                  -half_y + static_cast<float>(j) * row, 0.0F},
                 {0.0F, 0.0F, 1.0F}});
        }
    const auto at = [cols](std::uint32_t i, std::uint32_t j) {
        return j * cols + i;
    };
    for (std::uint32_t j = 0; j + 1 < rows; ++j)
        for (std::uint32_t i = 0; i + 1 < cols; ++i) {
            if (j % 2U == 0U) {
                // Even row below, the offset row above.
                mesh.indices.insert(mesh.indices.end(),
                                    {at(i, j), at(i + 1, j), at(i, j + 1)});
                mesh.indices.insert(
                    mesh.indices.end(),
                    {at(i + 1, j), at(i + 1, j + 1), at(i, j + 1)});
            } else {
                mesh.indices.insert(
                    mesh.indices.end(),
                    {at(i, j), at(i + 1, j), at(i + 1, j + 1)});
                mesh.indices.insert(
                    mesh.indices.end(),
                    {at(i, j), at(i + 1, j + 1), at(i, j + 1)});
            }
        }
    return mesh;
}

} // namespace dcc
