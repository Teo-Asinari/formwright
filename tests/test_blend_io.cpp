// .blend import against fixtures that scripts/make_blend_fixtures.py writes
// with Blender 3.6, 4.2 and 5.1. Every expected number below comes from that
// script, so no Blender is needed to run this.

#include "blend_file.hpp"
#include "dcc/blend_io.hpp"
#include "dcc/scene_load.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using dcc::Vec3;
namespace fs = std::filesystem;

void require(bool ok, const std::string &why) {
    if (!ok)
        throw std::runtime_error(why);
}

bool near(float a, float b, float eps = 1e-4F) {
    return std::abs(a - b) <= eps;
}
bool near(Vec3 a, Vec3 b, float eps = 1e-4F) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}
float coded(float linear) { return std::pow(linear, 1.F / 2.2F); }

int object(const dcc::PreviewScene &scene, const std::string &name) {
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (scene.objects[i].name == name)
            return static_cast<int>(i);
    throw std::runtime_error("no object named " + name);
}

// Takes a C string: with a std::string parameter, GCC 14's
// -Wdangling-reference flags every `const auto &x = get(s, "literal")`.
const dcc::PreviewObject &get(const dcc::PreviewScene &scene,
                              const char *name) {
    return scene.objects[static_cast<std::size_t>(object(scene, name))];
}

// Every vertex an object's draws reference.
std::vector<dcc::PreviewVertex> vertices_of(const dcc::PreviewScene &scene,
                                            const std::string &name) {
    const auto &ob = get(scene, name.c_str());
    std::vector<dcc::PreviewVertex> out;
    for (std::uint32_t d = ob.first_draw; d < ob.first_draw + ob.draw_count;
         ++d) {
        const auto &draw = scene.draws[d];
        for (std::uint32_t i = 0; i < draw.index_count; ++i)
            out.push_back(scene.vertices[scene.indices[draw.first_index + i]]);
    }
    return out;
}

std::array<std::uint8_t, 4> texel(const dcc::PreviewScene &scene, int texture,
                                  std::uint32_t x, std::uint32_t y) {
    require(texture >= 0, "texture is bound");
    const auto &t = scene.textures[static_cast<std::size_t>(texture)];
    const auto i = (static_cast<std::size_t>(y) * t.width + x) * 4;
    return {t.rgba[i], t.rgba[i + 1], t.rgba[i + 2], t.rgba[i + 3]};
}

void hierarchy(const dcc::PreviewScene &s) {
    require(s.objects.front().name == "Scene Collection" &&
                s.objects.front().kind == dcc::PreviewNodeKind::collection,
            "the master collection is the root");
    require(get(s, "Props").kind == dcc::PreviewNodeKind::collection &&
                get(s, "Props").parent == 0,
            "Props sits under the scene collection");
    require(get(s, "Pair").parent == object(s, "Props"),
            "Pair sits under Props");
    require(get(s, "Ell").parent == object(s, "Pair"),
            "Ell sits under its parent object");
    require(get(s, "Hidden").hide_render && !get(s, "Pair").hide_render,
            "render visibility is carried");
    require(get(s, "Cam").type == dcc::PreviewObjectType::camera &&
                get(s, "Spot").type == dcc::PreviewObjectType::light,
            "object types are carried");
}

void pair_geometry(const dcc::PreviewScene &s) {
    // Local (2,0,0), scaled by 2, turned 90 degrees about Z, moved by
    // (1,2,3): Blender (1,6,3), which is (1,3,-6) Y-up. UV (1,0).
    const auto verts = vertices_of(s, "Pair");
    require(verts.size() == 12, "two quads make four triangles");
    const bool found =
        std::any_of(verts.begin(), verts.end(), [](const auto &v) {
            return near(v.position, {1.F, 3.F, -6.F}) && near(v.u, 1.F) &&
                   near(v.v, 0.F);
        });
    require(found, "Pair's corner lands where Blender puts it, with its UV");
    for (const auto &v : verts)
        require(near(v.normal, {0.F, 1.F, 0.F}), "Pair faces up");
}

void pair_materials(const dcc::PreviewScene &s) {
    const auto &ob = get(s, "Pair");
    require(ob.draw_count == 2, "one draw per material slot");
    const auto &red = s.draws[ob.first_draw];
    require(near(red.base_color, {coded(0.5F), coded(0.1F), coded(0.05F)},
                 1e-3F) &&
                near(red.roughness, 0.3F) && red.textures[0] < 0,
            "the Principled values come across, gamma coded");
    require(red.material >= 0 &&
                s.materials[static_cast<std::size_t>(red.material)].name ==
                    "Red",
            "a slot shows its named material");
    const auto &painted = s.draws[ob.first_draw + 1];
    const auto bl = texel(s, painted.textures[0], 0, 0);
    const auto tr = texel(s, painted.textures[0], 1, 1);
    require(bl[0] == 255 && bl[1] == 0 && tr[0] == 255 && tr[1] == 255,
            "the packed image loads with Blender's bottom-left origin");
    const auto rough = texel(s, painted.textures[1], 0, 0);
    require(rough[0] == rough[1] && std::abs(rough[0] - 64) <= 1,
            "roughness is the green channel through Separate Color");
    require(texel(s, painted.textures[2], 0, 0)[0] == 255,
            "metallic is the blue channel through Separate Color");
}

