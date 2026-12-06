// Solid voxelization of real meshes, measured: enclosed volume against the
// analytic value, the interior solid where it should be and empty where it
// should not, the extracted surface where the mesh was, and the distance band
// the brushes rely on.
#include "dcc/primitives.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <cmath>
#include <iostream>
#include <numbers>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {
using namespace dcc;
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("voxelize test failed at line " +
                                 std::to_string(where.line()));
}
Mesh to_mesh(const PrimitiveMesh &primitive) {
    Mesh mesh{MeshId{1}, "primitive"};
    for (const auto &v : primitive.vertices)
        mesh.vertices.push_back({v.position, v.normal});
    mesh.indices = primitive.indices;
    return mesh;
}
Mesh primitive(PrimitiveKind kind) {
    return to_mesh(build_primitive(kind, primitive_defaults(kind)));
}
// Enclosed volume: cells on the solid side of the isovalue, times a cell.
double volume_of(const SparseVoxelVolume &v) {
    std::size_t solid = 0;
    for (const auto &[cell, density] : v.cells()) {
        static_cast<void>(cell);
        if (density >= 0.5F)
            ++solid;
    }
    const double s = v.voxel_size();
    return static_cast<double>(solid) * s * s * s;
}
float at(const SparseVoxelVolume &v, float x, float y, float z) {
    const float s = v.voxel_size();
    return v.density({static_cast<std::int32_t>(std::floor(x / s)),
                      static_cast<std::int32_t>(std::floor(y / s)),
                      static_cast<std::int32_t>(std::floor(z / s))});
}
bool near_volume(double measured, double expected, double tolerance) {
    std::cout << "  volume " << measured << " expected " << expected << " ("
              << 100.0 * (measured / expected - 1.0) << "%)\n";
    return std::abs(measured / expected - 1.0) < tolerance;
}
} // namespace

int main() {
    constexpr double pi = std::numbers::pi;
    const float voxel = 0.02F;

    // The meshes the strict closed-mesh test used to reject -- they came out
    // as one-cell hollow shells a carving brush had nothing to cut into.
    std::cout << "uv sphere\n";
    const auto sphere = SparseVoxelVolume::voxelize(
        primitive(PrimitiveKind::uv_sphere), voxel);
    require(near_volume(volume_of(sphere), 4.0 / 3.0 * pi * 0.125, 0.04));
    require(at(sphere, 0, 0, 0) == 1.0F &&
            at(sphere, 0.3F, 0.1F, -0.2F) == 1.0F);
    require(at(sphere, 0.7F, 0, 0) == 0.0F);

    std::cout << "cylinder\n";
    const auto cylinder =
        SparseVoxelVolume::voxelize(primitive(PrimitiveKind::cylinder), voxel);
    const auto cyl = primitive_defaults(PrimitiveKind::cylinder);
    require(near_volume(volume_of(cylinder),
                        pi * cyl.radius * cyl.radius * cyl.depth, 0.04));
    require(at(cylinder, 0, 0, 0) == 1.0F);

    std::cout << "torus\n";
    const auto torus =
        SparseVoxelVolume::voxelize(primitive(PrimitiveKind::torus), voxel);
    const auto tor = primitive_defaults(PrimitiveKind::torus);
    require(near_volume(volume_of(torus),
                        2.0 * pi * pi * tor.radius * tor.minor_radius *
                            tor.minor_radius,
                        0.08));
    require(at(torus, 0, 0, 0) == 0.0F); // the hole stays empty
    // The tube is solid somewhere on its core circle, whatever axis it lies
    // around.
    const float r = tor.radius;
    require(at(torus, r, 0, 0) == 1.0F || at(torus, 0, 0, r) == 1.0F ||
            at(torus, 0, r, 0) == 1.0F);

    // A scan with a hole: an ico sphere with its top cap missing. Rays through
    // the hole lose a crossing, but the other two axes outvote them.
    std::cout << "holed sphere\n";
    auto holed = primitive(PrimitiveKind::ico_sphere);
    std::vector<std::uint32_t> kept;
    for (std::size_t i = 0; i < holed.indices.size(); i += 3) {
        float cy = 0;
        for (std::size_t j = 0; j < 3; ++j)
            cy += holed.vertices[holed.indices[i + j]].position.y / 3.0F;
        if (cy < 0.4F)
            kept.insert(kept.end(),
                        holed.indices.begin() + static_cast<std::ptrdiff_t>(i),
                        holed.indices.begin() +
                            static_cast<std::ptrdiff_t>(i + 3));
    }
    require(kept.size() < holed.indices.size());
    holed.indices = kept;
    const auto holed_volume = SparseVoxelVolume::voxelize(holed, voxel);
    const auto whole = SparseVoxelVolume::voxelize(
        primitive(PrimitiveKind::ico_sphere), voxel);
    require(near_volume(volume_of(holed_volume), volume_of(whole), 0.03));
    require(at(holed_volume, 0, 0, 0) == 1.0F &&
            at(holed_volume, 0, 0.3F, 0) == 1.0F);

    // The extracted surface is where the mesh was: every vertex within half a
    // voxel of the sphere (the mesh itself is a 32-segment polygon).
    const auto surface = sphere.extract_surface(MeshId{2});
    double worst = 0;
    for (const auto &v : surface.vertices)
        worst = std::max(worst, std::abs(std::sqrt(static_cast<double>(
                                             v.position.x * v.position.x +
                                             v.position.y * v.position.y +
                                             v.position.z * v.position.z)) -
                                         0.5));
    std::cout << "  surface error " << worst / voxel << " voxels\n";
    require(worst < 0.5 * voxel);

    // Near the surface the field is the signed distance band: a cell centred
    // two voxels inside a cube face reads as two voxels inside.
    const auto cube =
        SparseVoxelVolume::voxelize(make_cube_mesh(MeshId{1}), 0.1F);
    require(std::abs(cube.density({3, 0, 0}) - sculpt_density_of(1.5F)) <
            0.02F); // centre 0.35: 1.5 voxels in
    require(std::abs(cube.density({5, 0, 0}) - sculpt_density_of(-0.5F)) <
            0.02F); // centre 0.55: 0.5 voxel out
    require(cube.density({0, 0, 0}) == 1.0F);

    std::cout << "voxelize tests passed\n";
}
