// The GPU path tracer against closed-form values and against the CPU tracer.
// Skipped (77) where no OpenGL 3.3 context can be made.

#include "gpu_path_trace.hpp"
#include "gpu_trace_resolve.hpp"

#include "adaptive_sampling_cases.hpp"
#include "camera_background_cases.hpp"
#include "dcc/path_trace.hpp"
#include "dcc/surface_relief.hpp"
#include "path_control_cases.hpp"
#include "path_trace_internal.hpp"
#include "sdl_compat.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using dcc::Vec3;
constexpr float kPi = 3.14159265358979323846F;

void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}

float coded(float linear) { return std::pow(linear, 1.F / 2.2F); }

dcc::PreviewDraw material(float linear_base, float roughness, float metallic) {
    dcc::PreviewDraw d;
    const float c = coded(linear_base);
    d.base_color = {c, c, c};
    d.roughness = roughness;
    d.metallic = metallic;
    return d;
}

void add_mesh(dcc::PreviewScene &scene,
              const std::vector<dcc::PreviewVertex> &vertices,
              const std::vector<std::uint32_t> &indices,
              const dcc::PreviewDraw &base) {
    const auto first = static_cast<std::uint32_t>(scene.vertices.size());
    dcc::PreviewDraw draw = base;
    draw.first_index = static_cast<std::uint32_t>(scene.indices.size());
    draw.index_count = static_cast<std::uint32_t>(indices.size());
    scene.vertices.insert(scene.vertices.end(), vertices.begin(),
                          vertices.end());
    for (const auto i : indices)
        scene.indices.push_back(first + i);
    dcc::PreviewObject object;
    object.first_draw = static_cast<std::uint32_t>(scene.draws.size());
    object.draw_count = 1;
    scene.draws.push_back(draw);
    scene.objects.push_back(object);
}

void add_quad(dcc::PreviewScene &scene, float cy, float z, float half,
              const dcc::PreviewDraw &draw) {
    const Vec3 n{0.F, 0.F, 1.F};
    add_mesh(scene,
             {{{-half, cy - half, z}, n, 0.F, 0.F},
              {{half, cy - half, z}, n, 1.F, 0.F},
              {{half, cy + half, z}, n, 1.F, 1.F},
              {{-half, cy + half, z}, n, 0.F, 1.F}},
             {0, 1, 2, 0, 2, 3}, draw);
}

void add_sphere(dcc::PreviewScene &scene, float radius,
                const dcc::PreviewDraw &draw) {
    std::vector<dcc::PreviewVertex> v;
    std::vector<std::uint32_t> idx;
    constexpr std::uint32_t kRings = 32, kSegments = 64;
    for (std::uint32_t r = 0; r <= kRings; ++r) {
        const float th = kPi * static_cast<float>(r) / kRings;
        for (std::uint32_t s = 0; s <= kSegments; ++s) {
            const float ph = 2.F * kPi * static_cast<float>(s) / kSegments;
            const Vec3 n{std::sin(th) * std::cos(ph), std::cos(th),
                         std::sin(th) * std::sin(ph)};
            v.push_back(
                {{n.x * radius, n.y * radius, n.z * radius}, n, 0.F, 0.F});
        }
    }
    for (std::uint32_t r = 0; r < kRings; ++r)
        for (std::uint32_t s = 0; s < kSegments; ++s) {
            const auto a = r * (kSegments + 1) + s, b = a + kSegments + 1;
            for (const auto i : {a, a + 1, b, a + 1, b + 1, b})
                idx.push_back(i);
        }
    add_mesh(scene, v, idx, draw);
}

dcc::TraceCamera looking_down(float height, float fov) {
    dcc::TraceCamera c;
    c.position = {0.F, 0.F, height};
    c.forward = {0.F, 0.F, -1.F};
    c.up = {0.F, 1.F, 0.F};
    c.vertical_fov = fov;
    return c;
}

dcc::TraceSettings settings(std::uint32_t w, std::uint32_t h) {
    dcc::TraceSettings s;
    s.width = w;
    s.height = h;
    s.indirect_clamp = 0.F;
    return s;
}

// One tracer for every check: compiling the shader is the slow part, about
// 12 s under WSLg's D3D12 driver. Made and dropped while the context lives.
std::unique_ptr<formwright_gpu::GpuTracer> g_tracer;

dcc::TraceFilm gpu_render(const dcc::TraceScene &scene,
                          const dcc::TraceCamera &camera,
                          const dcc::TraceSettings &s, std::uint32_t samples) {
    auto &tracer = *g_tracer;
    std::string error;
    require(tracer.init(error), error);
    require(glGetError() == GL_NO_ERROR, "OpenGL error before GPU trace");
    tracer.upload(scene);
    tracer.reset(s.width, s.height);
    for (std::uint32_t i = 0; i < samples; ++i)
        tracer.pass(camera, s, 16, 16);
    require(glGetError() == GL_NO_ERROR, "OpenGL error during GPU trace");
    return tracer.read_film();
}

dcc::TraceFilm cpu_render(const dcc::TraceScene &scene,
                          const dcc::TraceCamera &camera,
                          const dcc::TraceSettings &s, std::uint32_t samples) {
    auto film = dcc::make_trace_film(s.width, s.height);
    for (std::uint32_t i = 0; i < samples; ++i)
        (void)dcc::trace_sample_pass(scene, camera, s, film);
    return film;
}

std::array<float, 4> pixel(const dcc::TraceFilm &f, std::uint32_t x,
                           std::uint32_t y) {
    const auto i = (static_cast<std::size_t>(y) * f.width + x) * 4;
    const float inv = 1.F / static_cast<float>(f.samples);
    return {f.rgba[i] * inv, f.rgba[i + 1] * inv, f.rgba[i + 2] * inv,
            f.rgba[i + 3] * inv};
}

std::shared_ptr<const dcc::TraceScene> build(const dcc::PreviewScene &scene,
                                             Vec3 ambient = {},
                                             dcc::TraceEnvironment env = {}) {
    dcc::TraceSceneInput input;
    input.scene = &scene;
    input.ambient = ambient;
    input.environment = std::move(env);
    return dcc::build_trace_scene(input);
}

void closed_form_lights() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, 0.F, 4.F, material(0.5F, 1.F, 0.F));
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    scene.lights.push_back({dcc::PreviewLightType::point,
                            {1.F, 1.F, 1.F},
                            40.F,
                            {0.F, 0.F, 2.F}});
    const auto traced = build(scene);
    const auto film =
        gpu_render(*traced, looking_down(5.F, 0.2F), settings(9, 9), 4);
    const float reflect = 0.01F / kPi + 0.96F * 0.5F / kPi;
    const float expected = reflect * (kPi + 40.F / (16.F * kPi));
    const auto c = pixel(film, 4, 4);
    require(std::abs(c[0] - expected) < expected * 0.01F,
            "GPU direct light matches the closed form: got " +
                std::to_string(c[0]) + ", want " + std::to_string(expected));
    require(c[3] == 1.F, "GPU coverage is recorded");
    const auto *albedo = &film.features[(4 * 9 + 4) * dcc::kTraceFeatureCount];
    require(std::abs(albedo[0] * 0.25F - 0.5F) < 1e-3F &&
                std::abs(albedo[5] * 0.25F - 1.F) < 1e-3F &&
                std::abs(albedo[6] * 0.25F - 5.F) < 1e-3F,
            "GPU features carry albedo, normal and distance");
}

