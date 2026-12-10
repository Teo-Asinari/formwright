#include "camera_background_cases.hpp"
#include "dcc/path_trace.hpp"

#include "path_trace_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {

using dcc::Vec3;
using dcc::trace::kNoLeaf;
using dcc::trace::light_tree_pmf;
using dcc::trace::LightReceiver;
using dcc::trace::sample_light_tree;

void require(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool near(float value, float expected, float tolerance) {
    return std::abs(value - expected) <= tolerance;
}

constexpr float kPi = 3.14159265358979323846F;

// sRGB-coded channel value that decodes to `linear` with gamma 2.2.
float coded(float linear) { return std::pow(linear, 1.F / 2.2F); }

struct MeshSpec {
    std::vector<dcc::PreviewVertex> vertices;
    std::vector<std::uint32_t> indices;
    dcc::PreviewDraw draw;
};

void add_object(dcc::PreviewScene &scene, const MeshSpec &mesh) {
    const auto base = static_cast<std::uint32_t>(scene.vertices.size());
    dcc::PreviewDraw draw = mesh.draw;
    draw.first_index = static_cast<std::uint32_t>(scene.indices.size());
    draw.index_count = static_cast<std::uint32_t>(mesh.indices.size());
    scene.vertices.insert(scene.vertices.end(), mesh.vertices.begin(),
                          mesh.vertices.end());
    for (const auto i : mesh.indices)
        scene.indices.push_back(base + i);
    dcc::PreviewObject object;
    object.name = "mesh" + std::to_string(scene.objects.size());
    object.first_draw = static_cast<std::uint32_t>(scene.draws.size());
    object.draw_count = 1;
    scene.draws.push_back(draw);
    scene.objects.push_back(object);
}

// A square in the z = `z` plane facing +z.
MeshSpec quad(float cx, float cy, float z, float half) {
    MeshSpec m;
    const Vec3 n{0.F, 0.F, 1.F};
    m.vertices = {{{cx - half, cy - half, z}, n, 0.F, 0.F},
                  {{cx + half, cy - half, z}, n, 1.F, 0.F},
                  {{cx + half, cy + half, z}, n, 1.F, 1.F},
                  {{cx - half, cy + half, z}, n, 0.F, 1.F}};
    m.indices = {0, 1, 2, 0, 2, 3};
    return m;
}

void add_face(MeshSpec &m, std::array<Vec3, 4> p, Vec3 n) {
    const auto base = static_cast<std::uint32_t>(m.vertices.size());
    const std::array<float, 8> uv{0, 0, 1, 0, 1, 1, 0, 1};
    for (std::size_t i = 0; i < 4; ++i)
        m.vertices.push_back({p[i], n, uv[i * 2], uv[i * 2 + 1]});
    for (const auto i : {0U, 1U, 2U, 0U, 2U, 3U})
        m.indices.push_back(base + i);
}

MeshSpec box(Vec3 lo, Vec3 hi) {
    MeshSpec m;
    const auto p = [&](int x, int y, int z) {
        return Vec3{x != 0 ? hi.x : lo.x, y != 0 ? hi.y : lo.y,
                    z != 0 ? hi.z : lo.z};
    };
    add_face(m, {p(0, 0, 1), p(1, 0, 1), p(1, 1, 1), p(0, 1, 1)}, {0, 0, 1});
    add_face(m, {p(1, 0, 0), p(0, 0, 0), p(0, 1, 0), p(1, 1, 0)}, {0, 0, -1});
    add_face(m, {p(1, 0, 1), p(1, 0, 0), p(1, 1, 0), p(1, 1, 1)}, {1, 0, 0});
    add_face(m, {p(0, 0, 0), p(0, 0, 1), p(0, 1, 1), p(0, 1, 0)}, {-1, 0, 0});
    add_face(m, {p(0, 1, 1), p(1, 1, 1), p(1, 1, 0), p(0, 1, 0)}, {0, 1, 0});
    add_face(m, {p(0, 0, 0), p(1, 0, 0), p(1, 0, 1), p(0, 0, 1)}, {0, -1, 0});
    return m;
}

MeshSpec sphere(float radius, std::uint32_t rings, std::uint32_t segments) {
    MeshSpec m;
    for (std::uint32_t r = 0; r <= rings; ++r) {
        const float theta =
            kPi * static_cast<float>(r) / static_cast<float>(rings);
        for (std::uint32_t s = 0; s <= segments; ++s) {
            const float phi = 2.F * kPi * static_cast<float>(s) /
                              static_cast<float>(segments);
            const Vec3 n{std::sin(theta) * std::cos(phi), std::cos(theta),
                         std::sin(theta) * std::sin(phi)};
            m.vertices.push_back(
                {{n.x * radius, n.y * radius, n.z * radius}, n, 0.F, 0.F});
        }
    }
    for (std::uint32_t r = 0; r < rings; ++r)
        for (std::uint32_t s = 0; s < segments; ++s) {
            const auto a = r * (segments + 1) + s;
            const auto b = a + segments + 1;
            for (const auto i : {a, a + 1, b, a + 1, b + 1, b})
                m.indices.push_back(i);
        }
    return m;
}

dcc::PreviewDraw material(float linear_base, float roughness, float metallic) {
    dcc::PreviewDraw d;
    const float c = coded(linear_base);
    d.base_color = {c, c, c};
    d.roughness = roughness;
    d.metallic = metallic;
    return d;
}

dcc::TraceSceneInput input_for(const dcc::PreviewScene &scene) {
    dcc::TraceSceneInput input;
    input.scene = &scene;
    return input;
}

dcc::TraceCamera looking_down(float height) {
    dcc::TraceCamera camera;
    camera.position = {0.F, 0.F, height};
    camera.forward = {0.F, 0.F, -1.F};
    camera.up = {0.F, 1.F, 0.F};
    camera.vertical_fov = 0.2F;
    return camera;
}

struct Render {
    dcc::TraceFilm film;
    [[nodiscard]] std::array<float, 4> pixel(std::uint32_t x,
                                             std::uint32_t y) const {
        const auto i = (static_cast<std::size_t>(y) * film.width + x) * 4;
        const float inv = 1.F / static_cast<float>(film.samples);
        return {film.rgba[i] * inv, film.rgba[i + 1] * inv,
                film.rgba[i + 2] * inv, film.rgba[i + 3] * inv};
    }
    [[nodiscard]] std::array<float, 4> center() const {
        return pixel(film.width / 2, film.height / 2);
    }
};

Render render(const dcc::TraceSceneInput &input,
              const dcc::TraceCamera &camera, dcc::TraceSettings settings,
              std::uint32_t samples) {
    const auto scene = dcc::build_trace_scene(input);
    Render r{dcc::make_trace_film(settings.width, settings.height)};
    for (std::uint32_t i = 0; i < samples; ++i)
        require(dcc::trace_sample_pass(*scene, camera, settings, r.film),
                "an uncancelled pass completed");
    return r;
}

dcc::TraceSettings small_settings() {
    dcc::TraceSettings s;
    s.width = 9;
    s.height = 9;
    s.indirect_clamp = 0.F;
    return s;
}

// Lambert + GGX at normal incidence with the view along the normal.
float normal_incidence_reflectance(float albedo, float roughness) {
    const float a = roughness * roughness;
    const float spec = 0.04F / (kPi * a * a) * 0.25F;
    const float diff = (1.F - 0.04F) * albedo / kPi;
    return spec + diff;
}

void directional_light_matches_rendered_shading() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto r =
        render(input_for(scene), looking_down(5.F), small_settings(), 4);
    const float expected = normal_incidence_reflectance(0.5F, 1.F) * kPi;
    const auto c = r.center();
    require(near(c[0], expected, 1e-3F) && near(c[2], expected, 1e-3F),
            "a directional light gives the closed-form Lambert + GGX value");
    require(c[3] == 1.F, "a covered pixel reports full coverage");
}

void point_light_falls_off_with_distance_squared() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    const float power = 40.F;
    scene.lights.push_back({dcc::PreviewLightType::point,
                            {1.F, 1.F, 1.F},
                            power,
                            {0.F, 0.F, 2.F}});
    const auto r =
        render(input_for(scene), looking_down(5.F), small_settings(), 4);
    const float irradiance = power / (4.F * kPi * 4.F);
    const float expected =
        normal_incidence_reflectance(0.5F, 1.F) * irradiance;
    require(near(r.center()[1], expected, expected * 0.02F),
            "a point light's intensity is power over 4 pi d^2");
}

void occluder_casts_a_shadow() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    const auto blocker = box({0.7F, -0.3F, 0.9F}, {1.3F, 0.3F, 1.1F});
    add_object(scene,
               {blocker.vertices, blocker.indices, material(0.5F, 1.F, 0.F)});
    const float s = std::sqrt(0.5F);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {-s, 0.F, -s}});
    auto settings = small_settings();
    const auto r = render(input_for(scene), looking_down(5.F), settings, 16);
    const auto lit = r.pixel(0, 0);
    require(lit[0] > 0.2F, "the plane outside the shadow is lit");
    require(r.center()[0] < lit[0] * 0.05F,
            "the plane under the occluder is in shadow");
}

void emission_is_seen_directly() {
    dcc::PreviewScene scene;
    auto spec = quad(0, 0, 0, 4);
    scene.textures.push_back({1, 1, {255, 128, 0, 255}});
    spec.draw = material(0.5F, 1.F, 0.F);
    spec.draw.textures[5] = 0;
    add_object(scene, spec);
    auto settings = small_settings();
    settings.env_exposure = 2.F;
    const auto r = render(input_for(scene), looking_down(5.F), settings, 2);
    const auto c = r.center();
    const float green = std::pow(128.F / 255.F, 2.2F) * 2.F;
    require(near(c[0], 2.F, 1e-3F) && near(c[1], green, 1e-3F) &&
                near(c[2], 0.F, 1e-4F),
            "an emissive map is radiance scaled by the environment exposure");
}

// Blender's aperture: a 50 mm lens on a 36 mm sensor at f/2.8 is a lens
// 50 / 5.6 mm across in radius, whichever side the sensor spans.
void aperture_is_sized_as_blender_sizes_it() {
    dcc::TraceCamera camera;
    require(dcc::trace_aperture_radius(camera, 1.5F) == 0.F,
            "an f-stop of 0 is a pinhole");
    camera.fstop = 2.8F;
    camera.vertical_fov = 2.F * std::atan(0.24F); // 18/50 across 3:2
    const float expected = 0.05F / 5.6F;
    require(near(dcc::trace_aperture_radius(camera, 1.5F), expected, 1e-6F),
            "a landscape frame's sensor spans its width");
    camera.vertical_fov = 2.F * std::atan(0.36F);
    require(
        near(dcc::trace_aperture_radius(camera, 1.F / 1.5F), expected, 1e-6F),
        "a portrait frame's sensor spans its height");
    camera.unit_meters = 0.01F;
    require(near(dcc::trace_aperture_radius(camera, 1.F / 1.5F),
                 expected * 100.F, 1e-4F),
            "the aperture is measured in metres, not scene units");
    camera.orthographic = true;
    require(near(dcc::trace_aperture_radius(camera, 1.F), 1.F / 5.6F * 100.F,
                 1e-3F),
            "an orthographic camera's aperture is a metre over twice f");
}

