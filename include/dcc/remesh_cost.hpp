#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace dcc {

// A conservative interactive starting density, independent of model units.
// Explicit finer/coarser settings may override it for the active mesh.
inline constexpr int kDefaultSculptResolution = 96;
// Bounds and result use the same coordinate space. Returns zero for invalid
// or zero-size bounds; flat meshes with nonzero length remain valid.
[[nodiscard]] float default_sculpt_voxel_size(const float extent[3]) noexcept;

// Join as Voxels' cell budget for the bounds of all the parts together:
// 300 cells along each side of a cube, which voxelizes a part in about a
// second. An arrangement stretched along one axis gets more cells along it.
inline constexpr std::uint64_t kJoinMaxCells = 300ULL * 300ULL * 300ULL;

struct JoinVoxel {
    float voxel{};  // zero when there is nothing valid to join
    bool limited{}; // the budget made it coarser than a part asked for
};
// The cell Join as Voxels joins at. `part_voxels` holds what each part asks
// for -- the cell it would be sculpted at on its own, or finer where its
// triangles already carry finer detail -- and the finest wins, so joining
// does not cost a part its detail. `combined_extent` is the size of all the
// parts' bounds together; the cell grows until that box fits in
// `max_cells`. Non-positive and non-finite requests are ignored.
[[nodiscard]] JoinVoxel
join_voxel_size(std::span<const float> part_voxels,
                const float combined_extent[3],
                std::uint64_t max_cells = kJoinMaxCells) noexcept;

// Voxel-remesh cost estimator.
//
// A port of the calibrated model from the Blender Calipers add-on, kept pure
// so the viewport HUD and the headless tests share one definition of "how
// expensive is this scale".
//
// Coordinate space: every distance here — the bounds AND the voxel size — is
// OBJECT space. The native voxel size is object-space, so mixing world-scaled
// dimensions with it is exactly the mismatch this model exists to prevent.
//
// The scores are risk indicators, not memory predictions: sparse voxel grids
// allocate a narrow band around the surface, not the full bounding volume.

// A score beyond this is numerically meaningless; bounding_cells saturates
// here so downstream formatting and thresholds always see a bounded value.
inline constexpr std::uint64_t kSaturationCap = (1ULL << 63) - 1ULL;

// Per-axis padding. This is documented honesty rather than physics: the
// remesher adds narrow-band slop, and an exact count would imply false
// precision.
inline constexpr std::uint32_t kDefaultPadding = 1;

// log10(bounding_cells) band thresholds. 1e7 is roughly 215 cells/axis
// (seconds of work, real memory); 1e9 is roughly 1000 cells/axis (gigabytes of
// narrow band, likely stall). Honest ballpark defaults, not measurements.
inline constexpr double kDefaultYellowExp = 7.0;
inline constexpr double kDefaultRedExp = 9.0;

enum class RemeshRisk : std::uint8_t { green, yellow, red, invalid };

struct RemeshEstimate {
    bool valid{};
    std::uint64_t axis_cells[3]{};
    std::uint64_t
        bounding_cells{}; // saturating product of the padded axis counts
    std::uint64_t
        longest_axis_cells{}; // raw, unpadded; the number the UI leads with
    double surface_cells{};   // area / v^2, a relative complexity score
    RemeshRisk risk{RemeshRisk::invalid};
};

// `extent` is the object-space bounding-box size on each axis and `area` its
// surface area. Zero extents are valid (a flat plane remeshes fine); only a
// non-positive or non-finite voxel size, or non-finite bounds, are rejected.
[[nodiscard]] RemeshEstimate
estimate_remesh(const float extent[3], float voxel_size, float area = 0.0F,
                std::uint32_t padding = kDefaultPadding,
                double yellow_exp = kDefaultYellowExp,
                double red_exp = kDefaultRedExp) noexcept;

[[nodiscard]] const char *remesh_risk_name(RemeshRisk) noexcept;

// Whether a voxel size suits the mesh, in the two ways it can go wrong: too
// large a cell destroys the shape, too small a one costs too much.
enum class RemeshAdvice : std::uint8_t {
    good,
    coarse,         // detail will be lost
    far_too_coarse, // the shape itself will suffer
    fine,           // slow, and a heavy mesh to sculpt
    far_too_fine,   // may stall or run out of memory
    invalid
};

// `estimate` needs the surface area, for the triangle count it would make;
// `extent` is what it was made from, and `current_triangles` the mesh's now.
[[nodiscard]] RemeshAdvice
remesh_advice(const RemeshEstimate &estimate, const float extent[3],
              float voxel_size, std::size_t current_triangles) noexcept;
[[nodiscard]] const char *remesh_advice_text(RemeshAdvice) noexcept;
// The sizes that ask to be confirmed before they run.
[[nodiscard]] bool remesh_needs_confirm(RemeshAdvice) noexcept;

} // namespace dcc
