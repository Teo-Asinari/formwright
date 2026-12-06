// The sculpts the export benches measure: a few voxel sculpts built here,
// and OBJs loaded from the command line. Shared by dcc_uv_unwrap_bench and
// dcc_mesh_decimate_bench so both see the same meshes.
#pragma once

#include "dcc/obj_io.hpp"
#include "dcc/sculpt_shapes.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bench_corpus {

using dcc::Vec3;

struct Shape {
    std::string name;
    dcc::Mesh mesh; // world units, as the sculpt or the file had it
};

inline dcc::ShapeStamp stamp(dcc::StampShape shape, Vec3 centre, Vec3 extent,
                             bool subtract = false) {
    dcc::ShapeStamp s;
    s.shape = shape;
    s.center = centre;
    s.extent = extent;
    s.subtract = subtract;
    return s;
}

inline dcc::Mesh extract(const dcc::SparseVoxelVolume &volume,
                         const std::string &name) {
    return volume.extract_surface(dcc::MeshId{1}, name);
}

// Built fine, so re-extraction at the measured densities sees a smooth form.
inline constexpr float kBuildVoxel = 0.02F;

// A body with a head, four limbs and a tail: necks and junctions, which
// axis projection cuts into many small charts.
inline Shape creature() {
    dcc::SparseVoxelVolume v(kBuildVoxel);
    (void)dcc::apply_stamp(
        v, stamp(dcc::StampShape::sphere, {0, 0, 0}, {0.6F, 0.42F, 0.4F}));
    (void)dcc::apply_stamp(v, stamp(dcc::StampShape::sphere, {0.75F, 0.25F, 0},
                                    {0.26F, 0.24F, 0.24F}));
    for (const float x : {-0.35F, 0.35F})
        for (const float z : {-0.25F, 0.25F})
            (void)dcc::apply_tube(v, {x, -0.2F, z}, 0.12F,
                                  {x * 1.2F, -0.8F, z * 1.4F}, 0.07F, false);
    (void)dcc::apply_tube(v, {-0.55F, 0.05F, 0}, 0.1F, {-1.1F, 0.35F, 0.1F},
                          0.03F, false);
    return {"creature", extract(v, "creature")};
}

// A thick ring: a handle, which every unwrap must cut open.
inline Shape ring() {
    dcc::SparseVoxelVolume v(kBuildVoxel);
    (void)dcc::apply_stamp(
        v, stamp(dcc::StampShape::torus, {0, 0, 0}, {0.8F, 0.3F, 0.8F}));
    return {"ring", extract(v, "ring")};
}

// Hard-surface kitbash: boxes and cylinders, one carved out.
inline Shape kitbash() {
    dcc::SparseVoxelVolume v(kBuildVoxel);
    (void)dcc::apply_stamp(
        v, stamp(dcc::StampShape::box, {0, 0, 0}, {0.7F, 0.3F, 0.45F}));
    (void)dcc::apply_stamp(
        v, stamp(dcc::StampShape::box, {0.2F, 0.4F, 0}, {0.3F, 0.2F, 0.3F}));
    (void)dcc::apply_stamp(v, stamp(dcc::StampShape::cylinder,
                                    {-0.45F, 0.35F, 0}, {0.15F, 0.3F, 0.15F}));
    (void)dcc::apply_stamp(v, stamp(dcc::StampShape::cylinder, {0, 0, 0.45F},
                                    {0.18F, 0.18F, 0.25F}, true));
    return {"kitbash", extract(v, "kitbash")};
}

// A lumpy rock: one mass, bumps everywhere.
inline Shape rock() {
    dcc::SparseVoxelVolume v(kBuildVoxel);
    (void)dcc::apply_stamp(
        v, stamp(dcc::StampShape::sphere, {0, 0, 0}, {0.7F, 0.55F, 0.6F}));
    std::uint32_t seed = 12345;
    const auto next = [&seed] {
        seed = seed * 1664525U + 1013904223U;
        return static_cast<float>(seed >> 8) / 16777216.F;
    };
    for (int i = 0; i < 40; ++i) {
        const float a = next() * 6.2832F, b = std::acos(2.F * next() - 1.F);
        const Vec3 at{0.62F * std::sin(b) * std::cos(a), 0.5F * std::cos(b),
                      0.55F * std::sin(b) * std::sin(a)};
        const float r = 0.08F + 0.12F * next();
        (void)dcc::apply_stamp(
            v, stamp(dcc::StampShape::sphere, at, {r, r, r}, next() < 0.35F));
    }
    return {"rock", extract(v, "rock")};
}

inline std::optional<Shape> load(const std::filesystem::path &path,
                                 dcc::PreviewScene *with_uvs) {
    try {
        auto scene = dcc::import_obj_preview(path);
        Shape out{path.stem().string(),
                  dcc::Mesh{dcc::MeshId{1}, path.stem().string()}};
        for (const auto &v : scene.vertices)
            out.mesh.vertices.push_back({v.position, v.normal});
        out.mesh.indices = scene.indices;
        if (with_uvs != nullptr)
            *with_uvs = std::move(scene);
        return out;
    } catch (const std::exception &e) {
        std::cerr << path.string() << ": " << e.what() << '\n';
        return std::nullopt;
    }
}

// The four built sculpts.
inline std::vector<Shape> built() {
    return {creature(), ring(), kitbash(), rock()};
}

} // namespace bench_corpus