// A thin lens: every ray from a pixel meets the focal plane where the
// pinhole ray does, so an emitter on that plane is unchanged; out of focus,
// a point's light spreads over a disc of radius aperture * |D - F| / F.
void depth_of_field_is_a_thin_lens() {
    dcc::PreviewScene scene;
    auto spec = quad(-4.F, 0.F, 0.F, 4.F); // emits over x < 0
    scene.textures.push_back({1, 1, {255, 255, 255, 255}});
    spec.draw = material(0.F, 1.F, 0.F);
    spec.draw.textures[5] = 0;
    add_object(scene, spec);
    auto settings = small_settings();
    settings.width = 31;
    settings.height = 31;
    settings.max_bounces = 1;
    auto camera = looking_down(5.F);
    camera.vertical_fov = 0.6F;
    const auto pinhole = render(input_for(scene), camera, settings, 4);
    camera.fstop = 1.F;
    camera.focus_distance = 5.F;
    const auto focused = render(input_for(scene), camera, settings, 4);
    bool same = true;
    for (std::size_t i = 0; i < pinhole.film.rgba.size(); ++i)
        same = same && near(focused.film.rgba[i], pinhole.film.rgba[i], 1e-4F);
    require(same, "a lens focused on the emitter sees what a pinhole sees");

    // Focused halfway, the disc's radius on the plane is the aperture's.
    // Make it 1, and look half a radius off the edge: the disc's segment
    // past the edge is (acos h - h sqrt(1 - h^2)) / pi of it.
    camera.focus_distance = 2.5F;
    camera.unit_meters = dcc::trace_aperture_radius(camera, 1.F);
    require(near(dcc::trace_aperture_radius(camera, 1.F), 1.F, 1e-4F),
            "the test's aperture is one unit");
    const auto blurred = render(input_for(scene), camera, settings, 2048);
    const float half_width = 5.F * std::tan(0.3F);
    const auto column =
        static_cast<std::uint32_t>((0.5F / half_width + 1.F) * 0.5F * 31.F);
    const float x =
        ((static_cast<float>(column) + 0.5F) / 31.F * 2.F - 1.F) * half_width;
    const float expected = (std::acos(x) - x * std::sqrt(1.F - x * x)) / kPi;
    const float seen = blurred.pixel(column, 15)[0];
    require(near(seen, expected, 0.02F),
            "out of focus, an edge spreads over the circle of confusion");
    require(pinhole.pixel(column, 15)[0] < 1e-4F,
            "the pinhole sees no light there");

    // Blender's aperture ratio narrows the lens across the frame, so the
    // circle of confusion is an ellipse 1 / ratio as wide: the same segment
    // at a point 1.25 times further out.
    camera.aperture_ratio = 1.25F;
    const auto squeezed = render(input_for(scene), camera, settings, 2048);
    const float h = x * 1.25F;
    const float narrower = (std::acos(h) - h * std::sqrt(1.F - h * h)) / kPi;
    std::cout << "aperture ratio 1.25: round " << seen << " squeezed "
              << squeezed.pixel(column, 15)[0] << " expected " << narrower
              << '\n';
    require(near(squeezed.pixel(column, 15)[0], narrower, 0.02F),
            "the ratio squeezes the circle of confusion across the frame");
}

// The lens's shapes, sampled on a fine grid: a round aperture fills the
// unit disc; blades make a regular polygon with its corners on the unit
// circle, turned by the rotation; the ratio divides the width. Each is
// covered evenly: its second moment is the shape's.
void aperture_shapes() {
    using dcc::trace::sample_aperture;
    struct Moments {
        double x{}, y{}, xx{}, yy{};
        bool inside{true};
    };
    const auto measure = [](float blades, float rotation, float inv_ratio,
                            const auto &inside) {
        Moments m;
        constexpr int kN = 400;
        for (int i = 0; i < kN; ++i)
            for (int j = 0; j < kN; ++j) {
                const auto p =
                    sample_aperture(blades, rotation, inv_ratio,
                                    (static_cast<float>(i) + 0.5F) / kN,
                                    (static_cast<float>(j) + 0.5F) / kN);
                m.inside = m.inside && inside(p.x, p.y);
                m.x += p.x;
                m.y += p.y;
                m.xx += p.x * p.x;
                m.yy += p.y * p.y;
            }
        const double n = static_cast<double>(kN) * kN;
        m.x /= n;
        m.y /= n;
        m.xx /= n;
        m.yy /= n;
        return m;
    };
    const auto disc = measure(0.F, 0.F, 1.F, [](float x, float y) {
        return x * x + y * y <= 1.F + 1e-5F;
    });
    require(disc.inside, "a round aperture stays in the unit disc");
    require(std::abs(disc.x) < 2e-3 && std::abs(disc.y) < 2e-3 &&
                std::abs(disc.xx + disc.yy - 0.5) < 2e-3,
            "and covers it evenly");

    const float rotation = 0.3F, half = kPi / 5.F;
    const auto pentagon = measure(5.F, rotation, 1.F, [&](float x, float y) {
        for (int k = 0; k < 5; ++k) {
            const float a = rotation + 2.F * half * static_cast<float>(k);
            if (x * std::cos(a) + y * std::sin(a) > std::cos(half) + 1e-5F)
                return false;
        }
        return true;
    });
    require(pentagon.inside, "five blades make the turned pentagon");
    const double polygon_r2 = (1.0 + 2.0 * std::cos(half) * std::cos(half)) /
                              6.0; // a regular polygon's, circumradius 1
    require(std::abs(pentagon.x) < 2e-3 && std::abs(pentagon.y) < 2e-3 &&
                std::abs(pentagon.xx + pentagon.yy - polygon_r2) < 2e-3,
            "covered evenly");

    const auto squeezed = measure(0.F, 0.F, 0.5F, [](float x, float y) {
        return std::abs(x) <= 0.5F + 1e-5F && std::abs(y) <= 1.F + 1e-5F;
    });
    require(squeezed.inside && std::abs(squeezed.xx - 1.0 / 16.0) < 2e-3 &&
                std::abs(squeezed.yy - 0.25) < 2e-3,
            "a ratio of 2 halves the aperture's width");
}

// A focus object sets the distance along the view to its origin: an
// imported object's own, or the centre of what was made in the app.
void focus_objects() {
    dcc::PreviewScene scene;
    add_object(scene, quad(1.F, 2.F, -7.F, 0.5F));
    scene.objects.back().rest = {1, 0, 0, 0, 0, 1, 0,  0,
                                 0, 0, 1, 0, 3, 4, -2, 1};
    add_object(scene, quad(1.F, 2.F, -7.F, 0.5F));
    const auto origin = dcc::preview_object_origin(scene, 0, nullptr);
    require(origin.x == 3.F && origin.y == 4.F && origin.z == -2.F,
            "an imported object's origin is its rest translation");
    const auto made = dcc::preview_object_origin(scene, 1, nullptr);
    require(near(made.x, 1.F, 1e-6F) && near(made.y, 2.F, 1e-6F) &&
                near(made.z, -7.F, 1e-6F),
            "a made object's is its geometry's centre");
    const std::array<float, 16> moved{1, 0, 0, 0, 0, 1, 0, 0,
                                      0, 0, 1, 0, 0, 0, 3, 1};
    require(near(dcc::preview_object_origin(scene, 1, &moved).z, -4.F, 1e-6F),
            "and moves with the object");
    dcc::TraceCamera camera;
    camera.position = {0.F, 0.F, 1.F};
    camera.forward = {0.F, 0.F, -2.F};
    dcc::focus_trace_camera(camera, origin);
    require(near(camera.focus_distance, 3.F, 1e-6F),
            "the distance is along the view, not straight to the object");
    dcc::focus_trace_camera(camera, camera.position);
    require(near(camera.focus_distance, 3.F, 1e-6F),
            "an object at the camera leaves the focus alone");
}

// A white furnace (uniform environment, radiance 1) seen in a mirror-ish
// surface reflects its directional albedo: for a dielectric at normal
// incidence, Fresnel's ((n - 1) / (n + 1))^2.
Render furnace(const dcc::PreviewScene &scene, std::uint32_t samples,
               float fov = 0.2F) {
    auto input = input_for(scene);
    input.ambient = {1.F, 1.F, 1.F};
    auto camera = looking_down(5.F);
    camera.vertical_fov = fov;
    return render(input, camera, small_settings(), samples);
}

void transmission_reflects_by_fresnel() {
    for (const float ior : {1.5F, 2.F}) {
        dcc::PreviewScene scene;
        auto spec = quad(0, 0, 0, 4);
        spec.draw = material(0.F, 0.1F, 0.F); // black: no refraction seen
        spec.draw.bsdf.transmission = 1.F;
        spec.draw.bsdf.ior = ior;
        add_object(scene, spec);
        const float r = (ior - 1.F) / (ior + 1.F);
        const float seen = furnace(scene, 1024).center()[0];
        require(near(seen, r * r, r * r * 0.1F),
                "black glass reflects ((n - 1) / (n + 1))^2 at normal "
                "incidence");
    }
}

void glass_sphere_conserves_a_white_furnace() {
    dcc::PreviewScene scene;
    const auto ball = sphere(1.F, 48, 96);
    auto glass = material(1.F, 0.1F, 0.F);
    glass.bsdf.transmission = 1.F;
    add_object(scene, {ball.vertices, ball.indices, glass});
    auto input = input_for(scene);
    input.ambient = {1.F, 1.F, 1.F};
    auto camera = looking_down(6.F);
    camera.vertical_fov = 0.25F;
    auto settings = small_settings();
    settings.max_bounces = 32;
    const float seen = render(input, camera, settings, 1024).center()[0];
    require(seen > 0.9F && seen < 1.02F,
            "clear glass in a white furnace neither gains nor loses much");
    // Tinted glass colours what comes through it, once on the way in.
    glass.base_color = {coded(0.5F), 1.F, 1.F};
    dcc::PreviewScene tinted;
    add_object(tinted, {ball.vertices, ball.indices, glass});
    auto tinted_input = input_for(tinted);
    tinted_input.ambient = {1.F, 1.F, 1.F};
    const auto c = render(tinted_input, camera, settings, 1024).center();
    require(c[0] < c[1] * 0.7F && c[0] > c[1] * 0.4F,
            "the base colour tints transmission");
}

void emission_colour_times_strength() {
    dcc::PreviewScene scene;
    auto spec = quad(0, 0, 0, 4);
    spec.draw = material(0.F, 1.F, 0.F);
    spec.draw.bsdf.emission_color = {1.F, 0.5F, 0.F};
    spec.draw.bsdf.emission_strength = 3.F;
    add_object(scene, spec);
    const auto c =
        render(input_for(scene), looking_down(5.F), small_settings(), 2)
            .center();
    require(near(c[0], 3.F, 1e-3F) && near(c[1], 1.5F, 1e-3F) &&
                near(c[2], 0.F, 1e-4F),
            "emission is its colour times its strength");
}

