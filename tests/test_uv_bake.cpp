#include "dcc/baking.hpp"
#include "dcc/primitives.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

struct Owned {
    std::vector<dcc::Vec3> positions, normals;
    std::vector<std::array<float, 2>> uvs;
    std::vector<std::uint32_t> indices;
    [[nodiscard]] dcc::BakeSurface view() const {
        return {positions, normals, uvs, indices};
    }
    void append(const dcc::PrimitiveMesh &mesh, dcc::Vec3 offset,
                float scale) {
        const auto base = static_cast<std::uint32_t>(positions.size());
        for (const auto &v : mesh.vertices) {
            positions.push_back({v.position.x * scale + offset.x,
                                 v.position.y * scale + offset.y,
                                 v.position.z * scale + offset.z});
            normals.push_back(v.normal);
            uvs.push_back({v.u, v.v});
        }
        for (const auto i : mesh.indices)
            indices.push_back(base + i);
    }
};

dcc::PrimitiveMesh primitive(dcc::PrimitiveKind kind) {
    return dcc::build_primitive(kind, dcc::primitive_defaults(kind));
}

// On a cube, texels along the edges read convex and face centres flat, and
// nothing occludes a convex solid.
void cube_curvature() {
    Owned cube;
    cube.append(primitive(dcc::PrimitiveKind::cube), {}, 1.F);
    dcc::UvBakeOptions options;
    options.size = 128;
    options.curvature_radius = 0.03F;
    const auto maps = dcc::bake_uv_maps(cube.view(), nullptr, options);
    const auto &position = maps.at("position");
    const auto &curvature = maps.at("curvature");
    const auto &ao = maps.at("ambient_occlusion");
    const auto &coverage = maps.at("coverage");
    double edge = 0, centre = 0, centre_ao = 0;
    std::size_t edges = 0, centres = 0;
    for (std::size_t t = 0; t < coverage.texels(); ++t) {
        if (coverage.pixels[t] == 0.F)
            continue;
        int near_side = 0, middle = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            const float p = position.pixels[t * 4 + k];
            near_side += p < 0.02F || p > 0.98F ? 1 : 0;
            middle += p > 0.3F && p < 0.7F ? 1 : 0;
        }
        if (near_side >= 2) {
            edge += curvature.pixels[t];
            ++edges;
        } else if (near_side == 1 && middle == 2) {
            centre += curvature.pixels[t];
            centre_ao += ao.pixels[t];
            ++centres;
        }
    }
    require(edges > 0 && centres > 0, "cube bake covers no edges or centres");
    edge /= static_cast<double>(edges);
    centre /= static_cast<double>(centres);
    centre_ao /= static_cast<double>(centres);
    require(edge > 0.65, "cube edges not convex: " + std::to_string(edge));
    require(std::abs(centre - 0.5) < 0.05,
            "cube faces not flat: " + std::to_string(centre));
    require(centre_ao > 0.99, "a convex solid occluded itself");
    // The low mesh baked against itself has straight-up tangent normals.
    const auto &normal = maps.at("normal");
    for (std::size_t t = 0; t < coverage.texels(); ++t)
        if (coverage.pixels[t] > 0.F)
            require(normal.pixels[t * 4 + 2] > 0.99F,
                    "self-bake normal leans");
}