void emission_and_orientation() {
    dcc::PreviewScene scene;
    scene.textures.push_back({1, 1, {255, 128, 0, 255}});
    auto glow = material(0.5F, 1.F, 0.F);
    glow.textures[5] = 0;
    // Only the top of the frame is covered, which pins row order.
    add_quad(scene, 0.8F, 0.F, 0.5F, glow);
    const auto traced = build(scene);
    auto s = settings(16, 16);
    s.env_exposure = 2.F;
    const auto camera = looking_down(5.F, 0.4F);
    const auto gpu = gpu_render(*traced, camera, s, 2);
    const auto cpu = cpu_render(*traced, camera, s, 2);
    const auto top = pixel(gpu, 8, 1);
    require(std::abs(top[0] - 2.F) < 1e-3F && top[3] == 1.F,
            "GPU emission is radiance times exposure, at the top row");
    for (std::uint32_t y = 0; y < 16; ++y)
        require((pixel(gpu, 8, y)[3] > 0.5F) == (pixel(cpu, 8, y)[3] > 0.5F),
                "GPU and CPU films agree on row order");
}

double mean_luminance(const dcc::TraceFilm &f) {
    double sum = 0.0;
    const double inv = 1.0 / f.samples;
    for (std::size_t i = 0; i * 4 < f.rgba.size(); ++i)
        sum += (0.2126 * f.rgba[i * 4] + 0.7152 * f.rgba[i * 4 + 1] +
                0.0722 * f.rgba[i * 4 + 2]) *
               inv;
    return sum / static_cast<double>(f.rgba.size() / 4);
}

void converges_to_the_cpu_image() {
    dcc::PreviewScene scene;
    add_sphere(scene, 1.F, material(0.6F, 0.35F, 0.F));
    add_quad(scene, 0.F, -1.F, 3.F, material(0.7F, 0.8F, 0.F));
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 0.9F, 0.8F},
                            2.F,
                            {},
                            {-0.3F, -0.4F, -1.F}});
    dcc::TraceEnvironment env{16, 8, std::vector<float>(16 * 8 * 3, 0.3F)};
    for (std::size_t i = 0; i < 16 * 2 * 3; ++i)
        env.rgb[i] = 3.F;
    const auto traced = build(scene, {0.02F, 0.02F, 0.02F}, env);
    const auto s = settings(48, 48);
    const auto camera = looking_down(6.F, 0.7F);
    const double gpu = mean_luminance(gpu_render(*traced, camera, s, 256));
    const double cpu = mean_luminance(cpu_render(*traced, camera, s, 256));
    std::cout << "mean luminance cpu " << cpu << " gpu " << gpu << '\n';
    require(std::abs(gpu - cpu) < cpu * 0.02,
            "the GPU image converges to the CPU one");
}

// Voxel paint a mesh carries (PreviewScene::vertex_materials): red base and
// green emission at the left edge, none at the right, over a grey draw. Both
// tracers show it, blend it away by its weight, and agree.
void vertex_paint_matches_the_cpu() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, 0.F, 1.F, material(0.5F, 1.F, 0.F));
    scene.vertex_materials.resize(scene.vertices.size());
    for (const std::size_t left : {std::size_t{0}, std::size_t{3}})
        scene.vertex_materials[left] = {255, 0,   0, 255, 0, 255, 255, 13,
                                        0,   255, 0, 26,  0, 255, 51,  26};
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto traced = build(scene);
    const auto s = settings(16, 16);
    const auto camera = looking_down(5.F, 0.38F);
    // Enough samples that each pixel's jitter averages out: the weight
    // changes by a few percent across one pixel.
    const auto gpu = gpu_render(*traced, camera, s, 64);
    const auto cpu = cpu_render(*traced, camera, s, 64);
    const auto left = pixel(cpu, 0, 8), right = pixel(cpu, 15, 8);
    require(left[0] > 2.F * left[2] && left[1] > 0.5F,
            "the paint's colour and emission show at its edge");
    require(std::abs(right[0] - right[2]) < 0.05F * right[0] &&
                right[1] < 0.6F,
            "where the paint's weight is gone, the draw's grey shows");
    for (const std::uint32_t x : {0U, 4U, 8U, 12U, 15U}) {
        const auto g = pixel(gpu, x, 8), c = pixel(cpu, x, 8);
        for (std::size_t k = 0; k < 3; ++k)
            require(std::abs(g[k] - c[k]) < 0.02F + 0.02F * c[k],
                    "GPU voxel paint matches the CPU at column " +
                        std::to_string(x) + ": " + std::to_string(g[k]) +
                        " vs " + std::to_string(c[k]));
    }
    // Surface detail on the painted side, lit from a low angle so the bent
    // normals show: the painted half varies pixel to pixel, and the tracers
    // still agree on average.
    for (auto &m : scene.vertex_materials) {
        m[dcc::kVertexDetailByte] = 1;
        m[dcc::kVertexDetailByte + 1] = 255;
        m[dcc::kVertexDetailByte + 2] = 40;
    }
    scene.lights.back().direction = {0.8F, 0.F, -0.6F};
    const auto detailed = build(scene);
    const auto gd = gpu_render(*detailed, camera, s, 64);
    const auto cd = cpu_render(*detailed, camera, s, 64);
    double spread = 0.0, g_sum = 0.0, c_sum = 0.0;
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 0; x < 6; ++x) {
            spread += std::abs(pixel(cd, x, y)[0] - pixel(cd, x + 1, y)[0]);
            g_sum += pixel(gd, x, y)[0];
            c_sum += pixel(cd, x, y)[0];
        }
    require(spread / 96.0 > 0.01, "surface detail varies the shading: " +
                                      std::to_string(spread / 96.0));
    require(std::abs(g_sum - c_sum) < 0.03 * c_sum,
            "GPU surface detail matches the CPU: " + std::to_string(g_sum) +
                " vs " + std::to_string(c_sum));
    // Custom relief (dcc/surface_relief.hpp) on vertices with no paint at
    // all: an egg-crate of bumps, as a layer the vertices name.
    dcc::SurfaceRelief relief(0.25F);
    std::vector<dcc::VoxelCoord> cells;
    for (int z = -1; z <= 0; ++z)
        for (int y = -5; y <= 4; ++y)
            for (int x = -5; x <= 4; ++x)
                cells.push_back({x, y, z});
    dcc::ReliefStamp crate;
    crate.depth = 0.05F;
    crate.profile = [](Vec3 p) -> std::optional<float> {
        return 0.5F + 0.5F * std::sin(p.x * 12.F) * std::sin(p.y * 12.F);
    };
    (void)relief.stamp(
        cells,
        [](dcc::VoxelCoord c) {
            return std::optional<dcc::ReliefPlane>{
                dcc::ReliefPlane{{(static_cast<float>(c.x) + .5F) * .25F,
                                  (static_cast<float>(c.y) + .5F) * .25F, 0.F},
                                 {0.F, 0.F, 1.F}}};
        },
        crate);
    require(!relief.empty(), "the relief was painted");
    for (auto &m : scene.vertex_materials) {
        m = {};
        m[dcc::kVertexReliefByte] = 1;
    }
    scene.reliefs.push_back(
        {"Quad", std::make_shared<const dcc::SurfaceRelief>(relief)});
    const auto relieved = build(scene);
    const auto gr = gpu_render(*relieved, camera, s, 64);
    const auto cr = cpu_render(*relieved, camera, s, 64);
    spread = 0.0;
    g_sum = 0.0;
    c_sum = 0.0;
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 0; x < 15; ++x) {
            spread += std::abs(pixel(cr, x, y)[0] - pixel(cr, x + 1, y)[0]);
            g_sum += pixel(gr, x, y)[0];
            c_sum += pixel(cr, x, y)[0];
        }
    require(spread / 240.0 > 0.01, "custom relief varies the shading: " +
                                       std::to_string(spread / 240.0));
    require(std::abs(g_sum - c_sum) < 0.03 * c_sum,
            "GPU custom relief matches the CPU: " + std::to_string(g_sum) +
                " vs " + std::to_string(c_sum));
    double per_pixel = 0.0;
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 0; x < 16; ++x)
            per_pixel += std::abs(pixel(gr, x, y)[0] - pixel(cr, x, y)[0]);
    require(per_pixel / 256.0 < 0.08 * c_sum / 240.0,
            "GPU custom relief matches the CPU pixel by pixel: " +
                std::to_string(per_pixel / 256.0));
    // Relief paint over it: red and blue stripes, finer than the cells, the
    // red rough and the blue glossy. The GPU lays it as the CPU does, channel
    // by channel.
    dcc::ReliefPaintStamp stripes;
    stripes.sample = [](Vec3 p) -> std::optional<dcc::ReliefPaintSample> {
        const bool red = std::sin(p.x * 20.F) > 0.F;
        return dcc::ReliefPaintSample{
            red ? std::array<std::uint8_t, 3>{230, 30, 20}
                : std::array<std::uint8_t, 3>{20, 40, 220},
            static_cast<std::uint8_t>(red ? 220 : 40), 0, 1.F};
    };
    (void)relief.paint(
        cells,
        [](dcc::VoxelCoord c) {
            return std::optional<dcc::ReliefPlane>{
                dcc::ReliefPlane{{(static_cast<float>(c.x) + .5F) * .25F,
                                  (static_cast<float>(c.y) + .5F) * .25F, 0.F},
                                 {0.F, 0.F, 1.F}}};
        },
        stripes);
    require(relief.maybe_painted(), "the relief paint was laid");
    scene.reliefs.back().field =
        std::make_shared<const dcc::SurfaceRelief>(relief);
    const auto coated = build(scene);
    const auto gp = gpu_render(*coated, camera, s, 64);
    const auto cp = cpu_render(*coated, camera, s, 64);
    for (std::size_t k = 0; k < 3; ++k) {
        double g = 0.0, c = 0.0, apart = 0.0;
        for (std::uint32_t y = 0; y < 16; ++y)
            for (std::uint32_t x = 0; x < 16; ++x) {
                g += pixel(gp, x, y)[k];
                c += pixel(cp, x, y)[k];
                apart += std::abs(pixel(gp, x, y)[k] - pixel(cp, x, y)[k]);
            }
        require(c > 1e-3, "relief paint reaches channel " + std::to_string(k));
        require(std::abs(g - c) < 0.04 * c,
                "GPU relief paint matches the CPU in channel " +
                    std::to_string(k) + ": " + std::to_string(g) + " vs " +
                    std::to_string(c));
        require(apart / 256.0 < 0.1 * c / 256.0,
                "GPU relief paint matches the CPU pixel by pixel in channel " +
                    std::to_string(k) + ": " + std::to_string(apart / 256.0));
    }
    // The stripes show: neighbouring columns differ in red against blue.
    double stripe = 0.0;
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 0; x < 15; ++x)
            stripe +=
                std::abs((pixel(cp, x, y)[0] - pixel(cp, x, y)[2]) -
                         (pixel(cp, x + 1, y)[0] - pixel(cp, x + 1, y)[2]));
    require(stripe / 240.0 > 0.02,
            "relief paint stripes show: " + std::to_string(stripe / 240.0));
}