// A painted strength map replaces the material's strength where painted
// (premultiplied: red is the strength over its range of 10, alpha how much
// is painted) and leaves it where not.
void painted_emission_strength() {
    const auto lit = [](const dcc::PreviewTexture *strength) {
        dcc::PreviewScene scene;
        auto spec = quad(0, 0, 0, 4);
        spec.draw = material(0.F, 1.F, 0.F);
        spec.draw.bsdf.emission_color = {1.F, 1.F, 1.F};
        spec.draw.bsdf.emission_strength = 3.F;
        add_object(scene, spec);
        dcc::TraceDrawMaps maps{0, {}};
        maps.maps[dcc::kTraceEmissionStrength] = strength;
        auto input = input_for(scene);
        input.overrides = {&maps, 1};
        return render(input, looking_down(5.F), small_settings(), 2)
            .center()[0];
    };
    const dcc::PreviewTexture painted{1, 1, {51, 0, 0, 255}};
    const dcc::PreviewTexture unpainted{1, 1, {0, 0, 0, 0}};
    require(near(lit(&painted), 2.F, 1e-2F),
            "a painted strength of 0.2 is 2 times the colour");
    require(near(lit(&unpainted), 3.F, 1e-3F),
            "unpainted, the material's own strength shows");
}

void alpha_clips_and_blends() {
    const auto emitter = [](dcc::AlphaMode mode, float alpha) {
        dcc::PreviewScene scene;
        auto spec = quad(0, 0, 0, 4);
        spec.draw = material(0.F, 1.F, 0.F);
        spec.draw.bsdf.emission_color = {1.F, 1.F, 1.F};
        spec.draw.bsdf.alpha = alpha;
        spec.draw.bsdf.alpha_mode = mode;
        add_object(scene, spec);
        return render(input_for(scene), looking_down(5.F), small_settings(),
                      2048)
            .center();
    };
    const auto clipped = emitter(dcc::AlphaMode::clip, 0.3F);
    require(clipped[0] == 0.F && clipped[3] == 0.F,
            "below its cutoff a clipped surface is not there");
    const auto kept = emitter(dcc::AlphaMode::clip, 0.7F);
    require(near(kept[0], 1.F, 1e-4F) && kept[3] == 1.F,
            "above it, it is all there");
    const auto blended = emitter(dcc::AlphaMode::blend, 0.25F);
    require(near(blended[0], 0.25F, 0.03F) && near(blended[3], 0.25F, 0.03F),
            "a blended surface covers its alpha");
    const auto opaque = emitter(dcc::AlphaMode::opaque, 0.25F);
    require(near(opaque[0], 1.F, 1e-4F), "an opaque surface ignores alpha");

    // Shadow rays look through it too.
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    auto leaf = quad(0, 0, 1, 1);
    leaf.draw = material(0.5F, 1.F, 0.F);
    leaf.draw.bsdf.alpha = 0.F;
    leaf.draw.bsdf.alpha_mode = dcc::AlphaMode::clip;
    add_object(scene, leaf);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto r =
        render(input_for(scene), looking_down(5.F), small_settings(), 4);
    const float expected = normal_incidence_reflectance(0.5F, 1.F) * kPi;
    require(near(r.center()[0], expected, 1e-3F),
            "a clipped-away surface casts no shadow");
}

void coat_sheen_and_specular_level() {
    const auto black_plane = [](auto edit) {
        dcc::PreviewScene scene;
        auto spec = quad(0, 0, 0, 4);
        spec.draw = material(0.F, 0.2F, 0.F);
        edit(spec.draw.bsdf);
        add_object(scene, spec);
        return furnace(scene, 512).center()[0];
    };
    const float bare = black_plane([](dcc::BsdfInputs &) {});
    require(near(bare, 0.04F, 0.006F), "IOR 1.5 at level 0.5 is F0 0.04");
    const float none =
        black_plane([](dcc::BsdfInputs &b) { b.specular_level = 0.F; });
    require(none < 1e-4F, "specular level 0 reflects nothing");
    const float coated = black_plane([](dcc::BsdfInputs &b) { b.coat = 1.F; });
    require(near(coated, 0.04F * 0.96F + 0.04F, 0.01F),
            "a coat adds its reflection and takes it from the base");
    const float sheen = black_plane([](dcc::BsdfInputs &b) { b.sheen = 1.F; });
    require(sheen > bare + 0.01F && sheen < 0.5F,
            "sheen adds a bounded rim of light");
}

void uniform_environment_lights_a_sphere() {
    dcc::PreviewScene scene;
    const auto ball = sphere(1.F, 48, 96);
    add_object(scene, {ball.vertices, ball.indices, material(0.5F, 1.F, 0.F)});
    auto input = input_for(scene);
    input.ambient = {1.F, 1.F, 1.F};
    auto settings = small_settings();
    auto camera = looking_down(6.F);
    camera.vertical_fov = 0.6F;
    const auto r = render(input, camera, settings, 256);
    const float c = r.center()[0];
    require(c > 0.45F && c < 0.6F,
            "a grey sphere in a white furnace reflects about its albedo");
    require(r.pixel(0, 0)[3] == 0.F, "a missed pixel is transparent");
    settings.show_environment = true;
    const auto shown = render(input, camera, settings, 4);
    require(near(shown.pixel(0, 0)[0], 1.F, 1e-4F) &&
                shown.pixel(0, 0)[3] == 1.F,
            "a visible environment is seen by missed camera rays");
}

void smooth_metal_mirrors_the_environment() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(1.F, 0.045F, 1.F)});
    auto input = input_for(scene);
    input.ambient = {0.5F, 0.5F, 0.5F};
    const auto r = render(input, looking_down(5.F), small_settings(), 64);
    require(near(r.center()[0], 0.5F, 0.03F),
            "a smooth white metal reflects the environment unchanged");
}

// A world whose Light Path tells camera rays from the light: missed
// camera rays see the background, everything they bounce off the
// environment -- on the CPU, and in what the GPU tracers are given.
void camera_rays_see_the_background() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 1).vertices, quad(0, 0, 0, 1).indices,
                       material(1.F, 0.045F, 1.F)});
    auto input = input_for(scene);
    const auto uniform = [](Vec3 c) {
        dcc::TraceEnvironment env{8, 4, {}};
        for (int i = 0; i < 32; ++i)
            env.rgb.insert(env.rgb.end(), {c.x, c.y, c.z});
        return env;
    };
    input.environment = uniform({1.F, 0.F, 0.F});
    input.background = uniform({0.F, 0.F, 1.F});
    auto settings = small_settings();
    settings.show_environment = true;
    auto camera = looking_down(5.F);
    camera.vertical_fov = 1.2F;
    const auto r = render(input, camera, settings, 32);
    require(near(r.pixel(0, 0)[2], 1.F, 1e-3F) &&
                near(r.pixel(0, 0)[0], 0.F, 1e-3F),
            "a missed camera ray sees the background");
    require(r.center()[0] > 0.9F && r.center()[2] < 0.05F,
            "a mirror reflects the environment, not the background");
    const auto scene_built = dcc::build_trace_scene(input);
    const auto pack = dcc::trace::pack_gpu_scene(*scene_built);
    require(pack.env_background && pack.environment.size() == 2 * 32 * 4,
            "the GPU tracers get the background after the environment");
    input.background = uniform({0.F, 0.F, 1.F});
    input.background.width = 4;
    input.background.rgb.resize(4 * 4 * 3);
    bool refused = false;
    try {
        (void)dcc::build_trace_scene(input);
    } catch (const std::invalid_argument &) {
        refused = true;
    }
    require(refused, "a background of another size is refused");
}

void environment_sampling_is_a_valid_density() {
    dcc::TraceEnvironment env{16, 8, {}};
    env.rgb.resize(16 * 8 * 3);
    for (std::size_t i = 0; i < env.rgb.size(); ++i)
        env.rgb[i] = 0.1F + static_cast<float>((i * 37) % 11) * 0.25F;
    const auto sampler = dcc::trace::build_environment_sampler(env, {});
    dcc::trace::Rng rng(7);
    double inverse_pdf = 0.0;
    double brightest = 0.0, dimmest = 0.0;
    std::size_t bright_hits = 0, dim_hits = 0;
    constexpr int kSamples = 200000;
    for (int i = 0; i < kSamples; ++i) {
        const auto s =
            dcc::trace::sample_environment(sampler, rng.next(), rng.next());
        require(s.pdf > 0.F, "a sampled direction has positive density");
        require(std::abs(dcc::trace::environment_pdf(sampler, s.dir) -
                         s.pdf) <= s.pdf * 0.05F + 1e-3F,
                "the sampled density matches the looked-up density");
        inverse_pdf += 1.0 / s.pdf;
        const float r = s.radiance.x;
        if (r > 2.F) {
            ++bright_hits;
            brightest += r;
        } else if (r < 0.5F) {
            ++dim_hits;
            dimmest += r;
        }
    }
    // Monte Carlo estimate of the sphere's solid angle, 4 pi.
    const double sphere = inverse_pdf / kSamples;
    require(std::abs(sphere - 4.0 * 3.14159265358979) < 0.05,
            "the environment density integrates to one over the sphere");
    require(bright_hits > dim_hits,
            "bright parts of the environment are sampled more often");
}

dcc::PreviewScene backlit_slab(dcc::PreviewTexture *subsurface) {
    dcc::PreviewScene scene;
    const auto slab = box({-2.F, -2.F, -0.05F}, {2.F, 2.F, 0.05F});
    add_object(scene, {slab.vertices, slab.indices, material(0.8F, 1.F, 0.F)});
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            5.F,
                            {},
                            {0.F, 0.F, 1.F}});
    if (subsurface != nullptr)
        *subsurface = {1, 1, {255, 255, 255, 255}};
    return scene;
}

void subsurface_transmits_light() {
    dcc::PreviewTexture full;
    auto scene = backlit_slab(&full);
    auto settings = small_settings();
    scene.draws[0].subsurface_radius = {0.2F, 0.2F, 0.2F};
    const auto opaque =
        render(input_for(scene), looking_down(5.F), settings, 64);
    require(opaque.center()[0] < 1e-4F,
            "without subsurface a back-lit slab is dark in front");
    const dcc::TraceDrawMaps maps{
        0, {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &full}};
    auto input = input_for(scene);
    input.overrides = {&maps, 1};
    const auto translucent = render(input, looking_down(5.F), settings, 64);
    require(translucent.center()[0] > 0.01F,
            "subsurface scattering carries light through a thin slab");
    // A material's own weight does the same with no map painted, as an
    // imported Principled BSDF's does; a zero scale shuts the walk's reach.
    scene.draws[0].subsurface = 1.F;
    const auto weighted =
        render(input_for(scene), looking_down(5.F), settings, 64);
    require(weighted.center()[0] > 0.01F,
            "a material's subsurface weight scatters without a map");
    settings.subsurface_scale = 0.01F;
    const auto shallow =
        render(input_for(scene), looking_down(5.F), settings, 64);
    require(shallow.center()[0] < weighted.center()[0] * 0.5F,
            "the subsurface scale shortens how far light travels inside");
    // A painted subsurface scale does the same per texel; unpainted, the
    // material's radius stands.
    settings.subsurface_scale = 1.F;
    const dcc::PreviewTexture short_scale{1, 1, {3, 0, 0, 255}};
    const dcc::PreviewTexture unpainted{1, 1, {0, 0, 0, 0}};
    const auto with_scale = [&](const dcc::PreviewTexture *scale) {
        dcc::TraceDrawMaps painted{0, {}};
        painted.maps[dcc::kTraceSubsurfaceScale] = scale;
        auto in = input_for(scene);
        in.overrides = {&painted, 1};
        return render(in, looking_down(5.F), settings, 64).center()[0];
    };
    require(with_scale(&short_scale) < weighted.center()[0] * 0.5F,
            "a painted subsurface scale shortens the walk");
    require(with_scale(&unpainted) > weighted.center()[0] * 0.7F,
            "an unpainted scale keeps the material's radius");
}

