#pragma once
// Shape tools, 3D-Coat style: stamp a primitive into the volume, or draw a
// tube along a stroke. Both write the same signed-distance band the brushes
// keep, as a union (or a difference) of distances, so what they leave is
// immediately sculptable and meshes like any other surface.
#include "dcc/voxel_sculpt.hpp"
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>

namespace dcc {

enum class StampShape : std::uint8_t { sphere, box, cylinder, cone, torus };
inline constexpr std::size_t kStampShapeCount = 5;

// A reusable, immutable snapshot. Its longest axis maps to the stamp's size;
// capture/load happens once, never during pointer motion.
struct VoxelStamp {
    SparseVoxelVolume volume;
    Vec3 center{};
    float half_size{};
    // How far its solid reaches below `center` along its own y (its up), so
    // a placed part can stand on the surface rather than straddle it.
    float below{};
};
[[nodiscard]] std::shared_ptr<const VoxelStamp>
capture_voxel_stamp(const SparseVoxelVolume &volume);

// A primitive in an oriented frame. `extent` holds half-extents along the
// axes: sphere radius x; box x, y, z; cylinder and cone radius x and
// half-height y (the cone narrows to a point at +y); torus major radius x,
// tube radius y.
struct ShapeStamp {
    StampShape shape{StampShape::sphere};
    Vec3 center{};
    Vec3 axis_x{1, 0, 0}, axis_y{0, 1, 0}, axis_z{0, 0, 1};
    Vec3 extent{0.5F, 0.5F, 0.5F};
    bool subtract{false};
    std::shared_ptr<const VoxelStamp> source;
    // How far the stamp blends into the clay it meets, as a fraction of its
    // largest half-extent: a rounded fillet where they join (a rounded rim,
    // carving) instead of a crease. 0 joins them with a hard crease.
    float blend{0.F};
};

// Signed distance to the shape at a point in its own frame, negative inside.
[[nodiscard]] float stamp_distance(StampShape shape, Vec3 local, Vec3 extent);

// The stamp a pointer makes: centred on a surface point (a cone instead
// stands on it, its base a tenth of its height below), its y axis along the
// surface normal, turned `angle` radians about it, `size` across in each
// shape's own proportions.
[[nodiscard]] ShapeStamp orient_stamp(StampShape shape, Vec3 center,
                                      Vec3 normal, float size, float angle,
                                      bool subtract);
// The `angle` that turns orient_stamp's x axis toward `direction` (as it
// lies across `normal`): what lets a row of stamps follow a stroke. 0 when
// the direction has nothing across the normal.
[[nodiscard]] float stamp_angle_toward(Vec3 normal, Vec3 direction);

// How far a stamp reaches from its centre along its own axes at most: its
// largest half-extent (a torus's ring and tube together).
[[nodiscard]] float stamp_reach(const ShapeStamp &stamp) noexcept;
[[nodiscard]] SculptTransaction apply_stamp(SparseVoxelVolume &volume,
                                            const ShapeStamp &stamp);

// A tube stroke's own shape so far, kept apart from the clay it is drawn
// on. Each segment joins that clay with a small rounded fillet, so the
// crease where tube meets clay is no sharper than the voxels can show (a
// hard crease meshes as a staircase), while segments of one stroke meet
// each other exactly: a fillet between overlapping segments would swell
// the tube into beads.
struct TubeBlend {
    struct CellHash {
        [[nodiscard]] std::size_t operator()(VoxelCoord c) const noexcept {
            return static_cast<std::size_t>(
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) *
                    0x9E3779B97F4A7C15ULL ^
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.y)) *
                    0xC2B2AE3D27D4EB4FULL ^
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.z)) *
                    0x165667B19E3779F9ULL);
        }
    };
    // The fillet's reach, in voxels; 0 joins with a hard crease.
    float fillet{};
    // A cell's density before the stroke, where the stroke has changed it
    // (nothing: it is as it stands). Called concurrently.
    std::function<std::optional<float>(VoxelCoord)> before;
    // The stroke's own signed distance, in voxels, positive inside.
    std::unordered_map<VoxelCoord, float, CellHash> shape;
};

// One tube segment: a capsule whose radius runs from `from_radius` to
// `to_radius`, so a stroke's tube follows pen pressure along its length.
// With `blend`, the segment joins the stroke's shape exactly and the clay
// before the stroke with blend->fillet.
[[nodiscard]] SculptTransaction
apply_tube(SparseVoxelVolume &volume, Vec3 from, float from_radius, Vec3 to,
           float to_radius, bool subtract, TubeBlend *blend = nullptr);

} // namespace dcc