// Holdout and Indirect Only, as the CPU test has them, with the GPU's own read
// of the bits and its result beside the CPU's.
void holdout_and_indirect_only() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, 0.F, 8.F, material(0.5F, 1.F, 0.F));
    add_quad(scene, 0.F, 2.F, 2.F, material(0.5F, 1.F, 0.F));
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto s = settings(16, 16);
    const auto camera = looking_down(5.F, 0.5F);
    const auto at = [&] {
        const auto traced = build(scene);
        const auto gpu = pixel(gpu_render(*traced, camera, s, 16), 8, 8);
        const auto cpu = pixel(cpu_render(*traced, camera, s, 16), 8, 8);
        require(std::abs(gpu[3] - cpu[3]) < 0.01F,
                "GPU and CPU agree on coverage");
        return gpu;
    };
    const auto normal = at();
    require(normal[3] > 0.99F && normal[0] > 0.2F, "the occluder is seen");
    scene.objects[1].indirect_only = true;
    const auto unseen = at();
    require(unseen[3] > 0.99F && unseen[0] < normal[0] * 0.3F,
            "Indirect Only shows the floor, in the object's shadow");
    scene.objects[1].indirect_only = false;
    scene.objects[1].holdout = true;
    const auto cut = at();
    require(cut[3] < 0.01F && cut[0] < 0.01F, "a holdout is a hole");
}

// Every BSDF input the GPU tracers read from the material table: tinted
// glass, a coat, sheen, emission colour and strength, and an alpha-clipped
// leaf over a plane, which shadow rays must look through as well.
void bsdf_inputs_converge_to_the_cpu_image() {
    dcc::PreviewScene scene;
    auto glass = material(0.9F, 0.15F, 0.F);
    glass.base_color = {1.F, coded(0.6F), coded(0.4F)};
    glass.bsdf.transmission = 1.F;
    glass.bsdf.ior = 1.45F;
    add_sphere(scene, 0.8F, glass);
    auto floor = material(0.4F, 0.5F, 0.F);
    floor.bsdf.coat = 1.F;
    floor.bsdf.coat_roughness = 0.1F;
    floor.bsdf.sheen = 0.7F;
    floor.bsdf.sheen_tint = {0.2F, 0.4F, 1.F};
    add_quad(scene, 0.F, -1.F, 3.F, floor);
    auto lamp = material(0.F, 1.F, 0.F);
    lamp.bsdf.emission_color = {1.F, 0.8F, 0.5F};
    lamp.bsdf.emission_strength = 4.F;
    add_quad(scene, 2.F, 1.5F, 0.3F, lamp);
    auto leaf = material(0.5F, 1.F, 0.F);
    leaf.bsdf.alpha = 0.2F;
    leaf.bsdf.alpha_mode = dcc::AlphaMode::clip;
    add_quad(scene, -1.5F, 0.5F, 0.6F, leaf);
    auto veil = material(0.8F, 1.F, 0.F);
    veil.bsdf.alpha = 0.5F;
    veil.bsdf.alpha_mode = dcc::AlphaMode::blend;
    add_quad(scene, 1.F, 0.2F, 0.4F, veil);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            2.F,
                            {},
                            {-0.2F, 0.1F, -1.F}});
    const auto traced = build(scene, {0.3F, 0.3F, 0.3F});
    auto s = settings(48, 48);
    s.max_bounces = 12;
    const auto camera = looking_down(6.F, 0.8F);
    const double gpu = mean_luminance(gpu_render(*traced, camera, s, 512));
    const double cpu = mean_luminance(cpu_render(*traced, camera, s, 512));
    std::cout << "BSDF inputs: mean luminance cpu " << cpu << " gpu " << gpu
              << '\n';
    require(std::abs(gpu - cpu) < cpu * 0.03,
            "glass, coat, sheen, emission and alpha converge on the GPU");
}