void ngon(const dcc::PreviewScene &s) {
    // The U has area 5; its parent scales it by 2. Its notch is empty.
    const auto verts = vertices_of(s, "Ell");
    float area = 0.F;
    for (std::size_t t = 0; t + 2 < verts.size(); t += 3) {
        const auto a = verts[t].position, b = verts[t + 1].position,
                   c = verts[t + 2].position;
        const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z};
        const Vec3 w{c.x - a.x, c.y - a.y, c.z - a.z};
        const Vec3 n{u.y * w.z - u.z * w.y, u.z * w.x - u.x * w.z,
                     u.x * w.y - u.y * w.x};
        area += 0.5F * std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        require(n.y > 0.F, "the n-gon keeps its winding");
    }
    require(near(area, 20.F, 1e-3F),
            "the U n-gon is covered exactly: " + std::to_string(area));
    const auto &glow = s.draws[get(s, "Ell").first_draw];
    require(near(glow.metallic, 1.F) && near(glow.roughness, 0.6F),
            "a second material's values");
    const auto &b = glow.bsdf;
    const Vec3 e{b.emission_color.x * b.emission_strength,
                 b.emission_color.y * b.emission_strength,
                 b.emission_color.z * b.emission_strength};
    require(glow.textures[5] < 0 && near(e, {1.F, 0.5F, 0.25F}, 0.01F),
            "emission comes across as its linear colour and strength");
}

void smooth_sphere(const dcc::PreviewScene &s) {
    for (const auto &v : vertices_of(s, "Ball")) {
        const Vec3 d{v.position.x, v.position.y - 5.F, v.position.z};
        const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const float dot =
            (d.x * v.normal.x + d.y * v.normal.y + d.z * v.normal.z) / len;
        require(dot > 0.98F, "smooth shading averages normals radially");
    }
}

void group_material(const dcc::PreviewScene &s) {
    // Through a Mix Shader (fac 0.2) into a node group whose Principled
    // BSDF takes its roughness from the group's inputs, and its colour from
    // the tint input mixed halfway with white.
    const auto &draw = s.draws[get(s, "Hidden").first_draw];
    require(near(draw.base_color, {coded(0.6F), coded(0.7F), coded(0.8F)},
                 1e-3F) &&
                near(draw.roughness, 0.7F),
            "a node group's inputs reach the BSDF inside it");
}

void collection_instance(const dcc::PreviewScene &s) {
    // Parts is excluded, so only the instance shows: Tri's (0,0,1) corner
    // less the (0,0,1) offset, at (10,0,0): (10,0,0) Y-up.
    require(std::none_of(s.objects.begin(), s.objects.end(),
                         [](const auto &o) { return o.name == "Parts"; }),
            "an excluded collection is skipped");
    const auto &tri = get(s, "Tri");
    require(tri.parent == object(s, "Copy"), "the copy sits under its empty");
    const auto verts = vertices_of(s, "Tri");
    require(verts.size() == 3 && near(verts[0].position, {10.F, 0.F, 0.F}),
            "the instance is placed by the empty less the offset");
}

void lights_and_camera(const dcc::PreviewScene &s, int version) {
    // The 5.1 fixture adds an area light; the older ones predate it.
    require(s.lights.size() == (version >= 501 ? 4U : 3U), "the lights");
    const auto &point =
        s.lights[static_cast<std::size_t>(dcc::preview_component_index(
            s.objects, object(s, "Point"), dcc::PreviewObjectType::light))];
    require(point.type == dcc::PreviewLightType::point &&
                near(point.intensity, 100.F) &&
                near(point.position, {0.F, 4.F, 0.F}) &&
                near(point.color, {1.F, 0.9F, 0.8F}),
            "point light");
    const auto &sun =
        s.lights[static_cast<std::size_t>(dcc::preview_component_index(
            s.objects, object(s, "Sun"), dcc::PreviewObjectType::light))];
    require(sun.type == dcc::PreviewLightType::directional &&
                near(sun.direction, {0.F, -1.F, 0.F}) &&
                near(sun.intensity, 3.F),
            "sun light");
    const auto &spot =
        s.lights[static_cast<std::size_t>(dcc::preview_component_index(
            s.objects, object(s, "Spot"), dcc::PreviewObjectType::light))];
    require(spot.type == dcc::PreviewLightType::spot &&
                near(spot.outer_cos, std::cos(0.5235988F)) &&
                near(spot.inner_cos, std::cos(0.2617994F)),
            "spot cone is the half angle, eased by the blend");
    require(s.cameras.size() == 1, "one camera");
    const auto &cam = s.cameras.front();
    const float fov =
        2.F * std::atan(std::tan(std::atan(18.F / 50.F)) * 9.F / 16.F);
    require(near(cam.display_size, 1.F), "Blender's display size");
    require(near(cam.position, {0.F, 0.F, 10.F}) &&
                near(cam.direction, {0.F, 0.F, -1.F}) &&
                near(cam.up, {0.F, 1.F, 0.F}) && near(cam.vertical_fov, fov) &&
                near(cam.near_clip, 0.5F) && near(cam.far_clip, 200.F),
            "camera pose and lens");
    require(near(s.ambient, {0.05F, 0.1F, 0.15F}),
            "world colour times strength");
}