void light_collections_follow_render_visibility() {
    dcc::PreviewScene scene;
    scene.objects.resize(3);
    scene.objects[0].kind = dcc::PreviewNodeKind::collection;
    scene.objects[0].type = dcc::PreviewObjectType::empty;
    scene.objects[1].kind = dcc::PreviewNodeKind::collection;
    scene.objects[1].type = dcc::PreviewObjectType::empty;
    scene.objects[1].parent = 0;
    scene.objects[2].type = dcc::PreviewObjectType::light;
    scene.objects[2].parent = 1;
    scene.lights.resize(1);
    scene.lights[0].intensity = 0.5F;
    const auto count = [&] {
        return dcc::build_trace_scene(input_for(scene))->lights.size();
    };
    require(count() == 1, "a visible collection's light enters the trace");
    scene.objects[0].hide_viewport = true;
    require(count() == 1, "an eye toggle does not hide a render light");
    scene.objects[0].hide_render = true;
    require(count() == 0, "a collection's camera toggle hides its light");
    scene.objects[0].hide_render = false;
    require(count() == 1, "revealing a collection restores its light");
    const std::vector<std::uint8_t> deleted{1, 0, 0};
    auto input = input_for(scene);
    input.object_hidden = deleted;
    require(dcc::build_trace_scene(input)->lights.empty(),
            "a deleted collection cannot emit light through its children");
}

// A floor under an occluder, lit from straight above: what Indirect Only and
// Holdout do to the camera's view of the occluder, and not to its shadow.
void holdout_and_indirect_only() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 8).vertices, quad(0, 0, 0, 8).indices,
                       material(0.5F, 1.F, 0.F)});
    add_object(scene, {quad(0, 0, 2, 2).vertices, quad(0, 0, 2, 2).indices,
                       material(0.5F, 1.F, 0.F)});
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto at = [&] {
        return render(input_for(scene), looking_down(5.F), small_settings(), 8)
            .center();
    };
    const auto normal = at();
    require(normal[3] == 1.F && normal[0] > 0.2F,
            "the occluder is seen, lit, in the middle");
    scene.objects[1].indirect_only = true;
    const auto unseen = at();
    require(unseen[3] == 1.F, "under an Indirect Only object is the floor");
    require(unseen[0] < normal[0] * 0.3F,
            "and the floor keeps the object's shadow");
    scene.objects[1].indirect_only = false;
    scene.objects[1].holdout = true;
    const auto cut = at();
    require(cut[3] == 0.F, "a holdout leaves no coverage");
    require(cut[0] == 0.F && cut[1] == 0.F && cut[2] == 0.F, "and no colour");
    scene.objects[1].holdout = false;
    // Both reach down from a collection.
    dcc::PreviewObject holder;
    holder.kind = dcc::PreviewNodeKind::collection;
    holder.holdout = true;
    scene.objects.push_back(holder);
    scene.objects[1].parent = 2;
    require(at()[3] == 0.F, "a collection's holdout reaches what it holds");
    scene.objects[2].holdout = false;
    scene.objects[2].exclude = true;
    const auto excluded = at();
    require(excluded[3] == 1.F && excluded[0] > normal[0] * 0.8F,
            "an excluded collection's contents leave the render, shadow too");
}

// An Empty shows its collection at its own matrix, with the source excluded.
void collection_instances_render() {
    dcc::PreviewScene scene;
    dcc::PreviewObject source;
    source.name = "Source";
    source.kind = dcc::PreviewNodeKind::collection;
    source.exclude = true;
    scene.objects.push_back(source);
    add_object(scene, {quad(50, 0, 0, 2).vertices, quad(50, 0, 0, 2).indices,
                       material(0.5F, 1.F, 0.F)});
    scene.objects[1].parent = 0;
    dcc::PreviewObject empty;
    empty.name = "Instance";
    empty.type = dcc::PreviewObjectType::empty;
    scene.objects.push_back(empty);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto covered =
        [&](const std::vector<std::array<float, 16>> &models) {
            auto input = input_for(scene);
            input.object_models = models;
            return render(input, looking_down(5.F), small_settings(), 1)
                .center()[3];
        };
    const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                         0, 0, 1, 0, 0, 0, 0, 1};
    auto back = identity;
    back[12] = -50.F; // brings the source's quad under the camera
    const std::vector<std::array<float, 16>> models{identity, identity, back};
    require(covered(models) == 0.F,
            "without an instance the source stays out");
    scene.objects[2].instance_of = 0;
    require(covered(models) == 1.F,
            "the instance draws it at the Empty's matrix");
    scene.objects[2].hide_render = true;
    require(covered(models) == 0.F, "a hidden Empty shows nothing");
    scene.objects[2].hide_render = false;
    // A link keeps a mesh in the render when its first collection is excluded.
    scene.objects[2].instance_of = -1;
    dcc::PreviewObject other;
    other.name = "Other";
    other.kind = dcc::PreviewNodeKind::collection;
    scene.objects.push_back(other);
    scene.objects[1].collections = {3};
    const std::vector<std::array<float, 16>> moved{back, back, identity,
                                                   identity};
    require(covered(moved) == 1.F,
            "a linked mesh shows through its other route");
    scene.objects[3].exclude = true;
    require(covered(moved) == 0.F, "and hides when every route does");
    // An instance's light shines from the Empty's matrix.
    dcc::PreviewScene lit;
    add_object(lit, {quad(0, 0, 0, 8).vertices, quad(0, 0, 0, 8).indices,
                     material(0.5F, 1.F, 0.F)});
    dcc::PreviewObject holder;
    holder.name = "Lights";
    holder.kind = dcc::PreviewNodeKind::collection;
    holder.exclude = true;
    lit.objects.push_back(holder);
    dcc::PreviewObject lamp;
    lamp.name = "Lamp";
    lamp.type = dcc::PreviewObjectType::light;
    lamp.parent = 1;
    lit.objects.push_back(lamp);
    lit.lights.push_back({dcc::PreviewLightType::directional,
                          {1.F, 1.F, 1.F},
                          kPi,
                          {},
                          {0.F, 0.F, -1.F}});
    dcc::PreviewObject placed;
    placed.name = "Placed";
    placed.type = dcc::PreviewObjectType::empty;
    lit.objects.push_back(placed);
    const auto shade = [&] {
        return render(input_for(lit), looking_down(5.F), small_settings(), 4)
            .center()[0];
    };
    require(shade() == 0.F, "an excluded light does not shine");
    lit.objects[3].instance_of = 1;
    require(shade() > 0.1F, "an instance of it does");
}

void hidden_and_moved_objects() {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    const std::vector<std::uint8_t> hidden{1};
    auto input = input_for(scene);
    input.object_hidden = hidden;
    require(
        render(input, looking_down(5.F), small_settings(), 1).center()[3] ==
            0.F,
        "a hidden object is not rendered");
    scene.objects[0].hide_render = true;
    require(render(input_for(scene), looking_down(5.F), small_settings(), 1)
                    .center()[3] == 0.F,
            "hide_render keeps an object out of the render");
    scene.objects[0].hide_render = false;
    const std::vector<std::array<float, 16>> moved{
        {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 50, 0, 0, 1}};
    auto shifted = input_for(scene);
    shifted.object_models = moved;
    require(
        render(shifted, looking_down(5.F), small_settings(), 1).center()[3] ==
            0.F,
        "object matrices move geometry");
}

void passes_are_deterministic_and_cancellable() {
    dcc::PreviewScene scene;
    const auto ball = sphere(1.F, 16, 32);
    add_object(scene,
               {ball.vertices, ball.indices, material(0.5F, 0.3F, 0.F)});
    auto input = input_for(scene);
    input.ambient = {0.3F, 0.4F, 0.5F};
    const auto a = render(input, looking_down(6.F), small_settings(), 3);
    const auto b = render(input, looking_down(6.F), small_settings(), 3);
    require(a.film.rgba == b.film.rgba, "the same passes give the same film");
    const auto traced = dcc::build_trace_scene(input);
    auto film = dcc::make_trace_film(9, 9);
    const std::atomic<bool> cancel{true};
    require(!dcc::trace_sample_pass(*traced, looking_down(6.F),
                                    small_settings(), film, &cancel),
            "a cancelled pass reports it");
    require(film.samples == 0 && film.rgba == std::vector<float>(9 * 9 * 4),
            "a cancelled pass leaves the film untouched");
    auto wrong = dcc::make_trace_film(3, 3);
    bool threw = false;
    try {
        (void)dcc::trace_sample_pass(*traced, looking_down(6.F),
                                     small_settings(), wrong);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    require(threw, "a film of the wrong size is rejected");
}

void winding_does_not_flatten_smooth_normals() {
    // Clockwise seen from +z, so the face normal points away from the
    // camera, while the vertex normals lean toward +x and face the camera.
    dcc::PreviewScene scene;
    MeshSpec spec = quad(0, 0, 0, 1);
    spec.indices = {0, 2, 1, 0, 3, 2};
    const Vec3 tilted{0.6F, 0.F, 0.8F};
    for (auto &v : spec.vertices)
        v.normal = tilted;
    spec.draw = material(0.5F, 1.F, 0.F);
    add_object(scene, spec);
    const auto traced = dcc::build_trace_scene(input_for(scene));
    const dcc::trace::Ray ray{{0.1F, 0.1F, 5.F}, {0.F, 0.F, -1.F}};
    const auto hit = dcc::trace::intersect(traced->bvh, ray);
    require(hit.valid(), "the camera ray hits the quad");
    const auto p =
        dcc::trace::resolve_surface(*traced, ray, hit, small_settings());
    require(near(p.geometric_normal.z, 1.F, 1e-5F),
            "the geometric normal faces the ray");
    require(near(p.normal.x, 0.6F, 1e-4F) && near(p.normal.z, 0.8F, 1e-4F),
            "the interpolated normal survives a winding that disagrees");
}

void tone_maps_are_monotonic_and_bounded() {
    using dcc::TraceToneMap;
    const float half =
        dcc::trace_tone_map({0.5F, 0.5F, 0.5F}, TraceToneMap::standard).x;
    require(near(half, std::pow(0.5F, 1.F / 2.2F), 1e-5F),
            "the standard view is the viewport's gamma 2.2");
    for (const auto map : {TraceToneMap::filmic, TraceToneMap::agx}) {
        float last = -1.F;
        for (float v = 0.001F; v < 200.F; v *= 1.3F) {
            const float shown = dcc::trace_tone_map({v, v, v}, map).y;
            require(shown >= last - 1e-5F && shown >= 0.F && shown <= 1.F,
                    "a tone map is monotonic and stays in range");
            last = shown;
        }
        require(dcc::trace_tone_map({2.F, 2.F, 2.F}, map).x < 0.99F,
                "a filmic tone map does not clip twice the white point");
        require(dcc::trace_tone_map({0.F, 0.F, 0.F}, map).x < 0.02F,
                "black stays black");
    }
}

void exposure_is_in_stops() {
    auto film = dcc::make_trace_film(1, 1);
    film.rgba = {0.1F, 0.1F, 0.1F, 1.F};
    film.samples = 1;
    dcc::TraceDisplay display;
    display.exposure = 1.F;
    const auto pixel = dcc::resolve_trace_film(film, {}, display);
    const auto expected = static_cast<std::uint8_t>(
        std::lround(std::pow(0.2F, 1.F / 2.2F) * 255.F));
    require(pixel[0] == expected, "one stop of exposure doubles the light");
}

double rms_error(const std::vector<float> &a, const std::vector<float> &b,
                 const dcc::TraceFilm &reference) {
    double sum = 0.0;
    std::size_t count = 0;
    const float inv = 1.F / static_cast<float>(reference.samples);
    for (std::size_t i = 0; i * 4 < a.size(); ++i) {
        if (reference.rgba[i * 4 + 3] * inv < 0.999F)
            continue;
        for (std::size_t k = 0; k < 3; ++k) {
            const double d = a[i * 4 + k] - b[i * 4 + k];
            sum += d * d;
        }
        ++count;
    }
    return std::sqrt(sum /
                     static_cast<double>(std::max<std::size_t>(count, 1)));
}

void denoiser_reduces_error_and_keeps_clean_images() {
    dcc::PreviewScene scene;
    const auto ball = sphere(1.F, 32, 64);
    add_object(scene,
               {ball.vertices, ball.indices, material(0.5F, 0.4F, 0.F)});
    add_object(scene, {quad(0, 0, -1, 3).vertices, quad(0, 0, -1, 3).indices,
                       material(0.7F, 1.F, 0.F)});
    auto input = input_for(scene);
    dcc::TraceEnvironment env{8, 4, std::vector<float>(8 * 4 * 3, 0.2F)};
    for (std::size_t i = 0; i < 8 * 3; ++i)
        env.rgb[i] = 4.F; // a bright band overhead: plenty of noise
    input.environment = env;
    auto settings = small_settings();
    settings.width = 48;
    settings.height = 48;
    auto camera = looking_down(6.F);
    camera.vertical_fov = 0.7F;
    const auto noisy = render(input, camera, settings, 2);
    const auto reference = render(input, camera, settings, 512);
    const auto truth = dcc::denoise_trace_film(reference.film, 0.F);
    std::vector<float> raw(noisy.film.rgba.size());
    for (std::size_t i = 0; i < raw.size(); ++i)
        raw[i] = noisy.film.rgba[i] / static_cast<float>(noisy.film.samples);
    const auto denoised = dcc::denoise_trace_film(noisy.film, 1.F);
    const double before = rms_error(raw, truth, reference.film);
    const double after = rms_error(denoised, truth, reference.film);
    std::cout << "denoise rms " << before << " -> " << after << '\n';
    require(after < before * 0.6,
            "denoising a 2-sample image moves it toward the converged one");
    if (dcc::trace_oidn_available()) {
        const auto oidn = dcc::denoise_trace_film_oidn(noisy.film);
        require(oidn.has_value(), "an available OpenImageDenoise denoises");
        const double through_oidn = rms_error(*oidn, truth, reference.film);
        std::cout << "oidn rms " << before << " -> " << through_oidn << '\n';
        require(through_oidn < before * 0.6,
                "OpenImageDenoise moves a 2-sample image toward the "
                "converged one");
    } else {
        std::cout << "OpenImageDenoise unavailable; its check skipped\n";
    }

    dcc::PreviewScene plane;
    add_object(plane, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    plane.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            kPi,
                            {},
                            {0.F, 0.F, -1.F}});
    const auto clean =
        render(input_for(plane), looking_down(5.F), small_settings(), 4);
    const auto kept = dcc::denoise_trace_film(clean.film, 1.F);
    const float inv = 1.F / static_cast<float>(clean.film.samples);
    for (std::size_t i = 0; i < kept.size(); ++i)
        require(near(kept[i], clean.film.rgba[i] * inv, 1e-4F),
                "a noise-free image passes through the denoiser unchanged");
}