// Emissive triangles drawn as lights (by solid angle near the lamp, by area
// far from it), with a textured emission colour read at the drawn point,
// and met by the BSDF with MIS, converge to the CPU's image on the GPU.
void emissive_meshes_converge_to_the_cpu_image() {
    dcc::PreviewScene scene;
    scene.textures.push_back({2, 1, {255, 200, 120, 255, 120, 180, 255, 255}});
    add_quad(scene, 0.F, -1.F, 3.F, material(0.6F, 0.7F, 0.F));
    add_sphere(scene, 0.6F, material(0.8F, 0.25F, 0.F));
    auto lamp = material(0.F, 1.F, 0.F);
    lamp.textures[5] = 0;
    lamp.bsdf.emission_strength = 6.F;
    add_quad(scene, 0.9F, 1.4F, 0.35F, lamp);
    auto glow = material(0.2F, 1.F, 0.F);
    glow.bsdf.emission_color = {0.2F, 1.F, 0.4F};
    glow.bsdf.emission_strength = 3.F;
    add_quad(scene, -1.8F, -0.9F, 0.2F, glow);
    const auto traced = build(scene);
    require(traced->emitters.size() == 4, "both lamps' triangles are drawn");
    auto s = settings(48, 48);
    s.max_bounces = 4;
    const auto camera = looking_down(6.F, 0.8F);
    const double gpu = mean_luminance(gpu_render(*traced, camera, s, 512));
    const double cpu = mean_luminance(cpu_render(*traced, camera, s, 512));
    std::cout << "emissive meshes: mean luminance cpu " << cpu << " gpu "
              << gpu << '\n';
    require(std::abs(gpu - cpu) < cpu * 0.03,
            "emission sampling converges on the GPU");
    s.emission_sampling = false;
    const double unsampled =
        mean_luminance(gpu_render(*traced, camera, s, 1024));
    std::cout << "emissive meshes: GPU without emission sampling " << unsampled
              << '\n';
    require(std::abs(unsampled - gpu) < gpu * 0.04,
            "emission sampling leaves the GPU image unbiased");
}

// A solid ball inside a scattering, faintly glowing fog sphere over a floor,
// under a sun and an area light: media across boundaries, a surface inside
// a volume, shadow transmittance and multiple scattering converge to the
// CPU's image on the GPU.
void volumes_converge_to_the_cpu_image() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, -1.3F, 4.F, material(0.6F, 0.7F, 0.F));
    add_sphere(scene, 0.5F, material(0.7F, 0.4F, 0.F));
    auto fog = material(0.5F, 1.F, 0.F);
    fog.volume.density = 0.8F;
    fog.volume.color = {0.9F, 0.8F, 0.7F};
    fog.volume.absorption_color = {0.2F, 0.2F, 0.4F};
    fog.volume.anisotropy = 0.4F;
    fog.volume.emission_strength = 0.05F;
    fog.volume.surface = false;
    add_sphere(scene, 1.2F, fog);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 0.95F, 0.9F},
                            3.F,
                            {},
                            {-0.3F, 0.2F, -1.F}});
    dcc::PreviewLight panel;
    panel.type = dcc::PreviewLightType::area;
    panel.intensity = 40.F;
    panel.position = {1.5F, -1.F, 1.5F};
    panel.direction = {-0.5F, 0.4F, -1.F};
    panel.size = 1.F;
    scene.lights.push_back(panel);
    const auto traced = build(scene, {0.05F, 0.05F, 0.06F});
    require(traced->has_volume, "the fog makes the scene a volume scene");
    auto s = settings(48, 48);
    s.max_bounces = 6;
    s.volume_bounces = 3;
    const auto camera = looking_down(6.F, 0.8F);
    const double gpu = mean_luminance(gpu_render(*traced, camera, s, 512));
    const double cpu = mean_luminance(cpu_render(*traced, camera, s, 512));
    std::cout << "volumes: mean luminance cpu " << cpu << " gpu " << gpu
              << '\n';
    require(std::abs(gpu - cpu) < cpu * 0.03, "volumes converge on the GPU");
}

// A shadow catcher floor under a box in a slanted sun, over a dim sky: the
// GPU's darkened background and its alpha converge to the CPU's.
void shadow_catcher_converges_to_the_cpu_image() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, -1.F, 3.F, material(0.8F, 1.F, 0.F));
    scene.objects[0].shadow_catcher = true;
    add_sphere(scene, 0.5F, material(0.6F, 0.4F, 0.F));
    const float s = std::sqrt(0.5F);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            3.F,
                            {},
                            {s, 0.2F, -s}});
    dcc::TraceEnvironment sky{16, 8, std::vector<float>(16 * 8 * 3, 0.3F)};
    const auto traced = build(scene, {}, sky);
    auto st = settings(48, 48);
    st.max_bounces = 3;
    const auto camera = looking_down(6.F, 0.8F);
    const auto gpu = gpu_render(*traced, camera, st, 256);
    const auto cpu = cpu_render(*traced, camera, st, 256);
    const auto alpha = [](const dcc::TraceFilm &f) {
        double sum = 0.0;
        for (std::size_t i = 3; i < f.rgba.size(); i += 4)
            sum += f.rgba[i] / static_cast<float>(f.samples);
        return sum / static_cast<double>(f.rgba.size() / 4);
    };
    std::cout << "shadow catcher: alpha cpu " << alpha(cpu) << " gpu "
              << alpha(gpu) << '\n';
    require(std::abs(alpha(gpu) - alpha(cpu)) < 0.01,
            "the GPU catcher's alpha matches the CPU's");
    st.show_environment = true;
    const double g = mean_luminance(gpu_render(*traced, camera, st, 256));
    const double c = mean_luminance(cpu_render(*traced, camera, st, 256));
    std::cout << "shadow catcher over the sky: cpu " << c << " gpu " << g
              << '\n';
    require(std::abs(g - c) < c * 0.03,
            "the GPU catcher darkens the sky as the CPU's does");
}

// Many lights and emitters chosen one per point by the light tree converge
// to the CPU's image, and to the GPU's own with every light sampled.
void light_tree_converges_to_the_cpu_image() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, -1.F, 6.F, material(0.6F, 0.6F, 0.F));
    add_sphere(scene, 0.6F, material(0.8F, 0.3F, 0.F));
    for (int i = 0; i < 12; ++i) {
        const float a = static_cast<float>(i) * 0.5236F;
        dcc::PreviewLight l;
        l.type = i % 3 == 0   ? dcc::PreviewLightType::point
                 : i % 3 == 1 ? dcc::PreviewLightType::spot
                              : dcc::PreviewLightType::area;
        l.intensity = 30.F + static_cast<float>(i) * 4.F;
        l.position = {3.F * std::cos(a), 3.F * std::sin(a),
                      0.2F + 0.15F * static_cast<float>(i % 4)};
        l.direction = {-0.3F * std::cos(a), -0.3F * std::sin(a), -1.F};
        l.radius = i % 3 == 1 ? 0.1F : 0.F;
        l.size = 0.5F;
        scene.lights.push_back(l);
    }
    for (int i = 0; i < 20; ++i) {
        auto tile = material(0.F, 1.F, 0.F);
        tile.bsdf.emission_color = {1.F, 0.5F + 0.02F * static_cast<float>(i),
                                    0.3F};
        tile.bsdf.emission_strength = 8.F + static_cast<float>(i);
        add_quad(scene, -4.F + 0.4F * static_cast<float>(i),
                 -0.6F + 0.05F * static_cast<float>(i % 5), 0.1F, tile);
    }
    const auto traced = build(scene);
    require(traced->light_tree.entries.size() == 12 + 40,
            "the lights and emitters are in the tree");
    auto s = settings(48, 48);
    s.max_bounces = 3;
    const auto camera = looking_down(7.F, 0.9F);
    const double gpu = mean_luminance(gpu_render(*traced, camera, s, 512));
    const double cpu = mean_luminance(cpu_render(*traced, camera, s, 512));
    auto every = s;
    every.light_tree = false;
    const double all = mean_luminance(gpu_render(*traced, camera, every, 256));
    std::cout << "light tree: mean luminance cpu " << cpu << " gpu " << gpu
              << " gpu every light " << all << '\n';
    require(std::abs(gpu - cpu) < cpu * 0.03,
            "the light tree converges on the GPU");
    require(std::abs(gpu - all) < all * 0.03,
            "the GPU light tree leaves the image unbiased");
}

