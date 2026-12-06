#pragma once
// Smart materials on a voxel sculpt, with no UVs. Texture paint feeds a
// smart material's masks from a UV bake; a voxel sculpt has the same maps
// in its density field. This measures them per surface voxel -- curvature,
// ambient occlusion, thickness, world normal and position, on the same
// definitions and the same reach (against the sculpt's diagonal) as the UV
// bake -- and evaluates the material's layers there, so wear lands on edges
// and dirt in crevices.
//
// A material graph is an image graph: its noise lives in a UV square. On
// voxels each graph is split where it starts reading the maps. What comes
// before (noise, cells, ramps of them: nothing that reads a map) is
// rendered once as a tiling image and read triplanar around the sculpt, one
// tile across its largest side (over the fill's scale); what comes after
// runs per voxel. Per-pixel nodes are exact there; the few that read
// neighbouring pixels (blur, warp, transform, ...) pass their input
// through, since a voxel's neighbours in that list are not its neighbours
// on the surface.
#include "dcc/smart_material.hpp"
#include "dcc/voxel_material.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace dcc {

struct VoxelSmartOptions {
    // The grid's frame: world normals for top-down masks such as dust.
    SymmetryFrame frame{};
    // Pixels across a rendered tile.
    std::uint32_t tile_size{256};
    // Refused (std::runtime_error) above this many cells in the sculpt's
    // bounds, before any work.
    std::size_t max_cells{96'000'000};
};

// The density field over a sculpt's bounds, one byte a cell (x fastest),
// with a margin: a cheap snapshot to measure from on another thread.
struct VoxelDensityField {
    VoxelCoord lo{};
    int nx{}, ny{}, nz{};
    float voxel_size{0.1F};
    std::vector<std::uint8_t> d;
    [[nodiscard]] std::uint8_t raw(int x, int y, int z) const noexcept;
    [[nodiscard]] bool inside(int x, int y, int z) const noexcept;
    // At a point in cell units (cell i's centre at i + 0.5): the nearest
    // cell's side of the isosurface, and the trilinear density 0..1.
    [[nodiscard]] bool solid(Vec3 cell_units) const noexcept;
    [[nodiscard]] float at(Vec3 cell_units) const noexcept;
};
// Throws std::runtime_error above `max_cells` cells, before copying.
[[nodiscard]] VoxelDensityField
capture_voxel_field(const SparseVoxelVolume &volume,
                    std::size_t max_cells = 96'000'000);

// The maps a bake would give, measured from the field for every cell that
// supports the surface (each cell with a neighbour across the isosurface).
// `maps` are square images, cell k at texel k (row-major), side `side`;
// the texels past the last cell repeat the first.
struct VoxelSurfaceMaps {
    std::vector<VoxelCoord> cells;
    std::vector<Vec3> points;  // cell centres, grid units
    std::vector<Vec3> normals; // outward, grid frame
    std::uint32_t side{};
    // "curvature", "ambient_occlusion", "thickness", "world_normal",
    // "position".
    GraphInputs maps;
    // The surface cells' bounds' largest side, grid units.
    float extent{1.F};
    float voxel_size{0.1F};
};
[[nodiscard]] VoxelSurfaceMaps
measure_voxel_surface(const SparseVoxelVolume &volume,
                      const VoxelSmartOptions &options = {});
[[nodiscard]] VoxelSurfaceMaps
measure_voxel_surface(const VoxelDensityField &field,
                      const VoxelSmartOptions &options = {});

// What a smart material lays: each surface cell's colour, roughness and
// metallic (the other bytes default), in coordinate order; and, when any
// layer's fill has a height output, the fills' height as relief. `relief`
// answers at a point in grid units the signed target height, -1..1 of
// `relief_depth` (grid units), and how much the height layers cover there
// (0 none: relief already there is left as it is). Each height layer is
// masked as its colour is and blended over those below; a fill whose height
// reads no map is read from its tile at the point itself, so detail finer
// than the voxels survives. Safe to call from several threads.
struct VoxelSmartLaying {
    std::vector<std::pair<VoxelCoord, VoxelPbr>> cells;
    std::function<std::optional<std::pair<float, float>>(Vec3)> relief;
    float relief_depth{};
};
[[nodiscard]] VoxelSmartLaying
lay_smart_material_on_voxels(const SmartMaterial &material,
                             const VoxelSurfaceMaps &surface,
                             const VoxelSmartOptions &options = {});

// The smart material laid over the sculpt's surface cells: each cell's
// colour, roughness and metallic from the flattened layers, the rest of its
// bytes as they were (`base` where it had no paint). Cells in coordinate
// order.
[[nodiscard]] std::vector<std::pair<VoxelCoord, VoxelPbr>>
apply_smart_material_to_voxels(const SmartMaterial &material,
                               const SparseVoxelVolume &volume,
                               const SparseVoxelMaterial &paint, VoxelPbr base,
                               const VoxelSmartOptions &options = {});

// The same, on maps already measured (to apply several materials, or to
// test the evaluation alone).
[[nodiscard]] std::vector<std::pair<VoxelCoord, VoxelPbr>>
apply_smart_material_to_voxels(const SmartMaterial &material,
                               const VoxelSurfaceMaps &surface,
                               const SparseVoxelMaterial &paint, VoxelPbr base,
                               const VoxelSmartOptions &options = {});

} // namespace dcc