void invalid_input_is_rejected() {
    bool threw = false;
    try {
        (void)dcc::build_trace_scene(dcc::TraceSceneInput{});
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    require(threw, "a missing scene is rejected");
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 1).vertices, quad(0, 0, 0, 1).indices,
                       material(0.5F, 1.F, 0.F)});
    scene.indices[0] = 99;
    threw = false;
    try {
        (void)dcc::build_trace_scene(input_for(scene));
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    require(threw, "an out-of-range vertex index is rejected");
}

// Textures past the GPU's texel budget are halved, largest first, and a
// halved texel is the mean of the four it replaces.
void gpu_textures_fit_the_budget() {
    dcc::TraceScene scene;
    dcc::trace::Texture big{4, 4, std::vector<std::uint8_t>(64, 100)};
    big.rgba[0] = 0; // the top-left 2x2 averages to (0 + 3 * 100) / 4
    scene.textures = {big, {2, 2, std::vector<std::uint8_t>(16, 50)}};
    const auto whole = dcc::trace::pack_gpu_scene(scene);
    require(!whole.textures_reduced && whole.texels.size() == 80,
            "textures under the budget are packed whole");
    const auto cut = dcc::trace::pack_gpu_scene(scene, 8);
    require(cut.textures_reduced && cut.texels.size() == 32,
            "the largest texture is halved to fit");
    require(cut.texture_table[1] == 2 && cut.texture_table[2] == 2 &&
                cut.texture_table[4] == 4 && cut.texels[0] == 75,
            "a halved texture keeps its place and averages its texels");
}

} // namespace

// The passes come straight from the film's sums: half a pixel's samples hit
// at distance 4 with albedo (0.5, 0.25, 1) and normal +z, the other half
// missed, so coverage is 0.5 and each pass shows its hit's own value.
void film_passes_average_the_hits() {
    auto film = dcc::make_trace_film(2, 1);
    film.samples = 4;
    // Pixel 0: two hits of four. Pixel 1: four hits at distance 2.
    film.rgba = {2.F, 2.F, 2.F, 2.F, 4.F, 0.F, 0.F, 4.F};
    film.features.assign(2 * dcc::kTraceFeatureCount, 0.F);
    const float hit0[] = {1.F, 0.5F, 2.F, 0.F, 0.F, 2.F, 8.F, 0.F};
    const float hit1[] = {4.F, 4.F, 4.F, 4.F, 0.F, 0.F, 8.F, 0.F};
    std::copy(std::begin(hit0), std::end(hit0), film.features.begin());
    std::copy(std::begin(hit1), std::end(hit1),
              film.features.begin() + dcc::kTraceFeatureCount);
    const auto passes = dcc::trace_film_passes(film, {});
    require(near(passes.combined[0], 0.5F, 1e-6F) &&
                near(passes.combined[3], 0.5F, 1e-6F),
            "combined is the film's average");
    require(near(passes.albedo[0] / passes.albedo[3], 0.5F, 1e-6F) &&
                near(passes.albedo[1] / passes.albedo[3], 0.25F, 1e-6F) &&
                near(passes.albedo[2] / passes.albedo[3], 1.F, 1e-6F),
            "albedo is the hits' own colour");
    require(near(passes.normal[2] / passes.normal[3], 1.F, 1e-6F),
            "the normal is the hits' own");
    require(near(passes.depth[0] / passes.depth[3], 4.F, 1e-6F) &&
                near(passes.depth[4] / passes.depth[7], 2.F, 1e-6F),
            "depth is the mean distance of the hits");
    // Depth shows the nearest covered pixel white, the farthest black, each
    // laid over the background by its coverage.
    const auto shown = dcc::show_trace_pass(passes, dcc::TracePass::depth,
                                            {0.F, 0.F, 0.F}, {});
    require(shown[4] == 255 && shown[0] == 0, "depth runs near to far");
    const auto normal = dcc::show_trace_pass(passes, dcc::TracePass::normal,
                                             {0.F, 0.F, 0.F}, {});
    require(normal[4] == 255 && normal[5] == 128,
            "normals map -1..1 onto 0..255");
}

namespace {

dcc::TraceFilm render_with_passes(const dcc::TraceSceneInput &input,
                                  const dcc::TraceCamera &camera,
                                  const dcc::TraceSettings &settings,
                                  std::uint32_t samples) {
    const auto scene = dcc::build_trace_scene(input);
    auto film = dcc::make_trace_film(settings.width, settings.height, true);
    for (std::uint32_t i = 0; i < samples; ++i)
        require(dcc::trace_sample_pass(*scene, camera, settings, film),
                "an uncancelled pass completed");
    return film;
}

// A floor, a coated metal-ish box on it and an emissive tile, lit by a sun
// and a uniform sky.
dcc::PreviewScene passes_scene() {
    dcc::PreviewScene scene;
    scene.materials.push_back({});
    auto floor = quad(0, 0, 0, 4);
    floor.draw = material(0.5F, 0.6F, 0.F);
    add_object(scene, floor);
    auto block = box({-0.5F, -0.5F, 0.F}, {0.5F, 0.5F, 1.F});
    block.draw = material(0.7F, 0.3F, 0.4F);
    block.draw.bsdf.coat = 0.5F;
    block.draw.material = 0;
    add_object(scene, block);
    auto tile = quad(1.5F, 1.5F, 0.01F, 0.3F);
    tile.draw = material(0.2F, 0.8F, 0.F);
    tile.draw.bsdf.emission_color = {1.F, 0.5F, 0.25F};
    tile.draw.bsdf.emission_strength = 3.F;
    add_object(scene, tile);
    const float s = std::sqrt(0.5F);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            2.F,
                            {},
                            {-s, 0.F, -s}});
    return scene;
}

dcc::TraceSceneInput sky_input(const dcc::PreviewScene &scene) {
    auto input = input_for(scene);
    input.environment = {8, 4, std::vector<float>(8 * 4 * 3, 0.5F)};
    return input;
}

} // namespace

// Cycles' recombination holds exactly: emission plus each light pass, direct
// and indirect, times its colour is the image.
void blender_passes_recombine_into_the_image() {
    const auto scene = passes_scene();
    auto settings = small_settings();
    settings.width = 16;
    settings.height = 16;
    auto camera = looking_down(9.F);
    camera.vertical_fov = 0.6F;
    const auto film =
        render_with_passes(sky_input(scene), camera, settings, 8);
    const auto p = dcc::trace_film_passes(film, {});
    require(p.diffuse_direct.size() == p.combined.size() &&
                p.material_index.size() == p.combined.size(),
            "a film with aovs gives every pass");
    float worst = 0.F, diffuse = 0.F, glossy = 0.F, indirect = 0.F,
          emission = 0.F;
    for (std::size_t i = 0; i < p.combined.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c) {
            const float sum =
                p.emission[i + c] +
                (p.diffuse_direct[i + c] + p.diffuse_indirect[i + c]) *
                    p.diffuse_color[i + c] +
                (p.glossy_direct[i + c] + p.glossy_indirect[i + c]) *
                    p.glossy_color[i + c];
            worst = std::max(worst, std::abs(sum - p.combined[i + c]) /
                                        std::max(p.combined[i + c], 1.F));
            diffuse += p.diffuse_direct[i + c];
            glossy += p.glossy_direct[i + c];
            indirect += p.diffuse_indirect[i + c] + p.glossy_indirect[i + c];
            emission += p.emission[i + c];
        }
    require(worst < 1e-4F, "the passes add up to the image");
    require(diffuse > 0.F && glossy > 0.F && indirect > 0.F && emission > 0.F,
            "every kind of light lands in its pass");
}