// Area, sphere and sun-disc lights, sampled and hit with MIS, converge to
// the CPU's image on the GPU.
void sized_lights_converge_to_the_cpu_image() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, -1.F, 3.F, material(0.6F, 0.4F, 0.F));
    add_sphere(scene, 0.7F, material(0.8F, 0.2F, 0.6F));
    dcc::PreviewLight panel;
    panel.type = dcc::PreviewLightType::area;
    panel.intensity = 60.F;
    panel.position = {1.2F, 0.5F, 2.F};
    panel.direction = {-0.4F, 0.F, -1.F};
    panel.shape = dcc::AreaShape::ellipse;
    panel.size = 1.5F;
    panel.size_y = 0.6F;
    scene.lights.push_back(panel);
    dcc::PreviewLight spot;
    spot.type = dcc::PreviewLightType::spot;
    spot.intensity = 80.F;
    spot.color = {0.4F, 0.6F, 1.F};
    spot.position = {-1.5F, -1.F, 2.5F};
    spot.direction = {0.5F, 0.3F, -1.F};
    spot.inner_cos = 0.9F;
    spot.outer_cos = 0.8F;
    spot.radius = 0.4F;
    scene.lights.push_back(spot);
    dcc::PreviewLight sun;
    sun.intensity = 1.F;
    sun.direction = {0.3F, -0.2F, -1.F};
    sun.angle = 0.3F;
    scene.lights.push_back(sun);
    for (auto &l : scene.lights) {
        const float n = std::sqrt(l.direction.x * l.direction.x +
                                  l.direction.y * l.direction.y +
                                  l.direction.z * l.direction.z);
        l.direction = {l.direction.x / n, l.direction.y / n,
                       l.direction.z / n};
    }
    const auto traced = build(scene);
    auto s = settings(48, 48);
    const auto camera = looking_down(6.F, 0.9F);
    const double gpu = mean_luminance(gpu_render(*traced, camera, s, 512));
    const double cpu = mean_luminance(cpu_render(*traced, camera, s, 512));
    std::cout << "sized lights: mean luminance cpu " << cpu << " gpu " << gpu
              << '\n';
    require(std::abs(gpu - cpu) < cpu * 0.03,
            "area, sphere and sun-disc lights converge on the GPU");
}

// A six-bladed, turned, squeezed lens focused short of the floor; a
// rectangle light close over it, drawn over its solid angle; and two lamps
// whose light samples aim at one face only (one toward the floor, one
// away): the GPU's image matches the CPU's region by region, so the bokeh's
// shape and every sample's density agree.
void lens_and_light_shapes_converge_to_the_cpu_image() {
    dcc::PreviewScene scene;
    add_quad(scene, 0.F, -1.F, 3.F, material(0.6F, 0.6F, 0.F));
    add_sphere(scene, 0.6F, material(0.8F, 0.3F, 0.F));
    auto down = material(0.F, 1.F, 0.F);
    down.bsdf.emission_color = {1.F, 0.7F, 0.4F};
    down.bsdf.emission_strength = 5.F;
    down.bsdf.emission_sampling = dcc::EmissionSampling::back;
    add_quad(scene, 1.6F, 0.4F, 0.3F, down);
    auto up = down;
    up.bsdf.emission_color = {0.3F, 0.6F, 1.F};
    up.bsdf.emission_sampling = dcc::EmissionSampling::front;
    add_quad(scene, -1.7F, -0.5F, 0.25F, up);
    dcc::PreviewLight panel;
    panel.type = dcc::PreviewLightType::area;
    panel.intensity = 40.F;
    panel.position = {-0.8F, 0.6F, 0.2F};
    panel.direction = {0.F, 0.F, -1.F};
    panel.shape = dcc::AreaShape::rectangle;
    panel.size = 1.4F;
    panel.size_y = 0.7F;
    scene.lights.push_back(panel);
    const auto traced = build(scene, {0.05F, 0.05F, 0.05F});
    require(traced->emitter_sides.size() == 4 &&
                traced->emitter_sides[0] != traced->emitter_sides[2],
            "each lamp's triangles carry their own faces");
    auto s = settings(48, 48);
    s.max_bounces = 3;
    auto camera = looking_down(6.F, 0.9F);
    camera.fstop = 2.F;
    camera.focus_distance = 5.F;
    camera.unit_meters = 0.002F;
    camera.blades = 6;
    camera.blade_rotation = 0.4F;
    camera.aperture_ratio = 1.6F;
    const auto gpu = gpu_render(*traced, camera, s, 1024);
    const auto cpu = cpu_render(*traced, camera, s, 1024);
    const double whole = mean_luminance(cpu);
    std::cout << "lens and light shapes: mean luminance cpu " << whole
              << " gpu " << mean_luminance(gpu) << '\n';
    require(std::abs(mean_luminance(gpu) - whole) < whole * 0.03,
            "the image converges on the GPU");
    // Region by region: a 4 x 4 grid of 12 x 12 pixel blocks.
    const auto block = [](const dcc::TraceFilm &f, std::uint32_t bx,
                          std::uint32_t by) {
        double sum = 0.0;
        for (std::uint32_t y = by * 12; y < by * 12 + 12; ++y)
            for (std::uint32_t x = bx * 12; x < bx * 12 + 12; ++x) {
                const auto p = pixel(f, x, y);
                sum += 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
            }
        return sum / 144.0;
    };
    double worst = 0.0;
    for (std::uint32_t by = 0; by < 4; ++by)
        for (std::uint32_t bx = 0; bx < 4; ++bx)
            worst = std::max(
                worst, std::abs(block(gpu, bx, by) - block(cpu, bx, by)));
    std::cout << "lens and light shapes: worst block difference " << worst
              << '\n';
    require(worst < whole * 0.06, "every region converges on the GPU");
}

// The mean of a pass, or of a light pass times its colour (Cycles' light).
double pass_mean(const std::vector<float> &pass,
                 const std::vector<float> *color = nullptr) {
    double sum = 0.0;
    for (std::size_t i = 0; i < pass.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c)
            sum += pass[i + c] * (color != nullptr ? (*color)[i + c] : 1.F);
    return sum / static_cast<double>(pass.size() / 4 * 3);
}