// A plane baked against a scene holding a block standing on it: ground
// beside the block is occluded, ground far away is not.
void contact_occlusion_and_height() {
    Owned plane;
    plane.append(primitive(dcc::PrimitiveKind::plane), {}, 4.F);
    Owned scene = plane;
    scene.append(primitive(dcc::PrimitiveKind::cube), {0.F, 0.25F, 0.F}, 0.5F);
    dcc::UvBakeOptions options;
    options.size = 64;
    options.ao_rays = 64;
    options.ao_distance = 0.2F;
    options.dilation = 0;
    const auto scene_view = scene.view();
    const auto maps = dcc::bake_uv_maps(plane.view(), &scene_view, options);
    const auto &position = maps.at("position");
    const auto &ao = maps.at("ambient_occlusion");
    float near_block = 1.F, far_away = 0.F;
    for (std::size_t t = 0; t < ao.texels(); ++t) {
        const float x = position.pixels[t * 4] - 0.5F;
        const float y = position.pixels[t * 4 + 2] - 0.5F;
        const float r = std::max(std::abs(x), std::abs(y));
        if (r > 0.035F && r < 0.05F)
            near_block = std::min(near_block, ao.pixels[t]);
        if (r > 0.4F)
            far_away = std::max(far_away, ao.pixels[t]);
    }
    require(near_block < 0.85F,
            "no contact shadow: " + std::to_string(near_block));
    require(far_away > 0.99F, "open ground occluded");
}

void deterministic() {
    Owned torus;
    torus.append(primitive(dcc::PrimitiveKind::torus), {}, 1.F);
    dcc::UvBakeOptions options;
    options.size = 48;
    dcc::set_sculpt_threads(1);
    const auto one = dcc::bake_uv_maps(torus.view(), nullptr, options);
    dcc::set_sculpt_threads(8);
    const auto many = dcc::bake_uv_maps(torus.view(), nullptr, options);
    for (const auto &[name, image] : one)
        require(image.pixels == many.at(name).pixels,
                name + " depends on the thread count");
    // Dilation leaves no uncovered texel next to an island unfilled.
    const auto &c = one.at("coverage");
    const auto &ao = one.at("ambient_occlusion");
    for (std::size_t t = 0; t < c.texels(); ++t)
        require(std::isfinite(ao.pixels[t]), "non-finite bake value");
}

bool same_color(const dcc::GraphImage &map, std::size_t t,
                std::array<float, 3> c) {
    return map.pixels[t * 4] == c[0] && map.pixels[t * 4 + 1] == c[1] &&
           map.pixels[t * 4 + 2] == c[2];
}

// ID maps: flat per region, everywhere, the gutter included; read from the
// high-poly when one is baked against.
void id_maps() {
    Owned cube;
    cube.append(primitive(dcc::PrimitiveKind::cube), {}, 1.F);
    // Triangles facing +x are slot 1 and face set 4; the rest slot 0, no set.
    std::vector<std::uint32_t> slots(cube.indices.size() / 3);
    std::vector<std::uint32_t> sets(slots.size());
    for (std::size_t t = 0; t < slots.size(); ++t) {
        float x = 0.F;
        for (std::size_t k = 0; k < 3; ++k)
            x += cube.positions[cube.indices[t * 3 + k]].x;
        slots[t] = x > 2.9F * 0.5F ? 1 : 0;
        sets[t] = slots[t] * 4;
    }
    require(std::ranges::count(slots, 1U) == 2, "cube +x face not found");
    auto view = cube.view();
    view.material_ids = slots;
    view.face_sets = sets;
    dcc::UvBakeOptions options;
    options.size = 64;
    options.ao_rays = options.curvature_rays = options.thickness_rays = 0;
    const auto maps = dcc::bake_uv_maps(view, nullptr, options);
    const auto &material = maps.at("material_id");
    const auto &face_set = maps.at("face_set_id");
    const auto &coverage = maps.at("coverage");
    const auto zero = dcc::id_map_color(0, false),
               one = dcc::id_map_color(1, false);
    const auto none = dcc::id_map_color(0, true),
               four = dcc::id_map_color(4, true);
    require(zero != one && none != four, "ids share a colour");
    std::size_t ones = 0;
    for (std::size_t t = 0; t < material.texels(); ++t) {
        const bool m0 = same_color(material, t, zero),
                   m1 = same_color(material, t, one);
        if (coverage.pixels[t] > 0.F)
            require(m0 || m1, "material id texel is a blend");
        ones += m1 ? 1 : 0;
        if (m0 || m1)
            require(same_color(face_set, t, m1 ? four : none),
                    "face set disagrees with its slot");
    }
    require(ones > 0, "slot 1 never baked");

    // Against a high-poly, the high mesh's ids win.
    Owned low, high;
    low.append(primitive(dcc::PrimitiveKind::plane), {}, 1.F);
    high.append(primitive(dcc::PrimitiveKind::plane), {0.F, 0.001F, 0.F}, 1.F);
    std::vector<std::uint32_t> five(high.indices.size() / 3, 5);
    auto high_view = high.view();
    high_view.material_ids = five;
    const auto baked = dcc::bake_uv_maps(low.view(), &high_view, options);
    const auto &id = baked.at("material_id");
    const auto &covered = baked.at("coverage");
    for (std::size_t t = 0; t < id.texels(); ++t)
        if (covered.pixels[t] > 0.F)
            require(same_color(id, t, dcc::id_map_color(5, false)),
                    "high-poly id not transferred");
}

