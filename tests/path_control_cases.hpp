#pragma once
#include "dcc/path_trace.hpp"
#include <functional>
#include <stdexcept>
#include <vector>

inline void path_quad(dcc::PreviewScene &scene, float z,
                      dcc::PreviewDraw draw) {
    const auto base = static_cast<std::uint32_t>(scene.vertices.size());
    draw.first_index = static_cast<std::uint32_t>(scene.indices.size());
    draw.index_count = 6;
    scene.vertices.insert(scene.vertices.end(),
                          {{{-100, -100, z}, {0, 0, 1}, 0, 0},
                           {{100, -100, z}, {0, 0, 1}, 1, 0},
                           {{100, 100, z}, {0, 0, 1}, 1, 1},
                           {{-100, 100, z}, {0, 0, 1}, 0, 1}});
    for (auto v : {0U, 1U, 2U, 0U, 2U, 3U})
        scene.indices.push_back(base + v);
    dcc::PreviewObject object;
    object.name = "plane" + std::to_string(scene.objects.size());
    object.first_draw = static_cast<std::uint32_t>(scene.draws.size());
    object.draw_count = 1;
    scene.draws.push_back(draw);
    scene.objects.push_back(object);
}
inline dcc::TraceCamera control_camera() {
    dcc::TraceCamera c;
    c.position = {0, 0, 4};
    c.forward = {0, 0, -1};
    c.up = {0, 1, 0};
    c.vertical_fov = 0.2F;
    return c;
}
template <class Render> void path_control_cases(Render render) {
    const auto require = [](bool ok, const char *why) {
        if (!ok)
            throw std::runtime_error(why);
    };
    dcc::TraceSettings settings;
    settings.width = settings.height = 8;
    settings.max_bounces = 0;
    settings.indirect_clamp = 0;
    // These cases check what rays find by bounce and visibility; emissive
    // planes sampled as lights (as Cycles samples them) would light the
    // receivers directly whatever the budgets. That is checked at the end.
    settings.emission_sampling = false;
    dcc::PreviewDraw white;
    white.base_color = {1, 1, 1};
    white.roughness = 1;
    white.bsdf.specular_level = 0;
    auto blue = white;
    blue.bsdf.emission_color = {0, 0, 1};
    auto red = white;
    red.bsdf.emission_color = {1, 0, 0};
    dcc::PreviewScene scene;
    path_quad(scene, 0, white);
    dcc::PreviewLight sun;
    sun.direction = {0, 0, -1};
    sun.angle = 3.14159265F;
    sun.intensity = 3.14159265F;
    scene.lights.push_back(sun);
    auto direct = render(scene, settings);
    require(direct[0] > 0.75F && direct[0] < 1.25F,
            "Zero-bounce MIS darkened hemisphere illumination");
    scene = {};
    path_quad(scene, 0, blue);
    path_quad(scene, 1, red);
    auto px = render(scene, settings);
    require(px[0] > 0.9F && px[2] < 0.01F, "Camera visibility baseline");
    scene.objects[1].ray_visibility &= ~dcc::kRayCamera;
    px = render(scene, settings);
    require(px[2] > 0.9F && px[0] < 0.01F, "Camera-hidden object still seen");
    scene.objects[1].ray_visibility = dcc::kRayAll;
    dcc::PreviewObject parent;
    parent.name = "parent";
    parent.ray_visibility = dcc::kRayAll & ~dcc::kRayCamera;
    scene.objects.push_back(parent);
    scene.objects[1].parent = 2;
    px = render(scene, settings);
    require(px[2] > 0.9F && px[0] < 0.01F,
            "Parent camera restriction was not inherited");
    scene = {};
    path_quad(scene, 0, white);
    path_quad(scene, 1, white);
    scene.objects[1].ray_visibility &= ~dcc::kRayCamera;
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1, 1, 1},
                            3.14159265F,
                            {},
                            {0, 0, -1}});
    settings.max_bounces = 0;
    px = render(scene, settings);
    require(px[0] < 0.01F, "Camera-hidden object stopped casting shadows");
    scene.objects[1].ray_visibility &= ~dcc::kRayShadow;
    px = render(scene, settings);
    require(
        px[0] > 0.9F,
        "Shadow visibility did not let direct light through at zero bounces");
    scene = {};
    path_quad(scene, 0, white);
    path_quad(scene, 2, blue);
    scene.objects[1].ray_visibility &= ~dcc::kRayCamera;
    settings.max_bounces = 1;
    px = render(scene, settings);
    require(px[2] > 0.8F, "One diffuse bounce did not find emission");
    settings.diffuse_bounces = 0;
    px = render(scene, settings);
    require(px[2] < 0.01F, "Diffuse budget did not stop continuation");
    settings.diffuse_bounces = 8;
    settings.glossy_bounces = 0;
    px = render(scene, settings);
    require(px[2] > 0.8F, "Glossy budget incorrectly stopped diffuse ray");
    settings.glossy_bounces = 8;
    scene.objects[1].ray_visibility &= ~dcc::kRayDiffuse;
    px = render(scene, settings);
    require(px[2] < 0.01F, "Diffuse-hidden emitter still seen by diffuse ray");
    scene.objects[1].ray_visibility = dcc::kRayAll & ~dcc::kRayCamera;
    scene.draws[0].metallic = 1;
    scene.draws[0].roughness = 0;
    px = render(scene, settings);
    require(px[2] > 0.8F, "Glossy reflection did not find emission");
    settings.glossy_bounces = 0;
    px = render(scene, settings);
    require(px[2] < 0.01F, "Glossy budget did not stop reflection");
    settings.glossy_bounces = 8;
    scene.objects[1].ray_visibility &= ~dcc::kRayGlossy;
    px = render(scene, settings);
    require(px[2] < 0.01F, "Glossy-hidden emitter still reflected");
    scene = {};
    path_quad(scene, 0, blue);
    auto glass = white;
    glass.bsdf.transmission = 1;
    glass.bsdf.ior = 1;
    glass.roughness = 0;
    path_quad(scene, 1, glass);
    px = render(scene, settings);
    require(px[2] > 0.9F, "Transmission baseline did not reach emitter");
    settings.transmission_bounces = 0;
    px = render(scene, settings);
    require(px[2] < 0.01F, "Transmission budget ignored");
    settings.transmission_bounces = 8;
    scene.objects[0].ray_visibility &= ~dcc::kRayTransmission;
    px = render(scene, settings);
    require(px[2] < 0.01F,
            "Transmission-hidden object still seen through glass");
    scene = {};
    path_quad(scene, 0, blue);
    for (int i = 0; i < 80; ++i) {
        path_quad(scene, 3.F - float(i) * 0.03F, white);
        scene.objects.back().ray_visibility &= ~dcc::kRayCamera;
    }
    settings.max_bounces = 0;
    settings.transparent_bounces = 0;
    px = render(scene, settings);
    require(px[2] > 0.9F, "Invisible geometry consumed alpha/bounce budget or "
                          "hit old skip limit");
    for (std::size_t i = 1; i < scene.objects.size(); ++i) {
        scene.objects[i].ray_visibility = dcc::kRayAll;
        scene.draws[i].bsdf.alpha_mode = dcc::AlphaMode::clip;
        scene.draws[i].bsdf.alpha = 0;
    }
    settings.transparent_bounces = 80;
    px = render(scene, settings);
    require(px[2] > 0.9F, "Transparent budget above 64 did not reach emitter");
    settings.transparent_bounces = 79;
    px = render(scene, settings);
    require(px[2] < 0.01F, "Transparent path ignored its budget");

    // Emissive surfaces sampled as lights: direct light, so it reaches a
    // receiver at zero bounces and with the diffuse budget spent, as in
    // Cycles. A plane 100 wide one unit up fills nearly the hemisphere; the
    // white receiver then shows about 0.75 (1024 samples, CPU and GPU, with
    // and without the light tree). The bounds allow for the 16 samples the
    // renders take, about 0.11 deviation.
    settings = {};
    settings.width = settings.height = 8;
    settings.indirect_clamp = 0;
    settings.max_bounces = 0;
    scene = {};
    path_quad(scene, 0, white);
    path_quad(scene, 1, blue);
    scene.objects[1].ray_visibility &= ~dcc::kRayCamera;
    px = render(scene, settings);
    require(px[2] > 0.4F && px[2] < 1.1F && px[0] < 0.01F,
            "An emissive plane did not light directly at zero bounces");
    settings.max_bounces = 4;
    settings.diffuse_bounces = 0;
    px = render(scene, settings);
    require(px[2] > 0.4F && px[2] < 1.1F,
            "Emission sampling was stopped by the diffuse budget");
    // Hidden from diffuse rays, an emitter is not drawn as a light either.
    scene.objects[1].ray_visibility &= ~dcc::kRayDiffuse;
    px = render(scene, settings);
    require(px[2] < 0.01F, "A diffuse-hidden emitter was sampled as a light");
}