// Blender's passes from either GPU tracer converge to the CPU's.
void passes_converge_to_the_cpu(formwright_gpu::GpuTracer &tracer,
                                const char *which) {
    std::string error;
    require(tracer.init(error, &tracer == g_tracer.get()), error);
    dcc::PreviewScene scene;
    scene.materials.push_back({});
    auto floor = material(0.4F, 0.5F, 0.F);
    floor.bsdf.coat = 1.F;
    floor.bsdf.coat_roughness = 0.1F;
    floor.material = 0;
    add_quad(scene, 0.F, -1.F, 3.F, floor);
    add_sphere(scene, 0.8F, material(0.7F, 0.3F, 0.5F));
    auto lamp = material(0.F, 1.F, 0.F);
    lamp.bsdf.emission_color = {1.F, 0.8F, 0.5F};
    lamp.bsdf.emission_strength = 4.F;
    add_quad(scene, 2.F, 1.5F, 0.3F, lamp);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            2.F,
                            {},
                            {-0.2F, 0.1F, -1.F}});
    const auto traced = build(scene, {0.3F, 0.3F, 0.3F});
    auto s = settings(40, 40);
    s.ao_distance = 2.F;
    const auto camera = looking_down(6.F, 0.8F);
    tracer.upload(*traced);
    tracer.reset(s.width, s.height, true);
    for (int i = 0; i < 384; ++i)
        tracer.pass(camera, s, 16, 16);
    require(glGetError() == GL_NO_ERROR, "OpenGL error tracing passes");
    const auto gpu = dcc::trace_film_passes(tracer.read_film(), {});
    auto film = dcc::make_trace_film(s.width, s.height, true);
    for (int i = 0; i < 384; ++i)
        (void)dcc::trace_sample_pass(*traced, camera, s, film);
    const auto cpu = dcc::trace_film_passes(film, {});
    const auto close = [&](const char *name, double g, double c,
                           double tolerance) {
        std::cout << which << ' ' << name << ": cpu " << c << " gpu " << g
                  << '\n';
        require(std::abs(g - c) <= std::max(c * tolerance, 1e-4),
                std::string(which) + " " + name + " converges to the CPU's");
    };
    close("emission", pass_mean(gpu.emission), pass_mean(cpu.emission), 0.03);
    close("diffuse direct", pass_mean(gpu.diffuse_direct, &gpu.diffuse_color),
          pass_mean(cpu.diffuse_direct, &cpu.diffuse_color), 0.03);
    close("diffuse indirect",
          pass_mean(gpu.diffuse_indirect, &gpu.diffuse_color),
          pass_mean(cpu.diffuse_indirect, &cpu.diffuse_color), 0.05);
    close("glossy direct", pass_mean(gpu.glossy_direct, &gpu.glossy_color),
          pass_mean(cpu.glossy_direct, &cpu.glossy_color), 0.05);
    close("glossy indirect", pass_mean(gpu.glossy_indirect, &gpu.glossy_color),
          pass_mean(cpu.glossy_indirect, &cpu.glossy_color), 0.05);
    close("diffuse colour", pass_mean(gpu.diffuse_color),
          pass_mean(cpu.diffuse_color), 0.02);
    close("glossy colour", pass_mean(gpu.glossy_color),
          pass_mean(cpu.glossy_color), 0.02);
    close("AO", pass_mean(gpu.ao), pass_mean(cpu.ao), 0.03);
    // The indices are one sample's, so only edges may differ.
    std::size_t same = 0, total = 0;
    for (std::size_t i = 0; i < gpu.object_index.size(); i += 4, ++total)
        same += gpu.object_index[i] == cpu.object_index[i] &&
                gpu.material_index[i] == cpu.material_index[i];
    std::cout << which << " indices agree on " << same << " of " << total
              << '\n';
    require(same * 10 >= total * 9, std::string(which) + " indices agree");
}

void cryptomatte_tracks_gpu_hits(formwright_gpu::GpuTracer &tracer) {
    dcc::PreviewScene scene;
    scene.materials.push_back({});
    scene.materials[0].name = "paint";
    auto surface = material(0.5F, 0.5F, 0.F);
    surface.material = 0;
    add_sphere(scene, 0.6F, surface);
    const auto traced = build(scene);
    auto s = settings(24, 24);
    const auto camera = looking_down(3.F, 0.8F);
    tracer.upload(*traced);
    tracer.reset(s.width, s.height, true, true);
    for (int i = 0; i < 32; ++i)
        tracer.pass(camera, s, 16, 16);
    const auto film = tracer.read_film();
    require(glGetError() == GL_NO_ERROR, "GL error reading Cryptomatte IDs");
    const auto layers = film.crypto.resolve(film.samples);
    require(layers.size() == 2, "GPU Cryptomatte not captured");
    bool partial = false;
    for (std::size_t i = 0; i < film.rgba.size() / 4; ++i) {
        const float coverage = film.rgba[i * 4 + 3] / 32.F;
        require(std::abs(layers[0].ranks[0][i * 4 + 1] - coverage) < 1e-6F &&
                    std::abs(layers[1].ranks[0][i * 4 + 1] - coverage) < 1e-6F,
                "GPU Cryptomatte coverage differs from camera hits");
        partial = partial || (coverage > 0.F && coverage < 1.F);
    }
    require(partial, "GPU Cryptomatte fixture missed antialiased edges");
}

void adaptive_resolve(const dcc::TraceFilm &film) {
    formwright_gpu::GpuResolve resolve;
    std::string error;
    require(resolve.init(error), error);
    for (const auto denoiser :
         {dcc::TraceDenoiser::off, dcc::TraceDenoiser::edge_aware}) {
        dcc::TraceDisplay display;
        display.denoiser = denoiser;
        const auto cpu = dcc::resolve_trace_film(film, {}, display);
        const auto texture = resolve.resolve(*g_tracer, display, {}, 16, 16);
        std::vector<std::uint8_t> gpu(cpu.size());
        glBindTexture(GL_TEXTURE_2D, texture);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, gpu.data());
        for (std::size_t i = 0; i < gpu.size(); ++i)
            require(std::abs(int(gpu[i]) - int(cpu[i])) <= 2,
                    "Adaptive GPU resolve differs from CPU");
    }
}
void adaptive_gpu_controls() {
    adaptive_sampling_cases(
        [](const auto &scene, const auto &settings, unsigned limit) {
            const auto traced = build(scene, {}, {1, 1, {0, 0, 0}});
            g_tracer->upload(*traced);
            g_tracer->reset(settings.width, settings.height, true, true);
            for (unsigned i = 0; i < limit && !g_tracer->sampling_done(); ++i)
                g_tracer->pass(control_camera(), settings, 16, 16);
            auto film = g_tracer->read_film();
            if (settings.adaptive_sampling)
                adaptive_resolve(film);
            require(glGetError() == GL_NO_ERROR,
                    "OpenGL error in adaptive sampling");
            return film;
        });
}

void interop_budget_and_resets() {
    const bool hardware = g_tracer->hardware();
    dcc::PreviewScene scene;
    dcc::PreviewDraw glow;
    glow.bsdf.emission_color = {0.2F, 0.4F, 0.8F};
    path_quad(scene, 0, glow);
    const auto traced = build(scene, {}, {1, 1, {0, 0, 0}});
    auto settings = ::settings(13, 9);
    settings.max_bounces = 0;
    auto &tracer = *g_tracer;
    tracer.upload(*traced);
    for (bool passes : {false, true}) {
        // Leave work queued, then resize/clear before any film readback.
        tracer.reset(9, 11, !passes);
        auto old = settings;
        old.width = 9;
        old.height = 11;
        require(tracer.passes(control_camera(), old, 16, 16, 7) == 7,
                "Queued hardware batch lost samples");
        tracer.reset(settings.width, settings.height, passes);
        while (tracer.samples() < 17) {
            const auto before = tracer.samples();
            const auto done = tracer.passes_within(control_camera(), settings,
                                                   16, 16, 17, 0.5);
            require(done > 0 && tracer.samples() == before + done &&
                        tracer.samples() <= 17,
                    "Budgeted dispatch violated its sample limit");
        }
        require(tracer.passes_within(control_camera(), settings, 16, 16, 17,
                                     1.0) == 0,
                "Completed budget dispatched extra samples");
        const auto film = tracer.read_film();
        const auto cpu = cpu_render(*traced, control_camera(), settings, 17);
        for (std::size_t i = 0; i < film.rgba.size(); ++i)
            require(std::abs(film.rgba[i] - cpu.rgba[i]) < 0.0002F,
                    "Queued reset/resize retained stale film or parameters");
    }
    // Geometry/table replacement while work is queued must also drain safely.
    tracer.reset(settings.width, settings.height);
    require(tracer.passes(control_camera(), settings, 16, 16, 7) == 7,
            "Final queued batch lost samples");
    scene.draws[0].bsdf.emission_color = {0.8F, 0.2F, 0.1F};
    const auto changed = build(scene, {}, {1, 1, {0, 0, 0}});
    const auto actual = gpu_render(*changed, control_camera(), settings, 3);
    const auto expected = cpu_render(*changed, control_camera(), settings, 3);
    for (std::size_t i = 0; i < actual.rgba.size(); ++i)
        require(std::abs(actual.rgba[i] - expected.rgba[i]) < 0.0002F,
                "Queued scene replacement left stale resources");
    require(!hardware || g_tracer->hardware(),
            "Interop fixture silently abandoned hardware tracing");
    require(glGetError() == GL_NO_ERROR,
            "OpenGL error in interop lifetime checks");
}