void index_ao_and_mist_passes() {
    const auto scene = passes_scene();
    auto settings = small_settings();
    settings.width = 16;
    settings.height = 16;
    auto camera = looking_down(9.F);
    camera.vertical_fov = 0.6F;
    auto film = render_with_passes(sky_input(scene), camera, settings, 4);
    dcc::TraceDisplay display;
    display.mist_start = 0.F;
    display.mist_depth = 16.F;
    auto p = dcc::trace_film_passes(film, display);
    const std::size_t centre = (8 * 16 + 8) * 4, corner = 0;
    require(p.object_index[centre] == 2.F && p.object_index[corner] == 1.F,
            "the object index is the object's place plus one");
    require(p.material_index[centre] == 1.F && p.material_index[corner] == 0.F,
            "the material index is the datablock's place plus one");
    // The box top is 8 from the camera: (8 / 16)^2.
    require(near(p.mist[centre], 0.25F, 0.01F), "mist is quadratic");
    require(near(p.ao[centre], 1.F, 1e-6F), "the box top is open sky");

    // Inside a closed box, AO sees the walls only within its distance.
    dcc::PreviewScene room;
    const auto shell = box({-2.F, -2.F, -1.F}, {2.F, 2.F, 3.F});
    add_object(room, {shell.vertices, shell.indices, material(0.5F, 1.F, 0)});
    settings.ao_distance = 10.F;
    film = render_with_passes(input_for(room), looking_down(2.F), settings, 4);
    p = dcc::trace_film_passes(film, {});
    require(near(p.ao[centre], 0.F, 1e-6F), "a closed room occludes");
    settings.ao_distance = 0.5F;
    film = render_with_passes(input_for(room), looking_down(2.F), settings, 4);
    p = dcc::trace_film_passes(film, {});
    require(near(p.ao[centre], 1.F, 1e-6F),
            "nothing occludes beyond the AO distance");
}

// The passes are extra sums: a film with them traces the same image.
void passes_leave_the_image_alone() {
    const auto scene = passes_scene();
    const auto input = sky_input(scene);
    const auto settings = small_settings();
    const auto traced = dcc::build_trace_scene(input);
    auto plain = dcc::make_trace_film(settings.width, settings.height);
    auto with = dcc::make_trace_film(settings.width, settings.height, true);
    for (int i = 0; i < 3; ++i) {
        (void)dcc::trace_sample_pass(*traced, looking_down(9.F), settings,
                                     plain);
        (void)dcc::trace_sample_pass(*traced, looking_down(9.F), settings,
                                     with);
    }
    require(plain.rgba == with.rgba && plain.features == with.features,
            "passes change nothing in the image");
}

namespace {

dcc::PreviewLight light_of(dcc::PreviewLightType type, float power, Vec3 at) {
    dcc::PreviewLight light;
    light.type = type;
    light.intensity = power;
    light.position = at;
    light.direction = {0.F, 0.F, -1.F};
    return light;
}

dcc::PreviewScene lit_floor(const dcc::PreviewLight &light) {
    dcc::PreviewScene scene;
    add_object(scene, {quad(0, 0, 0, 4).vertices, quad(0, 0, 0, 4).indices,
                       material(0.5F, 1.F, 0.F)});
    scene.lights.push_back(light);
    return scene;
}

} // namespace

// A disk light straight above: Blender's power over pi A is its radiance,
// so the irradiance under it is P / (pi (h^2 + R^2)). The BSDF's rays find
// the disk too, and MIS must count each sample once.
void disk_light_irradiance() {
    auto disk = light_of(dcc::PreviewLightType::area, 100.F, {0.F, 0.F, 3.F});
    disk.shape = dcc::AreaShape::disk;
    disk.size = 1.F;
    auto settings = small_settings();
    // The panel faces down, away from the camera above it, and lights do
    // not block rays: the camera sees the floor through its back.
    const auto r =
        render(input_for(lit_floor(disk)), looking_down(5.F), settings, 256);
    const float irradiance = 100.F / (kPi * (9.F + 0.25F));
    const float expected =
        normal_incidence_reflectance(0.5F, 1.F) * irradiance;
    require(near(r.center()[1], expected, expected * 0.03F),
            "a disk light gives P / (pi (h^2 + R^2)) under it");
    // With the diffuse budget spent, the BSDF's diffuse rays no longer find
    // the disk; the light sample must take their share, not lose it.
    settings.diffuse_bounces = 0;
    const auto spent =
        render(input_for(lit_floor(disk)), looking_down(5.F), settings, 256);
    require(near(spent.center()[1], expected, expected * 0.03F),
            "a spent diffuse budget leaves direct light whole");
}

// A square panel close over a floor, so near that it fills a wide solid
// angle and is drawn over it (Urena's spherical rectangles): under its
// centre the irradiance is P times four corner form factors, and MIS with
// the BSDF's rays, or a spent diffuse budget, must not change it.
void rectangle_light_irradiance() {
    auto panel = light_of(dcc::PreviewLightType::area, 40.F, {0.F, 0.F, 1.F});
    panel.shape = dcc::AreaShape::square;
    panel.size = 2.F;
    const float x = 1.F / std::sqrt(2.F);
    const float corner = 2.F * x * std::atan(x) / (2.F * kPi);
    // Radiance P / (pi A) over four corner form factors: E = P corner.
    const float expected =
        normal_incidence_reflectance(0.5F, 1.F) * 40.F * corner;
    auto settings = small_settings();
    const auto r =
        render(input_for(lit_floor(panel)), looking_down(5.F), settings, 256);
    std::cout << "rectangle light: expected " << expected << " got "
              << r.center()[1] << '\n';
    require(near(r.center()[1], expected, expected * 0.03F),
            "a near rectangle gives its form factors' irradiance");
    settings.diffuse_bounces = 0;
    const auto spent =
        render(input_for(lit_floor(panel)), looking_down(5.F), settings, 256);
    require(near(spent.center()[1], expected, expected * 0.03F),
            "drawn over its solid angle, a spent budget leaves it whole");
}

// The emissive square of the next test with each of Blender's Emission
// Sampling choices: they change which faces light samples aim at, never the
// image. Aimed at the face away from the floor, samples find nothing and
// the BSDF's rays carry the light; Auto skips emission of 0.5 or less.
void emission_sampling_choices() {
    const auto make = [](dcc::EmissionSampling mode, float strength) {
        dcc::PreviewScene scene;
        auto floor = quad(0, 0, 0, 4);
        floor.draw = material(0.5F, 1.F, 0.F);
        floor.draw.bsdf.specular_level = 0.F;
        add_object(scene, floor);
        auto lamp = quad(0, 0, 1.F, 1.F);
        lamp.draw = material(0.F, 1.F, 0.F);
        lamp.draw.bsdf.emission_color = {1.F, 1.F, 1.F};
        lamp.draw.bsdf.emission_strength = strength;
        lamp.draw.bsdf.emission_sampling = mode;
        add_object(scene, lamp);
        scene.objects[1].ray_visibility &= ~dcc::kRayCamera;
        return scene;
    };
    using Mode = dcc::EmissionSampling;
    const auto emitters = [&](Mode mode, float strength) {
        const auto scene = make(mode, strength);
        return dcc::build_trace_scene(input_for(scene))->emitters.size();
    };
    require(emitters(Mode::none, 2.F) == 0 &&
                emitters(Mode::front, 2.F) == 2 &&
                emitters(Mode::automatic, 2.F) == 2 &&
                emitters(Mode::automatic, 0.5F) == 0 &&
                emitters(Mode::both, 0.25F) == 2,
            "None and a dim Auto sample nothing; the rest sample the lamp");
    const float x = 1.F / std::sqrt(2.F);
    const float corner = 2.F * x * std::atan(x) / (2.F * kPi);
    const float expected = 2.F * 0.5F * 4.F * corner;
    auto settings = small_settings();
    settings.max_bounces = 1;
    const auto camera = looking_down(5.F);
    const auto centre = [&](Mode mode, std::uint32_t samples) {
        const auto scene = make(mode, 2.F);
        return render(input_for(scene), camera, settings, samples);
    };
    for (const auto &[mode, samples, name] :
         {std::tuple{Mode::both, 512U, "Both"},
          std::tuple{Mode::front, 4096U, "Front"},
          std::tuple{Mode::back, 4096U, "Back"},
          std::tuple{Mode::none, 4096U, "None"}}) {
        const float got = centre(mode, samples).center()[1];
        std::cout << "emission sampling " << name << ": " << got
                  << " expected " << expected << '\n';
        require(near(got, expected, expected * 0.05F),
                "every emission sampling choice converges to the same light");
    }
    const auto noise = [&](Mode mode) {
        const auto r = centre(mode, 1);
        double sum = 0.0;
        for (std::uint32_t y = 0; y < settings.height; ++y)
            for (std::uint32_t px = 1; px < settings.width; ++px) {
                const double d = r.pixel(px, y)[1] - r.pixel(px - 1, y)[1];
                sum += d * d;
            }
        return std::sqrt(sum);
    };
    const double front = noise(Mode::front), back = noise(Mode::back),
                 both = noise(Mode::both);
    std::cout << "emission sampling noise: front " << front << " back " << back
              << " both " << both << '\n';
    require(std::min(front, back) < 0.5 * std::max(front, back),
            "only the face toward the floor cuts its noise");
}

// A floor under a camera-hidden emissive square: the analytic irradiance
// from a parallel square (four corner rectangles' form factors), reached by
// emission sampling at zero bounces, by the BSDF alone, and by both with
// MIS; sampling the emitter must not bias the image and must cut its noise.
void emissive_meshes_are_sampled_as_lights() {
    dcc::PreviewScene scene;
    auto floor = quad(0, 0, 0, 4);
    floor.draw = material(0.5F, 1.F, 0.F);
    floor.draw.bsdf.specular_level = 0.F;
    add_object(scene, floor);
    auto lamp = quad(0, 0, 1.F, 1.F);
    lamp.draw = material(0.F, 1.F, 0.F);
    lamp.draw.bsdf.emission_color = {1.F, 1.F, 1.F};
    lamp.draw.bsdf.emission_strength = 2.F;
    add_object(scene, lamp);
    scene.objects[1].ray_visibility &= ~dcc::kRayCamera;
    const float x = 1.F / std::sqrt(2.F);
    const float corner = 2.F * x * std::atan(x) / (2.F * kPi);
    const float expected = 2.F * 0.5F * 4.F * corner; // L albedo F
    auto settings = small_settings();
    const auto camera = looking_down(5.F);
    const auto centre = [&](bool sampled, std::uint32_t bounces,
                            std::uint32_t samples) {
        auto s = settings;
        s.emission_sampling = sampled;
        s.max_bounces = bounces;
        return render(input_for(scene), camera, s, samples);
    };
    const float direct = centre(true, 0, 512).center()[1];
    const float mis = centre(true, 1, 512).center()[1];
    const float bsdf = centre(false, 1, 4096).center()[1];
    std::cout << "emissive square: expected " << expected << " sampled "
              << direct << " mis " << mis << " bsdf only " << bsdf << '\n';
    require(near(direct, expected, expected * 0.03F),
            "emission sampling gives the analytic irradiance");
    require(near(mis, expected, expected * 0.03F),
            "MIS counts each emitter sample once");
    require(near(bsdf, expected, expected * 0.05F),
            "the BSDF alone converges to the same light");
    auto spent = settings;
    spent.max_bounces = 4;
    spent.diffuse_bounces = 0;
    const float budget =
        render(input_for(scene), camera, spent, 512).center()[1];
    require(near(budget, expected, expected * 0.03F),
            "emission sampling is direct light, whatever the diffuse budget");
    require(dcc::build_trace_scene(input_for(scene))->emitters.size() == 2,
            "the square's two triangles are the emitters");
    // Neighbouring pixels see nearly the same light, so one sample's
    // differences between them are its noise.
    const auto noise = [&](bool sampled) {
        const auto r = centre(sampled, 1, 1);
        double sum = 0.0;
        for (std::uint32_t y = 0; y < settings.height; ++y)
            for (std::uint32_t px = 1; px < settings.width; ++px) {
                const double d = r.pixel(px, y)[1] - r.pixel(px - 1, y)[1];
                sum += d * d;
            }
        return std::sqrt(sum);
    };
    const double with = noise(true), without = noise(false);
    std::cout << "emissive square noise: sampled " << with << " bsdf only "
              << without << '\n';
    require(with < without * 0.5, "emission sampling cuts the noise");
}