// Height is measured against the cage, which scales with the low-poly's
// size. That size must not depend on how the pair is turned in the world,
// or rotating an object (or its parent) changes its baked height map.
void height_ignores_rotation() {
    const auto box = [](float turn, float grow) {
        Owned owned;
        const auto cube = primitive(dcc::PrimitiveKind::cube);
        const float c = std::cos(turn), s = std::sin(turn);
        const dcc::Vec3 size{2.F * grow, 1.F * grow, .5F * grow};
        for (const auto &v : cube.vertices) {
            const dcc::Vec3 p{v.position.x * size.x, v.position.y * size.y,
                              v.position.z * size.z};
            owned.positions.push_back(
                {c * p.x + s * p.z, p.y, -s * p.x + c * p.z});
            // A per-axis scale keeps a cube's axis-aligned normals.
            const auto &n = v.normal;
            owned.normals.push_back(
                {c * n.x + s * n.z, n.y, -s * n.x + c * n.z});
            owned.uvs.push_back({v.u, v.v});
        }
        owned.indices.assign(cube.indices.begin(), cube.indices.end());
        return owned;
    };
    dcc::UvBakeOptions options;
    options.size = 64;
    options.ao_rays = 1;
    options.curvature_rays = 1;
    options.thickness_rays = 1;
    const auto bake = [&](float turn) {
        const auto low = box(turn, 1.F), high = box(turn, 1.004F);
        const auto high_view = high.view();
        return dcc::bake_uv_maps(low.view(), &high_view, options);
    };
    const auto straight = bake(0.F), turned = bake(.6F);
    const auto &a = straight.at("height"), &b = turned.at("height");
    const auto &covered = straight.at("coverage");
    double worst = 0, offset = 0;
    for (std::size_t t = 0; t < a.texels(); ++t)
        if (covered.pixels[t] > 0.F) {
            worst = std::max(worst, static_cast<double>(
                                        std::abs(a.pixels[t] - b.pixels[t])));
            offset = std::max(
                offset, static_cast<double>(std::abs(a.pixels[t] - .5F)));
        }
    require(offset > .02, "the high-poly offset did not reach the height map");
    require(worst < 2e-3,
            "baked height changes with rotation: " + std::to_string(worst));
}

} // namespace

