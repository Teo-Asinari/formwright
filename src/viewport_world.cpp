// The World settings: which environment lights Rendered and Path Traced
// shading, loaded HDRIs, and the resampled images each renderer reads.

#include "viewport_app.hpp"

#include "dcc/realtime_render.hpp"

#include <cmath>
#include <fstream>
#include <iterator>

namespace formwright_viewport {

namespace {

constexpr float kDegrees = 0.0174532925F;

} // namespace

Viewport::WorldSource Viewport::resolved_world() const {
    if (world_source == WorldSource::automatic && world_graph)
        return WorldSource::graph;
    if (world_source == WorldSource::automatic)
        return scene.lights.empty() ? WorldSource::sky
                                    : WorldSource::scene_colour;
    // HDRI chosen but none loaded yet: the sky, so the scene is not black.
    if (world_source == WorldSource::hdri && !world_image)
        return WorldSource::sky;
    return world_source;
}

// The sky and an HDRI are images; the other sources light by the ambient
// term alone (see world_ambient).
std::shared_ptr<const std::vector<float>>
Viewport::world_equirect(std::uint32_t width, std::uint32_t height,
                         bool camera) {
    const auto source = resolved_world();
    if (source != WorldSource::sky && source != WorldSource::hdri &&
        source != WorldSource::graph)
        return nullptr;
    camera = camera && source == WorldSource::graph;
    for (const auto &slot : world_cache)
        if (slot.rgb && slot.revision == world_revision &&
            slot.width == width && slot.height == height &&
            slot.camera == camera)
            return slot.rgb;
    std::vector<float> rgb;
    const float radians = world_rotation * kDegrees;
    if (source == WorldSource::hdri) {
        rgb = dcc::resample_environment(*world_image, width, height, radians,
                                        world_strength);
    } else {
        // The procedural sky and the world graph are generated in place;
        // turning them is a column shift.
        // A graph is baked by its shader on the GPU, the CPU renderer only
        // where the shader cannot be built.
        auto sky = source == WorldSource::graph
                       ? bake_world_sky(width, height, camera)
                       : dcc::build_procedural_env(width, height);
        if (sky.empty() && source == WorldSource::graph)
            sky = dcc::world::render(*world_graph, width, height, camera);
        rgb.resize(sky.size());
        const auto shift = static_cast<long>(
            std::lround(radians / 6.2831853F * static_cast<float>(width)));
        const auto w = static_cast<long>(width);
        for (std::uint32_t y = 0; y < height; ++y)
            for (long x = 0; x < w; ++x) {
                const long from = ((x - shift) % w + w) % w;
                for (std::size_t c = 0; c < 3; ++c)
                    rgb[(y * width + static_cast<std::size_t>(x)) * 3 + c] =
                        sky[(y * width + static_cast<std::size_t>(from)) * 3 +
                            c] *
                        world_strength;
            }
    }
    auto shared = std::make_shared<const std::vector<float>>(std::move(rgb));
    // The path tracer's size and the raster probe's, each as the light and
    // as camera rays see it.
    auto &slot = world_cache[(width >= 512 ? 0U : 1U) + (camera ? 2U : 0U)];
    slot = {world_revision, width, height, camera, shared};
    return shared;
}

dcc::Vec3 Viewport::world_ambient() const {
    switch (resolved_world()) {
    case WorldSource::sky:
    case WorldSource::graph:
        return scene.ambient;
    case WorldSource::scene_colour:
        return {scene.ambient.x * world_strength,
                scene.ambient.y * world_strength,
                scene.ambient.z * world_strength};
    default:
        return {};
    }
}

std::filesystem::path Viewport::world_graph_path() const {
    auto path = paint_project_path;
    path.replace_filename(path.stem().string() + ".world.json");
    return path;
}

// Twice a second: a changed world graph is read again and the world
// rebuilt from it; one that will not parse keeps the last good graph and
// says why. Image paths in it are relative to the project's folder.
void Viewport::watch_world_graph() {
    const auto now = formwright_sdl::ticks();
    if (world_graph_checked != 0 && now - world_graph_checked < 500)
        return;
    world_graph_checked = now;
    const auto path = world_graph_path();
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) {
        if (world_graph) {
            world_graph.reset();
            world_graph_error.clear();
            world_graph_stamp = {};
            ++world_revision;
        }
        return;
    }
    if (stamp == world_graph_stamp)
        return;
    world_graph_stamp = stamp;
    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    try {
        world_graph = std::make_shared<const dcc::world::Graph>(
            dcc::world::parse_graph(text, path.parent_path()));
        world_graph_error.clear();
        ++world_revision;
        say("World graph: " + path.filename().string());
    } catch (const std::exception &e) {
        world_graph_error = e.what();
        say_error(path.filename().string() + ": " + world_graph_error);
    }
}

bool Viewport::load_world_hdri(const std::filesystem::path &path) {
    try {
        world_image = std::make_shared<const dcc::EnvironmentImage>(
            dcc::load_environment_image(path));
    } catch (const std::exception &error) {
        say_error(std::string("World: ") + error.what());
        return false;
    }
    world_hdri = path;
    ++world_revision;
    return true;
}

// Rendered shading's prefiltered chain and probe, rebuilt when the world
// changes; the BRDF table is the studio environment's.
void Viewport::sync_world_environment() {
    const auto key =
        world_revision * 8U + static_cast<std::uint64_t>(resolved_world());
    if (world_env_built == key)
        return;
    const auto [w, h] = environment_size();
    const auto rgb = world_equirect(w, h);
    upload_environment(world_env, rgb ? *rgb : std::vector<float>{});
    world_env.brdf_lut = environment.brdf_lut;
    for (std::size_t i = 0; i < 9; ++i) {
        world_probe[i * 3 + 0] = world_env.probe.coefficients[i].x;
        world_probe[i * 3 + 1] = world_env.probe.coefficients[i].y;
        world_probe[i * 3 + 2] = world_env.probe.coefficients[i].z;
    }
    world_env_built = key;
}

dcc::ProjectWorld Viewport::project_world() const {
    dcc::ProjectWorld w;
    w.source = static_cast<std::uint32_t>(world_source);
    w.hdri = world_hdri.string();
    w.strength = world_strength;
    w.rotation = world_rotation;
    w.background = world_background;
    return w;
}

// An HDRI is found where the project says, or beside the project file.
void Viewport::apply_project_world(const dcc::ProjectWorld &world,
                                   const std::filesystem::path &project) {
    world_source = static_cast<WorldSource>(world.source);
    world_strength = world.strength;
    world_rotation = world.rotation;
    world_background = world.background;
    world_image.reset();
    world_hdri.clear();
    if (!world.hdri.empty()) {
        std::filesystem::path path = world.hdri;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
            path = project.parent_path() / path.filename();
        load_world_hdri(path);
    }
    ++world_revision;
}

} // namespace formwright_viewport