// Shade Flat gives each triangle its face normal at every corner, on the
// side the mesh's own normals face; Smooth keeps the vertex normals.
void flat_shading_uses_face_normals() {
    using namespace dcc::trace;
    dcc::PreviewScene scene;
    auto ball = sphere(1.F, 8, 12);
    ball.draw = material(0.5F, 0.5F, 0.F);
    add_object(scene, ball);
    const auto smooth = dcc::build_trace_scene(input_for(scene));
    scene.objects[0].flat_shading = true;
    const auto flat = dcc::build_trace_scene(input_for(scene));
    require(smooth->shading.size() == flat->shading.size(),
            "the same triangles either way");
    std::size_t differing = 0, faceted = 0;
    for (std::size_t t = 0; t < flat->shading.size(); ++t) {
        const auto &f = flat->shading[t].normal;
        const auto &s = smooth->shading[t].normal;
        if (length(s[0] - s[1]) > 1e-3F)
            ++differing;
        // The poles' triangles have no area, so no face normal: they keep
        // the vertex normals.
        if (length(f[0] - f[1]) > 1e-6F || length(f[0] - f[2]) > 1e-6F) {
            require(length(f[0] - s[0]) < 1e-6F,
                    "a triangle without a face normal keeps its own");
            continue;
        }
        ++faceted;
        require(std::abs(length(f[0]) - 1.F) < 1e-4F, "a unit normal");
        require(dot(f[0], s[0] + s[1] + s[2]) > 0.F,
                "the face normal points the mesh's way out");
    }
    require(faceted * 10 >= flat->shading.size() * 8,
            "nearly every triangle is faceted");
    require(differing > 0, "smooth corners keep their own normals");
}

// A box floating over a shadow-catcher floor, in a slanted sun.
dcc::PreviewScene catcher_scene() {
    dcc::PreviewScene scene;
    auto floor = quad(0, 0, 0, 3);
    floor.draw = material(0.8F, 1.F, 0.F);
    add_object(scene, floor);
    scene.objects[0].shadow_catcher = true;
    auto block = box({-0.4F, -0.3F, 0.3F}, {-0.2F, 0.3F, 0.4F});
    block.draw = material(0.5F, 0.6F, 0.F);
    add_object(scene, block);
    const float s = std::sqrt(0.5F);
    scene.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            3.F,
                            {},
                            {s, 0.F, -s}});
    return scene;
}

// A shadow catcher: the camera sees through it, keeping the shadow the box
// casts. With a transparent film the shadow is black with alpha and the lit
// floor is clear; with the background shown, the lit floor is the
// background and the shadow darkens it.
void shadow_catcher_keeps_only_shadows() {
    const auto scene = catcher_scene();
    auto settings = small_settings();
    settings.max_bounces = 2;
    const auto camera = looking_down(5.F);
    const auto clear = render(input_for(scene), camera, settings, 256);
    const auto shade = clear.pixel(4, 4), lit = clear.pixel(8, 4);
    // Pixel 1 spans x -0.39 to -0.28, inside the box's -0.4 to -0.2.
    const auto box_px = clear.pixel(1, 4);
    std::cout << "shadow catcher: shadow alpha " << shade[3] << " lit alpha "
              << lit[3] << " box alpha " << box_px[3] << '\n';
    require(shade[3] > 0.95F && shade[1] < 1e-3F,
            "the catcher's shadow is black with full alpha");
    require(lit[3] < 0.05F && lit[1] < 1e-3F,
            "the lit catcher is see-through");
    require(box_px[3] > 0.99F && box_px[1] > 0.01F,
            "the object over the catcher renders as usual");
    require(dcc::build_trace_scene(input_for(scene))->has_catcher,
            "the scene knows it has a catcher");

    auto sky = input_for(scene);
    sky.environment = {8, 4, std::vector<float>(8 * 4 * 3, 0.5F)};
    settings.show_environment = true;
    const auto shown = render(sky, camera, settings, 512);
    const auto open = shown.pixel(8, 4), dark = shown.pixel(4, 4);
    std::cout << "shadow catcher over the sky: lit " << open[1] << " shadow "
              << dark[1] << '\n';
    require(near(open[1], 0.5F, 0.03F) && open[3] > 0.99F,
            "the lit catcher shows the background");
    require(dark[1] < open[1] * 0.6F && dark[1] > 0.F,
            "the shadow darkens the background");
}

// Scattered point, spot and area lights and small emissive tiles over a
// floor, the many-light case the light tree is for.
dcc::PreviewScene many_lights(std::uint32_t lights, std::uint32_t tiles) {
    dcc::PreviewScene scene;
    auto floor = quad(0, 0, 0, 12);
    floor.draw = material(0.6F, 0.8F, 0.F);
    add_object(scene, floor);
    std::uint64_t h = 0x9E3779B97F4A7C15ULL;
    const auto next = [&h] {
        h ^= h >> 31U;
        h *= 0xBF58476D1CE4E5B9ULL;
        h ^= h >> 29U;
        return static_cast<float>(h >> 40U) * 0x1.0p-24F;
    };
    for (std::uint32_t i = 0; i < lights; ++i) {
        const auto type = i % 3 == 0   ? dcc::PreviewLightType::point
                          : i % 3 == 1 ? dcc::PreviewLightType::spot
                                       : dcc::PreviewLightType::area;
        auto light = light_of(
            type, 20.F + 60.F * next(),
            {next() * 20.F - 10.F, next() * 20.F - 10.F, 0.5F + next() * 2.F});
        light.radius = type == dcc::PreviewLightType::point ? 0.F : 0.1F;
        light.size = 0.4F;
        light.color = {0.5F + next() * 0.5F, 0.5F + next() * 0.5F,
                       0.5F + next() * 0.5F};
        scene.lights.push_back(light);
    }
    for (std::uint32_t i = 0; i < tiles; ++i) {
        auto tile = quad(next() * 20.F - 10.F, next() * 20.F - 10.F,
                         0.3F + next() * 1.5F, 0.08F);
        tile.draw = material(0.F, 1.F, 0.F);
        tile.draw.bsdf.emission_color = {1.F, 0.6F + 0.4F * next(), 0.4F};
        tile.draw.bsdf.emission_strength = 10.F + 40.F * next();
        add_object(scene, tile);
        scene.objects.back().ray_visibility &= ~dcc::kRayCamera;
    }
    return scene;
}

double image_mean(const Render &r) {
    double sum = 0.0;
    for (std::uint32_t y = 0; y < r.film.height; ++y)
        for (std::uint32_t x = 0; x < r.film.width; ++x)
            sum += r.pixel(x, y)[1];
    return sum / (r.film.width * r.film.height);
}

// The chances the light tree gives every leaf from a point sum to one, and
// its descent reaches each leaf that often.
void light_tree_probabilities_are_consistent() {
    const auto scene = many_lights(30, 60);
    const auto traced = dcc::build_trace_scene(input_for(scene));
    const auto &tree = traced->light_tree;
    require(tree.entries.size() == 30 + 120,
            "every positioned light and emissive triangle is in the tree");
    for (const Vec3 at :
         {Vec3{0.F, 0.F, 0.F}, Vec3{4.F, -3.F, 0.F}, Vec3{-9.F, 9.F, 0.F}}) {
        const LightReceiver r{at, {0.F, 0.F, 1.F}, false};
        std::vector<double> chance(tree.nodes.size(), 0.0);
        double total = 0.0;
        for (std::uint32_t n = 0; n < tree.nodes.size(); ++n)
            if (tree.nodes[n].leaf) {
                chance[n] = light_tree_pmf(tree, n, r);
                total += chance[n];
            }
        require(std::abs(total - 1.0) < 1e-4,
                "the tree's chances from a point sum to one");
        std::vector<double> seen(tree.nodes.size(), 0.0);
        constexpr int kDraws = 200000;
        for (int i = 0; i < kDraws; ++i) {
            const auto s = sample_light_tree(
                tree, r, (static_cast<float>(i) + 0.5F) / kDraws);
            require(s.leaf != kNoLeaf, "every draw reaches a leaf");
            require(std::abs(s.pmf - chance[s.leaf]) <= 1e-5F * s.pmf + 1e-9F,
                    "a descent's chance is the leaf's");
            seen[s.leaf] += 1.0 / kDraws;
        }
        for (std::uint32_t n = 0; n < tree.nodes.size(); ++n)
            require(std::abs(seen[n] - chance[n]) < 2e-3,
                    "the descent reaches each leaf as often as its chance");
    }
}

// One light chosen by the tree gives the same image as every light at every
// point with emitters by power (C4), and less noise than the flat emitter
// choice where most emitters are far away.
void light_tree_is_unbiased_and_cuts_noise() {
    const auto scene = many_lights(24, 80);
    auto settings = small_settings();
    settings.width = 24;
    settings.height = 24;
    settings.max_bounces = 2;
    auto camera = looking_down(9.F);
    camera.vertical_fov = 1.2F;
    auto off = settings;
    off.light_tree = false;
    const double tree =
        image_mean(render(input_for(scene), camera, settings, 384));
    const double all = image_mean(render(input_for(scene), camera, off, 192));
    std::cout << "many lights: tree " << tree << " every light " << all
              << '\n';
    require(std::abs(tree - all) < all * 0.02,
            "the light tree leaves the image unbiased");

    const auto tiles = many_lights(0, 300);
    auto close = looking_down(3.F);
    close.vertical_fov = 0.4F;
    const auto noise = [&](bool use_tree) {
        auto s = settings;
        s.max_bounces = 0;
        s.light_tree = use_tree;
        const auto r = render(input_for(tiles), close, s, 4);
        double sum = 0.0;
        for (std::uint32_t y = 0; y < s.height; ++y)
            for (std::uint32_t x = 1; x < s.width; ++x) {
                const double d = r.pixel(x, y)[1] - r.pixel(x - 1, y)[1];
                sum += d * d;
            }
        return std::sqrt(sum) / std::max(image_mean(r), 1e-9);
    };
    const double with = noise(true), flat = noise(false);
    std::cout << "300 emissive tiles, relative noise: tree " << with
              << " by power " << flat << '\n';
    require(with < flat * 0.7, "the light tree cuts many-emitter noise");
}

// A box with only a volume: its boundary lets rays through untouched.
MeshSpec fog_box(Vec3 lo, Vec3 hi, const dcc::VolumeInputs &volume) {
    auto box_mesh = box(lo, hi);
    box_mesh.draw = material(0.5F, 1.F, 0.F);
    box_mesh.draw.volume = volume;
    box_mesh.draw.volume.surface = false;
    return box_mesh;
}