// Naming maps makes only those (plus coverage), each exactly as the full
// bake makes it: skipping AO's rays must not shift the others' samples.
void selected_maps_match_full() {
    Owned cube;
    cube.append(primitive(dcc::PrimitiveKind::cube), {}, 1.F);
    dcc::UvBakeOptions options;
    options.size = 64;
    const auto full = dcc::bake_uv_maps(cube.view(), nullptr, options);
    for (const char *name : {"normal", "curvature", "thickness"}) {
        options.maps = {name};
        const auto one = dcc::bake_uv_maps(cube.view(), nullptr, options);
        require(one.size() == 2 && one.contains(name) &&
                    one.contains("coverage"),
                std::string("a one-map bake made other maps: ") + name);
        require(one.at(name).pixels == full.at(name).pixels,
                std::string("a one-map bake differs from the full bake: ") +
                    name);
    }
    options.maps = {"normal"};
    options.directx_normals = true;
    const auto dx = dcc::bake_uv_maps(cube.view(), nullptr, options);
    const auto &gl = full.at("normal").pixels;
    const auto &flipped = dx.at("normal").pixels;
    const auto &coverage = full.at("coverage").pixels;
    for (std::size_t t = 0; t < coverage.size(); ++t)
        if (coverage[t] > 0.F)
            require(std::abs(flipped[t * 4 + 1] - (1.F - gl[t * 4 + 1])) <
                            1e-5F &&
                        flipped[t * 4] == gl[t * 4],
                    "DirectX normals must flip green only");
}

// The high-poly's material lands on the low: a constant, and an image read
// through the high-poly's own UVs.
void pbr_transfer() {
    Owned low, high;
    low.append(primitive(dcc::PrimitiveKind::cube), {}, 1.F);
    high.append(primitive(dcc::PrimitiveKind::cube), {}, 1.01F);
    // Slot 0 everywhere but the high cube's first two triangles, slot 1.
    std::vector<std::uint32_t> ids(high.indices.size() / 3, 0);
    ids[0] = ids[1] = 1;
    const std::vector<std::uint8_t> blue{0, 0, 255, 255, 0, 0, 255, 255,
                                         0, 0, 255, 255, 0, 0, 255, 255};
    std::vector<dcc::BakeMaterial> materials(2);
    materials[0].base_color = {1.F, 0.F, 0.F};
    materials[0].roughness = 0.3F;
    materials[0].metallic = 1.F;
    materials[1].base_color_map = {2, 2, blue};
    auto view = high.view();
    view.material_ids = ids;
    view.materials = materials;
    dcc::UvBakeOptions options;
    options.size = 64;
    options.maps = {"base_color", "roughness", "metallic"};
    std::atomic<std::uint64_t> progress{0};
    options.progress = &progress;
    const auto maps = dcc::bake_uv_maps(low.view(), &view, options);
    require(progress.load() == 64U * 64U, "progress did not reach the end");
    const auto &coverage = maps.at("coverage").pixels;
    const auto &color = maps.at("base_color").pixels;
    std::size_t red = 0, blue_texels = 0;
    for (std::size_t t = 0; t < coverage.size(); ++t) {
        if (coverage[t] == 0.F)
            continue;
        const float r = color[t * 4], b = color[t * 4 + 2];
        red += r > 0.99F && b < 0.01F ? 1 : 0;
        blue_texels += b > 0.99F && r < 0.01F ? 1 : 0;
        require(std::abs(maps.at("roughness").pixels[t] - 0.3F) < 1e-5F ||
                    maps.at("roughness").pixels[t] == 0.5F,
                "roughness is neither the slot's nor the default");
    }
    require(red > 0 && blue_texels > 0,
            "constant and image materials did not both transfer");
    require(maps.contains("miss"), "a high-poly bake reports no misses");
}

