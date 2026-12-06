#include "dcc/paint_binding.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

dcc::PaintedTextureSet spot_set() {
    constexpr std::uint32_t n = 2;
    dcc::PaintedTextureSet set;
    set.object = "Hero";
    set.resolution = n;
    dcc::PaintedLayer base;
    base.name = "Base";
    for (auto &channel : base.channels) {
        channel.width = n;
        channel.height = n;
        channel.rgba.assign(n * n * 4, 40);
        for (std::size_t i = 0; i < n * n; ++i)
            channel.rgba[i * 4 + 3] = 255;
    }
    dcc::PaintedLayer stroke;
    stroke.name = "Paint";
    for (auto &channel : stroke.channels) {
        channel.width = n;
        channel.height = n;
        channel.rgba.assign(n * n * 4, 0);
    }
    stroke.channels[0].rgba[0] = 255;
    stroke.channels[0].rgba[3] = 255;
    set.layers.push_back(base);
    set.layers.push_back(stroke);
    return set;
}

dcc::PreviewScene hero_scene() {
    dcc::PreviewScene scene;
    scene.vertices.push_back({});
    scene.indices = {0, 0, 0};
    dcc::PreviewDraw draw;
    dcc::PreviewTexture roughness;
    roughness.width = 1;
    roughness.height = 1;
    roughness.rgba = {9, 9, 9, 255};
    scene.textures.push_back(roughness);
    draw.textures[1] = 0;
    scene.draws.push_back(draw);
    dcc::PreviewObject object;
    object.name = "Hero";
    object.first_draw = 0;
    object.draw_count = 1;
    object.parent = -1;
    scene.objects.push_back(object);
    dcc::PreviewObject other;
    other.name = "Other";
    other.first_draw = 0;
    other.draw_count = 0;
    other.parent = -1;
    scene.objects.push_back(other);
    return scene;
}

} // namespace

int main() {
    {
        // Composited apart (a worker's half) and bound after, the scene ends
        // exactly as the one-step binding leaves it.
        const auto set = spot_set();
        auto one = hero_scene();
        auto two = hero_scene();
        const auto a = dcc::apply_painted_materials(one, {&set, 1});
        const auto composite = dcc::composite_painted_set(set);
        const auto b = dcc::apply_painted_composite(two, set, composite);
        require(a == b && one.textures.size() == two.textures.size(),
                "two-step binding writes what one step does");
        for (std::size_t t = 0; t < one.textures.size(); ++t)
            require(one.textures[t].rgba == two.textures[t].rgba,
                    "two-step binding writes the same texels");
        require(one.draws[0].textures == two.draws[0].textures,
                "two-step binding points the draw at the same slots");
    }
    const auto set = spot_set();
    auto scene = hero_scene();
    const auto written = dcc::apply_painted_materials(scene, {&set, 1});
    require(written == 1, "only the painted base colour should be stored");
    require(scene.draws[0].textures[0] == 1,
            "base colour points at the paint");
    require(scene.draws[0].textures[1] == 0, "flat roughness keeps its map");
    const auto composite = dcc::composite_painted_channel(set, 0);
    require(scene.textures[1].rgba == composite.rgba,
            "the bound image is the composited paint");
    require(scene.textures[1].rgba[0] == 255, "the painted texel is red");
    require(scene.textures[1].rgba[4] == 40, "unpainted texels keep the base");
    const auto textures = scene.textures.size();
    require(dcc::apply_painted_materials(scene, {&set, 1}) == 0,
            "binding the same stack again changes nothing");
    require(scene.textures.size() == textures, "a second bind must not grow");

    dcc::PaintedTextureSet solid;
    solid.object = "Hero";
    solid.resolution = 1;
    dcc::PaintedLayer metal;
    metal.channels[2].width = 1;
    metal.channels[2].height = 1;
    metal.channels[2].rgba = {77, 77, 77, 255};
    metal.channels[2].authored = true;
    solid.layers.push_back(metal);
    require(dcc::apply_painted_materials(scene, {&solid, 1}) == 1,
            "a solid authored channel is still a map");
    require(scene.draws[0].textures[2] >= 0, "metallic points at that map");

    dcc::Project fresh;
    fresh.preview_scene = hero_scene();
    fresh.painted.push_back(set);
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_paint_bind.andcc";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    dcc::save_project_atomic(path, fresh);
    const auto loaded = dcc::load_project(path);
    require(loaded.project.preview_scene.has_value(),
            "reload keeps the preview");
    auto reopened = *loaded.project.preview_scene;
    require(reopened.draws[0].textures[0] < 0,
            "an old package does not already point at the paint");
    require(dcc::apply_painted_materials(reopened, loaded.project.painted) ==
                1,
            "reload binds the saved stack without a paint session");
    require(reopened.textures.back().rgba == composite.rgba,
            "reloaded paint matches the composite");
    require(dcc::apply_painted_materials(reopened, loaded.project.painted) ==
                0,
            "reopening twice does not duplicate the image");

    dcc::PreviewScene aliased;
    dcc::PreviewDraw broken;
    broken.textures = {-1, 0, 0, 0, 0, 0};
    aliased.draws.push_back(broken);
    dcc::PreviewObject hero;
    hero.name = "Hero";
    hero.draw_count = 1;
    hero.parent = -1;
    aliased.objects.push_back(hero);
    require(dcc::apply_painted_materials(aliased, {&set, 1}) == 1,
            "paint should still bind onto a draw with zero-filled slots");
    require(aliased.draws[0].textures[0] >= 0, "base colour was not bound");
    require(aliased.draws[0].textures[1] < 0,
            "roughness must not sample the paint");
    require(aliased.draws[0].textures[3] < 0,
            "normal must not sample the paint");
    dcc::PreviewDraw intentional;
    intentional.textures = {0, 0, -1, -1, -1, -1};
    aliased.draws.push_back(intentional);
    dcc::repair_unbound_channel_slots(aliased);
    require(aliased.draws[1].textures[1] == 0,
            "a real roughness map at slot 0 must stay");
    std::filesystem::remove(path, ec);
    std::cout << "paint binding tests passed\n";
    return 0;
}