void independent_scene_uploads() {
    const bool hardware = g_tracer->hardware();
    dcc::PreviewScene scene;
    dcc::PreviewDraw glow;
    glow.bsdf.emission_color = {0.8F, 0.1F, 0.2F};
    glow.bsdf.emission_sampling = dcc::EmissionSampling::none;
    path_quad(scene, 0, glow);
    auto settings = ::settings(8, 8);
    settings.max_bounces = 0;
    std::string stage = "initial";
    const auto render = [&](const dcc::PreviewScene &preview) {
        const auto traced = build(preview, {}, {1, 1, {0, 0, 0}});
        const auto gpu = gpu_render(*traced, control_camera(), settings, 1);
        const auto cpu = cpu_render(*traced, control_camera(), settings, 1);
        const auto a = pixel(gpu, 4, 4), b = pixel(cpu, 4, 4);
        for (std::size_t i = 0; i < a.size(); ++i)
            require(std::abs(a[i] - b[i]) < 0.0002F,
                    "Incremental upload left stale shading or geometry: "
                    "channel " +
                        std::to_string(i) + " gpu " + std::to_string(a[i]) +
                        " cpu " + std::to_string(b[i]) + " (" +
                        std::to_string(preview.vertex_materials.size()) +
                        " painted vertices, " + stage + ")");
        return g_tracer->upload_stats();
    };
    const auto initial = render(scene);
    stage = "repeated";
    const auto repeated = render(scene);
    require(repeated.table_uploads == initial.table_uploads,
            "Unchanged scene reuploaded cached tables");
    scene.draws[0].bsdf.emission_color = {0.1F, 0.8F, 0.2F};
    const auto material = render(scene);
    require(material.table_uploads > repeated.table_uploads &&
                material.table_uploads - repeated.table_uploads < 4,
            "Material update did not isolate shading uploads");
    dcc::PreviewVertexMaterial paint{};
    paint[3] = paint[6] = 255;
    paint[8] = 30;
    paint[9] = 60;
    paint[10] = 240;
    paint[11] = 30;
    scene.vertex_materials.assign(scene.vertices.size(), paint);
    stage = "painted";
    const auto painted = render(scene);
    require(painted.table_uploads > material.table_uploads,
            "Paint update did not upload paint data");
    if (g_tracer->hardware()) {
        require(painted.acceleration_builds == initial.acceleration_builds &&
                    painted.acceleration_reuses >=
                        initial.acceleration_reuses + 3,
                "Material/paint updates rebuilt acceleration structures");
    }
    for (auto &vertex : scene.vertices)
        vertex.position.z -= 0.25F;
    stage = "moved";
    const auto moved = render(scene);
    if (g_tracer->hardware())
        require(moved.acceleration_builds == painted.acceleration_builds + 1,
                "Changed geometry did not rebuild acceleration structures");
    const auto empty = render({});
    const auto empty_again = render({});
    require(empty_again.table_uploads == empty.table_uploads &&
                empty_again.acceleration_builds == empty.acceleration_builds,
            "Repeated empty scene did not reuse its resources");
    require(!hardware || g_tracer->hardware(),
            "Upload fixture silently abandoned hardware tracing");
    require(glGetError() == GL_NO_ERROR,
            "OpenGL error in scene upload checks");
}

// Compare GPU-resident convergence with the CPU scheduler on the same GPU
// integrator. Odd image sizes and batch sizes cross both check boundaries
// and dispatch workgroup edges; reading a partial film must not reset state.
void adaptive_gpu_resident_controls() {
    dcc::TraceSettings settings;
    settings.max_bounces = 0;
    settings.adaptive_sampling = true;
    settings.noise_threshold = 0.01F;
    dcc::PreviewDraw glow;
    glow.bsdf.specular_level = 0;
    glow.bsdf.emission_color = {0.2F, 0.4F, 0.8F};
    for (unsigned fixture : {0U, 1U, 2U}) {
        dcc::PreviewScene scene;
        path_quad(scene, 0, glow);
        if (fixture != 0U) {
            scene.draws[0].bsdf.alpha_mode = dcc::AlphaMode::blend;
            scene.draws[0].bsdf.alpha = 0.5F;
            if (fixture == 1U)
                scene.vertices[0].position.x = scene.vertices[3].position.x =
                    0;
            else
                scene.vertices[0].position.y = scene.vertices[1].position.y =
                    0;
        }
        const auto traced = build(scene, {}, {1, 1, {0, 0, 0}});
        for (unsigned minimum : {16U, 80U}) {
            settings.width = 13;
            settings.height = 9;
            settings.adaptive_min_samples = minimum;
            const auto render = [&](bool crypto, unsigned batch) {
                g_tracer->upload(*traced);
                g_tracer->reset(settings.width, settings.height, true, crypto);
                while (g_tracer->samples() < 128 &&
                       !g_tracer->sampling_done()) {
                    const auto wanted =
                        std::min(batch, 128U - g_tracer->samples());
                    const auto done = g_tracer->passes(
                        control_camera(), settings, 16, 16, wanted);
                    require(done > 0 && done <= wanted,
                            "Adaptive batch exceeded its budget");
                    if (g_tracer->samples() < 16) {
                        const auto partial = g_tracer->read_film(false);
                        require(partial.samples == g_tracer->samples(),
                                "Partial adaptive film lost samples");
                    }
                }
                auto film = g_tracer->read_film();
                require(glGetError() == GL_NO_ERROR,
                        "OpenGL error in GPU convergence");
                return film;
            };
            const auto reference = render(true, 1);
            for (unsigned batch : {1U, 7U, 13U}) {
                const auto film = render(false, batch);
                require(film.samples == reference.samples &&
                            film.sampling.counts ==
                                reference.sampling.counts &&
                            film.sampling.active == reference.sampling.active,
                        "GPU convergence differs from CPU scheduling");
                for (std::size_t i = 0; i < film.rgba.size(); ++i)
                    require(std::abs(film.rgba[i] - reference.rgba[i]) <
                                0.0002F,
                            "Adaptive batching changed accumulated radiance");
                adaptive_resolve(film);
            }
        }
    }
}