// Custom properties, as add-ons store them, read without Blender.
void id_properties(const fs::path &path) {
    const auto file = dcc::blend::BlendFile::open(path);
    for (const auto &ob : file.ids(dcc::blend::block_code('O', 'B'))) {
        if (ob.sub("id").str("name") != "OBPair")
            continue;
        const auto p = dcc::blend::read_id_property(file, ob, "sculpts_");
        require(p.has_value(), "the custom property group is found");
        require(p->num("number", 0) == 3 && p->num("real", 0) == 0.5 &&
                    p->str("text") == "hi",
                "ints, floats and strings");
        const auto list = p->vec("list");
        require(list.size() == 2 && list[0] == 1.5 && list[1] == 2.5,
                "float arrays");
        const auto &items = p->items("items");
        require(items.size() == 2 && items[1].num("k", 0) == 2,
                "arrays of groups (a CollectionProperty)");
        require(!dcc::blend::read_id_property(file, ob, "absent"),
                "a missing property is absent");
        return;
    }
    throw std::runtime_error("no Pair object");
}

// The Principled BSDF's other inputs and a camera's depth of field, in the
// fixtures made since they were added (Blender 5.1).
// Blender's soft shadows and area lights: the point light's radius, the
// sun's angle, and a rectangle turned a quarter about Z and stretched by its
// object along its own X.
void soft_and_area_lights(const dcc::PreviewScene &s) {
    const auto light = [&](const char *name) -> const dcc::PreviewLight & {
        return s.lights[static_cast<std::size_t>(dcc::preview_component_index(
            s.objects, object(s, name), dcc::PreviewObjectType::light))];
    };
    require(near(light("Point").radius, 0.25F), "a point light's radius");
    require(near(light("Sun").angle, 2.F * 3.14159265F / 180.F),
            "a sun's angle");
    const auto &area = light("Area");
    require(area.type == dcc::PreviewLightType::area &&
                area.shape == dcc::AreaShape::rectangle &&
                near(area.intensity, 50.F) && near(area.size, 3.F) &&
                near(area.size_y, 0.5F),
            "an area light, sized by its object");
    require(near(area.position, {0.F, 3.F, -3.F}) &&
                near(area.direction, {0.F, -1.F, 0.F}) &&
                near(area.axis, {0.F, 0.F, -1.F}),
            "the area light faces down, its length along Blender's Y");
}

void principled_layers_and_depth_of_field(const dcc::PreviewScene &s) {
    const auto &b = s.draws[get(s, "Lens").first_draw].bsdf;
    require(near(b.transmission, 1.F) && near(b.ior, 1.33F) &&
                near(b.coat, 0.5F) && near(b.coat_roughness, 0.2F) &&
                near(b.sheen, 0.3F) && near(b.sheen_roughness, 0.4F) &&
                near(b.sheen_tint, {0.2F, 0.4F, 0.6F}) &&
                near(b.specular_level, 0.7F) &&
                near(b.specular_tint, {1.F, 0.5F, 0.25F}),
            "transmission, IOR, coat, sheen and specular come across");
    require(near(b.alpha, 0.6F) && b.alpha_mode == dcc::AlphaMode::blend,
            "from Blender 4.2 a material with alpha blends");
    const auto &cam = s.cameras.front();
    // Focused on the ball: its distance along the view, not the typed 7.
    require(cam.dof && near(cam.fstop, 4.F) &&
                near(cam.focus_distance, 10.F) &&
                cam.focus_object == object(s, "Ball"),
            "the camera's depth of field follows its focus object");
    require(cam.aperture_blades == 6 &&
                near(cam.aperture_rotation, 15.F * 3.14159265F / 180.F) &&
                near(cam.aperture_ratio, 1.5F),
            "the aperture's blades, rotation and ratio");
    require(s.draws[get(s, "Ell").first_draw].bsdf.emission_sampling ==
                dcc::EmissionSampling::front,
            "Cycles' Emission Sampling comes from the material's properties");
    require(s.draws[get(s, "Pair").first_draw].bsdf.emission_sampling ==
                dcc::EmissionSampling::automatic,
            "and is Auto where it was never set");
    const auto &fog = s.draws[get(s, "Fog").first_draw].volume;
    require(near(fog.density, 2.F) && near(fog.color, {0.8F, 0.6F, 0.4F}) &&
                near(fog.anisotropy, 0.3F) && !fog.surface,
            "a Principled Volume with no surface");
}