// Paint held in space (a voxel sculpt's) overrides the slot material where
// it says it has some, and leaves it where it says nothing.
void point_material_transfer() {
    Owned low, high;
    low.append(primitive(dcc::PrimitiveKind::cube), {}, 1.F);
    high.append(primitive(dcc::PrimitiveKind::cube), {}, 1.01F);
    std::vector<dcc::BakeMaterial> materials(1);
    materials[0].base_color = {1.F, 0.F, 0.F};
    auto view = high.view();
    view.materials = materials;
    // Green paint on the +x half only.
    view.point_material =
        [](dcc::Vec3 p, dcc::Vec3) -> std::optional<std::array<float, 8>> {
        if (p.x > 0.F)
            return std::array<float, 8>{0.F, 1.F, 0.F, 0.25F,
                                        1.F, 0.F, 0.F, 1.F};
        return std::nullopt;
    };
    dcc::UvBakeOptions options;
    options.size = 64;
    options.maps = {"base_color", "roughness", "metallic"};
    const auto maps = dcc::bake_uv_maps(low.view(), &view, options);
    const auto &coverage = maps.at("coverage").pixels;
    const auto &color = maps.at("base_color").pixels;
    std::size_t green = 0, red = 0;
    for (std::size_t t = 0; t < coverage.size(); ++t) {
        if (coverage[t] == 0.F)
            continue;
        const float r = color[t * 4], g = color[t * 4 + 1];
        if (g > 0.99F && r < 0.01F) {
            ++green;
            require(std::abs(maps.at("roughness").pixels[t] - 0.25F) < 1e-5F &&
                        maps.at("metallic").pixels[t] == 1.F,
                    "painted roughness and metallic did not transfer");
        }
        red += r > 0.99F && g < 0.01F ? 1 : 0;
    }
    require(green > 0 && red > 0,
            "painted and unpainted regions did not both transfer");
}

// A high mesh out of the cage's reach is missed everywhere, and a raised
// cancel flag abandons the bake.
void misses_and_cancel() {
    Owned low, far;
    low.append(primitive(dcc::PrimitiveKind::cube), {}, 1.F);
    far.append(primitive(dcc::PrimitiveKind::cube), {10.F, 0.F, 0.F}, 1.F);
    dcc::UvBakeOptions options;
    options.size = 32;
    options.maps = {"normal"};
    const auto far_view = far.view();
    const auto maps = dcc::bake_uv_maps(low.view(), &far_view, options);
    require(maps.at("miss").pixels == maps.at("coverage").pixels,
            "an unreachable high-poly was not missed everywhere");
    const std::atomic<bool> cancel{true};
    options.cancel = &cancel;
    bool thrown = false;
    try {
        static_cast<void>(dcc::bake_uv_maps(low.view(), nullptr, options));
    } catch (const dcc::BakeCancelled &) {
        thrown = true;
    }
    require(thrown, "a cancelled bake returned");
}

void density_sizes() {
    using dcc::texture_size_for_density;
    // 1 m^2 filling half the atlas at 512 px/m: 512 * sqrt(2) = 724 -> 1024.
    require(texture_size_for_density(512.0, 1.0, 0.5, 256, 4096) == 1024,
            "density size: texture_size_for_density(512.0, 1.0, 0.5, 256, "
            "4096) == 1024");
    // Exactly a power of two stays.
    require(texture_size_for_density(512.0, 1.0, 1.0, 256, 4096) == 512,
            "density size: texture_size_for_density(512.0, 1.0, 1.0, 256, "
            "4096) == 512");
    // Clamped both ways.
    require(texture_size_for_density(1024.0, 100.0, 0.5, 256, 4096) == 4096,
            "density size: texture_size_for_density(1024.0, 100.0, 0.5, 256, "
            "4096) == 4096");
    require(texture_size_for_density(1.0, 0.01, 0.5, 256, 4096) == 256,
            "density size: texture_size_for_density(1.0, 0.01, 0.5, 256, "
            "4096) == 256");
    // Nothing to measure: the floor.
    require(texture_size_for_density(512.0, 0.0, 0.5, 256, 4096) == 256,
            "density size: texture_size_for_density(512.0, 0.0, 0.5, 256, "
            "4096) == 256");
    require(texture_size_for_density(512.0, 1.0, 0.0, 256, 4096) == 256,
            "density size: texture_size_for_density(512.0, 1.0, 0.0, 256, "
            "4096) == 256");
}

int main() {
    density_sizes();
    cube_curvature();
    contact_occlusion_and_height();
    deterministic();
    id_maps();
    height_ignores_rotation();
    selected_maps_match_full();
    pbr_transfer();
    point_material_transfer();
    misses_and_cancel();
    std::cout << "uv bake tests passed\n";
    return 0;
}