// The GPU resolve must show what the CPU resolve shows for the same film.
void resolve_matches_the_cpu() {
    dcc::PreviewScene scene;
    add_sphere(scene, 1.F, material(0.6F, 0.35F, 0.F));
    add_quad(scene, 0.F, -1.F, 3.F, material(0.7F, 0.8F, 0.F));
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 0.9F, 0.8F},
                            3.F,
                            {},
                            {-0.3F, -0.4F, -1.F}});
    const auto traced = build(scene, {0.05F, 0.05F, 0.05F});
    const auto s = settings(64, 48);
    (void)gpu_render(*traced, looking_down(6.F, 0.7F), s, 6);
    const auto film = g_tracer->read_film();
    formwright_gpu::GpuResolve resolve;
    std::string error;
    require(resolve.init(error), error);
    const dcc::Vec3 background{0.1F, 0.2F, 0.3F};
    for (const auto denoiser :
         {dcc::TraceDenoiser::off, dcc::TraceDenoiser::edge_aware})
        for (const auto tone :
             {dcc::TraceToneMap::standard, dcc::TraceToneMap::filmic,
              dcc::TraceToneMap::agx}) {
            dcc::TraceDisplay display;
            display.denoiser = denoiser;
            display.tone_map = tone;
            display.exposure = 0.5F;
            const auto cpu =
                dcc::resolve_trace_film(film, background, display);
            const GLuint texture =
                resolve.resolve(*g_tracer, display, background, 16, 16);
            std::vector<std::uint8_t> gpu(cpu.size());
            glBindTexture(GL_TEXTURE_2D, texture);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                          gpu.data());
            glBindTexture(GL_TEXTURE_2D, 0);
            require(glGetError() == GL_NO_ERROR, "OpenGL error in resolve");
            int worst = 0;
            double total = 0.0;
            for (std::size_t i = 0; i < cpu.size(); ++i) {
                const int d = std::abs(int(cpu[i]) - int(gpu[i]));
                worst = std::max(worst, d);
                total += d;
            }
            const double mean = total / static_cast<double>(cpu.size());
            std::cout << "resolve " << dcc::trace_denoiser_name(denoiser)
                      << ' ' << dcc::trace_tone_map_name(tone) << ": mean "
                      << mean << " max " << worst << '\n';
            require(mean < 0.5 && worst <= 4,
                    "the GPU resolve matches the CPU one");
        }
}

} // namespace

int main(int argc, char **argv) {
    const bool crypto_only =
        argc == 2 && std::string(argv[1]) == "--cryptomatte-only";
    const bool adaptive_only =
        argc == 2 && std::string(argv[1]) == "--adaptive-only";
    const bool upload_only =
        argc == 2 && (std::string(argv[1]) == "--upload-only" ||
                      std::string(argv[1]) == "--interop-only");
    SDL_SetMainReady();
    if (!formwright_sdl::init_video()) {
        std::cout << "SKIP: " << SDL_GetError() << '\n';
        return 77;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    auto *window = formwright_sdl::create_window(
        "GPU trace test", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    auto context = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!context) {
        std::cout << "SKIP: " << SDL_GetError() << '\n';
        if (window)
            SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    glewExperimental = GL_TRUE;
    // GitHub's Windows runners have no GPU: Windows hands out its OpenGL 1.1
    // software context, whose missing entry points are null and crashed the
    // first call through them. That is a machine without the feature, not a
    // failure.
    if (glewInit() != GLEW_OK || !GLEW_VERSION_3_3 ||
        glCreateShader == nullptr) {
        const auto *renderer = glGetString(GL_RENDERER);
        std::cout << "SKIP: no OpenGL 3.3 ("
                  << (renderer ? reinterpret_cast<const char *>(renderer)
                               : "no renderer")
                  << ")\n";
        SDL_GL_DeleteContext(context);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    while (glGetError() != GL_NO_ERROR) {
    }
    int result = 0;
    g_tracer = std::make_unique<formwright_gpu::GpuTracer>();
    try {
        std::string error;
        bool ready = g_tracer->init(error, true, true);
        while (!ready && g_tracer->initializing()) {
            // Vulkan pipeline creation must leave the caller free to pump
            // window events instead of blocking inside init().
            SDL_PumpEvents();
            SDL_Delay(1);
            ready = g_tracer->init(error, true, true);
        }
        require(ready, error);
        std::cout << "GPU handoff: "
                  << (g_tracer->hardware() ? (g_tracer->asynchronous_hardware()
                                                  ? "Vulkan semaphores"
                                                  : "Vulkan blocking")
                                           : "OpenGL")
                  << std::endl;
        if (adaptive_only || upload_only) {
            if (upload_only) {
                independent_scene_uploads();
                interop_budget_and_resets();
            }
            std::cout << "Adaptive checks: "
                      << (g_tracer->hardware() ? "Vulkan" : "OpenGL")
                      << std::endl;
            adaptive_gpu_controls();
            adaptive_gpu_resident_controls();
            if (g_tracer->hardware()) {
                auto hardware = std::move(g_tracer);
                g_tracer = std::make_unique<formwright_gpu::GpuTracer>();
                require(g_tracer->init(error, false), error);
                std::cout << "Adaptive checks: OpenGL fallback" << std::endl;
                adaptive_gpu_controls();
                adaptive_gpu_resident_controls();
                if (upload_only) {
                    independent_scene_uploads();
                    interop_budget_and_resets();
                }
                g_tracer = std::move(hardware);
            }
            std::cout << "Adaptive checks passed" << std::endl;
        }
        if (!crypto_only && !adaptive_only && !upload_only) {
            closed_form_lights();
            emission_and_orientation();
            converges_to_the_cpu_image();
            bsdf_inputs_converge_to_the_cpu_image();
            holdout_and_indirect_only();
            vertex_paint_matches_the_cpu();
            resolve_matches_the_cpu();
            sized_lights_converge_to_the_cpu_image();
            passes_converge_to_the_cpu(
                *g_tracer, g_tracer->hardware() ? "Vulkan" : "OpenGL");
        }
        if (!adaptive_only && !upload_only) {
            const auto controls = [] {
                camera_background_cases(
                    [](const dcc::TraceScene &scene,
                       const dcc::TraceSettings &settings) {
                        return gpu_render(scene, {}, settings, 4);
                    });
                adaptive_gpu_controls();
                adaptive_gpu_resident_controls();
                independent_scene_uploads();
                interop_budget_and_resets();
                emissive_meshes_converge_to_the_cpu_image();
                lens_and_light_shapes_converge_to_the_cpu_image();
                light_tree_converges_to_the_cpu_image();
                volumes_converge_to_the_cpu_image();
                shadow_catcher_converges_to_the_cpu_image();
                path_control_cases([](const dcc::PreviewScene &scene,
                                      const dcc::TraceSettings &s) {
                    dcc::TraceSceneInput in;
                    in.scene = &scene;
                    in.environment = {1, 1, {0, 0, 0}};
                    const auto traced = dcc::build_trace_scene(in);
                    const auto film =
                        gpu_render(*traced, control_camera(), s, 16);
                    const auto center =
                        (static_cast<std::size_t>(s.height / 2) * s.width +
                         s.width / 2) *
                        4;
                    std::vector<float> px(4);
                    for (std::size_t i = 0; i < 4; ++i)
                        px[i] = film.rgba[center + i] / float(film.samples);
                    return px;
                });
            };
            controls();
            if (g_tracer->hardware()) {
                auto hardware = std::move(g_tracer);
                g_tracer = std::make_unique<formwright_gpu::GpuTracer>();
                std::string note;
                require(g_tracer->init(note, false), note);
                controls();
                g_tracer = std::move(hardware);
            }
            cryptomatte_tracks_gpu_hits(*g_tracer);
            if (g_tracer->hardware()) {
                formwright_gpu::GpuTracer walk;
                require(walk.init(error, false), error);
                if (!crypto_only)
                    passes_converge_to_the_cpu(walk, "OpenGL");
                cryptomatte_tracks_gpu_hits(walk);
                if (!crypto_only) {
                    // The other tracer's own read of holdout and Indirect
                    // Only.
                    auto hardware = std::move(g_tracer);
                    g_tracer = std::make_unique<formwright_gpu::GpuTracer>();
                    holdout_and_indirect_only();
                    vertex_paint_matches_the_cpu();
                    g_tracer = std::move(hardware);
                }
            }
            std::cout << "GPU path trace tests passed\n";
        }
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    g_tracer.reset();
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
