#include "dcc/project.hpp"
#include "dcc/voxel_material.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

int main() {
    using namespace dcc;
    const auto require = [](bool ok, std::source_location at =
                                         std::source_location::current()) {
        if (!ok)
            throw std::runtime_error("voxel material test line " +
                                     std::to_string(at.line()));
    };

    // Compare the finite-column traversal with a brute-force geometric
    // oracle, including tilted/negative normals, off-centre dabs, zero
    // depth, deep penetration and sparse holes. Preserve the undo order.
    {
        SparseVoxelVolume v(1.F);
        for (int z = -8; z <= 8; ++z)
            for (int y = -8; y <= 8; ++y)
                for (int x = -8; x <= 8; ++x)
                    if ((x + y + z) % 3 != 0)
                        v.set_density({x, y, z}, 0.75F);
        for (const Vec3 axis :
             {Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{0.6F, 0.8F, 0},
              Vec3{1, 2, -3}, Vec3{0, 0, 0}})
            for (const float depth : {0.F, 2.F, 7.F}) {
                constexpr float radius = 2.7F;
                const Vec3 at{-1.2F, 0.4F, -0.5F};
                const float len = std::sqrt(axis.x * axis.x + axis.y * axis.y +
                                            axis.z * axis.z);
                const Vec3 n =
                    len > 0.F ? Vec3{axis.x / len, axis.y / len, axis.z / len}
                              : Vec3{0, 1, 0};
                std::vector<VoxelCoord> expected;
                const float reach = std::max(radius, depth + 1.F) + radius;
                const auto cell = [](float x) {
                    return static_cast<int>(std::floor(x));
                };
                for (int z = cell(at.z - reach); z <= cell(at.z + reach); ++z)
                    for (int y = cell(at.y - reach); y <= cell(at.y + reach);
                         ++y)
                        for (int x = cell(at.x - reach);
                             x <= cell(at.x + reach); ++x) {
                            const Vec3 d{static_cast<float>(x) + 0.5F - at.x,
                                         static_cast<float>(y) + 0.5F - at.y,
                                         static_cast<float>(z) + 0.5F - at.z};
                            const float along =
                                d.x * n.x + d.y * n.y + d.z * n.z;
                            const float across =
                                std::max(0.F, d.x * d.x + d.y * d.y +
                                                  d.z * d.z - along * along);
                            const float t = std::sqrt(across) / radius;
                            const float falloff =
                                1.F - t * t * (3.F - 2.F * t);
                            if (falloff > 0.F && -along <= depth + 1.F &&
                                along <= radius && across < radius * radius &&
                                v.density({x, y, z}) > 0.F)
                                expected.push_back({x, y, z});
                        }
                SparseVoxelMaterial painted;
                const VoxelPbr red{{200, 20, 40, 255}, 120, 80};
                const auto tx =
                    painted.paint(v, at, radius, axis, depth, red, 0.6F, {});
                require(tx.size() == expected.size());
                for (std::size_t i = 0; i < tx.size(); ++i)
                    require(tx[i].cell == expected[i]);
                const auto encoded = painted.encode();
                painted.undo(tx);
                require(painted.sample_count() == 0);
                painted.redo(tx);
                require(painted.encode() == encoded);
            }
    }

    // A deep diagonal across distant sparse bricks must be refused before
    // multiplying cache dimensions or mutating existing paint.
    {
        SparseVoxelVolume sparse(1.F);
        sparse.set_density({-1'000'000, -1'000'000, -1'000'000}, 1.F);
        sparse.set_density({0, 0, 0}, 1.F);
        SparseVoxelMaterial painted;
        painted.put({0, 0, 0}, VoxelPbr{});
        const auto before = painted.encode();
        bool refused = false;
        try {
            (void)painted.paint(sparse, {}, 1.F, {1, 1, 1}, 1'000'000.F,
                                VoxelPbr{}, 1.F, {});
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused && painted.encode() == before);
    }

    // Paint is a volume, not a surface vertex attribute: refinement fills
    // every old cell footprint, and coarsening preserves isolated samples.
    {
        SparseVoxelMaterial source;
        VoxelPbr red{{200, 0, 0, 255}, 40, 80};
        red.detail = 3;
        red.detail_strength = 90;
        red.detail_scale = 77;
        source.put({-1, 0, 0}, red);
        const auto original = source.encode();
        const auto fine = source.resampled(1.F, 0.5F);
        require(fine.sample_count() == 8);
        for (int z = 0; z < 2; ++z)
            for (int y = 0; y < 2; ++y)
                for (int x = -2; x < 0; ++x)
                    require(fine.sample({x, y, z}) &&
                            *fine.sample({x, y, z}) == red);
        require(fine.resampled(0.5F, 1.F).encode() == original);
        require(source.resampled(1.F, 1.F).encode() == original);
        require(source.resampled(1.F, 2.F).sample_count() == 1);
        SparseVoxelMaterial pair;
        pair.put({0, 0, 0}, red);
        auto blue = red;
        blue.color = {0, 0, 200, 255};
        pair.put({1, 0, 0}, blue);
        const auto coarse = pair.resampled(1.F, 2.F);
        require(coarse.sample_count() == 1);
        require(coarse.sample({0, 0, 0})->color ==
                std::array<std::uint8_t, 4>{100, 0, 100, 255});
        require(coarse.sample({0, 0, 0})->detail == 3);
        require(coarse.sample({0, 0, 0})->detail_strength == 90);
        const auto fractional = pair.resampled(1.F, 0.75F);
        require(fractional.sample_count() == 12);
        require(fractional.sample({0, 0, 0})->color == red.color);
        require(fractional.sample({1, 0, 0})->color ==
                std::array<std::uint8_t, 4>{67, 0, 133, 255});
        require(fractional.sample({2, 0, 0})->color == blue.color);
        require(fractional.sample({1, 0, 0})->detail == 3);
        require(source.resampled(1.F, 0.75F).sample_count() == 8);
        for (const float step : {0.25F, 0.75F}) {
            bool budget = false;
            try {
                (void)source.resampled(1.F, step, 4);
            } catch (const std::invalid_argument &) {
                budget = true;
            }
            require(budget && source.encode() == original);
        }
    }

    SparseVoxelVolume volume(1.0F);
    for (int z = -4; z <= 0; ++z)
        for (int y = -4; y <= 4; ++y)
            for (int x = -4; x <= 4; ++x)
                volume.set_density({x, y, z},
                                   sculpt_density_of(-static_cast<float>(z)));
    SparseVoxelMaterial field;
    const VoxelPbr copper{{180, 85, 40, 255}, 230, 45};
    const auto changes =
        field.dab(volume, {0.5F, 0.5F, 0.5F}, 4.5F, 2.0F, copper);
    require(!changes.empty());
    require(field.sample({0, 0, 0}) && *field.sample({0, 0, 0}) == copper);
    require(field.sample({0, 0, -2}) != nullptr);
    require(field.sample({0, 0, -3}) == nullptr);
    require(field.sample({0, 0, 1}) == nullptr);
    require(changes.size() == field.sample_count());
    const auto deep =
        field.dab(volume, {0.5F, 0.5F, 0.5F}, 4.5F, 100.0F, copper);
    require(deep.empty() && field.sample({0, 0, -3}) == nullptr);

    // Remeshing can change the vertex count, but painted spatial samples
    // remain.
    const auto before = volume.extract_surface(MeshId{1}).vertices.size();
    volume.set_density({0, 0, 0}, 0.0F);
    const auto after = volume.extract_surface(MeshId{1}).vertices.size();
    require(before != after);
    require(field.sample({0, 0, -1}) != nullptr);
    field.undo(changes);
    require(field.sample_count() == 0 && field.brick_count() == 0);
    field.redo(changes);
    require(field.sample_count() == changes.size());

    const auto encoded = field.encode();
    require(SparseVoxelMaterial::decode(encoded).encode() == encoded);
    auto corrupt = encoded;
    corrupt.pop_back();
    bool rejected = false;
    try {
        (void)SparseVoxelMaterial::decode(corrupt);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected);

    Project project;
    project.volumes.emplace("m10/voxel-pbr", encoded);
    const auto path = std::filesystem::temp_directory_path() /
                      "formwright_m10_voxel_material.andcc";
    save_project_atomic(path, project);
    const auto package_bytes = std::filesystem::file_size(path);
    const auto loaded = load_project(path);
    require(loaded.project.volumes.at("m10/voxel-pbr") == encoded);
    const auto baseline_path = path.string() + ".baseline";
    save_project_atomic(baseline_path, Project{});
    const auto baseline_bytes = std::filesystem::file_size(baseline_path);
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + ".bak");
    std::filesystem::remove(baseline_path);
    std::filesystem::remove(baseline_path + ".bak");
    std::cout << "samples=" << field.sample_count()
              << " bricks=" << field.brick_count()
              << " brick_storage=" << field.brick_storage_bytes()
              << " undo=" << changes.size() * sizeof(VoxelPbrChange)
              << " encoded=" << encoded.size() << " package=" << package_bytes
              << " package_delta=" << package_bytes - baseline_bytes
              << " vertices_before=" << before << " vertices_after=" << after
              << '\n';
}