// Volumes against closed forms: Beer-Lambert absorption on camera and
// shadow rays, emission per unit length, and a white furnace that a
// non-absorbing volume of any density or anisotropy leaves white.
void volumes_absorb_emit_and_conserve_energy() {
    // A sun straight down on a floor through a pure absorber one unit
    // thick, seen from above through the same slab: exp(-2 sigma).
    dcc::PreviewScene clear;
    auto floor = quad(0, 0, 0, 4);
    floor.draw = material(0.5F, 1.F, 0.F);
    floor.draw.bsdf.specular_level = 0.F;
    add_object(clear, floor);
    clear.lights.push_back({dcc::PreviewLightType::directional,
                            {1.F, 1.F, 1.F},
                            3.F,
                            {},
                            {0.F, 0.F, -1.F}});
    dcc::VolumeInputs absorber;
    absorber.density = 0.5F;
    absorber.color = {0.F, 0.F, 0.F};
    auto slab = clear;
    add_object(slab, fog_box({-3.F, -3.F, 1.F}, {3.F, 3.F, 2.F}, absorber));
    auto settings = small_settings();
    settings.max_bounces = 0;
    const auto camera = looking_down(5.F);
    const float lit =
        render(input_for(clear), camera, settings, 64).center()[1];
    const float dimmed =
        render(input_for(slab), camera, settings, 4096).center()[1];
    const float expected = lit * std::exp(-2.F * 0.5F);
    std::cout << "absorbing slab: " << dimmed << " expected " << expected
              << '\n';
    require(near(dimmed, expected, expected * 0.03F),
            "a pure absorber follows Beer-Lambert on camera and shadow rays");

    // Emission only, seen through two units of it: E L.
    dcc::PreviewScene glow;
    dcc::VolumeInputs light;
    light.emission_color = {1.F, 0.5F, 0.25F};
    light.emission_strength = 0.75F;
    add_object(glow, fog_box({-3.F, -3.F, 0.F}, {3.F, 3.F, 2.F}, light));
    const auto e = render(input_for(glow), camera, settings, 4).center();
    require(near(e[0], 1.5F, 1e-3F) && near(e[1], 0.75F, 1e-3F) &&
                near(e[2], 0.375F, 1e-3F),
            "volume emission is its strength per unit length");

    // A white furnace: a scattering sphere in uniform white light.
    for (const float g : {0.F, 0.6F}) {
        dcc::PreviewScene ball;
        const auto mesh = sphere(1.F, 32, 64);
        dcc::VolumeInputs cloud;
        cloud.density = 2.F;
        cloud.color = {1.F, 1.F, 1.F};
        cloud.anisotropy = g;
        auto draw = material(0.5F, 1.F, 0.F);
        draw.volume = cloud;
        draw.volume.surface = false;
        add_object(ball, {mesh.vertices, mesh.indices, draw});
        auto input = input_for(ball);
        input.ambient = {1.F, 1.F, 1.F};
        auto s = small_settings();
        s.max_bounces = 64;
        s.volume_bounces = 64;
        const float seen =
            render(input, looking_down(6.F), s, 1024).center()[1];
        std::cout << "white furnace cloud g " << g << ": " << seen << '\n';
        require(near(seen, 1.F, 0.03F),
                "a non-absorbing volume in a white furnace stays white");
        // Single scattering keeps less: the light that scatters twice.
        s.volume_bounces = 0;
        const float single =
            render(input, looking_down(6.F), s, 1024).center()[1];
        require(single < seen * 0.9F && single > 0.F,
                "single scattering loses the multiply scattered light");
    }
}

// A sphere lights a point as a point light of its power does, wherever it
// is wholly above the horizon; a sun's disc as a sun does, face on.
void sized_lights_match_their_points() {
    auto settings = small_settings();
    auto camera = looking_down(5.F);
    camera.vertical_fov = 1.F;
    const auto at = Vec3{0.F, 0.F, 3.F};
    auto sphere = light_of(dcc::PreviewLightType::point, 100.F, at);
    sphere.radius = 0.3F;
    const auto point = light_of(dcc::PreviewLightType::point, 100.F, at);
    // A corner, clear of the sphere seen from the camera.
    const auto soft =
        render(input_for(lit_floor(sphere)), camera, settings, 256)
            .pixel(0, 0);
    const auto hard =
        render(input_for(lit_floor(point)), camera, settings, 16).pixel(0, 0);
    require(near(soft[1], hard[1], hard[1] * 0.03F),
            "a sphere light lights as a point of its power");
    auto sun = light_of(dcc::PreviewLightType::directional, kPi, {});
    const auto sharp =
        render(input_for(lit_floor(sun)), looking_down(5.F), settings, 4);
    sun.angle = 0.2F;
    const auto disc =
        render(input_for(lit_floor(sun)), looking_down(5.F), settings, 256);
    require(
        near(disc.center()[1], sharp.center()[1], sharp.center()[1] * 0.03F),
        "a sun's disc gives its irradiance face on");
}

// Looking at a panel: its radiance is the power over pi times its area.
void panel_is_seen_at_its_radiance() {
    dcc::PreviewScene scene;
    auto panel = light_of(dcc::PreviewLightType::area, 30.F, {0.F, 0.F, 0.F});
    panel.direction = {0.F, 0.F, 1.F};
    panel.shape = dcc::AreaShape::rectangle;
    panel.size = 2.F;
    panel.size_y = 1.5F;
    panel.color = {1.F, 0.5F, 0.25F};
    scene.lights.push_back(panel);
    const auto r =
        render(input_for(scene), looking_down(5.F), small_settings(), 2);
    const float radiance = 30.F / (kPi * 3.F);
    const auto c = r.center();
    require(near(c[0], radiance, 1e-4F) && near(c[1], radiance * 0.5F, 1e-4F),
            "a panel is seen at P / (pi A)");
    panel.direction = {0.F, 0.F, -1.F};
    scene.lights[0] = panel;
    const auto back =
        render(input_for(scene), looking_down(5.F), small_settings(), 2);
    require(back.center()[0] == 0.F, "a panel emits from its front alone");
}

// A sphere light softens the edge of a shadow: a point on it that a point
// light leaves dark is partly lit.
void sphere_light_softens_shadows() {
    const auto edge_light = [](float radius) {
        auto scene = lit_floor(
            light_of(dcc::PreviewLightType::point, 200.F, {0.F, 0.F, 3.F}));
        scene.lights[0].radius = radius;
        // A blocker whose shadow edge falls on the floor's centre.
        const auto blocker = box({0.F, -2.F, 1.4F}, {2.F, 2.F, 1.5F});
        add_object(scene, {blocker.vertices, blocker.indices,
                           material(0.5F, 1.F, 0.F)});
        auto settings = small_settings();
        auto camera = looking_down(1.F);
        camera.position = {0.F, 0.F, 1.F};
        return render(input_for(scene), camera, settings, 256);
    };
    const auto hard = edge_light(0.F);
    const auto soft = edge_light(0.8F);
    // Columns left of centre are lit; right of it, under the blocker, only
    // light bounced off its underside arrives from a point light.
    const float hard_edge = hard.pixel(8, 4)[1] / hard.pixel(0, 4)[1];
    const float soft_edge = soft.pixel(8, 4)[1] / soft.pixel(0, 4)[1];
    std::cout << "shadow edge: point " << hard_edge << ", sphere " << soft_edge
              << '\n';
    require(hard_edge < 0.15F, "a point light's shadow is hard");
    require(soft_edge > hard_edge + 0.15F && soft_edge < 0.9F,
            "a sphere light's shadow has a penumbra");
}

void cryptomatte_tracks_sampled_coverage() {
    dcc::PreviewScene scene;
    add_object(scene, quad(0.F, 0.F, 0.F, 0.43F));
    const auto traced = dcc::build_trace_scene(input_for(scene));
    const auto settings = small_settings();
    auto film = dcc::make_trace_film(settings.width, settings.height);
    dcc::enable_trace_crypto(film, *traced);
    auto camera = looking_down(1.F);
    camera.vertical_fov = 1.2F;
    for (int i = 0; i < 16; ++i)
        require(dcc::trace_sample_pass(*traced, camera, settings, film),
                "Cryptomatte render cancelled unexpectedly");
    const auto layers = film.crypto.resolve(film.samples);
    require(layers.size() == 2 && !layers[0].names.empty(),
            "render did not attach Cryptomatte names");
    bool partial = false;
    for (std::size_t i = 0; i < film.rgba.size() / 4; ++i) {
        const float coverage = film.rgba[i * 4 + 3] / 16.F;
        require(near(layers[0].ranks[0][i * 4 + 1], coverage, 1e-6F),
                "Cryptomatte object coverage differs from actual camera hits");
        partial = partial || (coverage > 0.F && coverage < 1.F);
    }
    require(partial, "Cryptomatte fixture did not exercise antialiased edges");
    const auto before = film.crypto.objects;
    std::atomic<bool> cancel{true};
    require(
        !dcc::trace_sample_pass(*traced, camera, settings, film, &cancel) &&
            film.crypto.objects == before,
        "cancelled sample changed Cryptomatte coverage");
}

int main() {
    camera_background_cases(
        [](const dcc::TraceScene &scene, const dcc::TraceSettings &settings) {
            auto film = dcc::make_trace_film(settings.width, settings.height);
            for (int sample = 0; sample < 4; ++sample)
                (void)dcc::trace_sample_pass(scene, {}, settings, film);
            return film;
        });
    cryptomatte_tracks_sampled_coverage();
    directional_light_matches_rendered_shading();
    point_light_falls_off_with_distance_squared();
    occluder_casts_a_shadow();
    emission_is_seen_directly();
    aperture_is_sized_as_blender_sizes_it();
    depth_of_field_is_a_thin_lens();
    aperture_shapes();
    focus_objects();
    transmission_reflects_by_fresnel();
    glass_sphere_conserves_a_white_furnace();
    emission_colour_times_strength();
    painted_emission_strength();
    alpha_clips_and_blends();
    coat_sheen_and_specular_level();
    uniform_environment_lights_a_sphere();
    smooth_metal_mirrors_the_environment();
    environment_sampling_is_a_valid_density();
    camera_rays_see_the_background();
    subsurface_transmits_light();
    light_collections_follow_render_visibility();
    hidden_and_moved_objects();
    holdout_and_indirect_only();
    collection_instances_render();
    passes_are_deterministic_and_cancellable();
    winding_does_not_flatten_smooth_normals();
    tone_maps_are_monotonic_and_bounded();
    exposure_is_in_stops();
    denoiser_reduces_error_and_keeps_clean_images();
    invalid_input_is_rejected();
    film_passes_average_the_hits();
    gpu_textures_fit_the_budget();
    blender_passes_recombine_into_the_image();
    index_ao_and_mist_passes();
    passes_leave_the_image_alone();
    disk_light_irradiance();
    sized_lights_match_their_points();
    panel_is_seen_at_its_radiance();
    sphere_light_softens_shadows();
    emissive_meshes_are_sampled_as_lights();
    emission_sampling_choices();
    rectangle_light_irradiance();
    light_tree_probabilities_are_consistent();
    light_tree_is_unbiased_and_cuts_noise();
    volumes_absorb_emit_and_conserve_energy();
    shadow_catcher_keeps_only_shadows();
    flat_shading_uses_face_normals();
    std::cout << "path trace tests passed\n";
    return 0;
}