void fixture(const fs::path &path, int version, bool compressed) {
    dcc::BlendImportReport report;
    const auto s = dcc::import_blend(path, {}, &report);
    for (const auto &w : report.warnings)
        std::cout << "  " << w << '\n';
    require(report.blender_version == version,
            path.filename().string() + " version");
    require(report.compressed == compressed,
            path.filename().string() + " compression");
    hierarchy(s);
    pair_geometry(s);
    pair_materials(s);
    ngon(s);
    smooth_sphere(s);
    collection_instance(s);
    group_material(s);
    lights_and_camera(s, version);
    if (version >= 501) {
        principled_layers_and_depth_of_field(s);
        soft_and_area_lights(s);
    }
    id_properties(path);
    const bool noted = std::any_of(
        report.warnings.begin(), report.warnings.end(),
        [](const std::string &w) { return w.find("Subdivision") != w.npos; });
    require(noted, "the skipped modifier is reported");
    std::cout << path.filename().string() << ": " << s.objects.size()
              << " objects, " << report.triangles << " triangles, "
              << report.warnings.size() << " warnings\n";
}

// The camera frame keeps its size relative to the scene through framing
// and through a saved snapshot.
void camera_display_size(const dcc::PreviewScene &framed) {
    // Unframed, Blender's default display size of 1 comes across as is.
    const auto &shot = framed.cameras.front();
    require(shot.display_size > 0.F && shot.display_size < 0.2F,
            "framing shrinks the camera frame with the scene: " +
                std::to_string(shot.display_size));
    const auto path = fs::temp_directory_path() / "formwright_camera.andmesh";
    dcc::save_preview_scene(path, framed);
    const auto loaded = dcc::load_preview_scene(path);
    fs::remove(path);
    require(near(loaded.cameras.front().display_size, shot.display_size),
            "the snapshot keeps the display size");
}

// Damaged files must fail with an exception, never crash.
void damaged(const fs::path &raw) {
    std::ifstream in(raw, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in),
                                          std::istreambuf_iterator<char>()};
    for (const std::size_t keep : {std::size_t{5}, std::size_t{40},
                                   bytes.size() / 2, bytes.size() - 7}) {
        try {
            (void)dcc::blend::BlendFile::parse(
                {bytes.begin(),
                 bytes.begin() + static_cast<std::ptrdiff_t>(keep)});
        } catch (const std::runtime_error &) {
        }
    }
    std::uint32_t seed = 12345;
    for (int trial = 0; trial < 200; ++trial) {
        auto copy = bytes;
        for (int k = 0; k < 16; ++k) {
            seed = seed * 1664525U + 1013904223U;
            copy[seed % copy.size()] ^= static_cast<std::uint8_t>(seed >> 24);
        }
        // Through the whole import, so corrupt counts and pointers inside
        // intact blocks are exercised too.
        const auto path = fs::temp_directory_path() / "formwright_damaged.blend";
        {
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(copy.data()),
                      static_cast<std::streamsize>(copy.size()));
        }
        try {
            (void)dcc::import_blend(path);
        } catch (const std::exception &) {
        }
        fs::remove(path);
    }
}

} // namespace

int main(int argc, char **argv) {
    try {
        require(argc > 1, "usage: dcc_blend_io_tests FIXTURE_DIR");
        const fs::path dir = argv[1];
        fixture(dir / "scene_36.blend", 306, true);
        fixture(dir / "scene_42.blend", 402, true);
        fixture(dir / "scene_42_raw.blend", 402, false);
        fixture(dir / "scene_42_gzip.blend", 402, true);
        fixture(dir / "scene_51.blend", 501, true);
        require(dcc::is_blend_path("x/Y.BLEND") &&
                    dcc::is_loadable_scene_path("a.blend"),
                ".blend is an openable scene");
        const auto framed = dcc::load_scene_file(dir / "scene_51.blend");
        require(!framed.vertices.empty(), "load_scene_file opens .blend");
        camera_display_size(framed);
        damaged(dir / "scene_42_raw.blend");
        std::cout << "blend import tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
